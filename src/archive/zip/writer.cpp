// archive/zip's Writer, ported from Go 1.27.3's archive/zip/writer.go.
#include "internal.hpp"

#include <gopp/bufio.hpp>
#include <gopp/hash/crc32.hpp>
#include <gopp/strings.hpp>

#include <algorithm>

namespace gopp::zip {

const error errLongName = errors::detail::forever(errors::New("zip: FileHeader.Name too long"));
const error errLongExtra = errors::detail::forever(errors::New("zip: FileHeader.Extra too long"));

namespace {

// dirWriter: the writer of a directory, which takes no data.
struct dirWriter final : io::Writer {
    std::pair<isize, error> Write(std::span<const byte> b) override {
        if (b.empty()) return {0, nullptr};
        return {0, errors::New("zip: write to directory")};
    }
};

error writeHeader(io::Writer& w, const header& h);

}  // namespace

Writer::Writer(ptr<io::Writer> w) : cw_(make_ptr<countWriter>(make_ptr<bufio::Writer>(std::move(w)))) {}

Writer::~Writer() = default;

ptr<Writer> NewWriter(ptr<io::Writer> w) { return make_ptr<Writer>(std::move(w)); }

void Writer::SetOffset(int64 n) {
    if (cw_->count != 0) panic("zip: SetOffset called after data was written");
    cw_->count = n;
}

error Writer::Flush() { return dynamic_pointer_cast<bufio::Writer>(cw_->w)->Flush(); }

error Writer::SetComment(std::string_view comment) {
    if (comment.size() > uint16max) return errors::New("zip: Writer.Comment too long");
    comment_ = string(comment);
    return nullptr;
}

error Writer::Close() {
    if (last_ && !last_->closed) {
        if (auto err = last_->close()) return err;
        last_ = nullptr;
    }
    if (closed_) return errors::New("zip: writer closed twice");
    closed_ = true;

    // write central directory
    int64 start = cw_->count;
    bool usedZip64 = false;
    for (auto& hp : dir_) {
        FileHeader& h = hp->fh;
        // For the Central Directory, we always have the correct sizes.
        //
        // Implementations disagree on what triggers the inclusion of a Zip64
        // extra field: Info-ZIP only writes it if any size or offset EXCEEDS
        // 4GiB - 1, while libarchive writes it if any size REACHES OR EXCEEDS
        // 4GiB - 1, or if the offset EXCEEDS 4GiB - 1. The spec is ambiguous.
        //
        // We conservatively write Zip64 extra fields if any size or offset
        // REACHES OR EXCEEDS 4GiB - 1, to maximize compatibility with readers.
        // There is no ambiguity in parsing, so there is no downside to it.
        //
        // The spec is clear though that all and only the fields that REACH OR
        // EXCEED 4GiB - 1 are included in the Zip64 extra, once it's present.
        uint16 readerVersion = h.ReaderVersion;
        if (h.CompressedSize64 >= uint32max || h.UncompressedSize64 >= uint32max || hp->offset >= uint32max) {
            usedZip64 = true;
            readerVersion = std::max(readerVersion, zipVersion45);
            uint16 size = 0;
            byte buf[28];  // 2x uint16 + up to 3x uint64
            writeBuf eb{buf};
            eb.u16(zip64ExtraID);
            eb.u16(0);  // size to be filled out later
            if (h.UncompressedSize64 >= uint32max) {
                eb.u64(h.UncompressedSize64);
                size += 8;
            }
            if (h.CompressedSize64 >= uint32max) {
                eb.u64(h.CompressedSize64);
                size += 8;
            }
            if (hp->offset >= uint32max) {
                eb.u64(hp->offset);
                size += 8;
            }
            writeBuf sb{std::span<byte>(buf).subspan(2)};
            sb.u16(size);
            h.Extra = appendSpan(h.Extra, std::span<const byte>(buf, 4 + std::size_t(size)));
        }

        byte buf[directoryHeaderLen];
        writeBuf b{buf};
        b.u32(directoryHeaderSignature);
        b.u16(h.CreatorVersion);
        b.u16(readerVersion);
        b.u16(h.Flags);
        b.u16(h.Method);
        b.u16(h.ModifiedTime);
        b.u16(h.ModifiedDate);
        b.u32(h.CRC32);
        b.u32(uint32(std::min(h.CompressedSize64, uint32max)));
        b.u32(uint32(std::min(h.UncompressedSize64, uint32max)));
        b.u16(uint16(h.Name.size()));
        b.u16(uint16(h.Extra.len()));
        b.u16(uint16(h.Comment.size()));
        b.skip(4);  // skip disk number start and internal file attr (2x uint16)
        b.u32(h.ExternalAttrs);
        b.u32(uint32(std::min(hp->offset, uint32max)));
        if (auto [_, err] = cw_->Write(buf); err) return err;
        if (auto [_, err] = io::WriteString(*cw_, h.Name); err) return err;
        if (auto [_, err] = cw_->Write(h.Extra); err) return err;
        if (auto [_, err] = io::WriteString(*cw_, h.Comment); err) return err;
    }
    int64 end = cw_->count;

    uint64 records = uint64(dir_.size());
    uint64 size = uint64(end - start);
    uint64 offset = uint64(start);

    if (testHookCloseSizeOffset) testHookCloseSizeOffset(size, offset);

    // Emit the Zip64 EOCD records whenever any individual entry needed a Zip64
    // extra field, even if the EOCD's own fields fit in 32 bits, matching
    // Info-ZIP (but not libarchive). See APPNOTE 4.3.9.2: "when Zip64
    // extensions are in use, the EOCD64 record must be present."
    if (usedZip64 || records >= uint16max || size >= uint32max || offset >= uint32max) {
        byte buf[directory64EndLen + directory64LocLen];
        writeBuf b{buf};

        // zip64 end of central directory record
        b.u32(directory64EndSignature);
        b.u64(directory64EndLen - 12);  // length minus signature (uint32) and length fields (uint64)
        b.u16(zipVersion45);            // version made by
        b.u16(zipVersion45);            // version needed to extract
        b.u32(0);                       // number of this disk
        b.u32(0);                       // number of the disk with the start of the central directory
        b.u64(records);                 // total number of entries in the central directory on this disk
        b.u64(records);                 // total number of entries in the central directory
        b.u64(size);                    // size of the central directory
        b.u64(offset);                  // offset of start of central directory with respect to the starting disk number

        // zip64 end of central directory locator
        b.u32(directory64LocSignature);
        b.u32(0);              // number of the disk with the start of the zip64 end of central directory
        b.u64(uint64(end));    // relative offset of the zip64 end of central directory record
        b.u32(1);              // total number of disks

        if (auto [_, err] = cw_->Write(buf); err) return err;
    }

    // write end record
    byte buf[directoryEndLen];
    writeBuf b{buf};
    b.u32(directoryEndSignature);
    b.skip(4);                                        // skip over disk number and first disk number (2x uint16)
    b.u16(uint16(std::min(uint16max, records)));     // number of entries this disk
    b.u16(uint16(std::min(uint16max, records)));     // number of entries total
    b.u32(uint32(std::min(uint32max, size)));        // size of directory
    b.u32(uint32(std::min(uint32max, offset)));      // start of directory
    b.u16(uint16(comment_.size()));                   // byte size of EOCD comment
    if (auto [_, err] = cw_->Write(buf); err) return err;
    if (auto [_, err] = io::WriteString(*cw_, comment_); err) return err;

    return Flush();
}

std::pair<ptr<io::Writer>, error> Writer::Create(std::string_view name) {
    return CreateHeader(FileHeader{.Name = string(name), .Method = Deflate});
}

// prepare performs the bookkeeping operations required at the start of
// CreateHeader and CreateRaw.
error Writer::prepare() {
    if (last_ && !last_->closed) {
        if (auto err = last_->close()) return err;
    }
    return nullptr;
}

std::pair<ptr<io::Writer>, error> Writer::CreateHeader(FileHeader fh) {
    if (auto err = prepare()) return {nullptr, err};

    // The ZIP format has a sad state of affairs regarding character encoding.
    // Officially, the name and comment fields are supposed to be encoded
    // in CP-437 (which is mostly compatible with ASCII), unless the UTF-8
    // flag bit is set. However, there are several problems:
    //
    //	* Many ZIP readers still do not support UTF-8.
    //	* If the UTF-8 flag is cleared, several readers simply interpret the
    //	name and comment fields as whatever the local system encoding is.
    //
    // In order to avoid breaking readers without UTF-8 support,
    // we avoid setting the UTF-8 flag if the strings are CP-437 compatible.
    // However, if the strings require multibyte UTF-8 encoding and is a
    // valid UTF-8 string, then we set the UTF-8 bit.
    //
    // For the case, where the user explicitly wants to specify the encoding
    // as UTF-8, they will need to set the flag bit themselves.
    auto [utf8Valid1, utf8Require1] = detectUTF8(fh.Name);
    auto [utf8Valid2, utf8Require2] = detectUTF8(fh.Comment);
    if (fh.NonUTF8) {
        fh.Flags &= uint16(~0x800);
    } else if ((utf8Require1 || utf8Require2) && (utf8Valid1 && utf8Valid2)) {
        fh.Flags |= 0x800;
    }

    fh.CreatorVersion = uint16((fh.CreatorVersion & 0xff00) | zipVersion20);  // preserve compatibility byte
    fh.ReaderVersion = zipVersion20;

    // If Modified is set, this takes precedence over MS-DOS timestamp fields.
    if (!fh.Modified.IsZero()) {
        // Contrary to the FileHeader.SetModTime method, we intentionally
        // do not convert to UTC, because we assume the user intends to encode
        // the date using the specified timezone. A user may want this control
        // because many legacy ZIP readers interpret the timestamp according
        // to the local timezone.
        //
        // The timezone is only non-UTC if a user directly sets the Modified
        // field directly themselves. All other approaches sets UTC.
        std::tie(fh.ModifiedDate, fh.ModifiedTime) = timeToMsDosTime(fh.Modified);

        // Use "extended timestamp" format since this is what Info-ZIP uses.
        // Nearly every major ZIP implementation uses a different format,
        // but at least most seem to be able to understand the other formats.
        //
        // This format happens to be identical for both local and central header
        // if modification time is the only timestamp being encoded.
        byte mbuf[9];  // 2*SizeOf(uint16) + SizeOf(uint8) + SizeOf(uint32)
        uint32 mt = uint32(fh.Modified.Unix());
        writeBuf eb{mbuf};
        eb.u16(extTimeExtraID);
        eb.u16(5);   // Size: SizeOf(uint8) + SizeOf(uint32)
        eb.u8(1);    // Flags: ModTime
        eb.u32(mt);  // ModTime
        fh.Extra = appendSpan(fh.Extra, std::span<const byte>(mbuf));
    }

    ptr<io::Writer> ow;
    ptr<fileWriter> fw;
    auto h = make_ptr<header>();
    h->offset = uint64(cw_->count);

    if (fh.Name.ends_with("/")) {
        // Set the compression method to Store to ensure data length is truly zero,
        // which the writeHeader method always encodes for the size fields.
        // This is necessary as most compression formats have non-zero lengths
        // even when compressing an empty string.
        fh.Method = Store;
        fh.Flags &= uint16(~0x8);  // we will not write a data descriptor

        // Explicitly clear sizes as they have no meaning for directories.
        fh.CompressedSize = 0;
        fh.CompressedSize64 = 0;
        fh.UncompressedSize = 0;
        fh.UncompressedSize64 = 0;

        ow = make_ptr<dirWriter>();
        h->fh = std::move(fh);
    } else {
        fh.Flags |= 0x8;  // we will write a data descriptor

        fw = make_ptr<fileWriter>();
        fw->zipw = cw_;
        fw->compCount = make_ptr<countWriter>(cw_);
        fw->crc32 = crc32::NewIEEE();
        auto comp = compressor(fh.Method);
        if (!comp) return {nullptr, ErrAlgorithm};
        error err;
        std::tie(fw->comp, err) = comp(fw->compCount);
        if (err) return {nullptr, err};
        fw->rawCount = make_ptr<countWriter>(fw->comp);
        h->fh = std::move(fh);
        fw->h = h;
        ow = fw;
    }
    dir_.push_back(h);
    if (auto err = writeHeader(*cw_, *h)) return {nullptr, err};
    // If we're creating a directory, fw is nil.
    last_ = fw;
    return {ow, nullptr};
}

namespace {

error writeHeader(io::Writer& w, const header& hp) {
    const FileHeader& h = hp.fh;
    constexpr std::size_t maxUint16 = (1 << 16) - 1;
    if (h.Name.size() > maxUint16) return errLongName;
    if (h.Extra.len() > maxUint16) return errLongExtra;

    // The correct behavior of a streaming writer, implemented by Info-ZIP 3.0,
    // would be to write 0xFFFFFFFF in the size fields and then write a Zip64
    // extra field with the sizes at zero (to signal they are stored in a ZIP64
    // data descriptor, in case the file is > 4GiB).
    //
    // We don't do that, and instead write zeroes directly in the size fields,
    // because that wastes 28 bytes for every file smaller than 4GiB, and
    // because it would change the encoding of nearly every zip file created by
    // archive/zip. (No one should rely on it being stable, but still.)
    //
    // Anyway, the Local File Header is not that important, as the Central
    // Directory is authoritative, and there we always write the correct sizes.
    //
    // If we do know the sizes, because [Writer.CreateRaw] is used and the data
    // descriptor flag is not set, then we write them to the header. If either
    // size reaches 4GiB, we write 0xFFFFFFFF placeholders and a Zip64 extra
    // field with BOTH sizes, per the spec and matching Info-ZIP. Note this is
    // different from the Central Directory Zip64 extra field logic, somehow.
    //
    // (One final interesting case that doesn't apply to us: if the input is
    // streaming but the output is seekable, Info-ZIP always writes Zip64 extra
    // fields, and then goes back and patches in the sizes, even for files < 4GiB.)

    byte zip64ExtraInfo[20];  // 2x uint16 + 2x uint64
    std::size_t zip64Len = 0;
    uint16 readerVersion = h.ReaderVersion;
    bool noDataDescriptor = hp.raw && !h.hasDataDescriptor();
    if (noDataDescriptor && (h.CompressedSize64 > uint32max || h.UncompressedSize64 > uint32max)) {
        readerVersion = std::max(readerVersion, zipVersion45);
        zip64Len = sizeof zip64ExtraInfo;
        writeBuf b{zip64ExtraInfo};
        b.u16(zip64ExtraID);
        b.u16(16);  // size of Zip64 extra field data
        b.u64(h.UncompressedSize64);
        b.u64(h.CompressedSize64);
    }

    byte buf[fileHeaderLen];
    writeBuf b{buf};
    b.u32(fileHeaderSignature);
    b.u16(readerVersion);
    b.u16(h.Flags);
    b.u16(h.Method);
    b.u16(h.ModifiedTime);
    b.u16(h.ModifiedDate);
    if (noDataDescriptor) {
        b.u32(h.CRC32);
        if (zip64Len > 0) {
            b.u32(uint32(uint32max));
            b.u32(uint32(uint32max));
        } else {
            b.u32(uint32(h.CompressedSize64));
            b.u32(uint32(h.UncompressedSize64));
        }
    } else {
        b.u32(0);  // crc32
        b.u32(0);  // compressed size
        b.u32(0);  // uncompressed size
    }
    b.u16(uint16(h.Name.size()));
    b.u16(uint16(h.Extra.len() + zip64Len));
    if (auto [_, err] = w.Write(buf); err) return err;
    if (auto [_, err] = io::WriteString(w, h.Name); err) return err;
    if (auto [_, err] = w.Write(h.Extra); err) return err;
    if (auto [_, err] = w.Write(std::span<const byte>(zip64ExtraInfo, zip64Len)); err) return err;
    return nullptr;
}

}  // namespace

std::pair<ptr<io::Writer>, error> Writer::CreateRaw(FileHeader fh) {
    if (auto err = prepare()) return {nullptr, err};

    fh.CompressedSize = uint32(std::min(fh.CompressedSize64, uint32max));
    fh.UncompressedSize = uint32(std::min(fh.UncompressedSize64, uint32max));

    auto h = make_ptr<header>();
    h->offset = uint64(cw_->count);
    h->raw = true;
    h->fh = std::move(fh);
    dir_.push_back(h);
    if (auto err = writeHeader(*cw_, *h)) return {nullptr, err};

    if (h->fh.Name.ends_with("/")) {
        last_ = nullptr;
        return {make_ptr<dirWriter>(), nullptr};
    }

    auto fw = make_ptr<fileWriter>();
    fw->h = h;
    fw->zipw = cw_;
    last_ = fw;
    return {fw, nullptr};
}

error Writer::Copy(const zip::File& f) {
    auto [r, err] = f.OpenRaw();
    if (err) return err;
    auto [fw, cerr] = CreateRaw(f);
    if (cerr) return cerr;
    auto [_, werr] = io::Copy(*fw, *r);
    return werr;
}

void Writer::RegisterCompressor(uint16 method, Compressor comp) { compressors_[method] = std::move(comp); }

error Writer::AddFS(fs::FS& fsys) {
    return fs::WalkDir(fsys, ".", [&](std::string_view name, const ptr<fs::DirEntry>& d, error err) -> error {
        if (err) return err;
        if (name == ".") return nullptr;
        auto [info, ierr] = d->Info();
        if (ierr) return ierr;
        if (!d->IsDir() && !info->Mode().IsRegular()) return errors::New("zip: cannot add non-regular file");
        auto [h, herr] = FileInfoHeader(*info);
        if (herr) return herr;
        h.Name = string(name);
        if (d->IsDir()) h.Name = h.Name + "/";
        h.Method = Deflate;
        auto [fw, cerr] = CreateHeader(std::move(h));
        if (cerr) return cerr;
        if (d->IsDir()) return nullptr;
        auto [f, oerr] = fsys.Open(name);
        if (oerr) return oerr;
        auto [_, copyErr] = io::Copy(*fw, *f);
        f->Close();
        return copyErr;
    });
}

Compressor Writer::compressor(uint16 method) const {
    if (auto it = compressors_.find(method); it != compressors_.end() && it->second) return it->second;
    return zip::compressor(method);
}

}  // namespace gopp::zip
