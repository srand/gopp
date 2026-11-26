// The unexported parts of archive/tar, for its sources and for the tests
// ported from Go's in-package tests: the block layouts (format.go), the
// number and PAX record codecs (strconv.go), sparse maps (common.go) and the
// file readers and writers.
#pragma once

#include <gopp/archive/tar.hpp>
#include <gopp/slice.hpp>

#include <cstring>
#include <map>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace gopp::tar {

using paxMap = std::map<string, string, std::less<>>;

extern const error errMissData;       // sparse file references non-existent data
extern const error errUnrefData;      // sparse file contains unreferenced data
extern const error errWriteHole;      // write non-NUL byte in sparse hole
extern const error errSparseTooLong;  // sparse map too long

// headerError: why a Header can't be encoded.
struct headerError : errorInterface {
    explicit headerError(std::vector<string> why) : why_(std::move(why)) {}
    string Error() const override;

private:
    std::vector<string> why_;
};

// Formats that only the Reader detects, and the end of the bits.
inline constexpr Format formatV7{1};     // the original Unix V7 format
inline constexpr Format formatSTAR{16};  // Schily's STAR: USTAR with atime and ctime
inline constexpr Format formatMax{32};

// Keywords of PAX extended header records.
inline constexpr std::string_view paxNone = "";  // no PAX key is suitable
inline constexpr std::string_view paxPath = "path";
inline constexpr std::string_view paxLinkpath = "linkpath";
inline constexpr std::string_view paxSize = "size";
inline constexpr std::string_view paxUid = "uid";
inline constexpr std::string_view paxGid = "gid";
inline constexpr std::string_view paxUname = "uname";
inline constexpr std::string_view paxGname = "gname";
inline constexpr std::string_view paxMtime = "mtime";
inline constexpr std::string_view paxAtime = "atime";
inline constexpr std::string_view paxCtime = "ctime";  // removed from later PAX revisions, but was valid
inline constexpr std::string_view paxCharset = "charset";
inline constexpr std::string_view paxComment = "comment";
inline constexpr std::string_view paxSchilyXattr = "SCHILY.xattr.";
// Keywords of GNU sparse files in a PAX extended header.
inline constexpr std::string_view paxGNUSparse = "GNU.sparse.";
inline constexpr std::string_view paxGNUSparseNumBlocks = "GNU.sparse.numblocks";
inline constexpr std::string_view paxGNUSparseOffset = "GNU.sparse.offset";
inline constexpr std::string_view paxGNUSparseNumBytes = "GNU.sparse.numbytes";
inline constexpr std::string_view paxGNUSparseMap = "GNU.sparse.map";
inline constexpr std::string_view paxGNUSparseName = "GNU.sparse.name";
inline constexpr std::string_view paxGNUSparseMajor = "GNU.sparse.major";
inline constexpr std::string_view paxGNUSparseMinor = "GNU.sparse.minor";
inline constexpr std::string_view paxGNUSparseSize = "GNU.sparse.size";
inline constexpr std::string_view paxGNUSparseRealSize = "GNU.sparse.realsize";

// Mode bits of the USTAR spec, and common Unix ones, which Header::FileInfo
// understands but FileInfoHeader never produces.
inline constexpr int64 c_ISUID = 04000;    // set uid
inline constexpr int64 c_ISGID = 02000;    // set gid
inline constexpr int64 c_ISVTX = 01000;    // save text (sticky bit)
inline constexpr int64 c_ISDIR = 040000;   // directory
inline constexpr int64 c_ISFIFO = 010000;  // FIFO
inline constexpr int64 c_ISREG = 0100000;  // regular file
inline constexpr int64 c_ISLNK = 0120000;  // symbolic link
inline constexpr int64 c_ISBLK = 060000;   // block special file
inline constexpr int64 c_ISCHR = 020000;   // character special file
inline constexpr int64 c_ISSOCK = 0140000; // socket

inline constexpr std::string_view magicGNU = "ustar ", versionGNU = std::string_view(" \0", 2);
inline constexpr std::string_view magicUSTAR = std::string_view("ustar\0", 6), versionUSTAR = "00";
inline constexpr std::string_view trailerSTAR = std::string_view("tar\0", 4);

inline constexpr int blockSize = 512;  // size of each block in a tar stream
inline constexpr int nameSize = 100;   // max length of the name field in USTAR
inline constexpr int prefixSize = 155; // max length of the prefix field in USTAR
// The most a "special" file (PAX records, GNU long names) may hold.
inline constexpr int maxSpecialFileSize = 1 << 20;
// The most entries a sparse map may have.
inline constexpr int maxSparseFileEntries = 1 << 20;

// blockPadding: the bytes from offset to the next block boundary.
constexpr int64 blockPadding(int64 offset) noexcept { return -offset & (blockSize - 1); }

// sparseArray: the entries of a sparse map, as in a GNU header or an
// extension block.
struct sparseArray {
    std::span<byte> s;
    std::span<byte> entry(int i) const { return s.subspan(std::size_t(i) * 24, 24); }
    std::span<byte> isExtended() const { return s.subspan(std::size_t(maxEntries()) * 24, 1); }
    int maxEntries() const noexcept { return int(s.size() / 24); }
};
inline std::span<byte> sparseOffset(std::span<byte> e) { return e.subspan(0, 12); }
inline std::span<byte> sparseLength(std::span<byte> e) { return e.subspan(12, 12); }

// The fields of the header formats.
struct headerV7 {
    byte* h;
    std::span<byte> name() const { return {h + 0, 100}; }
    std::span<byte> mode() const { return {h + 100, 8}; }
    std::span<byte> uid() const { return {h + 108, 8}; }
    std::span<byte> gid() const { return {h + 116, 8}; }
    std::span<byte> size() const { return {h + 124, 12}; }
    std::span<byte> modTime() const { return {h + 136, 12}; }
    std::span<byte> chksum() const { return {h + 148, 8}; }
    std::span<byte> typeFlag() const { return {h + 156, 1}; }
    std::span<byte> linkName() const { return {h + 157, 100}; }
};

struct headerGNU {
    byte* h;
    std::span<byte> magic() const { return {h + 257, 6}; }
    std::span<byte> version() const { return {h + 263, 2}; }
    std::span<byte> userName() const { return {h + 265, 32}; }
    std::span<byte> groupName() const { return {h + 297, 32}; }
    std::span<byte> devMajor() const { return {h + 329, 8}; }
    std::span<byte> devMinor() const { return {h + 337, 8}; }
    std::span<byte> accessTime() const { return {h + 345, 12}; }
    std::span<byte> changeTime() const { return {h + 357, 12}; }
    sparseArray sparse() const { return {{h + 386, 24 * 4 + 1}}; }
    std::span<byte> realSize() const { return {h + 483, 12}; }
};

struct headerSTAR {
    byte* h;
    std::span<byte> magic() const { return {h + 257, 6}; }
    std::span<byte> version() const { return {h + 263, 2}; }
    std::span<byte> userName() const { return {h + 265, 32}; }
    std::span<byte> groupName() const { return {h + 297, 32}; }
    std::span<byte> devMajor() const { return {h + 329, 8}; }
    std::span<byte> devMinor() const { return {h + 337, 8}; }
    std::span<byte> prefix() const { return {h + 345, 131}; }
    std::span<byte> accessTime() const { return {h + 476, 12}; }
    std::span<byte> changeTime() const { return {h + 488, 12}; }
    std::span<byte> trailer() const { return {h + 508, 4}; }
};

struct headerUSTAR {
    byte* h;
    std::span<byte> magic() const { return {h + 257, 6}; }
    std::span<byte> version() const { return {h + 263, 2}; }
    std::span<byte> userName() const { return {h + 265, 32}; }
    std::span<byte> groupName() const { return {h + 297, 32}; }
    std::span<byte> devMajor() const { return {h + 329, 8}; }
    std::span<byte> devMinor() const { return {h + 337, 8}; }
    std::span<byte> prefix() const { return {h + 345, 155}; }
};

// block: a 512-byte block of a tar stream, viewed as any of the formats.
struct block {
    byte b[blockSize]{};

    std::span<byte> bytes() noexcept { return b; }
    headerV7 toV7() noexcept { return {b}; }
    headerGNU toGNU() noexcept { return {b}; }
    headerSTAR toSTAR() noexcept { return {b}; }
    headerUSTAR toUSTAR() noexcept { return {b}; }
    sparseArray toSparse() noexcept { return {b}; }

    // The format of the block: FormatUnknown if its checksum is wrong,
    // otherwise V7, USTAR | PAX, GNU or STAR.
    Format getFormat();
    // Writes the magic of format and the checksum.
    void setFormat(Format format);
    // The checksum, over unsigned and over signed bytes.
    std::pair<int64, int64> computeChecksum() const noexcept;
    void reset() noexcept { std::memset(b, 0, sizeof b); }
};

// The block of a Reader's or Writer's raw storage.
inline block& asBlock(byte (&b)[blockSize]) noexcept { return *reinterpret_cast<block*>(b); }

// Field codecs (strconv.go).
bool hasNUL(std::string_view s) noexcept;
bool isASCII(std::string_view s) noexcept;
string toASCII(const string& s);

struct parser {
    error err;  // last error seen
    string parseString(std::span<const byte> b);
    int64 parseNumeric(std::span<const byte> b);
    int64 parseOctal(std::span<const byte> b);
};

struct formatter {
    error err;  // last error seen
    void formatString(std::span<byte> b, std::string_view s);
    void formatNumeric(std::span<byte> b, int64 x);
    void formatOctal(std::span<byte> b, int64 x);
};

bool fitsInBase256(int n, int64 x) noexcept;
bool fitsInOctal(int n, int64 x) noexcept;
std::pair<time::Time, error> parsePAXTime(std::string_view s);
string formatPAXTime(const time::Time& ts);
// The key, value and rest of the first PAX record of s.
std::tuple<string, string, string, error> parsePAXRecord(const string& s);
std::pair<string, error> formatPAXRecord(std::string_view k, std::string_view v);
bool validPAXRecord(std::string_view k, std::string_view v) noexcept;

// sparseEntry: a fragment of Length bytes at Offset of a file.
struct sparseEntry {
    int64 Offset = 0;
    int64 Length = 0;
    int64 endOffset() const noexcept { return Offset + Length; }
    friend bool operator==(const sparseEntry&, const sparseEntry&) = default;
};

// The data fragments of a sparse file, or its holes. Nil means a file that
// isn't sparse; empty is a sparse file without data (or holes).
using sparseDatas = slice<sparseEntry>;
using sparseHoles = slice<sparseEntry>;

bool validateSparseEntries(const slice<sparseEntry>& sp, int64 size);
slice<sparseEntry> alignSparseEntries(slice<sparseEntry> src, int64 size);
slice<sparseEntry> invertSparseEntries(slice<sparseEntry> src, int64 size);

// headerAllowedFormats: Go's Header.allowedFormats: the formats that can
// encode h, the PAX records for the fields that can't be encoded directly,
// and why there are no formats.
std::tuple<Format, paxMap, error> allowedFormats(const Header& h);

// isHeaderOnlyType: whether flag is of a type with no data section even if
// a size is given.
bool isHeaderOnlyType(byte flag) noexcept;

// splitUSTARPath: name split into a USTAR prefix and suffix, if it can be.
std::tuple<string, string, bool> splitUSTARPath(const string& name);

// Whether a and b are the same header, as reflect.DeepEqual has it, with
// times compared by Equal and location.
bool equalHeaders(const Header& a, const Header& b);

// fileState: the logical (holes included) and physical (in the archive)
// bytes left of the current file. logicalRemaining >= physicalRemaining.
struct fileState : public virtual object {
    virtual int64 logicalRemaining() const = 0;
    virtual int64 physicalRemaining() const = 0;
};

struct fileReader : public io::Reader, public fileState {
    virtual std::pair<int64, error> WriteTo(io::Writer& w) = 0;
};

struct fileWriter : public io::Writer, public fileState {
    virtual std::pair<int64, error> ReadFrom(io::Reader& r) = 0;
};

// regFileReader: reads the data of a regular file entry.
struct regFileReader final : fileReader {
    regFileReader(ptr<io::Reader> r, int64 nb) : r(std::move(r)), nb(nb) {}
    std::pair<isize, error> Read(std::span<byte> b) override;
    std::pair<int64, error> WriteTo(io::Writer& w) override;
    int64 logicalRemaining() const override { return nb; }
    int64 physicalRemaining() const override { return nb; }

    ptr<io::Reader> r;  // underlying reader
    int64 nb;           // remaining bytes to read
};

// sparseFileReader: reads a sparse file entry, its holes as NULs.
struct sparseFileReader final : fileReader {
    sparseFileReader(ptr<fileReader> fr, sparseHoles sp, int64 pos) : fr(std::move(fr)), sp(std::move(sp)), pos(pos) {}
    std::pair<isize, error> Read(std::span<byte> b) override;
    std::pair<int64, error> WriteTo(io::Writer& w) override;
    int64 logicalRemaining() const override { return sp[sp.len() - 1].endOffset() - pos; }
    int64 physicalRemaining() const override { return fr->physicalRemaining(); }

    ptr<fileReader> fr;  // underlying file reader
    sparseHoles sp;      // normalized list of sparse holes
    int64 pos;           // current position in the sparse file
};

// regFileWriter: writes the data of a regular file entry.
struct regFileWriter final : fileWriter {
    regFileWriter(ptr<io::Writer> w, int64 nb) : w(std::move(w)), nb(nb) {}
    std::pair<isize, error> Write(std::span<const byte> b) override;
    std::pair<int64, error> ReadFrom(io::Reader& r) override;
    int64 logicalRemaining() const override { return nb; }
    int64 physicalRemaining() const override { return nb; }

    ptr<io::Writer> w;  // underlying writer
    int64 nb;           // remaining bytes to write
};

// sparseFileWriter: writes a sparse file entry, whose holes may only be
// written with NULs.
struct sparseFileWriter final : fileWriter {
    sparseFileWriter(ptr<fileWriter> fw, sparseDatas sp, int64 pos) : fw(std::move(fw)), sp(std::move(sp)), pos(pos) {}
    std::pair<isize, error> Write(std::span<const byte> b) override;
    std::pair<int64, error> ReadFrom(io::Reader& r) override;
    int64 logicalRemaining() const override { return sp[sp.len() - 1].endOffset() - pos; }
    int64 physicalRemaining() const override { return fw->physicalRemaining(); }

    ptr<fileWriter> fw;  // underlying file writer
    sparseDatas sp;      // normalized list of data fragments
    int64 pos;           // current position in the sparse file
};

// The sparse maps of the reader (reader.go).
std::pair<sparseDatas, error> readOldGNUSparseMap(io::Reader& r, Header& hdr, block& blk);
std::pair<sparseDatas, error> readGNUSparsePAXHeaders(fileReader& curr, Header& hdr);
std::pair<sparseDatas, error> readGNUSparseMap1x0(io::Reader& r);
std::pair<sparseDatas, error> readGNUSparseMap0x1(const paxMap& paxHdrs);
error mergePAX(Header& hdr, const paxMap& paxHdrs);
std::pair<paxMap, error> parsePAX(io::Reader& r);

// Reading helpers: as io::ReadFull, but tryReadFull returns io::EOF_ and
// mustReadFull io::ErrUnexpectedEOF when the input ends early.
std::pair<isize, error> tryReadFull(io::Reader& r, std::span<byte> b);
std::pair<isize, error> mustReadFull(io::Reader& r, std::span<byte> b);

}  // namespace gopp::tar
