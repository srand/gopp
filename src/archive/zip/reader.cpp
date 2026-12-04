// archive/zip's Reader, ported from Go 1.27.3's archive/zip/reader.go.
#include "internal.hpp"

#include "../../internal/godebug.hpp"

#include <gopp/bufio.hpp>
#include <gopp/fmt.hpp>
#include <gopp/hash/crc32.hpp>
#include <gopp/os.hpp>
#include <gopp/path.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/slices.hpp>
#include <gopp/strings.hpp>

#include <algorithm>
#include <mutex>
#include <set>
#include <unordered_map>

namespace gopp::zip {

const error ErrFormat = errors::detail::forever(errors::New("zip: not a valid zip file"));
const error ErrAlgorithm = errors::detail::forever(errors::New("zip: unsupported compression algorithm"));
const error ErrChecksum = errors::detail::forever(errors::New("zip: checksum error"));
const error ErrInsecurePath = errors::detail::forever(errors::New("zip: insecure file path"));

namespace {

// dirReader: the contents of a directory, which only has an error.
struct dirReader final : io::ReadCloser {
    explicit dirReader(error err) : err(std::move(err)) {}
    std::pair<isize, error> Read(std::span<byte>) override { return {0, err}; }
    error Close() override { return nullptr; }
    error err;
};

// GODEBUG=zipinsecurepath.
bool zipInsecurePathOff() { return godebug::value("zipinsecurepath") == "0"; }

// split: the directory and element of a valid name, and whether it ended in
// a slash.
std::tuple<std::string_view, std::string_view, bool> split(std::string_view name) {
    bool isDir = name.ends_with('/');
    if (isDir) name.remove_suffix(1);
    auto i = name.rfind('/');
    if (i == name.npos) return {".", name, isDir};
    return {name.substr(0, i), name.substr(i + 1), isDir};
}

int fileEntryCompare(std::string_view x, std::string_view y) {
    auto [xdir, xelem, _x] = split(x);
    auto [ydir, yelem, _y] = split(y);
    if (xdir != ydir) return strings::Compare(xdir, ydir);
    return strings::Compare(xelem, yelem);
}

// The FileInfo and DirEntry of a directory of the file list.
class dirInfo final : public fs::FileInfo, public fs::DirEntry {
public:
    explicit dirInfo(fileListEntry e) : e_(std::move(e)) {}

    string Name() const override {
        auto [_, elem, __] = split(e_.name);
        return string(elem);
    }
    int64 Size() const override { return 0; }
    fs::FileMode Mode() const override { return fs::ModeDir | 0555; }
    fs::FileMode Type() const override { return fs::ModeDir; }
    bool IsDir() const override { return true; }
    time::Time ModTime() const override {
        if (!e_.file) return time::Time();
        return e_.file->Modified.UTC();
    }
    std::pair<ptr<fs::FileInfo>, error> Info() const override {
        return {ptr<fs::FileInfo>(const_cast<dirInfo*>(this)), nullptr};
    }

private:
    fileListEntry e_;
};

// The FileInfo of an entry of the file list, which is also its DirEntry.
std::pair<ptr<fs::DirEntry>, error> stat(const fileListEntry& f) {
    if (f.isDup) return {nullptr, errors::New(f.name + ": duplicate entries in zip file")};
    if (!f.isDir) return {make_ptr<headerFileInfo>(*f.file), nullptr};
    return {make_ptr<dirInfo>(f), nullptr};
}

// openDir: a directory of the file list, opened.
struct openDir final : fs::ReadDirFile {
    openDir(fileListEntry e, std::vector<fileListEntry> files) : e(std::move(e)), files(std::move(files)) {}

    error Close() override { return nullptr; }
    std::pair<ptr<fs::FileInfo>, error> Stat() override {
        auto [d, err] = stat(e);
        if (err) return {nullptr, err};
        return {dynamic_pointer_cast<fs::FileInfo>(d), nullptr};
    }
    std::pair<isize, error> Read(std::span<byte>) override {
        return {0, make_ptr<fs::PathError>("read", e.name, errors::New("is a directory"))};
    }

    std::pair<std::vector<ptr<fs::DirEntry>>, error> ReadDir(int count) override {
        isize n = isize(files.size()) - offset;
        if (count > 0 && n > count) n = count;
        if (n == 0) {
            if (count <= 0) return {{}, nullptr};
            return {{}, io::EOF_};
        }
        std::vector<ptr<fs::DirEntry>> list(static_cast<std::size_t>(n));
        for (std::size_t i = 0; i < list.size(); i++) {
            auto [s, err] = stat(files[std::size_t(offset) + i]);
            if (err) return {{}, err};
            if (auto name = s->Name(); name == "." || !fs::ValidPath(name)) {
                return {{},
                        make_ptr<fs::PathError>("readdir", e.name,
                                                fmt::Errorf("invalid file name: {}", files[std::size_t(offset) + i].name))};
            }
            list[i] = s;
        }
        offset += n;
        return {std::move(list), nullptr};
    }

    fileListEntry e;
    std::vector<fileListEntry> files;
    isize offset = 0;
};

}  // namespace

std::pair<ptr<ReadCloser>, error> OpenReader(std::string_view name) {
    auto [f, err] = os::Open(name);
    if (err) return {nullptr, err};
    auto [fi, serr] = f->Stat();
    if (serr) {
        f->Close();
        return {nullptr, serr};
    }
    auto r = make_ptr<ReadCloser>();
    if (auto ierr = r->init(f, fi->Size()); ierr && ierr != ErrInsecurePath) {
        f->Close();
        return {nullptr, ierr};
    } else {
        r->f_ = f;
        return {r, ierr};
    }
}

std::pair<ptr<Reader>, error> NewReader(ptr<io::ReaderAt> r, int64 size) {
    if (size < 0) return {nullptr, errors::New("zip: size cannot be negative")};
    auto zr = make_ptr<Reader>();
    if (auto err = zr->init(std::move(r), size); err && err != ErrInsecurePath) return {nullptr, err};
    else return {zr, err};
}

Reader::Reader() : decompressors_(make_ptr<decompressorTable>()) {}

Reader::~Reader() = default;

error Reader::init(ptr<io::ReaderAt> rdr, int64 size) {
    auto [end, baseOffset, err] = readDirectoryEnd(rdr, size);
    if (err) return err;
    r_ = rdr;
    baseOffset_ = baseOffset;
    // Since the number of directory records is not validated, it is not
    // safe to preallocate r.File without first checking that the specified
    // number of files is reasonable, since a malformed archive may
    // indicate it contains up to 1 << 128 - 1 files. Since each file has a
    // header which will be _at least_ 30 bytes we can safely preallocate
    // if (data size / 30) >= end.directoryRecords.
    if (end.directorySize < uint64(size) && (uint64(size) - end.directorySize) / 30 >= end.directoryRecords) {
        File.reserve(std::size_t(end.directoryRecords));
    }
    Comment = end.comment;
    auto rs = io::NewSectionReader(rdr, 0, size);
    if (std::tie(std::ignore, err) = rs->Seek(baseOffset_ + int64(end.directoryOffset), io::SeekStart); err) return err;
    auto buf = make_ptr<bufio::Reader>(rs);

    // The count of files inside a zip is truncated to fit in a uint16.
    // Gloss over this by reading headers until we encounter
    // a bad one, and then only report an ErrFormat or UnexpectedEOF if
    // the file count modulo 65536 is incorrect.
    for (;;) {
        auto f = make_ptr<zip::File>(decompressors_, rdr);
        err = readDirectoryHeader(*f, *buf);
        if (err == ErrFormat || err == io::ErrUnexpectedEOF) break;
        if (err) return err;
        f->headerOffset += baseOffset_;
        File.push_back(f);
    }
    if (uint16(File.size()) != uint16(end.directoryRecords)) {  // only compare 16 bits here
        // Return the readDirectoryHeader error if we read
        // the wrong number of directory entries.
        return err;
    }
    if (zipInsecurePathOff()) {
        for (auto& f : File) {
            if (f->Name.empty()) continue;  // zip permits an empty file name field
            // The zip specification states that names must use forward slashes,
            // so consider any backslashes in the name insecure.
            if (!filepath::IsLocal(f->Name) || strings::Contains(f->Name, "\\")) return ErrInsecurePath;
        }
    }
    return nullptr;
}

void Reader::RegisterDecompressor(uint16 method, Decompressor dcomp) {
    std::lock_guard lock(decompressors_->mu);
    decompressors_->m[method] = std::move(dcomp);
}

error ReadCloser::Close() { return f_->Close(); }

File::File(ptr<decompressorTable> zip, ptr<io::ReaderAt> zipr) : zip_(std::move(zip)), zipr_(std::move(zipr)) {}

File::~File() = default;

std::pair<int64, error> File::DataOffset() const {
    auto [bodyOffset, err] = findBodyOffset();
    if (err) return {0, err};
    return {headerOffset + bodyOffset, nullptr};
}

std::pair<ptr<io::ReadCloser>, error> File::Open() const {
    auto [bodyOffset, err] = findBodyOffset();
    if (err) return {nullptr, err};
    if (Name.ends_with("/")) {
        // The ZIP specification (APPNOTE.TXT) specifies that directories, which
        // are technically zero-byte files, must not have any associated file
        // data. We previously tried failing here if f.CompressedSize64 != 0,
        // but it turns out that a number of implementations (namely, the Java
        // jar tool) don't properly set the storage method on directories
        // resulting in a file with compressed size > 0 but uncompressed size ==
        // 0. We still want to fail when a directory has associated uncompressed
        // data, but we are tolerant of cases where the uncompressed size is
        // zero but compressed size is not.
        if (UncompressedSize64 != 0) return {make_ptr<dirReader>(ErrFormat), nullptr};
        return {make_ptr<dirReader>(io::EOF_), nullptr};
    }
    int64 size = int64(CompressedSize64);
    auto r = io::NewSectionReader(zipr_, headerOffset + bodyOffset, size);
    auto dcomp = zip_->get(Method);
    if (!dcomp) return {nullptr, ErrAlgorithm};
    ptr<io::ReadCloser> rc = dcomp(r);
    ptr<io::Reader> desr;
    if (hasDataDescriptor()) desr = io::NewSectionReader(zipr_, headerOffset + bodyOffset + size, dataDescriptorLen);
    return {make_ptr<checksumReader>(std::move(rc), ptr<const zip::File>(this), std::move(desr)), nullptr};
}

std::pair<ptr<io::Reader>, error> File::OpenRaw() const {
    auto [bodyOffset, err] = findBodyOffset();
    if (err) return {nullptr, err};
    return {io::NewSectionReader(zipr_, headerOffset + bodyOffset, int64(CompressedSize64)), nullptr};
}

// findBodyOffset does the minimum work to verify the file has a header
// and returns the file body offset.
std::pair<int64, error> File::findBodyOffset() const {
    byte buf[fileHeaderLen];
    if (auto [_, err] = zipr_->ReadAt(buf, headerOffset); err) return {0, err};
    readBuf b{buf};
    if (b.u32() != fileHeaderSignature) return {0, ErrFormat};
    b.skip(22);  // skip over most of the header
    int filenameLen = int(b.u16());
    int extraLen = int(b.u16());
    return {int64(fileHeaderLen + filenameLen + extraLen), nullptr};
}

// readDirectoryHeader attempts to read a directory header from r.
// It returns io.ErrUnexpectedEOF if it cannot read a complete header,
// and ErrFormat if it doesn't find a valid header signature.
error readDirectoryHeader(File& f, io::Reader& r) {
    byte buf[directoryHeaderLen];
    if (auto [_, err] = io::ReadFull(r, buf); err) return err;
    readBuf b{buf};
    if (b.u32() != directoryHeaderSignature) return ErrFormat;
    f.CreatorVersion = b.u16();
    f.ReaderVersion = b.u16();
    f.Flags = b.u16();
    f.Method = b.u16();
    f.ModifiedTime = b.u16();
    f.ModifiedDate = b.u16();
    f.CRC32 = b.u32();
    f.CompressedSize = b.u32();
    f.UncompressedSize = b.u32();
    f.CompressedSize64 = uint64(f.CompressedSize);
    f.UncompressedSize64 = uint64(f.UncompressedSize);
    std::size_t filenameLen = b.u16();
    std::size_t extraLen = b.u16();
    std::size_t commentLen = b.u16();
    b.skip(4);  // skipped start disk number and internal attributes (2x uint16)
    f.ExternalAttrs = b.u32();
    f.headerOffset = int64(b.u32());
    auto d = slice<byte>::make(filenameLen + extraLen + commentLen);
    if (auto [_, err] = io::ReadFull(r, d); err) return err;
    f.Name = String(d.span().first(filenameLen));
    // A copy, unlike Go's d[...]: a File then doesn't keep d, which holds
    // its name and comment too, alive.
    f.Extra = slice<byte>::of(d.span().subspan(filenameLen, extraLen));
    f.Comment = String(d.span().subspan(filenameLen + extraLen));

    // Determine the character encoding.
    auto [utf8Valid1, utf8Require1] = detectUTF8(f.Name);
    auto [utf8Valid2, utf8Require2] = detectUTF8(f.Comment);
    if (!utf8Valid1 || !utf8Valid2) {
        // Name and Comment definitely not UTF-8.
        f.NonUTF8 = true;
    } else if (!utf8Require1 && !utf8Require2) {
        // Name and Comment use only single-byte runes that overlap with UTF-8.
        f.NonUTF8 = false;
    } else {
        // Might be UTF-8, might be some other encoding; preserve existing flag.
        // Some ZIP writers use UTF-8 encoding without setting the UTF-8 flag.
        // Since it is impossible to always distinguish valid UTF-8 from some
        // other encoding (e.g., GBK or Shift-JIS), we trust the flag.
        f.NonUTF8 = (f.Flags & 0x800) == 0;
    }

    // Best effort to find what we need.
    // Other zip authors might not even follow the basic format,
    // and we'll just ignore the Extra content in that case.
    time::Time modified;
    for (readBuf extra{f.Extra}; extra.len() >= 4;) {  // need at least tag and size
        uint16 fieldTag = extra.u16();
        std::size_t fieldSize = extra.u16();
        if (extra.len() < fieldSize) break;
        readBuf fieldBuf = extra.sub(fieldSize);

        switch (fieldTag) {
        case zip64ExtraID:
            // update directory values from the zip64 extra block.
            // They should only be consulted if the sizes read earlier
            // are maxed out.
            // See go.dev/issue/13367 and go.dev/issue/31692.
            if (f.UncompressedSize == ~uint32(0)) {
                if (fieldBuf.len() < 8) return ErrFormat;
                f.UncompressedSize64 = fieldBuf.u64();
            }
            if (f.CompressedSize == ~uint32(0)) {
                if (fieldBuf.len() < 8) return ErrFormat;
                f.CompressedSize64 = fieldBuf.u64();
            }
            if (f.headerOffset == int64(~uint32(0))) {
                if (fieldBuf.len() < 8) return ErrFormat;
                f.headerOffset = int64(fieldBuf.u64());
            }
            break;
        case ntfsExtraID: {
            if (fieldBuf.len() < 4) continue;
            fieldBuf.u32();                   // reserved (ignored)
            while (fieldBuf.len() >= 4) {  // need at least tag and size
                uint16 attrTag = fieldBuf.u16();
                std::size_t attrSize = fieldBuf.u16();
                if (fieldBuf.len() < attrSize) break;
                readBuf attrBuf = fieldBuf.sub(attrSize);
                if (attrTag != 1 || attrSize != 24) continue;  // ignore irrelevant attributes

                constexpr int64 ticksPerSecond = 10000000;  // Windows timestamp resolution
                int64 ts = int64(attrBuf.u64());            // ModTime since Windows epoch
                int64 secs = ts / ticksPerSecond;
                int64 nsecs = (1000000000 / ticksPerSecond) * (ts % ticksPerSecond);
                time::Time epoch = time::Date(1601, time::January, 1, 0, 0, 0, 0, time::UTC);
                modified = time::Unix(epoch.Unix() + secs, nsecs);
            }
            break;
        }
        case unixExtraID:
        case infoZipUnixExtraID: {
            if (fieldBuf.len() < 8) continue;
            fieldBuf.u32();                   // AcTime (ignored)
            int64 ts = int64(fieldBuf.u32());  // ModTime since Unix epoch
            modified = time::Unix(ts, 0);
            break;
        }
        case extTimeExtraID: {
            if (fieldBuf.len() < 5 || (fieldBuf.u8() & 1) == 0) continue;
            int64 ts = int64(fieldBuf.u32());  // ModTime since Unix epoch
            modified = time::Unix(ts, 0);
            break;
        }
        }
    }

    time::Time msdosModified = msDosTimeToTime(f.ModifiedDate, f.ModifiedTime);
    f.Modified = msdosModified;
    if (!modified.IsZero()) {
        f.Modified = modified.UTC();

        // If legacy MS-DOS timestamps are set, we can use the delta between
        // the legacy and extended versions to estimate timezone offset.
        //
        // A non-UTC timezone is always used (even if offset is zero).
        // Thus, FileHeader.Modified.Location() == time.UTC is useful for
        // determining whether extended timestamps are present.
        // This is necessary for users that need to do additional time
        // calculations when dealing with legacy ZIP formats.
        if (f.ModifiedTime != 0 || f.ModifiedDate != 0) f.Modified = modified.In(timeZone(msdosModified.Sub(modified)));
    }
    return nullptr;
}

error readDataDescriptor(io::Reader& r, const File& f) {
    byte buf[dataDescriptorLen];
    // The spec says: "Although not originally assigned a
    // signature, the value 0x08074b50 has commonly been adopted
    // as a signature value for the data descriptor record.
    // Implementers should be aware that ZIP files may be
    // encountered with or without this signature marking data
    // descriptors and should account for either case when reading
    // ZIP files to ensure compatibility."
    //
    // dataDescriptorLen includes the size of the signature but
    // first read just those 4 bytes to see if it exists.
    if (auto [_, err] = io::ReadFull(r, std::span<byte>(buf, 4)); err) return err;
    std::size_t off = 0;
    readBuf maybeSig{std::span<const byte>(buf, 4)};
    if (maybeSig.u32() != dataDescriptorSignature) {
        // No data descriptor signature. Keep these four
        // bytes.
        off += 4;
    }
    if (auto [_, err] = io::ReadFull(r, std::span<byte>(buf + off, 12 - off)); err) return err;
    readBuf b{std::span<const byte>(buf, 12)};
    if (b.u32() != f.CRC32) return ErrChecksum;

    // The two sizes that follow here can be either 32 bits or 64 bits
    // but the spec is not very clear on this and different
    // interpretations has been made causing incompatibilities. We
    // already have the sizes from the central directory so we can
    // just ignore these.
    return nullptr;
}

std::tuple<directoryEnd, int64, error> readDirectoryEnd(const ptr<io::ReaderAt>& rp, int64 size) {
    io::ReaderAt& r = *rp;
    // look for directoryEndSignature in the last 1k, then in the last 65k
    slice<byte> buf;
    int64 directoryEndOffset = 0;
    const int64 lens[] = {1024, 65 * 1024};
    for (int i = 0; i < 2; i++) {
        int64 bLen = lens[i];
        if (bLen > size) bLen = size;
        buf = slice<byte>::make(std::size_t(bLen));
        if (auto [_, err] = r.ReadAt(buf, size - bLen); err && err != io::EOF_) return {{}, 0, err};
        if (int p = findSignatureInBlock(buf); p >= 0) {
            buf = buf.Sub(std::size_t(p));
            directoryEndOffset = size - bLen + int64(p);
            break;
        }
        if (i == 1 || bLen == size) return {{}, 0, ErrFormat};
    }

    // read header into struct
    readBuf b{buf.span().subspan(4)};  // skip signature
    directoryEnd d;
    d.diskNbr = uint32(b.u16());
    d.dirDiskNbr = uint32(b.u16());
    d.dirRecordsThisDisk = uint64(b.u16());
    d.directoryRecords = uint64(b.u16());
    d.directorySize = uint64(b.u32());
    d.directoryOffset = uint64(b.u32());
    d.commentLen = b.u16();
    std::size_t l = d.commentLen;
    if (l > b.len()) return {{}, 0, errors::New("zip: invalid comment length")};
    d.comment = String(b.b.first(l));

    // These values mean that the file can be a zip64 file
    if (d.directoryRecords == 0xffff || d.directorySize == 0xffffffff || d.directoryOffset == 0xffffffff) {
        auto [p, err] = findDirectory64End(r, directoryEndOffset);
        if (!err && p >= 0) {
            directoryEndOffset = p;
            err = readDirectory64End(r, p, d);
        }
        if (err) return {{}, 0, err};
    }

    constexpr uint64 maxInt64 = (uint64(1) << 63) - 1;
    if (d.directorySize > maxInt64 || d.directoryOffset > maxInt64) return {{}, 0, ErrFormat};

    int64 baseOffset = directoryEndOffset - int64(d.directorySize) - int64(d.directoryOffset);

    // Make sure directoryOffset points to somewhere in our file.
    if (int64 o = baseOffset + int64(d.directoryOffset); o < 0 || o >= size) return {{}, 0, ErrFormat};

    // If the directory end data tells us to use a non-zero baseOffset,
    // but we would find a valid directory entry if we assume that the
    // baseOffset is 0, then just use a baseOffset of 0.
    // We've seen files in which the directory end data gives us
    // an incorrect baseOffset.
    if (baseOffset > 0) {
        int64 off = int64(d.directoryOffset);
        io::SectionReader rs(rp, off, size - off);
        zip::File tmp(nullptr, nullptr);
        if (!readDirectoryHeader(tmp, rs)) baseOffset = 0;
    }

    return {std::move(d), baseOffset, nullptr};
}

// findDirectory64End tries to read the zip64 locator just before the
// directory end and returns the offset of the zip64 directory end if
// found.
std::pair<int64, error> findDirectory64End(io::ReaderAt& r, int64 directoryEndOffset) {
    int64 locOffset = directoryEndOffset - directory64LocLen;
    if (locOffset < 0) return {-1, nullptr};  // no need to look for a header outside the file
    byte buf[directory64LocLen];
    if (auto [_, err] = r.ReadAt(buf, locOffset); err) return {-1, err};
    readBuf b{buf};
    if (b.u32() != directory64LocSignature) return {-1, nullptr};
    // number of the disk with the start of the zip64 end of central directory
    if (b.u32() != 0) return {-1, nullptr};  // the file is not a valid zip64-file
    uint64 p = b.u64();                       // relative offset of the zip64 end of central directory record
    if (b.u32() != 1) return {-1, nullptr};  // total number of disks; the file is not a valid zip64-file
    return {int64(p), nullptr};
}

// readDirectory64End reads the zip64 directory end and updates the
// directory end with the zip64 directory end values.
error readDirectory64End(io::ReaderAt& r, int64 offset, directoryEnd& d) {
    byte buf[directory64EndLen];
    if (auto [_, err] = r.ReadAt(buf, offset); err) return err;

    readBuf b{buf};
    if (b.u32() != directory64EndSignature) return ErrFormat;

    b.skip(12);                       // skip dir size, version and version needed (uint64 + 2x uint16)
    d.diskNbr = b.u32();              // number of this disk
    d.dirDiskNbr = b.u32();           // number of the disk with the start of the central directory
    d.dirRecordsThisDisk = b.u64();   // total number of entries in the central directory on this disk
    d.directoryRecords = b.u64();     // total number of entries in the central directory
    d.directorySize = b.u64();        // size of the central directory
    d.directoryOffset = b.u64();      // offset of start of central directory with respect to the starting disk number
    return nullptr;
}

int findSignatureInBlock(std::span<const byte> b) {
    for (isize i = isize(b.size()) - directoryEndLen; i >= 0; i--) {
        // defined from directoryEndSignature in struct.go
        if (b[std::size_t(i)] == 'P' && b[std::size_t(i) + 1] == 'K' && b[std::size_t(i) + 2] == 0x05 &&
            b[std::size_t(i) + 3] == 0x06) {
            // n is length of comment
            isize n = isize(b[std::size_t(i) + directoryEndLen - 2]) | isize(b[std::size_t(i) + directoryEndLen - 1]) << 8;
            if (n + directoryEndLen + i > isize(b.size())) {
                // Truncated comment.
                // Some parsers (such as Info-ZIP) ignore the truncated comment
                // rather than treating it as a hard error.
                return -1;
            }
            return int(i);
        }
    }
    return -1;
}

// toValidName coerces name to be a valid name for fs.FS.Open.
string toValidName(std::string_view name) {
    string p = path::Clean(strings::ReplaceAll(string(name), "\\", "/").view());
    p = strings::TrimPrefix(p, "/");
    while (p.starts_with("../")) p = p.slice(3);
    return p;
}

void Reader::initFileList() {
    fileListOnce_.Do([&] {
        // Preallocate the minimum size of the index.
        // We may also synthesize additional directory entries.
        fileList_.reserve(File.size());
        // files and knownDirs map from a file/directory name
        // to an index into the r.fileList entry that we are
        // building. They are used to mark duplicate entries.
        std::unordered_map<string, std::size_t> files, knownDirs;

        // dirs[name] is true if name is known to be a directory,
        // because it appears as a prefix in a path.
        std::set<string> dirs;

        for (auto& file : File) {
            bool isDir = !file->Name.empty() && file->Name[file->Name.size() - 1] == '/';
            string name = toValidName(file->Name);
            if (name.empty()) continue;

            if (auto it = files.find(name); it != files.end()) {
                fileList_[it->second].isDup = true;
                continue;
            }
            if (auto it = knownDirs.find(name); it != knownDirs.end()) {
                fileList_[it->second].isDup = true;
                continue;
            }

            std::string_view dir = name;
            for (;;) {
                auto idx = dir.rfind('/');
                if (idx == dir.npos) break;
                dir = dir.substr(0, idx);
                if (dirs.contains(string(dir))) break;
                dirs.insert(string(dir));
            }

            std::size_t idx = fileList_.size();
            fileList_.push_back(fileListEntry{.name = name, .file = file, .isDir = isDir});
            if (isDir) {
                knownDirs[name] = idx;
            } else {
                files[name] = idx;
            }
        }
        for (auto& dir : dirs) {
            if (knownDirs.contains(dir)) continue;
            if (auto it = files.find(dir); it != files.end()) {
                fileList_[it->second].isDup = true;
            } else {
                fileList_.push_back(fileListEntry{.name = dir, .file = nullptr, .isDir = true});
            }
        }

        std::stable_sort(fileList_.begin(), fileList_.end(), [](const fileListEntry& a, const fileListEntry& b) {
            return fileEntryCompare(a.name, b.name) < 0;
        });
    });
}

std::pair<ptr<fs::File>, error> Reader::Open(std::string_view name) {
    initFileList();

    if (!fs::ValidPath(name)) return {nullptr, make_ptr<fs::PathError>("open", string(name), fs::ErrInvalid)};
    auto* e = openLookup(name);
    if (!e) return {nullptr, make_ptr<fs::PathError>("open", string(name), fs::ErrNotExist)};
    if (e->isDir) return {make_ptr<openDir>(*e, openReadDir(name)), nullptr};
    auto [rc, err] = e->file->Open();
    if (err) return {nullptr, err};
    return {dynamic_pointer_cast<fs::File>(rc), nullptr};
}

const fileListEntry* Reader::openLookup(std::string_view name) const {
    static const fileListEntry dotFile{.name = "./"_s, .file = nullptr, .isDir = true};
    if (name == ".") return &dotFile;

    auto [dir, elem, _] = split(name);
    auto it = std::lower_bound(fileList_.begin(), fileList_.end(), 0, [&](const fileListEntry& a, int) {
        auto [idir, ielem, __] = split(a.name);
        if (dir != idir) return idir < dir;
        return ielem < elem;
    });
    if (it != fileList_.end()) {
        std::string_view fname = it->name;
        if (fname == name || (fname.size() == name.size() + 1 && fname[name.size()] == '/' && fname.starts_with(name))) {
            return &*it;
        }
    }
    return nullptr;
}

std::vector<fileListEntry> Reader::openReadDir(std::string_view dir) const {
    // The entries with dir as their directory.
    auto i = std::lower_bound(fileList_.begin(), fileList_.end(), 0, [&](const fileListEntry& a, int) {
        auto [idir, _, __] = split(a.name);
        return idir < dir;
    });
    auto j = std::upper_bound(i, fileList_.end(), 0, [&](int, const fileListEntry& a) {
        auto [jdir, _, __] = split(a.name);
        return dir < jdir;
    });
    return std::vector<fileListEntry>(i, j);
}

}  // namespace gopp::zip
