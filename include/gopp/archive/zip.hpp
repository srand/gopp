// The archive/zip package: ZIP archives, ported from Go 1.27.3, with ZIP64
// but without disk spanning.
//
//     auto zw = zip::NewWriter(out);
//     auto [w, err] = zw->Create("hello.txt");   // deflated
//     io::WriteString(*w, "hello\n");
//     zw->Close();
//
//     auto [zr, err] = zip::OpenReader("archive.zip");
//     for (auto& f : zr->File) {
//         auto [rc, err] = f->Open();
//         io::Copy(*out, *rc);   // the contents of f->Name
//         rc->Close();
//     }
//
// A Reader is also an fs::FS of the archive's files.
//
// About ZIP64: a FileHeader has both 32- and 64-bit sizes. The 64-bit ones
// are always right; for files that need ZIP64, the 32-bit ones are
// 0xffffffff.
//
// Differences from Go: a FileHeader is a value, which CreateHeader and
// CreateRaw copy, and FileHeader::FileInfo holds a copy of the header. A
// Compressor and a Decompressor are std::functions. Readers don't pool
// their decompressors, nor Writers their compressors.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>
#include <gopp/sync.hpp>
#include <gopp/time.hpp>

#include <functional>
#include <map>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#endif

namespace gopp::zip {

extern const error ErrFormat;     // "zip: not a valid zip file"
extern const error ErrAlgorithm;  // "zip: unsupported compression algorithm"
extern const error ErrChecksum;   // "zip: checksum error"
// NewReader's and OpenReader's error for a file name that isn't local
// (filepath::IsLocal) or has backslashes, with GODEBUG=zipinsecurepath=0.
extern const error ErrInsecurePath;  // "zip: insecure file path"

// Compression methods.
inline constexpr uint16 Store = 0;    // no compression
inline constexpr uint16 Deflate = 8;  // DEFLATE compressed

// zip.FileHeader: a file within a ZIP archive. The fields are in Go's order.
struct FileHeader {
    // The name of the file: a relative path, without a drive letter (such
    // as "C:"), with forward slashes. A trailing slash makes it a directory,
    // which has no data.
    string Name = {};

    // Any user-defined string shorter than 64 KiB.
    string Comment = {};

    // Whether Name and Comment are not UTF-8. Set it only for a
    // non-portable ZIP file for a specific localized region: otherwise the
    // Writer sets the UTF-8 flag for valid UTF-8.
    bool NonUTF8 = false;

    uint16 CreatorVersion = 0;
    uint16 ReaderVersion = 0;
    uint16 Flags = 0;

    // The compression method. If zero, Store is used.
    uint16 Method = 0;

    // The modification time. Reading prefers an extended timestamp to the
    // MS-DOS one, and uses the offset between them as the time zone (UTC
    // without an extended timestamp). Writing emits an extended timestamp,
    // and the MS-DOS date in Modified's location.
    time::Time Modified = {};

    // Deprecated: use Modified. The MS-DOS time and date.
    uint16 ModifiedTime = 0;
    uint16 ModifiedDate = 0;

    // The CRC-32 checksum of the content.
    uint32 CRC32 = 0;

    // Deprecated: use CompressedSize64 and UncompressedSize64. 0xffffffff
    // if either size doesn't fit in 32 bits.
    uint32 CompressedSize = 0;
    uint32 UncompressedSize = 0;

    uint64 CompressedSize64 = 0;    // the compressed size in bytes
    uint64 UncompressedSize64 = 0;  // the uncompressed size in bytes

    // The extensible data fields. The Writer adds a ZIP64 field when it's
    // needed, and Close appends the central directory's ZIP64 field.
    slice<byte> Extra = {};

    uint32 ExternalAttrs = 0;  // meaning depends on CreatorVersion

    // An fs::FileInfo of the header.
    ptr<fs::FileInfo> FileInfo() const;
    // Deprecated: use Modified. The time of the MS-DOS fields, in UTC.
    time::Time ModTime() const;
    // Deprecated: use Modified. Sets Modified, ModifiedTime and
    // ModifiedDate to t in UTC.
    void SetModTime(time::Time t);
    // The permission and mode bits.
    fs::FileMode Mode() const;
    // Sets the permission and mode bits.
    void SetMode(fs::FileMode mode);

    // Whether the file has a data descriptor after its data.
    bool hasDataDescriptor() const noexcept { return (Flags & 0x8) != 0; }
};

// zip.FileInfoHeader: a partially populated FileHeader of fi. As the name
// is fi's base name, it may need to be set to the full path. Set Method to
// compress.
std::pair<FileHeader, error> FileInfoHeader(const fs::FileInfo& fi);

// zip.Compressor: a new compressing writer to w, whose Close flushes what's
// pending. It may be called from several fibers at once.
using Compressor = std::function<std::pair<ptr<io::WriteCloser>, error>(ptr<io::Writer> w)>;
// zip.Decompressor: a new decompressing reader of r. It may be called from
// several fibers at once.
using Decompressor = std::function<ptr<io::ReadCloser>(ptr<io::Reader> r)>;

// zip.RegisterDecompressor: a decompressor for method; Store and Deflate are
// built in. Panics if method has one.
void RegisterDecompressor(uint16 method, Decompressor dcomp);
// zip.RegisterCompressor: a compressor for method; Store and Deflate are
// built in. Panics if method has one.
void RegisterCompressor(uint16 method, Compressor comp);

// A Reader's decompressors, which its Files share.
struct decompressorTable;

// zip.File: a file in a ZIP archive, described by its FileHeader.
class File final : public object, public FileHeader {
public:
    File(ptr<decompressorTable> zip, ptr<io::ReaderAt> zipr);
    ~File() override;

    // The offset of the (possibly compressed) data from the start of the
    // zip file. Most callers should Open instead, which decompresses and
    // checks the checksum.
    std::pair<int64, error> DataOffset() const;
    // A reader of the contents. Files may be read concurrently. For a
    // file, it's also an fs::File.
    std::pair<ptr<io::ReadCloser>, error> Open() const;
    // A reader of the contents without decompressing them.
    std::pair<ptr<io::Reader>, error> OpenRaw() const;

    std::pair<int64, error> findBodyOffset() const;

    int64 headerOffset = 0;  // includes the overall archive's base offset

private:
    ptr<decompressorTable> zip_;
    ptr<io::ReaderAt> zipr_;
};

// The files of a Reader sorted for fs::FS.
struct fileListEntry;

// zip.Reader: the contents of a ZIP archive. It's an fs::FS, whose names
// are the archive's made valid: slash separated, without leading "/" or
// "../".
class Reader : public fs::FS {
public:
    Reader();
    ~Reader() override;

    std::vector<ptr<zip::File>> File;
    string Comment;

    // Registers or overrides the decompressor for method, for this Reader;
    // other methods fall back to the package's.
    void RegisterDecompressor(uint16 method, Decompressor dcomp);

    // fs::FS: the named file, which is a directory if the archive has files
    // under it.
    std::pair<ptr<fs::File>, error> Open(std::string_view name) override;

    error init(ptr<io::ReaderAt> rdr, int64 size);

private:
    void initFileList();
    const fileListEntry* openLookup(std::string_view name) const;
    std::vector<fileListEntry> openReadDir(std::string_view dir) const;

    ptr<io::ReaderAt> r_;
    ptr<decompressorTable> decompressors_;
    // Some JAR files are zip files with a prefix that is a bash script:
    // the start of the zip file proper.
    int64 baseOffset_ = 0;
    // The files sorted by name, for Open.
    sync::Once fileListOnce_;
    std::vector<fileListEntry> fileList_;
};

// zip.ReadCloser: a Reader of a file, which Close closes.
class ReadCloser final : public Reader, public io::Closer {
public:
    error Close() override;

private:
    friend std::pair<ptr<ReadCloser>, error> OpenReader(std::string_view name);
    ptr<io::Closer> f_;
};

// zip.OpenReader: a ReadCloser of the named file. With
// GODEBUG=zipinsecurepath=0, an archive with an insecure file name comes
// with ErrInsecurePath.
std::pair<ptr<ReadCloser>, error> OpenReader(std::string_view name);
// zip.NewReader: a Reader of r, of size bytes. With
// GODEBUG=zipinsecurepath=0, an archive with an insecure file name comes
// with ErrInsecurePath.
std::pair<ptr<Reader>, error> NewReader(ptr<io::ReaderAt> r, int64 size);

struct countWriter;
struct header;
struct fileWriter;

// zip.Writer: writes a ZIP archive. Write each file's contents before
// creating the next file or closing.
class Writer final : public object {
public:
    explicit Writer(ptr<io::Writer> w);
    ~Writer() override;

    // The offset of the zip data in the underlying writer, for zip data
    // appended to an existing file such as a binary. Call it before
    // writing; panics otherwise.
    void SetOffset(int64 n);
    // Flushes what's buffered to the underlying writer. Close does.
    error Flush();
    // The end-of-central-directory comment. Call it before Close.
    error SetComment(std::string_view comment);
    // Writes the central directory. It doesn't close the underlying writer.
    error Close();
    // Adds a file named name, deflated, and returns its writer. A trailing
    // slash makes a directory. Duplicate names don't replace earlier files.
    std::pair<ptr<io::Writer>, error> Create(std::string_view name);
    // Adds a file described by fh, compressed by its Method.
    std::pair<ptr<io::Writer>, error> CreateHeader(FileHeader fh);
    // Adds a file described by fh, whose writer takes the data as it's to
    // be stored: already compressed, with the sizes and CRC-32 in fh.
    std::pair<ptr<io::Writer>, error> CreateRaw(FileHeader fh);
    // Copies f, of a Reader, as it's stored: without decompressing,
    // compressing or checking it.
    error Copy(const zip::File& f);
    // Registers or overrides the compressor for method, for this Writer;
    // other methods fall back to the package's.
    void RegisterCompressor(uint16 method, Compressor comp);
    // Adds the files of fsys, deflated, walking it from its root.
    error AddFS(fs::FS& fsys);

    // Called by Close with the size and offset of the central directory,
    // for the tests.
    std::function<void(uint64 size, uint64 offset)> testHookCloseSizeOffset;

private:
    error prepare();
    Compressor compressor(uint16 method) const;

    ptr<countWriter> cw_;
    std::vector<ptr<header>> dir_;
    ptr<fileWriter> last_;
    bool closed_ = false;
    std::map<uint16, Compressor> compressors_;
    string comment_;
};

// zip.NewWriter
ptr<Writer> NewWriter(ptr<io::Writer> w);

}  // namespace gopp::zip
