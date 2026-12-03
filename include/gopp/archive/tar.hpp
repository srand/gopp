// The archive/tar package: tape archives, ported from Go 1.27.3. It reads
// the V7, USTAR, PAX, GNU and STAR formats, sparse files among them, and
// writes USTAR, PAX and GNU.
//
//     auto tw = tar::NewWriter(out);
//     tw->WriteHeader({.Typeflag = tar::TypeReg, .Name = "hello.txt", .Size = 6, .Mode = 0644});
//     io::WriteString(*tw, "hello\n");
//     tw->Close();
//
//     auto tr = tar::NewReader(in);
//     for (;;) {
//         auto [hdr, err] = tr->Next();
//         if (err == io::EOF_) break;
//         if (err) return err;
//         io::Copy(*out, *tr);   // the contents of hdr.Name
//     }
//
// Differences from Go: a Header is a value. Reader::Next returns one, and
// Writer::WriteHeader copies its argument. Header::FileInfo holds a copy of
// the Header, and its Sys() points to that copy.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/ptr.hpp>
#include <gopp/string.hpp>
#include <gopp/time.hpp>

#include <format>
#include <functional>
#include <map>
#include <ostream>
#include <span>
#include <string_view>
#include <utility>
#endif

namespace gopp::tar {

extern const error ErrHeader;           // "archive/tar: invalid tar header"
extern const error ErrWriteTooLong;     // "archive/tar: write too long"
extern const error ErrFieldTooLong;     // "archive/tar: header field too long"
extern const error ErrWriteAfterClose;  // "archive/tar: write after close"
// Reader::Next's error for a name that isn't local (filepath::IsLocal),
// with GODEBUG=tarinsecurepath=0.
extern const error ErrInsecurePath;  // "archive/tar: insecure file path"

// Type flags for Header::Typeflag.
inline constexpr byte TypeReg = '0';  // a regular file
// Deprecated: use TypeReg.
inline constexpr byte TypeRegA = '\0';
// Types '1' to '6' are header-only flags and may not have a data body.
inline constexpr byte TypeLink = '1';     // hard link
inline constexpr byte TypeSymlink = '2';  // symbolic link
inline constexpr byte TypeChar = '3';     // character device node
inline constexpr byte TypeBlock = '4';    // block device node
inline constexpr byte TypeDir = '5';      // directory
inline constexpr byte TypeFifo = '6';     // FIFO node
// Type '7' is reserved.
inline constexpr byte TypeCont = '7';
// PAX key-value records that are only relevant to the next file. The
// Reader and Writer handle them transparently.
inline constexpr byte TypeXHeader = 'x';
// PAX key-value records relevant to all subsequent files. Only parsing and
// composing them is supported, not persisting the global state.
inline constexpr byte TypeXGlobalHeader = 'g';
// A sparse file in the GNU format.
inline constexpr byte TypeGNUSparse = 'S';
// GNU meta files for the path or link name of the next file, handled
// transparently.
inline constexpr byte TypeGNULongName = 'L';
inline constexpr byte TypeGNULongLink = 'K';

// tar.Format: a set of tar formats. Writer::WriteHeader picks the first of
// USTAR, PAX and GNU that can encode a Header, unless its Format says which.
class Format {
public:
    constexpr Format() noexcept = default;
    constexpr explicit Format(int v) noexcept : v_(v) {}
    constexpr explicit operator int() const noexcept { return v_; }
    constexpr explicit operator bool() const noexcept { return v_ != 0; }

    // "USTAR", "(USTAR | PAX)", or "<unknown>".
    string String() const;

    // The unexported methods, for the package's sources.
    constexpr bool has(Format f) const noexcept { return (v_ & f.v_) != 0; }
    constexpr void mayBe(Format f) noexcept { v_ |= f.v_; }
    constexpr void mayOnlyBe(Format f) noexcept { v_ &= f.v_; }
    constexpr void mustNotBe(Format f) noexcept { v_ &= ~f.v_; }

    friend constexpr Format operator|(Format a, Format b) noexcept { return Format(a.v_ | b.v_); }
    friend constexpr Format operator&(Format a, Format b) noexcept { return Format(a.v_ & b.v_); }
    friend constexpr bool operator==(Format a, Format b) noexcept = default;
    friend constexpr auto operator<=>(Format a, Format b) noexcept = default;
    friend std::ostream& operator<<(std::ostream& os, Format f) { return os << f.String(); }

private:
    int v_ = 0;
};

// The format is unknown.
inline constexpr Format FormatUnknown{0};
// The USTAR format of POSIX.1-1988: names up to 256 bytes (split into a
// prefix and a suffix), ASCII strings, numbers in octal.
inline constexpr Format FormatUSTAR{2};
// The PAX format of POSIX.1-2001: USTAR with records of extended headers,
// which encode what USTAR can't.
inline constexpr Format FormatPAX{4};
// The GNU format: base-256 numbers, long names, access and change times.
inline constexpr Format FormatGNU{8};

// tar.Header: a single header in a tar archive. Some fields may not be
// populated. The fields are in Go's order.
struct Header {
    // The type of the entry. The zero value is promoted to TypeReg, or to
    // TypeDir if Name ends with a slash.
    byte Typeflag = 0;

    string Name = {};      // name of the file entry
    string Linkname = {};  // target name of a link (TypeLink or TypeSymlink)

    int64 Size = 0;  // logical file size in bytes
    int64 Mode = 0;  // permission and mode bits
    isize Uid = 0;   // user ID of the owner
    isize Gid = 0;   // group ID of the owner
    string Uname = {};    // user name of the owner
    string Gname = {};    // group name of the owner

    // Without a Format, WriteHeader rounds ModTime to the nearest second
    // and ignores AccessTime and ChangeTime: they need PAX or GNU, and
    // sub-second times need PAX.
    time::Time ModTime = {};     // modification time
    time::Time AccessTime = {};  // access time (PAX or GNU)
    time::Time ChangeTime = {};  // change time (PAX or GNU)

    int64 Devmajor = 0;  // major device number (TypeChar or TypeBlock)
    int64 Devminor = 0;  // minor device number (TypeChar or TypeBlock)

    // Extended attributes, as PAX records under "SCHILY.xattr.": they take
    // precedence over those in PAXRecords.
    //
    // Deprecated: use PAXRecords.
    std::map<string, string, std::less<>> Xattrs = {};

    // PAX extended header records. User-defined records should have keys
    // of the form VENDOR.keyword ("GOLANG.pkg.version"), and non-empty
    // UTF-8 keys and values. Records derived from the other fields take
    // precedence.
    std::map<string, string, std::less<>> PAXRecords = {};

    // The format of the header: Reader::Next's best guess, which can be
    // FormatUnknown, or the one WriteHeader must use.
    tar::Format Format = {};

    // An fs::FileInfo of the header.
    ptr<fs::FileInfo> FileInfo() const;
};

// tar.FileInfoNames: a FileInfo that gives FileInfoHeader the user and
// group names, so that it doesn't look them up.
struct FileInfoNames : public virtual fs::FileInfo {
    virtual std::pair<string, error> Uname() const = 0;
    virtual std::pair<string, error> Gname() const = 0;
};

// tar.FileInfoHeader: a partially populated Header from fi. A symlink gets
// link as its target, and a directory's name a trailing slash. As the name
// is fi's base name, it may need to be set to the full path.
//
// The FileInfos of Header::FileInfo, and of the os package (whose Sys()
// is a syscall::Stat_t), give the owner, times and device numbers too; the
// user and group names come from fi if it's a FileInfoNames, otherwise from
// /etc/passwd and /etc/group.
std::pair<Header, error> FileInfoHeader(const fs::FileInfo& fi, std::string_view link);

struct fileReader;
struct fileWriter;

// tar.Reader: sequential access to the contents of a tar archive. Next
// advances to the next file (the first one too), which can then be read.
class Reader final : public io::Reader {
public:
    explicit Reader(ptr<io::Reader> r);
    ~Reader() override;

    // The next entry. At the end of the archive, io::EOF_. What's left of
    // the current file is discarded. The header's Size says how much can
    // be read. With GODEBUG=tarinsecurepath=0, a name that isn't local
    // comes with ErrInsecurePath.
    std::pair<Header, error> Next();

    // Reads from the current file; io::EOF_ at its end, until Next. A
    // sparse file's holes read as NULs. Header-only types (TypeLink,
    // TypeDir, ...) read nothing, whatever their Size.
    std::pair<isize, error> Read(std::span<byte> b) override;

    // Go's unexported writeTo: writes what's left of the current file to w,
    // seeking over the holes of a sparse file if w is an io::Seeker.
    std::pair<int64, error> writeTo(io::Writer& w);

private:
    std::pair<Header, error> next();
    error handleRegularFile(const Header& hdr);
    error handleSparseFile(Header& hdr);
    std::pair<Header, error> readHeader();

    ptr<io::Reader> r_;
    int64 pad_ = 0;          // amount of padding (ignored) after the current file
    ptr<fileReader> curr_;  // reader for the current file
    byte blk_[512];          // temporary local storage
    error err_;              // sticky error
};

// tar.NewReader
ptr<Reader> NewReader(ptr<io::Reader> r);

// tar.Writer: writes a tar archive sequentially. WriteHeader begins a new
// file, whose contents are then written to the Writer.
class Writer final : public io::WriteCloser {
public:
    explicit Writer(ptr<io::Writer> w);
    ~Writer() override;

    // Writes the padding of the current file, which must have been
    // written in full. WriteHeader and Close do this too.
    error Flush();
    // Writes hdr and prepares for the file's contents, Size bytes. An
    // error if the current file isn't fully written. An error that hdr
    // can't be encoded isn't sticky.
    error WriteHeader(const Header& hdr);
    // Writes to the current file: ErrWriteTooLong past the Size of its
    // header (at once for header-only types).
    std::pair<isize, error> Write(std::span<const byte> b) override;
    // Writes the padding and the trailer (two zero blocks). An error if
    // the current file isn't fully written. It doesn't close the
    // underlying writer.
    error Close() override;
    // Adds the files of fsys, walking it from its root, as directories,
    // regular files and symbolic links.
    error AddFS(fs::FS& fsys);

    // Go's unexported readFrom: the contents of the current file from r,
    // seeking over the holes of a sparse file if r is an io::Seeker.
    std::pair<int64, error> readFrom(io::Reader& r);

private:
    error writeUSTARHeader(Header& hdr);
    error writePAXHeader(Header& hdr, const std::map<string, string, std::less<>>& paxHdrs);
    error writeGNUHeader(Header& hdr);
    error writeRawFile(std::string_view name, std::string_view data, byte flag, tar::Format format);
    error writeRawHeader(int64 size, byte flag);
    template <typename FS, typename FN>
    void templateV7Plus(const Header& hdr, FS fmtStr, FN fmtNum);

    ptr<io::Writer> w_;
    int64 pad_ = 0;          // amount of padding to write after the current file
    ptr<fileWriter> curr_;  // writer for the current file
    Header hdr_;             // copy of the Header that is safe for mutations
    byte blk_[512];          // temporary local storage
    error err_;              // sticky error
};

// tar.NewWriter
ptr<Writer> NewWriter(ptr<io::Writer> w);

}  // namespace gopp::tar

template <>
struct std::formatter<gopp::tar::Format> : std::formatter<std::string_view> {
    auto format(const gopp::tar::Format& f, auto& ctx) const {
        return std::formatter<std::string_view>::format(f.String().view(), ctx);
    }
};
