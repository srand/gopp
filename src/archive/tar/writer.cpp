// archive/tar's Writer, ported from Go 1.27.3's archive/tar/writer.go.
#include "internal.hpp"

#include <gopp/fmt.hpp>
#include <gopp/path.hpp>
#include <gopp/strings.hpp>

#include <algorithm>

namespace gopp::tar {

namespace {

constexpr byte zeroBlock[blockSize] = {};

// zeroWriter may only be written with NULs, otherwise it returns errWriteHole.
struct zeroWriter final : io::Writer {
    std::pair<isize, error> Write(std::span<const byte> b) override {
        for (std::size_t i = 0; i < b.size(); i++) {
            if (b[i] != 0) return {isize(i), errWriteHole};
        }
        return {isize(b.size()), nullptr};
    }
};

// ensureEOF checks whether r is at EOF, reporting ErrWriteTooLong if not so.
error ensureEOF(io::Reader& r) {
    byte b[1] = {0};
    auto [n, err] = tryReadFull(r, b);
    if (n > 0) return ErrWriteTooLong;
    if (err == io::EOF_) return nullptr;
    return err;
}

}  // namespace

Writer::Writer(ptr<io::Writer> w) : w_(w), curr_(make_ptr<regFileWriter>(std::move(w), 0)) {}

Writer::~Writer() = default;

ptr<Writer> NewWriter(ptr<io::Writer> w) { return make_ptr<Writer>(std::move(w)); }

error Writer::Flush() {
    if (err_) return err_;
    if (int64 nb = curr_->logicalRemaining(); nb > 0) return fmt::Errorf("archive/tar: missed writing {} bytes", nb);
    if (std::tie(std::ignore, err_) = w_->Write(std::span<const byte>(zeroBlock, std::size_t(pad_))); err_) return err_;
    pad_ = 0;
    return nullptr;
}

error Writer::WriteHeader(const Header& hdr) {
    if (auto err = Flush()) return err;
    hdr_ = hdr;  // copy of the Header

    // Avoid usage of the legacy TypeRegA flag, and automatically promote
    // it to use TypeReg or TypeDir.
    if (hdr_.Typeflag == TypeRegA) hdr_.Typeflag = hdr_.Name.ends_with("/") ? TypeDir : TypeReg;

    // Round ModTime and ignore AccessTime and ChangeTime unless
    // the format is explicitly chosen.
    // This ensures nominal usage of WriteHeader (without specifying the format)
    // does not always result in the PAX format being chosen, which
    // causes a 1KiB increase to every header.
    if (hdr_.Format == FormatUnknown) {
        hdr_.ModTime = hdr_.ModTime.Round(time::Second);
        hdr_.AccessTime = time::Time();
        hdr_.ChangeTime = time::Time();
    }

    auto [allowed, paxHdrs, err] = allowedFormats(hdr_);
    if (allowed.has(FormatUSTAR)) {
        err_ = writeUSTARHeader(hdr_);
        return err_;
    }
    if (allowed.has(FormatPAX)) {
        err_ = writePAXHeader(hdr_, paxHdrs);
        return err_;
    }
    if (allowed.has(FormatGNU)) {
        err_ = writeGNUHeader(hdr_);
        return err_;
    }
    return err;  // non-fatal error
}

error Writer::writeUSTARHeader(Header& hdr) {
    // Check if we can use USTAR prefix/suffix splitting.
    string namePrefix;
    if (auto [prefix, suffix, ok] = splitUSTARPath(hdr.Name); ok) {
        namePrefix = prefix;
        hdr.Name = suffix;
    }

    // Pack the main header.
    formatter f;
    templateV7Plus(
        hdr, [&](std::span<byte> b, std::string_view s) { f.formatString(b, s); },
        [&](std::span<byte> b, int64 x) { f.formatOctal(b, x); });
    block& blk = asBlock(blk_);
    f.formatString(blk.toUSTAR().prefix(), namePrefix);
    blk.setFormat(FormatUSTAR);
    if (f.err) return f.err;  // should never happen since header is validated
    return writeRawHeader(hdr.Size, hdr.Typeflag);
}

error Writer::writePAXHeader(Header& hdr, const paxMap& paxHdrs) {
    string realName = hdr.Name;

    // Sparse files aren't written: Go's support is disabled
    // (https://golang.org/issue/22735).

    // Write PAX records to the output.
    bool isGlobal = hdr.Typeflag == TypeXGlobalHeader;
    if (!paxHdrs.empty() || isGlobal) {
        // Write each record to a buffer; the map's keys are sorted, for
        // deterministic ordering.
        std::string buf;
        for (auto& [k, v] : paxHdrs) {
            auto [rec, err] = formatPAXRecord(k, v);
            if (err) return err;
            buf += rec.view();
        }

        // Write the extended header file.
        string name;
        byte flag;
        if (isGlobal) {
            name = realName;
            if (name.empty()) name = "GlobalHead.0.0"_s;
            flag = TypeXGlobalHeader;
        } else {
            auto [dir, file] = path::Split(realName);
            name = path::Join(dir, "PaxHeaders.0", file);
            flag = TypeXHeader;
        }
        if (buf.size() > std::size_t(maxSpecialFileSize)) return ErrFieldTooLong;
        if (auto err = writeRawFile(name, buf, flag, FormatPAX); err || isGlobal) return err;  // global headers return here
    }

    // Pack the main header.
    formatter f;  // ignore errors since they are expected
    templateV7Plus(
        hdr, [&](std::span<byte> b, const string& s) { f.formatString(b, toASCII(s)); },
        [&](std::span<byte> b, int64 x) { f.formatOctal(b, x); });
    asBlock(blk_).setFormat(FormatPAX);
    return writeRawHeader(hdr.Size, hdr.Typeflag);
}

error Writer::writeGNUHeader(Header& hdr) {
    // Use long-link files if Name or Linkname exceeds the field size.
    constexpr std::string_view longName = "././@LongLink";
    if (hdr.Name.size() > std::size_t(nameSize)) {
        std::string data = std::string(hdr.Name.view()) + '\0';
        if (auto err = writeRawFile(longName, data, TypeGNULongName, FormatGNU)) return err;
    }
    if (hdr.Linkname.size() > std::size_t(nameSize)) {
        std::string data = std::string(hdr.Linkname.view()) + '\0';
        if (auto err = writeRawFile(longName, data, TypeGNULongLink, FormatGNU)) return err;
    }

    // Pack the main header. Sparse files aren't written: Go's support is
    // disabled (https://golang.org/issue/22735).
    formatter f;  // ignore errors since they are expected
    templateV7Plus(
        hdr, [&](std::span<byte> b, std::string_view s) { f.formatString(b, s); },
        [&](std::span<byte> b, int64 x) { f.formatNumeric(b, x); });
    block& blk = asBlock(blk_);
    if (!hdr.AccessTime.IsZero()) f.formatNumeric(blk.toGNU().accessTime(), hdr.AccessTime.Unix());
    if (!hdr.ChangeTime.IsZero()) f.formatNumeric(blk.toGNU().changeTime(), hdr.ChangeTime.Unix());
    blk.setFormat(FormatGNU);
    return writeRawHeader(hdr.Size, hdr.Typeflag);
}

// templateV7Plus fills out the V7 fields of a block using values from hdr.
// It also fills out fields (uname, gname, devmajor, devminor) that are
// shared in the USTAR, PAX, and GNU formats using the provided formatters.
//
// The block is only valid until the next call to
// templateV7Plus or writeRawFile.
template <typename FS, typename FN>
void Writer::templateV7Plus(const Header& hdr, FS fmtStr, FN fmtNum) {
    block& blk = asBlock(blk_);
    blk.reset();

    time::Time modTime = hdr.ModTime;
    if (modTime.IsZero()) modTime = time::Unix(0, 0);

    auto v7 = blk.toV7();
    v7.typeFlag()[0] = hdr.Typeflag;
    fmtStr(v7.name(), hdr.Name);
    fmtStr(v7.linkName(), hdr.Linkname);
    fmtNum(v7.mode(), hdr.Mode);
    fmtNum(v7.uid(), int64(hdr.Uid));
    fmtNum(v7.gid(), int64(hdr.Gid));
    fmtNum(v7.size(), hdr.Size);
    fmtNum(v7.modTime(), modTime.Unix());

    auto ustar = blk.toUSTAR();
    fmtStr(ustar.userName(), hdr.Uname);
    fmtStr(ustar.groupName(), hdr.Gname);
    fmtNum(ustar.devMajor(), hdr.Devmajor);
    fmtNum(ustar.devMinor(), hdr.Devminor);
}

// writeRawFile writes a minimal file with the given name and flag type.
// It uses format to encode the header format and will write data as the body.
// It uses default values for all of the other fields (as BSD and GNU tar does).
error Writer::writeRawFile(std::string_view nameIn, std::string_view data, byte flag, Format format) {
    block& blk = asBlock(blk_);
    blk.reset();

    // Best effort for the filename.
    string name = toASCII(string(nameIn));
    if (name.size() > std::size_t(nameSize)) name = name.slice(0, std::size_t(nameSize));
    name = strings::TrimRight(name, "/");

    formatter f;
    auto v7 = blk.toV7();
    v7.typeFlag()[0] = flag;
    f.formatString(v7.name(), name);
    f.formatOctal(v7.mode(), 0);
    f.formatOctal(v7.uid(), 0);
    f.formatOctal(v7.gid(), 0);
    f.formatOctal(v7.size(), int64(data.size()));  // must be < 8GiB
    f.formatOctal(v7.modTime(), 0);
    blk.setFormat(format);
    if (f.err) return f.err;  // only occurs if size condition is violated

    // Write the header and data.
    if (auto err = writeRawHeader(int64(data.size()), flag)) return err;
    auto [_, err] = io::WriteString(*this, data);
    return err;
}

// writeRawHeader writes the value of the block, regardless of its value.
// It sets up the Writer such that it can accept a file of the given size.
// If the flag is a special header-only flag, then the size is treated as zero.
error Writer::writeRawHeader(int64 size, byte flag) {
    if (auto err = Flush()) return err;
    if (auto [_, err] = w_->Write(std::span<const byte>(blk_, blockSize)); err) return err;
    if (isHeaderOnlyType(flag)) size = 0;
    curr_ = make_ptr<regFileWriter>(w_, size);
    pad_ = blockPadding(size);
    return nullptr;
}

error Writer::AddFS(fs::FS& fsys) {
    return fs::WalkDir(fsys, ".", [&](std::string_view name, const ptr<fs::DirEntry>& d, error err) -> error {
        if (err) return err;
        if (name == ".") return nullptr;
        auto [info, ierr] = d->Info();
        if (ierr) return ierr;
        string linkTarget;
        if (auto typ = d->Type(); typ == fs::ModeSymlink) {
            error lerr;
            std::tie(linkTarget, lerr) = fs::ReadLink(fsys, name);
            if (lerr) return lerr;
        } else if (!typ.IsRegular() && typ != fs::ModeDir) {
            return errors::New("tar: cannot add non-regular file");
        }
        auto [h, herr] = FileInfoHeader(*info, linkTarget);
        if (herr) return herr;
        h.Name = string(name);
        if (d->IsDir()) h.Name = h.Name + "/";
        if (auto err = WriteHeader(h)) return err;
        if (!d->Type().IsRegular()) return nullptr;
        auto [f, oerr] = fsys.Open(name);
        if (oerr) return oerr;
        auto [_, cerr] = io::Copy(*this, *f);
        f->Close();
        return cerr;
    });
}

std::pair<isize, error> Writer::Write(std::span<const byte> b) {
    if (err_) return {0, err_};
    auto [n, err] = curr_->Write(b);
    if (err && err != ErrWriteTooLong) err_ = err;
    return {n, err};
}

std::pair<int64, error> Writer::readFrom(io::Reader& r) {
    if (err_) return {0, err_};
    auto [n, err] = curr_->ReadFrom(r);
    if (err && err != ErrWriteTooLong) err_ = err;
    return {n, err};
}

error Writer::Close() {
    if (err_ == ErrWriteAfterClose) return nullptr;
    if (err_) return err_;

    // Trailer: two zero blocks.
    error err = Flush();
    for (int i = 0; i < 2 && !err; i++) std::tie(std::ignore, err) = w_->Write(std::span<const byte>(zeroBlock, blockSize));

    // Ensure all future actions are invalid.
    err_ = ErrWriteAfterClose;
    return err;  // report IO errors
}

std::pair<isize, error> regFileWriter::Write(std::span<const byte> b) {
    bool overwrite = int64(b.size()) > nb;
    if (overwrite) b = b.first(std::size_t(nb));
    isize n = 0;
    error err;
    if (!b.empty()) {
        std::tie(n, err) = w->Write(b);
        nb -= int64(n);
    }
    if (err) return {n, err};
    if (overwrite) return {n, ErrWriteTooLong};
    return {n, nullptr};
}

std::pair<int64, error> regFileWriter::ReadFrom(io::Reader& r) { return io::Copy(*this, r); }

std::pair<isize, error> sparseFileWriter::Write(std::span<const byte> b) {
    bool overwrite = int64(b.size()) > logicalRemaining();
    if (overwrite) b = b.first(std::size_t(logicalRemaining()));

    auto b0 = b;
    int64 endPos = pos + int64(b.size());
    error err;
    while (endPos > pos && !err) {
        isize nf = 0;  // bytes written in fragment
        int64 dataStart = sp[0].Offset, dataEnd = sp[0].endOffset();
        if (pos < dataStart) {  // in a hole fragment
            auto bf = b.first(std::size_t(std::min(int64(b.size()), dataStart - pos)));
            std::tie(nf, err) = zeroWriter().Write(bf);
        } else {  // in a data fragment
            auto bf = b.first(std::size_t(std::min(int64(b.size()), dataEnd - pos)));
            std::tie(nf, err) = fw->Write(bf);
        }
        b = b.subspan(std::size_t(nf));
        pos += int64(nf);
        if (pos >= dataEnd && sp.len() > 1) sp = sp.Sub(1);  // ensure last fragment always remains
    }

    isize n = isize(b0.size() - b.size());
    if (err == ErrWriteTooLong) return {n, errMissData};  // not possible; implies bug in validation logic
    if (err) return {n, err};
    if (logicalRemaining() == 0 && physicalRemaining() > 0) return {n, errUnrefData};  // not possible; implies bug in validation logic
    if (overwrite) return {n, ErrWriteTooLong};
    return {n, nullptr};
}

std::pair<int64, error> sparseFileWriter::ReadFrom(io::Reader& r) {
    auto* rs = dynamic_cast<io::Seeker*>(&r);
    if (rs) {
        if (auto [_, err] = rs->Seek(0, io::SeekCurrent); err) rs = nullptr;  // not all io.Seeker can really seek
    }
    if (!rs) return io::Copy(*this, r);

    bool readLastByte = false;
    int64 pos0 = pos;
    error err;
    while (logicalRemaining() > 0 && !readLastByte && !err) {
        int64 nf;  // size of fragment
        int64 dataStart = sp[0].Offset, dataEnd = sp[0].endOffset();
        if (pos < dataStart) {  // in a hole fragment
            nf = dataStart - pos;
            if (physicalRemaining() == 0) {
                readLastByte = true;
                nf--;
            }
            std::tie(std::ignore, err) = rs->Seek(nf, io::SeekCurrent);
        } else {  // in a data fragment
            nf = dataEnd - pos;
            std::tie(nf, err) = io::CopyN(*fw, r, nf);
        }
        pos += nf;
        if (pos >= dataEnd && sp.len() > 1) sp = sp.Sub(1);  // ensure last fragment always remains
    }

    // If the last fragment is a hole, then seek to 1-byte before EOF, and
    // read a single byte to ensure the file is the right size.
    if (readLastByte && !err) {
        byte b[1] = {0};
        std::tie(std::ignore, err) = mustReadFull(r, b);
        pos++;
    }

    int64 n = pos - pos0;
    if (err == io::EOF_) return {n, io::ErrUnexpectedEOF};
    if (err == ErrWriteTooLong) return {n, errMissData};  // not possible; implies bug in validation logic
    if (err) return {n, err};
    if (logicalRemaining() == 0 && physicalRemaining() > 0) return {n, errUnrefData};  // not possible; implies bug in validation logic
    return {n, ensureEOF(r)};
}

}  // namespace gopp::tar
