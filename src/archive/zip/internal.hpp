// The unexported parts of archive/zip, for its sources and for the tests
// ported from Go's in-package tests.
#pragma once

#include <gopp/archive/zip.hpp>
#include <gopp/hash.hpp>
#include <gopp/hash/crc32.hpp>
#include <gopp/path.hpp>

#include <cstring>
#include <map>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

namespace gopp::zip {

inline constexpr uint32 fileHeaderSignature = 0x04034b50;
inline constexpr uint32 directoryHeaderSignature = 0x02014b50;
inline constexpr uint32 directoryEndSignature = 0x06054b50;
inline constexpr uint32 directory64LocSignature = 0x07064b50;
inline constexpr uint32 directory64EndSignature = 0x06064b50;
inline constexpr uint32 dataDescriptorSignature = 0x08074b50;  // de-facto standard; required by OS X Finder
inline constexpr int fileHeaderLen = 30;        // + filename + extra
inline constexpr int directoryHeaderLen = 46;   // + filename + extra + comment
inline constexpr int directoryEndLen = 22;      // + comment
inline constexpr int dataDescriptorLen = 16;    // four uint32: descriptor signature, crc32, compressed size, size
inline constexpr int dataDescriptor64Len = 24;  // two uint32: signature, crc32 | two uint64: compressed size, size
inline constexpr int directory64LocLen = 20;
inline constexpr int directory64EndLen = 56;  // + extra

// Constants for the first byte in CreatorVersion.
inline constexpr uint16 creatorFAT = 0;
inline constexpr uint16 creatorUnix = 3;
inline constexpr uint16 creatorNTFS = 11;
inline constexpr uint16 creatorVFAT = 14;
inline constexpr uint16 creatorMacOSX = 19;

// Version numbers.
inline constexpr uint16 zipVersion20 = 20;  // 2.0
inline constexpr uint16 zipVersion45 = 45;  // 4.5 (reads and writes zip64 archives)

// Limits for non zip64 files.
inline constexpr uint64 uint16max = (1 << 16) - 1;
inline constexpr uint64 uint32max = (uint64(1) << 32) - 1;

// Extra header IDs. See http://mdfs.net/Docs/Comp/Archiving/Zip/ExtraField.
inline constexpr uint16 zip64ExtraID = 0x0001;        // Zip64 extended information
inline constexpr uint16 ntfsExtraID = 0x000a;         // NTFS
inline constexpr uint16 unixExtraID = 0x000d;         // UNIX
inline constexpr uint16 extTimeExtraID = 0x5455;      // Extended timestamp
inline constexpr uint16 infoZipUnixExtraID = 0x5855;  // Info-ZIP Unix extension

// Unix mode bits, which tools agree on.
inline constexpr uint32 s_IFMT = 0xf000;
inline constexpr uint32 s_IFSOCK = 0xc000;
inline constexpr uint32 s_IFLNK = 0xa000;
inline constexpr uint32 s_IFREG = 0x8000;
inline constexpr uint32 s_IFBLK = 0x6000;
inline constexpr uint32 s_IFDIR = 0x4000;
inline constexpr uint32 s_IFCHR = 0x2000;
inline constexpr uint32 s_IFIFO = 0x1000;
inline constexpr uint32 s_ISUID = 0x800;
inline constexpr uint32 s_ISGID = 0x400;
inline constexpr uint32 s_ISVTX = 0x200;
inline constexpr uint32 msdosDir = 0x10;
inline constexpr uint32 msdosReadOnly = 0x01;

struct directoryEnd {
    uint32 diskNbr = 0;             // unused
    uint32 dirDiskNbr = 0;          // unused
    uint64 dirRecordsThisDisk = 0;  // unused
    uint64 directoryRecords = 0;
    uint64 directorySize = 0;
    uint64 directoryOffset = 0;  // relative to file
    uint16 commentLen = 0;
    string comment;
};

const time::Location* timeZone(time::Duration offset);
time::Time msDosTimeToTime(uint16 dosDate, uint16 dosTime);
std::pair<uint16, uint16> timeToMsDosTime(const time::Time& t);
fs::FileMode msdosModeToFileMode(uint32 m);
uint32 fileModeToUnixMode(fs::FileMode mode);
fs::FileMode unixModeToFileMode(uint32 m);
// Whether s is valid UTF-8, and whether it must be taken as UTF-8 (isn't
// compatible with CP-437, ASCII, or other common encodings).
std::pair<bool, bool> detectUTF8(std::string_view s);

// The package's registered compressors and decompressors.
Compressor compressor(uint16 method);
Decompressor decompressor(uint16 method);

struct decompressorTable : object {
    sync::Mutex mu;
    std::map<uint16, Decompressor> m;

    Decompressor get(uint16 method);
};

// readBuf: reads little-endian values off the front of a buffer.
struct readBuf {
    std::span<const byte> b;

    std::size_t len() const noexcept { return b.size(); }
    uint8 u8() {
        uint8 v = b[0];
        b = b.subspan(1);
        return v;
    }
    uint16 u16() {
        uint16 v = uint16(b[0] | b[1] << 8);
        b = b.subspan(2);
        return v;
    }
    uint32 u32() {
        uint32 v = uint32(b[0]) | uint32(b[1]) << 8 | uint32(b[2]) << 16 | uint32(b[3]) << 24;
        b = b.subspan(4);
        return v;
    }
    uint64 u64() {
        uint64 v = uint64(u32());
        return v | uint64(u32()) << 32;
    }
    readBuf sub(std::size_t n) {
        readBuf b2{b.first(n)};
        b = b.subspan(n);
        return b2;
    }
    void skip(std::size_t n) { b = b.subspan(n); }
};

// writeBuf: writes little-endian values to the front of a buffer.
struct writeBuf {
    std::span<byte> b;

    void u8(uint8 v) {
        b[0] = v;
        b = b.subspan(1);
    }
    void u16(uint16 v) {
        b[0] = byte(v), b[1] = byte(v >> 8);
        b = b.subspan(2);
    }
    void u32(uint32 v) {
        u16(uint16(v));
        u16(uint16(v >> 16));
    }
    void u64(uint64 v) {
        u32(uint32(v));
        u32(uint32(v >> 32));
    }
    void skip(std::size_t n) { b = b.subspan(n); }
};

error readDirectoryHeader(File& f, io::Reader& r);
error readDataDescriptor(io::Reader& r, const File& f);
std::tuple<directoryEnd, int64, error> readDirectoryEnd(const ptr<io::ReaderAt>& r, int64 size);
std::pair<int64, error> findDirectory64End(io::ReaderAt& r, int64 directoryEndOffset);
error readDirectory64End(io::ReaderAt& r, int64 offset, directoryEnd& d);
int findSignatureInBlock(std::span<const byte> b);
string toValidName(std::string_view name);

// fileListEntry: a File and its valid name; file is nil for a directory
// without metadata.
struct fileListEntry {
    string name;
    ptr<File> file;
    bool isDir = false;
    bool isDup = false;
};

// countWriter: a writer that counts the bytes it writes.
struct countWriter final : io::Writer {
    explicit countWriter(ptr<io::Writer> w) : w(std::move(w)) {}
    std::pair<isize, error> Write(std::span<const byte> p) override {
        auto [n, err] = w->Write(p);
        count += int64(n);
        return {n, err};
    }

    ptr<io::Writer> w;
    int64 count = 0;
};

// headerFileInfo implements fs.FileInfo and fs.DirEntry, over a copy of the
// FileHeader.
class headerFileInfo final : public fs::FileInfo, public fs::DirEntry {
public:
    explicit headerFileInfo(FileHeader fh) : fh(std::move(fh)) {}

    string Name() const override { return path::Base(fh.Name); }
    int64 Size() const override {
        if (fh.UncompressedSize64 > 0) return int64(fh.UncompressedSize64);
        return int64(fh.UncompressedSize);
    }
    bool IsDir() const override { return Mode().IsDir(); }
    time::Time ModTime() const override {
        if (fh.Modified.IsZero()) return fh.ModTime();
        return fh.Modified.UTC();
    }
    fs::FileMode Mode() const override { return fh.Mode(); }
    fs::FileMode Type() const override { return fh.Mode().Type(); }
    const void* Sys() const override { return &fh; }
    std::pair<ptr<fs::FileInfo>, error> Info() const override {
        return {ptr<fs::FileInfo>(const_cast<headerFileInfo*>(this)), nullptr};
    }

    FileHeader fh;
};


struct header final : object {
    FileHeader fh;
    uint64 offset = 0;
    bool raw = false;
};

extern const error errLongName;   // "zip: FileHeader.Name too long"
extern const error errLongExtra;  // "zip: FileHeader.Extra too long"

// fileWriter: the writer of a file's contents.
struct fileWriter final : io::Writer {
    std::pair<isize, error> Write(std::span<const byte> p) override {
        if (closed) return {0, errors::New("zip: write to closed file")};
        if (h->raw) return zipw->Write(p);
        crc32->Write(p);
        return rawCount->Write(p);
    }

    error close() {
        if (closed) return errors::New("zip: file closed twice");
        closed = true;
        if (h->raw) return writeDataDescriptor();
        if (auto err = comp->Close()) return err;

        // update FileHeader
        FileHeader& fh = h->fh;
        fh.CRC32 = crc32->Sum32();
        fh.CompressedSize64 = uint64(compCount->count);
        fh.UncompressedSize64 = uint64(rawCount->count);

        if (fh.CompressedSize64 > uint32max || fh.UncompressedSize64 > uint32max) {
            fh.CompressedSize = uint32(uint32max);
            fh.UncompressedSize = uint32(uint32max);
            fh.ReaderVersion = zipVersion45;  // requires 4.5 - File uses ZIP64 format extensions
        } else {
            fh.CompressedSize = uint32(fh.CompressedSize64);
            fh.UncompressedSize = uint32(fh.UncompressedSize64);
        }
        return writeDataDescriptor();
    }

    error writeDataDescriptor() {
        const FileHeader& fh = h->fh;
        if (!fh.hasDataDescriptor()) return nullptr;
        // See the comment in [writeHeader] about how and why we don't signal ZIP64
        // mode in the local file header. If one of the sizes turns out to exceed
        // 4GiB, we use the 64-bit sizes anyway, for lack of alternatives.
        //
        // See also https://bugs.openjdk.org/browse/JDK-7073588.
        bool zip64 = fh.CompressedSize64 > uint32max || fh.UncompressedSize64 > uint32max;
        byte buf[dataDescriptor64Len];
        std::size_t n = zip64 ? dataDescriptor64Len : dataDescriptorLen;
        writeBuf b{std::span<byte>(buf, n)};
        b.u32(dataDescriptorSignature);  // de-facto standard, required by OS X
        b.u32(fh.CRC32);
        if (zip64) {
            b.u64(fh.CompressedSize64);
            b.u64(fh.UncompressedSize64);
        } else {
            b.u32(fh.CompressedSize);
            b.u32(fh.UncompressedSize);
        }
        auto [_, err] = zipw->Write(std::span<const byte>(buf, n));
        return err;
    }

    ptr<header> h;
    ptr<io::Writer> zipw;
    ptr<countWriter> rawCount;
    ptr<io::WriteCloser> comp;
    ptr<countWriter> compCount;
    ptr<hash::Hash32> crc32;
    bool closed = false;
};

// checksumReader: reads a file's contents, checking the size and CRC-32. It's
// an io::ReadCloser, and an fs::File for Reader::Open.
struct checksumReader final : fs::File, io::ReadCloser {
    checksumReader(ptr<io::ReadCloser> rc, ptr<const zip::File> f, ptr<io::Reader> desr)
        : rc(std::move(rc)), hash(crc32::NewIEEE()), f(std::move(f)), desr(std::move(desr)) {}

    std::pair<ptr<fs::FileInfo>, error> Stat() override { return {make_ptr<headerFileInfo>(*f), nullptr}; }

    std::pair<isize, error> Read(std::span<byte> b) override {
        if (err) return {0, err};
        auto [n, rerr] = rc->Read(b);
        hash->Write(b.first(std::size_t(n)));
        nread += uint64(n);
        if (nread > f->UncompressedSize64) return {0, ErrFormat};
        if (!rerr) return {n, nullptr};
        if (rerr == io::EOF_) {
            if (nread != f->UncompressedSize64) return {0, io::ErrUnexpectedEOF};
            if (desr) {
                if (auto err1 = readDataDescriptor(*desr, *f)) {
                    rerr = err1 == io::EOF_ ? io::ErrUnexpectedEOF : err1;
                } else if (hash->Sum32() != f->CRC32) {
                    rerr = ErrChecksum;
                }
            } else {
                // If there's not a data descriptor, we still compare
                // the CRC32 of what we've read against the file header
                // or TOC's CRC32, if it seems like it was set.
                if (f->CRC32 != 0 && hash->Sum32() != f->CRC32) rerr = ErrChecksum;
            }
        }
        err = rerr;
        return {n, rerr};
    }

    error Close() override { return rc->Close(); }

    ptr<io::ReadCloser> rc;
    ptr<hash::Hash32> hash;
    uint64 nread = 0;  // number of bytes read so far
    ptr<const zip::File> f;
    ptr<io::Reader> desr;  // if non-nil, where to read the data descriptor
    error err;             // sticky error
};

}  // namespace gopp::zip
