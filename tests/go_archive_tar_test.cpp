// Ported from Go 1.27.3's archive/tar tests (tar_test.go, reader_test.go,
// writer_test.go and strconv_test.go), with Go's test names and tables.
// Go's testdata is in tests/testdata/archive/tar, embedded; the two
// bzip2-compressed files are gzip-compressed there, as go++ has no
// compress/bzip2, and the obscured ones (.base64) are decoded with
// encoding/base64 as Go's internal/obscuretestdata does. Left out: the
// benchmarks, the fuzz test, the examples, FileInfoHeader of a nil FileInfo
// (it takes a reference), and the writer vectors Go has commented out
// (sparse files, which Go's Writer doesn't write).
#include "archive/tar/internal.hpp"

#include "go_archive_testdata.hpp"
#include "go_os_test_util.hpp"

#include <gopp/archive/tar.hpp>
#include <gopp/bytes.hpp>
#include <gopp/compress/gzip.hpp>
#include <gopp/encoding/base64.hpp>
#include <gopp/encoding/hex.hpp>
#include <gopp/fmt.hpp>
#include <gopp/hash/crc32.hpp>
#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/path.hpp>
#include <gopp/path/filepath.hpp>
#include <gopp/slices.hpp>
#include <gopp/strings.hpp>
#include <gopp/testing/fstest.hpp>
#include <gopp/testing/iotest.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>
#include <map>
#include <string>
#include <variant>
#include <vector>

using namespace gopp;
using namespace gopp::tar;
using namespace std::literals;
using go_archive_testdata::testdata;

namespace {

constexpr int64 maxInt64 = std::numeric_limits<int64>::max();
constexpr int64 minInt64 = std::numeric_limits<int64>::min();

using strMap = std::map<string, string, std::less<>>;

std::string str(std::string_view s) { return std::string(s); }

// The contents of Go's testdata file at path ("testdata/gnu.tar"): decoded
// from base64 if obscured, as obscuretestdata.DecodeToTempFile does.
slice<byte> readTestdata(std::string_view path, bool obscured = false) {
    std::string name = "tar/" + str(path.substr("testdata/"sv.size()));
    if (name.ends_with(".bz2")) name = name.substr(0, name.size() - 4) + ".gz";
    auto data = testdata(name);
    if (obscured) {
        auto [dec, err] = base64::StdEncoding.DecodeString(asStringView(data));
        if (err) panic("bad base64 testdata");
        return dec;
    }
    return data;
}

// A Go-like rendering of a header, for failure messages.
std::string fmtHeader(const Header& h) {
    std::string s = std::format("{{Typeflag:{} Name:{} Linkname:{} Size:{} Mode:{:o} Uid:{} Gid:{} Uname:{} Gname:{} "
                                "ModTime:{} AccessTime:{} ChangeTime:{} Devmajor:{} Devminor:{} Xattrs:map[",
                                int(h.Typeflag), strconv::Quote(h.Name), strconv::Quote(h.Linkname), h.Size, h.Mode,
                                h.Uid, h.Gid, h.Uname, h.Gname, h.ModTime, h.AccessTime, h.ChangeTime, h.Devmajor,
                                h.Devminor);
    for (auto& [k, v] : h.Xattrs) s += std::format("{}:{} ", strconv::Quote(k), strconv::Quote(v));
    s += "] PAXRecords:map[";
    for (auto& [k, v] : h.PAXRecords) s += std::format("{}:{} ", strconv::Quote(k), strconv::Quote(v));
    return s + std::format("] Format:{}}}", h.Format);
}

std::string fmtMap(const strMap& m) {
    std::string s = "map[";
    for (auto& [k, v] : m) s += std::format("{}:{} ", strconv::Quote(k), strconv::Quote(v));
    return s + "]";
}

std::string fmtSparse(const slice<sparseEntry>& sp) {
    if (sp.isNil()) return "nil";
    std::string s = "[";
    for (auto& e : sp) s += std::format("{{{} {}}}", e.Offset, e.Length);
    return s + "]";
}

slice<sparseEntry> sparse(std::initializer_list<sparseEntry> es) {
    auto s = slice<sparseEntry>::make(0, es.size());
    for (auto& e : es) s = append(s, e);
    return s;
}

// slices.Equal of sparse maps: nil and empty are equal.
bool equalSparse(const slice<sparseEntry>& a, const slice<sparseEntry>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end());
}

// testError: an error of testFile, not of the code under test.
struct testError : errorInterface {
    explicit testError(string msg) : msg(std::move(msg)) {}
    string Error() const override { return msg; }
    string msg;
};

// The operations on a testFile: a string is a Read or Write of it, an int64
// a Seek by it.
using fileOp = std::variant<std::string, int64>;
using fileOps = std::vector<fileOp>;

// testFile is an io.ReadWriteSeeker where the IO operations performed
// on it must match the list of operations in ops.
class testFile final : public io::Reader, public io::Writer, public io::Seeker {
public:
    explicit testFile(fileOps ops) : ops(std::move(ops)) {}

    std::pair<isize, error> Read(std::span<byte> b) override {
        if (b.empty()) return {0, nullptr};
        if (ops.empty()) return {0, io::EOF_};
        auto* s = std::get_if<std::string>(&ops[0]);
        if (!s) return {0, errors::New("unexpected Read operation")};

        std::size_t n = Copy(b, as_bytes(*s));
        if (s->size() > n) {
            ops[0] = s->substr(n);
        } else {
            ops.erase(ops.begin());
        }
        pos += int64(b.size());
        return {isize(n), nullptr};
    }

    std::pair<isize, error> Write(std::span<const byte> b) override {
        if (b.empty()) return {0, nullptr};
        if (ops.empty()) return {0, errors::New("unexpected Write operation")};
        auto* s = std::get_if<std::string>(&ops[0]);
        if (!s) return {0, errors::New("unexpected Write operation")};

        if (!s->starts_with(asStringView(b))) {
            return {0, make_ptr<testError>(fmt::Sprint("got Write({}), want Write({})", strconv::Quote(asStringView(b)),
                                                       strconv::Quote(*s)))};
        }
        if (s->size() > b.size()) {
            ops[0] = s->substr(b.size());
        } else {
            ops.erase(ops.begin());
        }
        pos += int64(b.size());
        return {isize(b.size()), nullptr};
    }

    std::pair<int64, error> Seek(int64 offset, int whence) override {
        if (offset == 0 && whence == io::SeekCurrent) return {pos, nullptr};
        if (ops.empty()) return {0, errors::New("unexpected Seek operation")};
        auto* s = std::get_if<int64>(&ops[0]);
        if (!s) return {0, errors::New("unexpected Seek operation")};

        if (*s != offset || whence != io::SeekCurrent) {
            return {0, make_ptr<testError>(fmt::Sprint("got Seek({}, {}), want Seek({}, {})", offset, whence, *s,
                                                       io::SeekCurrent))};
        }
        pos += *s;
        ops.erase(ops.begin());
        return {pos, nullptr};
    }

    fileOps ops;
    int64 pos = 0;
};

bool isTestError(const error& err) { return errors::As<testError>(err) != nullptr; }

}  // namespace

// ---------------------------------------------------------------------------
// tar_test.go

TEST(GoTar, SparseEntries) {
    struct vector {
        slice<sparseEntry> in;
        int64 size;

        bool wantValid;                     // result of validateSparseEntries
        slice<sparseEntry> wantAligned;     // result of alignSparseEntries
        slice<sparseEntry> wantInverted;    // result of invertSparseEntries
    };
    std::vector<vector> vectors = {
        {sparse({}), 0, true, {}, sparse({{0, 0}})},
        {sparse({}), 5000, true, {}, sparse({{0, 5000}})},
        {sparse({{0, 5000}}), 5000, true, sparse({{0, 5000}}), sparse({{5000, 0}})},
        {sparse({{1000, 4000}}), 5000, true, sparse({{1024, 3976}}), sparse({{0, 1000}, {5000, 0}})},
        {sparse({{0, 3000}}), 5000, true, sparse({{0, 2560}}), sparse({{3000, 2000}})},
        {sparse({{3000, 2000}}), 5000, true, sparse({{3072, 1928}}), sparse({{0, 3000}, {5000, 0}})},
        {sparse({{2000, 2000}}), 5000, true, sparse({{2048, 1536}}), sparse({{0, 2000}, {4000, 1000}})},
        {sparse({{0, 2000}, {8000, 2000}}), 10000, true, sparse({{0, 1536}, {8192, 1808}}),
         sparse({{2000, 6000}, {10000, 0}})},
        {sparse({{0, 2000}, {2000, 2000}, {4000, 0}, {4000, 3000}, {7000, 1000}, {8000, 0}, {8000, 2000}}), 10000,
         true, sparse({{0, 1536}, {2048, 1536}, {4096, 2560}, {7168, 512}, {8192, 1808}}), sparse({{10000, 0}})},
        {sparse({{0, 0}, {1000, 0}, {2000, 0}, {3000, 0}, {4000, 0}, {5000, 0}}), 5000, true, {}, sparse({{0, 5000}})},
        {sparse({{1, 0}}), 0, false, {}, {}},
        {sparse({{-1, 0}}), 100, false, {}, {}},
        {sparse({{0, -1}}), 100, false, {}, {}},
        {sparse({{0, 0}}), -100, false, {}, {}},
        {sparse({{maxInt64, 3}, {6, -5}}), 35, false, {}, {}},
        {sparse({{1, 3}, {6, -5}}), 35, false, {}, {}},
        {sparse({{maxInt64, maxInt64}}), maxInt64, false, {}, {}},
        {sparse({{3, 3}}), 5, false, {}, {}},
        {sparse({{2, 0}, {1, 0}, {0, 0}}), 3, false, {}, {}},
        {sparse({{1, 3}, {2, 2}}), 10, false, {}, {}},
    };

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        bool gotValid = validateSparseEntries(v.in, v.size);
        if (gotValid != v.wantValid) {
            ADD_FAILURE() << "test " << i << ", validateSparseEntries() = " << gotValid << ", want " << v.wantValid;
        }
        if (!v.wantValid) continue;
        auto gotAligned = alignSparseEntries(slice<sparseEntry>::of(v.in), v.size);
        if (!equalSparse(gotAligned, v.wantAligned)) {
            ADD_FAILURE() << "test " << i << ", alignSparseEntries():\ngot  " << fmtSparse(gotAligned) << "\nwant "
                          << fmtSparse(v.wantAligned);
        }
        auto gotInverted = invertSparseEntries(slice<sparseEntry>::of(v.in), v.size);
        if (!equalSparse(gotInverted, v.wantInverted)) {
            ADD_FAILURE() << "test " << i << ", inverseSparseEntries():\ngot  " << fmtSparse(gotInverted) << "\nwant "
                          << fmtSparse(v.wantInverted);
        }
    }
}

TEST(GoTar, FileInfoHeader) {
    os_test::TempDir dir;
    std::string small = os_test::join(dir.path(), "small.txt");
    ASSERT_FALSE(os::WriteFile(small, testdata("tar/small.txt"), 0644));
    auto [fi, err] = os::Stat(small);
    ASSERT_FALSE(err) << err;
    auto [h, herr] = FileInfoHeader(*fi, "");
    ASSERT_FALSE(herr) << "FileInfoHeader: " << herr;
    EXPECT_EQ(h.Name, "small.txt");
    EXPECT_EQ(h.Mode, int64(uint32(fi->Mode().Perm())));
    EXPECT_EQ(h.Size, 5);
    EXPECT_TRUE(h.ModTime.Equal(fi->ModTime())) << "ModTime = " << h.ModTime.String() << "; want " << fi->ModTime().String();
}

TEST(GoTar, FileInfoHeaderDir) {
    os_test::TempDir tmp;
    std::string dir = os_test::join(tmp.path(), "testdata");
    ASSERT_FALSE(os::Mkdir(dir, 0755));
    auto [fi, err] = os::Stat(dir);
    ASSERT_FALSE(err) << err;
    auto [h, herr] = FileInfoHeader(*fi, "");
    ASSERT_FALSE(herr) << "FileInfoHeader: " << herr;
    EXPECT_EQ(h.Name, "testdata/");
    // Ignoring c_ISGID for golang.org/issue/4867
    EXPECT_EQ(h.Mode & ~c_ISGID, int64(uint32(fi->Mode().Perm())));
    EXPECT_EQ(h.Size, 0);
    EXPECT_TRUE(h.ModTime.Equal(fi->ModTime())) << "ModTime = " << h.ModTime.String() << "; want " << fi->ModTime().String();
}

TEST(GoTar, FileInfoHeaderSymlink) {
    os_test::TempDir tmpdir;

    std::string link = os_test::join(tmpdir.path(), "link");
    std::string target = std::string(tmpdir.path());
    ASSERT_FALSE(os::Symlink(target, link));
    auto [fi, err] = os::Lstat(link);
    ASSERT_FALSE(err) << err;

    auto [h, herr] = FileInfoHeader(*fi, target);
    ASSERT_FALSE(herr) << herr;
    EXPECT_EQ(h.Name, fi->Name());
    EXPECT_EQ(h.Linkname, target);
    EXPECT_EQ(h.Typeflag, TypeSymlink);
}

TEST(GoTar, RoundTrip) {
    std::string_view data = "some file contents";

    auto b = make_ptr<bytes::Buffer>();
    auto tw = NewWriter(b);
    Header hdr{
        .Typeflag = TypeReg,
        .Name = "file.txt",
        .Size = int64(data.size()),
        .Uid = 1 << 21,  // too big for 8 octal digits
        .ModTime = time::Now().Round(time::Second),
        .PAXRecords = {{"uid", "2097152"}},
        .Format = FormatPAX,
    };
    ASSERT_FALSE(tw->WriteHeader(hdr));
    auto [_, werr] = tw->Write(as_bytes(data));
    ASSERT_FALSE(werr) << "tw.Write: " << werr;
    ASSERT_FALSE(tw->Close());

    // Read it back.
    auto tr = NewReader(b);
    auto [rHdr, err] = tr->Next();
    ASSERT_FALSE(err) << "tr.Next: " << err;
    EXPECT_TRUE(equalHeaders(rHdr, hdr)) << "Header mismatch.\n got " << fmtHeader(rHdr) << "\nwant " << fmtHeader(hdr);
    auto [rData, rerr] = io::ReadAll(*tr);
    ASSERT_FALSE(rerr) << "Read: " << rerr;
    EXPECT_EQ(asStringView(rData), data);
}

TEST(GoTar, HeaderRoundTrip) {
    struct headerRoundTripTest {
        Header h;
        fs::FileMode fm;
    };
    std::vector<headerRoundTripTest> vectors =
{
    {.h = Header{.Typeflag = TypeReg, .Name = "test.txt"sv, .Size = 12, .Mode = 0644, .ModTime = time::Unix(1360600916, 0)}, .fm = 0644},
    {.h = Header{.Typeflag = TypeSymlink, .Name = "link.txt"sv, .Size = 0, .Mode = 0777, .ModTime = time::Unix(1360600852, 0)}, .fm = 0777 | fs::ModeSymlink},
    {.h = Header{.Typeflag = TypeChar, .Name = "dev/null"sv, .Size = 0, .Mode = 0666, .ModTime = time::Unix(1360578951, 0)}, .fm = 0666 | fs::ModeDevice | fs::ModeCharDevice},
    {.h = Header{.Typeflag = TypeBlock, .Name = "dev/sda"sv, .Size = 0, .Mode = 0660, .ModTime = time::Unix(1360578954, 0)}, .fm = 0660 | fs::ModeDevice},
    {.h = Header{.Typeflag = TypeDir, .Name = "dir/"sv, .Size = 0, .Mode = 0755, .ModTime = time::Unix(1360601116, 0)}, .fm = 0755 | fs::ModeDir},
    {.h = Header{.Typeflag = TypeFifo, .Name = "dev/initctl"sv, .Size = 0, .Mode = 0600, .ModTime = time::Unix(1360578949, 0)}, .fm = 0600 | fs::ModeNamedPipe},
    {.h = Header{.Typeflag = TypeReg, .Name = "bin/su"sv, .Size = 23232, .Mode = 0755 | c_ISUID, .ModTime = time::Unix(1355405093, 0)}, .fm = 0755 | fs::ModeSetuid},
    {.h = Header{.Typeflag = TypeReg, .Name = "group.txt"sv, .Size = 0, .Mode = 0750 | c_ISGID, .ModTime = time::Unix(1360602346, 0)}, .fm = 0750 | fs::ModeSetgid},
    {.h = Header{.Typeflag = TypeReg, .Name = "sticky.txt"sv, .Size = 7, .Mode = 0600 | c_ISVTX, .ModTime = time::Unix(1360602540, 0)}, .fm = 0600 | fs::ModeSticky},
    {.h = Header{.Typeflag = TypeLink, .Name = "hard.txt"sv, .Linkname = "file.txt"sv, .Size = 0, .Mode = 0644, .ModTime = time::Unix(1360600916, 0)}, .fm = 0644},
    {.h = Header{.Typeflag = TypeReg, .Name = "info.txt"sv, .Size = 0, .Mode = 0600, .Uid = 1000, .Gid = 1000, .Uname = "slartibartfast"sv, .Gname = "users"sv, .ModTime = time::Unix(1360602540, 0)}, .fm = 0600},
};

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        auto fi = v.h.FileInfo();
        auto [h2, err] = FileInfoHeader(*fi, "");
        if (err) {
            ADD_FAILURE() << err;
            continue;
        }
        if (strings::Contains(fi->Name(), "/")) {
            ADD_FAILURE() << "FileInfo of " << v.h.Name << " contains slash: " << fi->Name();
        }
        string name = path::Base(v.h.Name);
        if (fi->IsDir()) name = name + "/";
        EXPECT_EQ(h2.Name, name) << "i=" << i;
        EXPECT_EQ(h2.Size, v.h.Size) << "i=" << i;
        EXPECT_EQ(h2.Uid, v.h.Uid) << "i=" << i;
        EXPECT_EQ(h2.Gid, v.h.Gid) << "i=" << i;
        EXPECT_EQ(h2.Uname, v.h.Uname) << "i=" << i;
        EXPECT_EQ(h2.Gname, v.h.Gname) << "i=" << i;
        EXPECT_EQ(h2.Linkname, v.h.Linkname) << "i=" << i;
        EXPECT_EQ(h2.Typeflag, v.h.Typeflag) << "i=" << i;
        EXPECT_EQ(h2.Mode, v.h.Mode) << "i=" << i;
        EXPECT_EQ(fi->Mode(), v.fm) << "i=" << i;
        EXPECT_TRUE(h2.AccessTime.Equal(v.h.AccessTime)) << "i=" << i;
        EXPECT_TRUE(h2.ChangeTime.Equal(v.h.ChangeTime)) << "i=" << i;
        EXPECT_TRUE(h2.ModTime.Equal(v.h.ModTime)) << "i=" << i;
        // Sys is the FileInfo's copy of the Header.
        auto* sysh = static_cast<const Header*>(fi->Sys());
        EXPECT_TRUE(sysh && equalHeaders(*sysh, v.h)) << "i=" << i << ": Sys didn't return original *Header";
    }
}

TEST(GoTar, HeaderAllowedFormats) {
    struct allowedTest {
        Header header = {};   // input header
        strMap paxHdrs = {};  // expected PAX headers that may be needed
        Format formats = {};  // expected formats that can encode the header
    };
    std::vector<allowedTest> vectors =
{
    {.header = Header{}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Size = 077777777777}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Size = 077777777777, .Format = FormatUSTAR}, .formats = FormatUSTAR},
    {.header = Header{.Size = 077777777777, .Format = FormatPAX}, .formats = FormatUSTAR | FormatPAX},
    {.header = Header{.Size = 077777777777, .Format = FormatGNU}, .formats = FormatGNU},
    {.header = Header{.Size = 077777777777 + 1}, .paxHdrs = {{string(paxSize), "8589934592"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.Size = 077777777777 + 1, .Format = FormatPAX}, .paxHdrs = {{string(paxSize), "8589934592"sv}}, .formats = FormatPAX},
    {.header = Header{.Size = 077777777777 + 1, .Format = FormatGNU}, .paxHdrs = {{string(paxSize), "8589934592"sv}}, .formats = FormatGNU},
    {.header = Header{.Mode = 07777777}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Mode = 07777777 + 1}, .formats = FormatGNU},
    {.header = Header{.Devmajor = -123}, .formats = FormatGNU},
    {.header = Header{.Devmajor = (int64(1) << 56) - 1}, .formats = FormatGNU},
    {.header = Header{.Devmajor = int64(1) << 56}, .formats = FormatUnknown},
    {.header = Header{.Devmajor = -(int64(1) << 56)}, .formats = FormatGNU},
    {.header = Header{.Devmajor = -(int64(1) << 56) - 1}, .formats = FormatUnknown},
    {.header = Header{.Name = "用戶名"sv, .Devmajor = -(int64(1) << 56)}, .formats = FormatGNU},
    {.header = Header{.Size = maxInt64}, .paxHdrs = {{string(paxSize), "9223372036854775807"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.Size = minInt64}, .paxHdrs = {{string(paxSize), "-9223372036854775808"sv}}, .formats = FormatUnknown},
    {.header = Header{.Uname = "0123456789abcdef0123456789abcdef"sv}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Uname = "0123456789abcdef0123456789abcdefx"sv}, .paxHdrs = {{string(paxUname), "0123456789abcdef0123456789abcdefx"sv}}, .formats = FormatPAX},
    {.header = Header{.Name = "foobar"sv}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Name = strings::Repeat("a"sv, nameSize)}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Name = strings::Repeat("a"sv, nameSize+1)}, .paxHdrs = {{string(paxPath), strings::Repeat("a"sv, nameSize+1)}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.Linkname = "用戶名"sv}, .paxHdrs = {{string(paxLinkpath), "用戶名"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.Linkname = strings::Repeat("用戶名\x00"sv, nameSize)}, .paxHdrs = {{string(paxLinkpath), strings::Repeat("用戶名\x00"sv, nameSize)}}, .formats = FormatUnknown},
    {.header = Header{.Linkname = "\x00hello"sv}, .paxHdrs = {{string(paxLinkpath), "\x00hello"sv}}, .formats = FormatUnknown},
    {.header = Header{.Uid = 07777777}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Uid = 07777777 + 1}, .paxHdrs = {{string(paxUid), "2097152"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.Xattrs = {}}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Xattrs = {{"foo"sv, "bar"sv}}}, .paxHdrs = {{string(paxSchilyXattr) + "foo"sv, "bar"sv}}, .formats = FormatPAX},
    {.header = Header{.Xattrs = {{"foo"sv, "bar"sv}}, .Format = FormatGNU}, .paxHdrs = {{string(paxSchilyXattr) + "foo"sv, "bar"sv}}, .formats = FormatUnknown},
    {.header = Header{.Xattrs = {{"用戶名"sv, "\x00hello"sv}}}, .paxHdrs = {{string(paxSchilyXattr) + "用戶名"sv, "\x00hello"sv}}, .formats = FormatPAX},
    {.header = Header{.Xattrs = {{"foo=bar"sv, "baz"sv}}}, .formats = FormatUnknown},
    {.header = Header{.Xattrs = {{"foo"sv, ""sv}}}, .paxHdrs = {{string(paxSchilyXattr) + "foo"sv, ""sv}}, .formats = FormatPAX},
    {.header = Header{.ModTime = time::Unix(0, 0)}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(077777777777, 0)}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(077777777777+1, 0)}, .paxHdrs = {{string(paxMtime), "8589934592"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(maxInt64, 0)}, .paxHdrs = {{string(paxMtime), "9223372036854775807"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(maxInt64, 0), .Format = FormatUSTAR}, .paxHdrs = {{string(paxMtime), "9223372036854775807"sv}}, .formats = FormatUnknown},
    {.header = Header{.ModTime = time::Unix(-1, 0)}, .paxHdrs = {{string(paxMtime), "-1"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(1, 500)}, .paxHdrs = {{string(paxMtime), "1.0000005"sv}}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(1, 0)}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(1, 0), .Format = FormatPAX}, .formats = FormatUSTAR | FormatPAX},
    {.header = Header{.ModTime = time::Unix(1, 500), .Format = FormatUSTAR}, .paxHdrs = {{string(paxMtime), "1.0000005"sv}}, .formats = FormatUSTAR},
    {.header = Header{.ModTime = time::Unix(1, 500), .Format = FormatPAX}, .paxHdrs = {{string(paxMtime), "1.0000005"sv}}, .formats = FormatPAX},
    {.header = Header{.ModTime = time::Unix(1, 500), .Format = FormatGNU}, .paxHdrs = {{string(paxMtime), "1.0000005"sv}}, .formats = FormatGNU},
    {.header = Header{.ModTime = time::Unix(-1, 500)}, .paxHdrs = {{string(paxMtime), "-0.9999995"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.ModTime = time::Unix(-1, 500), .Format = FormatGNU}, .paxHdrs = {{string(paxMtime), "-0.9999995"sv}}, .formats = FormatGNU},
    {.header = Header{.AccessTime = time::Unix(0, 0)}, .paxHdrs = {{string(paxAtime), "0"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.AccessTime = time::Unix(0, 0), .Format = FormatUSTAR}, .paxHdrs = {{string(paxAtime), "0"sv}}, .formats = FormatUnknown},
    {.header = Header{.AccessTime = time::Unix(0, 0), .Format = FormatPAX}, .paxHdrs = {{string(paxAtime), "0"sv}}, .formats = FormatPAX},
    {.header = Header{.AccessTime = time::Unix(0, 0), .Format = FormatGNU}, .paxHdrs = {{string(paxAtime), "0"sv}}, .formats = FormatGNU},
    {.header = Header{.AccessTime = time::Unix(-123, 0)}, .paxHdrs = {{string(paxAtime), "-123"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.AccessTime = time::Unix(-123, 0), .Format = FormatPAX}, .paxHdrs = {{string(paxAtime), "-123"sv}}, .formats = FormatPAX},
    {.header = Header{.ChangeTime = time::Unix(123, 456)}, .paxHdrs = {{string(paxCtime), "123.000000456"sv}}, .formats = FormatPAX | FormatGNU},
    {.header = Header{.ChangeTime = time::Unix(123, 456), .Format = FormatUSTAR}, .paxHdrs = {{string(paxCtime), "123.000000456"sv}}, .formats = FormatUnknown},
    {.header = Header{.ChangeTime = time::Unix(123, 456), .Format = FormatGNU}, .paxHdrs = {{string(paxCtime), "123.000000456"sv}}, .formats = FormatGNU},
    {.header = Header{.ChangeTime = time::Unix(123, 456), .Format = FormatPAX}, .paxHdrs = {{string(paxCtime), "123.000000456"sv}}, .formats = FormatPAX},
    {.header = Header{.Typeflag = TypeDir, .Name = "foo/"sv}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
    {.header = Header{.Typeflag = TypeReg, .Name = "foo/"sv}, .formats = FormatUnknown},
    {.header = Header{.Typeflag = TypeSymlink, .Name = "foo/"sv}, .formats = FormatUSTAR | FormatPAX | FormatGNU},
};

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        auto [formats, paxHdrs, err] = allowedFormats(v.header);
        if (formats != v.formats) {
            ADD_FAILURE() << "test " << i << ", allowedFormats(): got " << formats << ", want " << v.formats;
        }
        if ((formats & FormatPAX) && paxHdrs != v.paxHdrs) {
            ADD_FAILURE() << "test " << i << ", allowedFormats():\ngot  " << fmtMap(paxHdrs) << "\nwant "
                          << fmtMap(v.paxHdrs);
        }
        if (formats != FormatUnknown && err) ADD_FAILURE() << "test " << i << ", unexpected error: " << err;
        if (formats == FormatUnknown && !err) ADD_FAILURE() << "test " << i << ", got nil-error, want non-nil error";
    }
}

namespace {

class fileInfoNames final : public FileInfoNames {
public:
    string Name() const override { return "tmp"; }
    int64 Size() const override { return 0; }
    fs::FileMode Mode() const override { return 0777; }
    time::Time ModTime() const override { return time::Time(); }
    bool IsDir() const override { return false; }
    const void* Sys() const override { return nullptr; }
    std::pair<string, error> Uname() const override { return {"Uname", nullptr}; }
    std::pair<string, error> Gname() const override { return {"Gname", nullptr}; }
};

}  // namespace

TEST(GoTar, FileInfoHeaderUseFileInfoNames) {
    fileInfoNames info;
    auto [header, err] = FileInfoHeader(info, "");
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(header.Uname, "Uname");
    ASSERT_EQ(header.Gname, "Gname");
}

// ---------------------------------------------------------------------------
// reader_test.go

TEST(GoTar, Reader) {
    struct readerTest {
        std::string_view file;                     // test input file
        bool obscured = false;                     // obscured with obscuretestdata package
        std::vector<Header> headers = {};          // expected output headers
        std::vector<std::string_view> chksums = {};  // CRC32 checksum of files, leave as nil if not checked
        error err = nullptr;                       // expected error to occur
    };
    std::vector<readerTest> vectors =
{
    {.file = "testdata/gnu.tar"sv, .headers = {{.Typeflag = '0', .Name = "small.txt"sv, .Size = 5, .Mode = 0640, .Uid = 73025, .Gid = 5000, .Uname = "dsymonds"sv, .Gname = "eng"sv, .ModTime = time::Unix(1244428340, 0), .Format = FormatGNU}, {.Typeflag = '0', .Name = "small2.txt"sv, .Size = 11, .Mode = 0640, .Uid = 73025, .Gid = 5000, .Uname = "dsymonds"sv, .Gname = "eng"sv, .ModTime = time::Unix(1244436044, 0), .Format = FormatGNU}}, .chksums = {"6cbd88fc"sv, "ddac04b3"sv}},
    {.file = "testdata/sparse-formats.tar"sv, .headers = {{.Typeflag = 0x53, .Name = "sparse-gnu"sv, .Linkname = ""sv, .Size = 200, .Mode = 420, .Uid = 1000, .Gid = 1000, .Uname = "david"sv, .Gname = "david"sv, .ModTime = time::Unix(1392395740, 0), .Devmajor = 0, .Devminor = 0, .Format = FormatGNU}, {.Typeflag = 0x30, .Name = "sparse-posix-0.0"sv, .Linkname = ""sv, .Size = 200, .Mode = 420, .Uid = 1000, .Gid = 1000, .Uname = "david"sv, .Gname = "david"sv, .ModTime = time::Unix(1392342187, 0), .Devmajor = 0, .Devminor = 0, .PAXRecords = {{"GNU.sparse.size"sv, "200"sv}, {"GNU.sparse.numblocks"sv, "95"sv}, {"GNU.sparse.map"sv, "1,1,3,1,5,1,7,1,9,1,11,1,13,1,15,1,17,1,19,1,21,1,23,1,25,1,27,1,29,1,31,1,33,1,35,1,37,1,39,1,41,1,43,1,45,1,47,1,49,1,51,1,53,1,55,1,57,1,59,1,61,1,63,1,65,1,67,1,69,1,71,1,73,1,75,1,77,1,79,1,81,1,83,1,85,1,87,1,89,1,91,1,93,1,95,1,97,1,99,1,101,1,103,1,105,1,107,1,109,1,111,1,113,1,115,1,117,1,119,1,121,1,123,1,125,1,127,1,129,1,131,1,133,1,135,1,137,1,139,1,141,1,143,1,145,1,147,1,149,1,151,1,153,1,155,1,157,1,159,1,161,1,163,1,165,1,167,1,169,1,171,1,173,1,175,1,177,1,179,1,181,1,183,1,185,1,187,1,189,1"sv}}, .Format = FormatPAX}, {.Typeflag = 0x30, .Name = "sparse-posix-0.1"sv, .Linkname = ""sv, .Size = 200, .Mode = 420, .Uid = 1000, .Gid = 1000, .Uname = "david"sv, .Gname = "david"sv, .ModTime = time::Unix(1392340456, 0), .Devmajor = 0, .Devminor = 0, .PAXRecords = {{"GNU.sparse.size"sv, "200"sv}, {"GNU.sparse.numblocks"sv, "95"sv}, {"GNU.sparse.map"sv, "1,1,3,1,5,1,7,1,9,1,11,1,13,1,15,1,17,1,19,1,21,1,23,1,25,1,27,1,29,1,31,1,33,1,35,1,37,1,39,1,41,1,43,1,45,1,47,1,49,1,51,1,53,1,55,1,57,1,59,1,61,1,63,1,65,1,67,1,69,1,71,1,73,1,75,1,77,1,79,1,81,1,83,1,85,1,87,1,89,1,91,1,93,1,95,1,97,1,99,1,101,1,103,1,105,1,107,1,109,1,111,1,113,1,115,1,117,1,119,1,121,1,123,1,125,1,127,1,129,1,131,1,133,1,135,1,137,1,139,1,141,1,143,1,145,1,147,1,149,1,151,1,153,1,155,1,157,1,159,1,161,1,163,1,165,1,167,1,169,1,171,1,173,1,175,1,177,1,179,1,181,1,183,1,185,1,187,1,189,1"sv}, {"GNU.sparse.name"sv, "sparse-posix-0.1"sv}}, .Format = FormatPAX}, {.Typeflag = 0x30, .Name = "sparse-posix-1.0"sv, .Linkname = ""sv, .Size = 200, .Mode = 420, .Uid = 1000, .Gid = 1000, .Uname = "david"sv, .Gname = "david"sv, .ModTime = time::Unix(1392337404, 0), .Devmajor = 0, .Devminor = 0, .PAXRecords = {{"GNU.sparse.major"sv, "1"sv}, {"GNU.sparse.minor"sv, "0"sv}, {"GNU.sparse.realsize"sv, "200"sv}, {"GNU.sparse.name"sv, "sparse-posix-1.0"sv}}, .Format = FormatPAX}, {.Typeflag = 0x30, .Name = "end"sv, .Linkname = ""sv, .Size = 4, .Mode = 420, .Uid = 1000, .Gid = 1000, .Uname = "david"sv, .Gname = "david"sv, .ModTime = time::Unix(1392398319, 0), .Devmajor = 0, .Devminor = 0, .Format = FormatGNU}}, .chksums = {"5375e1d2"sv, "5375e1d2"sv, "5375e1d2"sv, "5375e1d2"sv, "8eb179ba"sv}},
    {.file = "testdata/star.tar"sv, .headers = {{.Typeflag = '0', .Name = "small.txt"sv, .Size = 5, .Mode = 0640, .Uid = 73025, .Gid = 5000, .Uname = "dsymonds"sv, .Gname = "eng"sv, .ModTime = time::Unix(1244592783, 0), .AccessTime = time::Unix(1244592783, 0), .ChangeTime = time::Unix(1244592783, 0)}, {.Typeflag = '0', .Name = "small2.txt"sv, .Size = 11, .Mode = 0640, .Uid = 73025, .Gid = 5000, .Uname = "dsymonds"sv, .Gname = "eng"sv, .ModTime = time::Unix(1244592783, 0), .AccessTime = time::Unix(1244592783, 0), .ChangeTime = time::Unix(1244592783, 0)}}},
    {.file = "testdata/v7.tar"sv, .headers = {{.Typeflag = '0', .Name = "small.txt"sv, .Size = 5, .Mode = 0444, .Uid = 73025, .Gid = 5000, .ModTime = time::Unix(1244593104, 0)}, {.Typeflag = '0', .Name = "small2.txt"sv, .Size = 11, .Mode = 0444, .Uid = 73025, .Gid = 5000, .ModTime = time::Unix(1244593104, 0)}}},
    {.file = "testdata/pax.tar"sv, .headers = {{.Typeflag = TypeReg, .Name = "a/123456789101112131415161718192021222324252627282930313233343536373839404142434445464748495051525354555657585960616263646566676869707172737475767778798081828384858687888990919293949596979899100"sv, .Size = 7, .Mode = 0664, .Uid = 1000, .Gid = 1000, .Uname = "shane"sv, .Gname = "shane"sv, .ModTime = time::Unix(1350244992, 23960108), .AccessTime = time::Unix(1350244992, 23960108), .ChangeTime = time::Unix(1350244992, 23960108), .PAXRecords = {{"path"sv, "a/123456789101112131415161718192021222324252627282930313233343536373839404142434445464748495051525354555657585960616263646566676869707172737475767778798081828384858687888990919293949596979899100"sv}, {"mtime"sv, "1350244992.023960108"sv}, {"atime"sv, "1350244992.023960108"sv}, {"ctime"sv, "1350244992.023960108"sv}}, .Format = FormatPAX}, {.Typeflag = TypeSymlink, .Name = "a/b"sv, .Linkname = "123456789101112131415161718192021222324252627282930313233343536373839404142434445464748495051525354555657585960616263646566676869707172737475767778798081828384858687888990919293949596979899100"sv, .Size = 0, .Mode = 0777, .Uid = 1000, .Gid = 1000, .Uname = "shane"sv, .Gname = "shane"sv, .ModTime = time::Unix(1350266320, 910238425), .AccessTime = time::Unix(1350266320, 910238425), .ChangeTime = time::Unix(1350266320, 910238425), .PAXRecords = {{"linkpath"sv, "123456789101112131415161718192021222324252627282930313233343536373839404142434445464748495051525354555657585960616263646566676869707172737475767778798081828384858687888990919293949596979899100"sv}, {"mtime"sv, "1350266320.910238425"sv}, {"atime"sv, "1350266320.910238425"sv}, {"ctime"sv, "1350266320.910238425"sv}}, .Format = FormatPAX}}},
    {.file = "testdata/pax-bad-hdr-file.tar"sv, .err = ErrHeader},
    {.file = "testdata/pax-bad-hdr-large.tar.bz2"sv, .err = ErrFieldTooLong},
    {.file = "testdata/pax-bad-mtime-file.tar"sv, .err = ErrHeader},
    {.file = "testdata/pax-pos-size-file.tar"sv, .headers = {{.Typeflag = '0', .Name = "foo"sv, .Size = 999, .Mode = 0640, .Uid = 319973, .Gid = 5000, .Uname = "joetsai"sv, .Gname = "eng"sv, .ModTime = time::Unix(1442282516, 0), .PAXRecords = {{"size"sv, "000000000000000000000999"sv}}, .Format = FormatPAX}}, .chksums = {"5fd7e86a"sv}},
    {.file = "testdata/pax-records.tar"sv, .headers = {{.Typeflag = TypeReg, .Name = "file"sv, .Uname = strings::Repeat("long"sv, 10), .ModTime = time::Unix(0, 0), .PAXRecords = {{"GOLANG.pkg"sv, "tar"sv}, {"comment"sv, "Hello, 世界"sv}, {"uname"sv, strings::Repeat("long"sv, 10)}}, .Format = FormatPAX}}},
    {.file = "testdata/pax-global-records.tar"sv, .headers = {{.Typeflag = TypeXGlobalHeader, .Name = "global1"sv, .PAXRecords = {{"path"sv, "global1"sv}, {"mtime"sv, "1500000000.0"sv}}, .Format = FormatPAX}, {.Typeflag = TypeReg, .Name = "file1"sv, .ModTime = time::Unix(0, 0), .Format = FormatUSTAR}, {.Typeflag = TypeReg, .Name = "file2"sv, .ModTime = time::Unix(0, 0), .PAXRecords = {{"path"sv, "file2"sv}}, .Format = FormatPAX}, {.Typeflag = TypeXGlobalHeader, .Name = "GlobalHead.0.0"sv, .PAXRecords = {{"path"sv, ""sv}}, .Format = FormatPAX}, {.Typeflag = TypeReg, .Name = "file3"sv, .ModTime = time::Unix(0, 0), .Format = FormatUSTAR}, {.Typeflag = TypeReg, .Name = "file4"sv, .ModTime = time::Unix(1400000000, 0), .PAXRecords = {{"mtime"sv, "1400000000"sv}}, .Format = FormatPAX}}},
    {.file = "testdata/nil-uid.tar"sv, .headers = {{.Typeflag = TypeReg, .Name = "P1050238.JPG.log"sv, .Linkname = ""sv, .Size = 14, .Mode = 0664, .Uid = 0, .Gid = 0, .Uname = "eyefi"sv, .Gname = "eyefi"sv, .ModTime = time::Unix(1365454838, 0), .Devmajor = 0, .Devminor = 0, .Format = FormatGNU}}},
    {.file = "testdata/xattrs.tar"sv, .headers = {{.Typeflag = '0', .Name = "small.txt"sv, .Size = 5, .Mode = 0644, .Uid = 1000, .Gid = 10, .Uname = "alex"sv, .Gname = "wheel"sv, .ModTime = time::Unix(1386065770, 448252320), .AccessTime = time::Unix(1389782991, 419875220), .ChangeTime = time::Unix(1389782956, 794414986), .Xattrs = {{"user.key"sv, "value"sv}, {"user.key2"sv, "value2"sv}, {"security.selinux"sv, "unconfined_u:object_r:default_t:s0\x00"sv}}, .PAXRecords = {{"mtime"sv, "1386065770.44825232"sv}, {"atime"sv, "1389782991.41987522"sv}, {"ctime"sv, "1389782956.794414986"sv}, {"SCHILY.xattr.user.key"sv, "value"sv}, {"SCHILY.xattr.user.key2"sv, "value2"sv}, {"SCHILY.xattr.security.selinux"sv, "unconfined_u:object_r:default_t:s0\x00"sv}}, .Format = FormatPAX}, {.Typeflag = '0', .Name = "small2.txt"sv, .Size = 11, .Mode = 0644, .Uid = 1000, .Gid = 10, .Uname = "alex"sv, .Gname = "wheel"sv, .ModTime = time::Unix(1386065770, 449252304), .AccessTime = time::Unix(1389782991, 419875220), .ChangeTime = time::Unix(1386065770, 449252304), .Xattrs = {{"security.selinux"sv, "unconfined_u:object_r:default_t:s0\x00"sv}}, .PAXRecords = {{"mtime"sv, "1386065770.449252304"sv}, {"atime"sv, "1389782991.41987522"sv}, {"ctime"sv, "1386065770.449252304"sv}, {"SCHILY.xattr.security.selinux"sv, "unconfined_u:object_r:default_t:s0\x00"sv}}, .Format = FormatPAX}}},
    {.file = "testdata/gnu-multi-hdrs.tar"sv, .headers = {{.Typeflag = '2', .Name = "GNU2/GNU2/long-path-name"sv, .Linkname = "GNU4/GNU4/long-linkpath-name"sv, .ModTime = time::Unix(0, 0), .Format = FormatGNU}}},
    {.file = "testdata/gnu-incremental.tar"sv, .headers = {{.Typeflag = 'D', .Name = "test2/"sv, .Size = 14, .Mode = 16877, .Uid = 1000, .Gid = 1000, .Uname = "rawr"sv, .Gname = "dsnet"sv, .ModTime = time::Unix(1441973427, 0), .AccessTime = time::Unix(1441974501, 0), .ChangeTime = time::Unix(1441973436, 0), .Format = FormatGNU}, {.Typeflag = '0', .Name = "test2/foo"sv, .Size = 64, .Mode = 33188, .Uid = 1000, .Gid = 1000, .Uname = "rawr"sv, .Gname = "dsnet"sv, .ModTime = time::Unix(1441973363, 0), .AccessTime = time::Unix(1441974501, 0), .ChangeTime = time::Unix(1441973436, 0), .Format = FormatGNU}, {.Typeflag = 'S', .Name = "test2/sparse"sv, .Size = 536870912, .Mode = 33188, .Uid = 1000, .Gid = 1000, .Uname = "rawr"sv, .Gname = "dsnet"sv, .ModTime = time::Unix(1441973427, 0), .AccessTime = time::Unix(1441991948, 0), .ChangeTime = time::Unix(1441973436, 0), .Format = FormatGNU}}},
    {.file = "testdata/pax-multi-hdrs.tar"sv, .headers = {{.Typeflag = '2', .Name = "bar"sv, .Linkname = "PAX4/PAX4/long-linkpath-name"sv, .ModTime = time::Unix(0, 0), .PAXRecords = {{"linkpath"sv, "PAX4/PAX4/long-linkpath-name"sv}}, .Format = FormatPAX}}},
    {.file = "testdata/gnu-long-nul.tar"sv, .headers = {{.Typeflag = '0', .Name = "0123456789"sv, .Mode = 0644, .Uid = 1000, .Gid = 1000, .Uname = "rawr"sv, .Gname = "dsnet"sv, .ModTime = time::Unix(1486082191, 0), .Format = FormatGNU}}},
    {.file = "testdata/gnu-utf8.tar"sv, .headers = {{.Typeflag = '0', .Name = "☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹"sv, .Mode = 0644, .Uid = 1000, .Gid = 1000, .Uname = "☺"sv, .Gname = "⚹"sv, .ModTime = time::Unix(0, 0), .Format = FormatGNU}}},
    {.file = "testdata/gnu-not-utf8.tar"sv, .headers = {{.Typeflag = '0', .Name = "hi\x80\x81\x82\x83" "bye"sv, .Mode = 0644, .Uid = 1000, .Gid = 1000, .Uname = "rawr"sv, .Gname = "dsnet"sv, .ModTime = time::Unix(0, 0), .Format = FormatGNU}}},
    {.file = "testdata/pax-nul-xattrs.tar"sv, .err = ErrHeader},
    {.file = "testdata/pax-nul-path.tar"sv, .err = ErrHeader},
    {.file = "testdata/neg-size.tar.base64"sv, .obscured = true, .err = ErrHeader},
    {.file = "testdata/issue10968.tar"sv, .err = ErrHeader},
    {.file = "testdata/issue11169.tar"sv, .err = ErrHeader},
    {.file = "testdata/issue12435.tar"sv, .err = ErrHeader},
    {.file = "testdata/invalid-go17.tar"sv, .headers = {{.Typeflag = '0', .Name = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa/foo"sv, .Uid = 010000000, .ModTime = time::Unix(0, 0)}}},
    {.file = "testdata/ustar-file-devs.tar"sv, .headers = {{.Typeflag = '0', .Name = "file"sv, .Mode = 0644, .ModTime = time::Unix(0, 0), .Devmajor = 1, .Devminor = 1, .Format = FormatUSTAR}}},
    {.file = "testdata/gnu-nil-sparse-data.tar"sv, .headers = {{.Typeflag = TypeGNUSparse, .Name = "sparse.db"sv, .Size = 1000, .ModTime = time::Unix(0, 0), .Format = FormatGNU}}},
    {.file = "testdata/gnu-nil-sparse-hole.tar"sv, .headers = {{.Typeflag = TypeGNUSparse, .Name = "sparse.db"sv, .Size = 1000, .ModTime = time::Unix(0, 0), .Format = FormatGNU}}},
    {.file = "testdata/pax-nil-sparse-data.tar"sv, .headers = {{.Typeflag = TypeReg, .Name = "sparse.db"sv, .Size = 1000, .ModTime = time::Unix(0, 0), .PAXRecords = {{"size"sv, "1512"sv}, {"GNU.sparse.major"sv, "1"sv}, {"GNU.sparse.minor"sv, "0"sv}, {"GNU.sparse.realsize"sv, "1000"sv}, {"GNU.sparse.name"sv, "sparse.db"sv}}, .Format = FormatPAX}}},
    {.file = "testdata/pax-nil-sparse-hole.tar"sv, .headers = {{.Typeflag = TypeReg, .Name = "sparse.db"sv, .Size = 1000, .ModTime = time::Unix(0, 0), .PAXRecords = {{"size"sv, "512"sv}, {"GNU.sparse.major"sv, "1"sv}, {"GNU.sparse.minor"sv, "0"sv}, {"GNU.sparse.realsize"sv, "1000"sv}, {"GNU.sparse.name"sv, "sparse.db"sv}}, .Format = FormatPAX}}},
    {.file = "testdata/trailing-slash.tar"sv, .headers = {{.Typeflag = TypeDir, .Name = strings::Repeat("123456789/"sv, 30), .ModTime = time::Unix(0, 0), .PAXRecords = {{"path"sv, strings::Repeat("123456789/"sv, 30)}}, .Format = FormatPAX}}},
    {.file = "testdata/gnu-sparse-many-zeros.tar.bz2"sv, .err = errSparseTooLong},
};

    for (auto& v : vectors) {
        std::string name = str(path::Base(strings::TrimSuffix(string(v.file), ".base64")));
        SCOPED_TRACE(name);
        [&] {
            ptr<io::Reader> fr = bytes::NewReader(readTestdata(v.file, v.obscured));
            if (v.file.ends_with(".bz2")) {
                auto [zr, err] = gzip::NewReader(fr);
                ASSERT_FALSE(err) << err;
                fr = zr;
            }

            // Capture all headers and checksums.
            auto tr = NewReader(fr);
            std::vector<Header> hdrs;
            std::vector<std::string> chksums;
            byte rdbuf[8];
            error err;
            for (;;) {
                Header hdr;
                std::tie(hdr, err) = tr->Next();
                if (err) {
                    if (err == io::EOF_) err = nullptr;  // expected error
                    break;
                }
                hdrs.push_back(hdr);

                if (v.chksums.empty()) continue;
                auto h = crc32::NewIEEE();
                std::tie(std::ignore, err) = io::CopyBuffer(*h, *tr, rdbuf);  // effectively an incremental read
                if (err) break;
                chksums.push_back(str(hex::EncodeToString(h->Sum({}))));
            }

            for (std::size_t i = 0; i < hdrs.size(); i++) {
                ASSERT_LT(i, v.headers.size()) << "entry " << i << ": unexpected header:\ngot " << fmtHeader(hdrs[i]);
                ASSERT_TRUE(equalHeaders(hdrs[i], v.headers[i]))
                    << "entry " << i << ": incorrect header:\ngot  " << fmtHeader(hdrs[i]) << "\nwant "
                    << fmtHeader(v.headers[i]);
            }
            ASSERT_EQ(hdrs.size(), v.headers.size()) << "got " << hdrs.size() << " headers";

            for (std::size_t i = 0; i < chksums.size(); i++) {
                ASSERT_LT(i, v.chksums.size()) << "entry " << i << ": unexpected sum: got " << chksums[i];
                ASSERT_EQ(chksums[i], v.chksums[i]) << "entry " << i << ": incorrect checksum";
            }

            ASSERT_TRUE(err == v.err) << "unexpected error: got " << err << ", want " << v.err;
        }();
    }
}

TEST(GoTar, PartialRead) {
    struct testCase {
        int cnt;              // number of bytes to read
        std::string_view output;  // expected value of string read
    };
    struct vector {
        std::string_view file;
        std::vector<testCase> cases;
    };
    std::vector<vector> vectors = {
        {"testdata/gnu.tar", {{4, "Kilt"}, {6, "Google"}}},
        {"testdata/sparse-formats.tar",
         {{2, "\x00G"sv}, {4, "\x00G\x00o"sv}, {6, "\x00G\x00o\x00G"sv}, {8, "\x00G\x00o\x00G\x00o"sv}, {4, "end\n"}}},
    };

    for (auto& v : vectors) {
        SCOPED_TRACE(str(path::Base(v.file)));
        [&] {
            auto tr = NewReader(bytes::NewReader(readTestdata(v.file)));
            for (std::size_t i = 0; i < v.cases.size(); i++) {
                auto& tc = v.cases[i];
                auto [hdr, err] = tr->Next();
                ASSERT_FALSE(err) << "entry " << i << ", Next(): got " << err;
                std::string buf(std::size_t(tc.cnt), '\0');
                auto [_, rerr] = io::ReadFull(*tr, std::span<byte>(reinterpret_cast<byte*>(buf.data()), buf.size()));
                ASSERT_FALSE(rerr) << "entry " << i << ", ReadFull(): got " << rerr;
                ASSERT_EQ(buf, tc.output) << "entry " << i << ", ReadFull()";
            }

            auto [_, err] = tr->Next();
            ASSERT_TRUE(err == io::EOF_) << "Next(): got " << err << ", want EOF";
        }();
    }
}

TEST(GoTar, UninitializedRead) {
    auto tr = NewReader(bytes::NewReader(readTestdata("testdata/gnu.tar")));
    auto [_, err] = tr->Read({});
    EXPECT_TRUE(err == io::EOF_) << "Unexpected error: " << err << ", wanted " << io::EOF_;
}

namespace {

struct reader final : io::Reader {
    explicit reader(ptr<io::Reader> r) : r(std::move(r)) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return r->Read(p); }
    ptr<io::Reader> r;
};

struct readSeeker final : io::Reader, io::Seeker {
    explicit readSeeker(ptr<io::StringReader> r) : r(std::move(r)) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return r->Read(p); }
    std::pair<int64, error> Seek(int64 offset, int whence) override { return r->Seek(offset, whence); }
    ptr<io::StringReader> r;
};

struct readBadSeeker final : io::Reader, io::Seeker {
    explicit readBadSeeker(ptr<io::StringReader> r) : r(std::move(r)) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return r->Read(p); }
    std::pair<int64, error> Seek(int64, int) override { return {0, errors::New("illegal seek")}; }
    ptr<io::StringReader> r;
};

}  // namespace

// TestReadTruncation tests the ending condition on various truncated files and
// that truncated files are still detected even if the underlying io.Reader
// satisfies io.Seeker.
TEST(GoTar, ReadTruncation) {
    std::vector<std::string> ss;
    for (auto p : {"testdata/gnu.tar", "testdata/ustar-file-reg.tar", "testdata/pax-path-hdr.tar",
                   "testdata/sparse-formats.tar"}) {
        ss.push_back(str(asStringView(readTestdata(p))));
    }

    std::string data1 = ss[0], data2 = ss[1], pax = ss[2], sparse = ss[3];
    data2 += std::string(10 * 512, '\0');
    std::string trash = str(strings::Repeat("garbage ", 64));  // exactly 512 bytes

    struct vector {
        std::string input;  // input stream
        int cnt;            // expected number of headers read
        error err;          // expected error outcome
    };
    auto p = [](const std::string& s, std::size_t n) { return s.substr(0, n); };
    std::vector<vector> vectors = {
        {"", 0, io::EOF_},  // empty file is a "valid" tar file
        {p(data1, 511), 0, io::ErrUnexpectedEOF},
        {p(data1, 512), 1, io::ErrUnexpectedEOF},
        {p(data1, 1024), 1, io::EOF_},
        {p(data1, 1536), 2, io::ErrUnexpectedEOF},
        {p(data1, 2048), 2, io::EOF_},
        {data1, 2, io::EOF_},
        {p(data1, 2048) + p(data2, 1536), 3, io::EOF_},
        {p(data2, 511), 0, io::ErrUnexpectedEOF},
        {p(data2, 512), 1, io::ErrUnexpectedEOF},
        {p(data2, 1195), 1, io::ErrUnexpectedEOF},
        {p(data2, 1196), 1, io::EOF_},  // exact end of data and start of padding
        {p(data2, 1200), 1, io::EOF_},
        {p(data2, 1535), 1, io::EOF_},
        {p(data2, 1536), 1, io::EOF_},  // exact end of padding
        {p(data2, 1536) + p(trash, 1), 1, io::ErrUnexpectedEOF},
        {p(data2, 1536) + p(trash, 511), 1, io::ErrUnexpectedEOF},
        {p(data2, 1536) + trash, 1, ErrHeader},
        {p(data2, 2048), 1, io::EOF_},  // exactly 1 empty block
        {p(data2, 2048) + p(trash, 1), 1, io::ErrUnexpectedEOF},
        {p(data2, 2048) + p(trash, 511), 1, io::ErrUnexpectedEOF},
        {p(data2, 2048) + trash, 1, ErrHeader},
        {p(data2, 2560), 1, io::EOF_},  // exactly 2 empty blocks (normal end-of-stream)
        {p(data2, 2560) + p(trash, 1), 1, io::EOF_},
        {p(data2, 2560) + p(trash, 511), 1, io::EOF_},
        {p(data2, 2560) + trash, 1, io::EOF_},
        {p(data2, 3072), 1, io::EOF_},
        {pax, 0, io::EOF_},  // PAX header without data is a "valid" tar file
        {pax + p(trash, 1), 0, io::ErrUnexpectedEOF},
        {pax + p(trash, 511), 0, io::ErrUnexpectedEOF},
        {p(sparse, 511), 0, io::ErrUnexpectedEOF},
        {p(sparse, 512), 0, io::ErrUnexpectedEOF},
        {p(sparse, 3584), 1, io::EOF_},
        {p(sparse, 9200), 1, io::EOF_},  // terminate in padding of sparse header
        {p(sparse, 9216), 1, io::EOF_},
        {p(sparse, 9728), 2, io::ErrUnexpectedEOF},
        {p(sparse, 10240), 2, io::EOF_},
        {p(sparse, 11264), 2, io::ErrUnexpectedEOF},
        {sparse, 5, io::EOF_},
        {sparse + trash, 5, io::EOF_},
    };

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        for (int j = 0; j < 6; j++) {
            ptr<Reader> tr;
            std::string s1, s2;

            switch (j) {
            case 0:
                tr = NewReader(make_ptr<reader>(strings::NewReader(v.input)));
                s1 = "io.Reader", s2 = "auto";
                break;
            case 1:
                tr = NewReader(make_ptr<reader>(strings::NewReader(v.input)));
                s1 = "io.Reader", s2 = "manual";
                break;
            case 2:
                tr = NewReader(make_ptr<readSeeker>(strings::NewReader(v.input)));
                s1 = "io.ReadSeeker", s2 = "auto";
                break;
            case 3:
                tr = NewReader(make_ptr<readSeeker>(strings::NewReader(v.input)));
                s1 = "io.ReadSeeker", s2 = "manual";
                break;
            case 4:
                tr = NewReader(make_ptr<readBadSeeker>(strings::NewReader(v.input)));
                s1 = "ReadBadSeeker", s2 = "auto";
                break;
            case 5:
                tr = NewReader(make_ptr<readBadSeeker>(strings::NewReader(v.input)));
                s1 = "ReadBadSeeker", s2 = "manual";
                break;
            }

            int cnt = 0;
            error err;
            for (;;) {
                if (std::tie(std::ignore, err) = tr->Next(); err) break;
                cnt++;
                if (s2 == "manual") {
                    if (std::tie(std::ignore, err) = tr->writeTo(io::Discard()); err) break;
                }
            }
            if (err != v.err) {
                ADD_FAILURE() << "test " << i << ", NewReader(" << s1 << ") with " << s2 << " discard: got " << err
                              << ", want " << v.err;
            }
            if (cnt != v.cnt) {
                ADD_FAILURE() << "test " << i << ", NewReader(" << s1 << ") with " << s2 << " discard: got " << cnt
                              << " headers, want " << v.cnt << " headers";
            }
        }
    }
}

// TestReadHeaderOnly tests that Reader does not attempt to read special
// header-only files.
TEST(GoTar, ReadHeaderOnly) {
    std::vector<Header> hdrs;
    auto tr = NewReader(bytes::NewReader(readTestdata("testdata/hdr-only.tar")));
    for (;;) {
        auto [hdr, err] = tr->Next();
        if (err == io::EOF_) break;
        if (err) {
            ADD_FAILURE() << "Next(): got " << err << ", want nil";
            continue;
        }
        hdrs.push_back(hdr);

        // If a special flag, we should read nothing.
        byte b[1] = {0};
        auto [cnt, _] = io::ReadFull(*tr, b);
        if (cnt > 0 && hdr.Typeflag != TypeReg) ADD_FAILURE() << "ReadFull(...): got " << cnt << " bytes, want 0 bytes";
    }

    // File is crafted with 16 entries. The later 8 are identical to the first
    // 8 except that the size is set.
    ASSERT_EQ(hdrs.size(), 16u);
    for (int i = 0; i < 8; i++) {
        Header hdr1 = hdrs[std::size_t(i)], hdr2 = hdrs[std::size_t(i) + 8];
        hdr1.Size = 0, hdr2.Size = 0;
        EXPECT_TRUE(equalHeaders(hdr1, hdr2)) << "incorrect header:\ngot  " << fmtHeader(hdr1) << "\nwant "
                                              << fmtHeader(hdr2);
    }
}

TEST(GoTar, MergePAX) {
    struct vector {
        strMap in;
        Header want;
        bool ok;
    };
    std::vector<vector> vectors = {
        {
            {{"path", "a/b/c"}, {"uid", "1000"}, {"mtime", "1350244992.023960108"}},
            Header{.Name = "a/b/c",
                   .Uid = 1000,
                   .ModTime = time::Unix(1350244992, 23960108),
                   .PAXRecords = {{"path", "a/b/c"}, {"uid", "1000"}, {"mtime", "1350244992.023960108"}}},
            true,
        },
        {
            {{"gid", "gtgergergersagersgers"}},
            Header{},
            false,
        },
        {
            {{"missing", "missing"}, {"SCHILY.xattr.key", "value"}},
            Header{.Xattrs = {{"key", "value"}}, .PAXRecords = {{"missing", "missing"}, {"SCHILY.xattr.key", "value"}}},
            true,
        },
    };

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        Header got;
        error err = mergePAX(got, v.in);
        if (v.ok && !equalHeaders(got, v.want)) {
            ADD_FAILURE() << "test " << i << ", mergePAX(...):\ngot  " << fmtHeader(got) << "\nwant "
                          << fmtHeader(v.want);
        }
        if (bool ok = !err; ok != v.ok) ADD_FAILURE() << "test " << i << ", mergePAX(...): got " << ok << ", want " << v.ok;
    }
}

TEST(GoTar, ParsePAX) {
    struct vector {
        std::string_view in;
        strMap want;
        bool ok;
    };
    std::vector<vector> vectors = {
        {"", {}, true},
        {"6 k=1\n", {{"k", "1"}}, true},
        {"10 a=name\n", {{"a", "name"}}, true},
        {"9 a=name\n", {{"a", "name"}}, true},
        {"30 mtime=1350244992.023960108\n", {{"mtime", "1350244992.023960108"}}, true},
        {"3 somelongkey=\n", {}, false},
        {"50 tooshort=\n", {}, false},
        {"13 key1=haha\n13 key2=nana\n13 key3=kaka\n", {{"key1", "haha"}, {"key2", "nana"}, {"key3", "kaka"}}, true},
        {"13 key1=val1\n13 key2=val2\n8 key1=\n", {{"key1", ""}, {"key2", "val2"}}, true},
        {"22 GNU.sparse.size=10\n26 GNU.sparse.numblocks=2\n"
         "23 GNU.sparse.offset=1\n25 GNU.sparse.numbytes=2\n"
         "23 GNU.sparse.offset=3\n25 GNU.sparse.numbytes=4\n",
         {{string(paxGNUSparseSize), "10"}, {string(paxGNUSparseNumBlocks), "2"}, {string(paxGNUSparseMap), "1,2,3,4"}},
         true},
        {"22 GNU.sparse.size=10\n26 GNU.sparse.numblocks=1\n"
         "25 GNU.sparse.numbytes=2\n23 GNU.sparse.offset=1\n",
         {}, false},
        {"22 GNU.sparse.size=10\n26 GNU.sparse.numblocks=1\n"
         "25 GNU.sparse.offset=1,2\n25 GNU.sparse.numbytes=2\n",
         {}, false},
    };

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        auto r = strings::NewReader(string(v.in));
        auto [got, err] = parsePAX(*r);
        if (got != v.want) {
            ADD_FAILURE() << "test " << i << ", parsePAX():\ngot  " << fmtMap(got) << "\nwant " << fmtMap(v.want);
        }
        if (bool ok = !err; ok != v.ok) ADD_FAILURE() << "test " << i << ", parsePAX(): got " << ok << ", want " << v.ok;
    }
}

TEST(GoTar, ReadOldGNUSparseMap) {
    auto populateSparseMap = [](sparseArray sa, std::vector<std::string> sps) -> std::vector<std::string> {
        for (int i = 0; !sps.empty() && i < sa.maxEntries(); i++) {
            Copy(sa.entry(i), as_bytes(sps[0]));
            sps.erase(sps.begin());
        }
        if (!sps.empty()) Copy(sa.isExtended(), as_bytes("\x80"));
        return sps;
    };

    auto makeInput = [&](Format format, std::string_view size, std::vector<std::string> sps) -> std::string {
        // Write the initial GNU header.
        block blk;
        auto gnu = blk.toGNU();
        auto sparse = gnu.sparse();
        Copy(gnu.realSize(), as_bytes(size));
        sps = populateSparseMap(sparse, std::move(sps));
        if (format != FormatUnknown) blk.setFormat(format);
        std::string out(asStringView(blk.bytes()));

        // Write extended sparse blocks. Go's populateSparseMap drops the
        // entries it writes, so this takes them by slice: a vector would be
        // quadratic for the million entries of the last case.
        std::size_t next = 0;
        while (next < sps.size()) {
            block ext;
            auto sa = ext.toSparse();
            int i = 0;
            for (; next < sps.size() && i < sa.maxEntries(); i++) Copy(sa.entry(i), as_bytes(sps[next++]));
            if (next < sps.size()) Copy(sa.isExtended(), as_bytes("\x80"));
            out += asStringView(ext.bytes());
        }
        return out;
    };

    auto makeSparseStrings = [](const slice<sparseEntry>& sp) -> std::vector<std::string> {
        std::vector<std::string> out;
        formatter f;
        for (auto& s : sp) {
            byte b[24] = {};
            f.formatNumeric(std::span<byte>(b, 12), s.Offset);
            f.formatNumeric(std::span<byte>(b + 12, 12), s.Length);
            out.emplace_back(asStringView(b));
        }
        return out;
    };
    auto concat = [](std::vector<std::string> a, const std::vector<std::string>& b) {
        a.insert(a.end(), b.begin(), b.end());
        return a;
    };

    struct vector {
        std::string input;
        slice<sparseEntry> wantMap;
        int64 wantSize;
        error wantErr;
    };
    std::vector<vector> vectors = {
        {makeInput(FormatUnknown, "", {}), {}, 0, ErrHeader},
        {makeInput(FormatGNU, "1234", {"fewa"}), {}, 01234, ErrHeader},
        {makeInput(FormatGNU, "0031", {}), {}, 031, nullptr},
        {makeInput(FormatGNU, "80", {}), {}, 0, ErrHeader},
        {makeInput(FormatGNU, "1234", makeSparseStrings(sparse({{0, 0}, {1, 1}}))), sparse({{0, 0}, {1, 1}}), 01234,
         nullptr},
        {makeInput(FormatGNU, "1234", concat(makeSparseStrings(sparse({{0, 0}, {1, 1}})), {"", "blah"})),
         sparse({{0, 0}, {1, 1}}), 01234, nullptr},
        {makeInput(FormatGNU, "3333", makeSparseStrings(sparse({{0, 1}, {2, 1}, {4, 1}, {6, 1}}))),
         sparse({{0, 1}, {2, 1}, {4, 1}, {6, 1}}), 03333, nullptr},
        {makeInput(FormatGNU, "",
                   concat(concat(makeSparseStrings(sparse({{0, 1}, {2, 1}})), {"", ""}),
                          makeSparseStrings(sparse({{4, 1}, {6, 1}})))),
         sparse({{0, 1}, {2, 1}, {4, 1}, {6, 1}}), 0, nullptr},
        {makeInput(FormatGNU, "", makeSparseStrings(sparse({{0, 1}, {2, 1}, {4, 1}, {6, 1}, {8, 1}, {10, 1}})))
             .substr(0, blockSize),
         {}, 0, io::ErrUnexpectedEOF},
        {makeInput(FormatGNU, "", makeSparseStrings(sparse({{0, 1}, {2, 1}, {4, 1}, {6, 1}, {8, 1}, {10, 1}})))
             .substr(0, 3 * blockSize / 2),
         {}, 0, io::ErrUnexpectedEOF},
        {makeInput(FormatGNU, "", makeSparseStrings(sparse({{0, 1}, {2, 1}, {4, 1}, {6, 1}, {8, 1}, {10, 1}}))),
         sparse({{0, 1}, {2, 1}, {4, 1}, {6, 1}, {8, 1}, {10, 1}}), 0, nullptr},
        {makeInput(FormatGNU, "", makeSparseStrings(sparse({{int64(10) << 30, 512}, {int64(20) << 30, 512}}))),
         sparse({{int64(10) << 30, 512}, {int64(20) << 30, 512}}), 0, nullptr},
        {makeInput(FormatGNU, "", makeSparseStrings([] {
                       slice<sparseEntry> datas;
                       // This is more than enough entries to exceed our limit.
                       for (int64 i = 0; i < int64(1) << 20; i++) datas = append(datas, sparseEntry{i * 2, (i * 2) + 1});
                       return datas;
                   }())),
         {}, 0, errSparseTooLong},
    };

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        block blk;
        Header hdr;
        std::size_t n = Copy(blk.bytes(), as_bytes(v.input));
        auto r = bytes::NewReader(toBytes(std::string_view(v.input).substr(n)));
        auto [got, err] = readOldGNUSparseMap(*r, hdr, blk);
        if (!equalSparse(got, v.wantMap)) {
            ADD_FAILURE() << "test " << i << ", readOldGNUSparseMap(): got " << fmtSparse(got) << ", want "
                          << fmtSparse(v.wantMap);
        }
        if (err != v.wantErr) ADD_FAILURE() << "test " << i << ", readOldGNUSparseMap() = " << err << ", want " << v.wantErr;
        if (hdr.Size != v.wantSize) ADD_FAILURE() << "test " << i << ", Header.Size = " << hdr.Size << ", want " << v.wantSize;
    }
}

TEST(GoTar, ReadGNUSparsePAXHeaders) {
    auto padInput = [](std::string_view sv) {
        std::string s(sv);
        s += std::string(std::size_t(blockPadding(int64(s.size()))), '\0');
        return s;
    };
    const std::string zeroBlock(blockSize, '\0');

    struct paxTest {
        std::string inputData = {};
        strMap inputHdrs = {};
        slice<sparseEntry> wantMap = {};
        int64 wantSize = 0;
        std::string_view wantName = {};
        error wantErr = nullptr;
    };
    std::vector<paxTest> vectors =
{
    {.inputHdrs = {}, .wantErr = nullptr},
    {.inputHdrs = {{string(paxGNUSparseNumBlocks), strconv::FormatInt(maxInt64, 10)}, {string(paxGNUSparseMap), "0,1,2,3"sv}}, .wantErr = ErrHeader},
    {.inputHdrs = {{string(paxGNUSparseNumBlocks), "4\x00"sv}, {string(paxGNUSparseMap), "0,1,2,3"sv}}, .wantErr = ErrHeader},
    {.inputHdrs = {{string(paxGNUSparseNumBlocks), "4"sv}, {string(paxGNUSparseMap), "0,1,2,3"sv}}, .wantErr = ErrHeader},
    {.inputHdrs = {{string(paxGNUSparseNumBlocks), "2"sv}, {string(paxGNUSparseMap), "0,1,2,3"sv}}, .wantMap = sparseDatas{{0, 1}, {2, 3}}},
    {.inputHdrs = {{string(paxGNUSparseNumBlocks), "2"sv}, {string(paxGNUSparseMap), "0, 1,2,3"sv}}, .wantErr = ErrHeader},
    {.inputHdrs = {{string(paxGNUSparseNumBlocks), "2"sv}, {string(paxGNUSparseMap), "0,1,02,3"sv}, {string(paxGNUSparseRealSize), "4321"sv}}, .wantMap = sparseDatas{{0, 1}, {2, 3}}, .wantSize = 4321},
    {.inputHdrs = {{string(paxGNUSparseNumBlocks), "2"sv}, {string(paxGNUSparseMap), "0,one1,2,3"sv}}, .wantErr = ErrHeader},
    {.inputHdrs = {{string(paxGNUSparseMajor), "0"sv}, {string(paxGNUSparseMinor), "0"sv}, {string(paxGNUSparseNumBlocks), "2"sv}, {string(paxGNUSparseMap), "0,1,2,3"sv}, {string(paxGNUSparseSize), "1234"sv}, {string(paxGNUSparseRealSize), "4321"sv}, {string(paxGNUSparseName), "realname"sv}}, .wantMap = sparseDatas{{0, 1}, {2, 3}}, .wantSize = 1234, .wantName = "realname"sv},
    {.inputHdrs = {{string(paxGNUSparseMajor), "0"sv}, {string(paxGNUSparseMinor), "0"sv}, {string(paxGNUSparseNumBlocks), "1"sv}, {string(paxGNUSparseMap), "10737418240,512"sv}, {string(paxGNUSparseSize), "10737418240"sv}, {string(paxGNUSparseName), "realname"sv}}, .wantMap = sparseDatas{{10737418240, 512}}, .wantSize = 10737418240, .wantName = "realname"sv},
    {.inputHdrs = {{string(paxGNUSparseMajor), "0"sv}, {string(paxGNUSparseMinor), "0"sv}, {string(paxGNUSparseNumBlocks), "0"sv}, {string(paxGNUSparseMap), ""sv}}, .wantMap = sparseDatas{}},
    {.inputHdrs = {{string(paxGNUSparseMajor), "0"sv}, {string(paxGNUSparseMinor), "1"sv}, {string(paxGNUSparseNumBlocks), "4"sv}, {string(paxGNUSparseMap), "0,5,10,5,20,5,30,5"sv}}, .wantMap = sparseDatas{{0, 5}, {10, 5}, {20, 5}, {30, 5}}},
    {.inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}, {string(paxGNUSparseNumBlocks), "4"sv}, {string(paxGNUSparseMap), "0,5,10,5,20,5,30,5"sv}}, .wantErr = io::ErrUnexpectedEOF},
    {.inputData = padInput("0\n"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantMap = sparseDatas{}},
    {.inputData = padInput("0\n").substr(0, blockSize - 1) + "#", .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantMap = sparseDatas{}},
    {.inputData = padInput("0"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantErr = io::ErrUnexpectedEOF},
    {.inputData = padInput("ab\n"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantErr = ErrHeader},
    {.inputData = padInput("1\n2\n3\n"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantMap = sparseDatas{{2, 3}}},
    {.inputData = padInput("1\n2\n"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantErr = io::ErrUnexpectedEOF},
    {.inputData = padInput("1\n2\n\n"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantErr = ErrHeader},
    {.inputData = zeroBlock + padInput("0\n"), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantErr = ErrHeader},
    {.inputData = str(strings::Repeat("0", blockSize)) + padInput("1\n5\n1\n"), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantMap = sparseDatas{{5, 1}}},
    {.inputData = padInput(std::format("{}\n", maxInt64)), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantErr = ErrHeader},
    {.inputData = padInput(strings::Repeat("0"sv, 300) + "1\n"sv + strings::Repeat("0"sv, 1000) + "5\n"sv + strings::Repeat("0"sv, 800) + "2\n"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantMap = sparseDatas{{5, 2}}},
    {.inputData = padInput("2\n10737418240\n512\n21474836480\n512\n"sv), .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}}, .wantMap = sparseDatas{{10737418240, 512}, {21474836480, 512}}},
    {.inputData = padInput("100\n" + [] {
         std::string ss;
         for (int i = 0; i < 100; i++) ss += std::format("{}\n{}\n", int64(i) << 30, 512);
         return ss;
     }()),
     .inputHdrs = {{string(paxGNUSparseMajor), "1"sv}, {string(paxGNUSparseMinor), "0"sv}},
     .wantMap = [] {
         slice<sparseEntry> spd;
         for (int i = 0; i < 100; i++) spd = append(spd, sparseEntry{int64(i) << 30, 512});
         return spd;
     }()},
};

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        Header hdr;
        hdr.PAXRecords = v.inputHdrs;
        auto r = strings::NewReader(string(v.inputData + "#"));  // add canary byte
        auto curr = make_ptr<regFileReader>(r, int64(r->len()));
        auto [got, err] = readGNUSparsePAXHeaders(*curr, hdr);
        if (!equalSparse(got, v.wantMap)) {
            ADD_FAILURE() << "test " << i << ", readGNUSparsePAXHeaders(): got " << fmtSparse(got) << ", want "
                          << fmtSparse(v.wantMap);
        }
        if (err != v.wantErr) {
            ADD_FAILURE() << "test " << i << ", readGNUSparsePAXHeaders() = " << err << ", want " << v.wantErr;
        }
        if (hdr.Size != v.wantSize) ADD_FAILURE() << "test " << i << ", Header.Size = " << hdr.Size << ", want " << v.wantSize;
        if (hdr.Name != v.wantName) ADD_FAILURE() << "test " << i << ", Header.Name = " << hdr.Name << ", want " << v.wantName;
        if (!v.wantErr && r->len() == 0) ADD_FAILURE() << "test " << i << ", canary byte unexpectedly consumed";
    }
}

namespace {

// testNonEmptyReader wraps an io.Reader and ensures that
// Read is never called with an empty buffer.
struct testNonEmptyReader final : io::Reader {
    explicit testNonEmptyReader(ptr<io::Reader> r) : r(std::move(r)) {}
    std::pair<isize, error> Read(std::span<byte> b) override {
        if (b.empty()) return {0, errors::New("unexpected empty Read call")};
        return r->Read(b);
    }
    ptr<io::Reader> r;
};

}  // namespace

TEST(GoTar, FileReader) {
    struct testRead {  // Read(cnt) == (wantStr, wantErr)
        int cnt;
        std::string_view wantStr;
        error wantErr;
    };
    struct testWriteTo {  // WriteTo(testFile{ops}) == (wantCnt, wantErr)
        fileOps ops;
        int64 wantCnt;
        error wantErr;
    };
    struct testRemaining {  // logicalRemaining() == wantLCnt, physicalRemaining() == wantPCnt
        int64 wantLCnt;
        int64 wantPCnt;
    };
    using testFnc = std::variant<testRead, testWriteTo, testRemaining>;

    struct makeReg {
        std::string_view str;
        int64 size;
    };
    struct makeSparse {
        makeReg reg;
        slice<sparseEntry> spd;
        int64 size;
    };
    using fileMaker = std::variant<makeReg, makeSparse>;

    struct vector {
        fileMaker maker;
        std::vector<testFnc> tests;
    };
    auto S = [](std::initializer_list<sparseEntry> es) { return sparse(es); };
    std::vector<vector> vectors = {
        {makeReg{"", 0},
         {testRemaining{0, 0}, testRead{0, "", io::EOF_}, testRead{1, "", io::EOF_}, testWriteTo{{}, 0, nullptr},
          testRemaining{0, 0}}},
        {makeReg{"", 1},
         {testRemaining{1, 1}, testRead{5, "", io::ErrUnexpectedEOF}, testWriteTo{{}, 0, io::ErrUnexpectedEOF},
          testRemaining{1, 1}}},
        {makeReg{"hello", 5}, {testRemaining{5, 5}, testRead{5, "hello", io::EOF_}, testRemaining{0, 0}}},
        {makeReg{"hello, world", 50},
         {testRemaining{50, 50}, testRead{7, "hello, ", nullptr}, testRemaining{43, 43}, testRead{5, "world", nullptr},
          testRemaining{38, 38}, testWriteTo{{}, 0, io::ErrUnexpectedEOF}, testRead{1, "", io::ErrUnexpectedEOF},
          testRemaining{38, 38}}},
        {makeReg{"hello, world", 5},
         {testRemaining{5, 5}, testRead{0, "", nullptr}, testRead{4, "hell", nullptr}, testRemaining{1, 1},
          testWriteTo{{"o"}, 1, nullptr}, testRemaining{0, 0}, testWriteTo{{}, 0, nullptr}, testRead{0, "", io::EOF_}}},
        {makeSparse{makeReg{"abcde", 5}, S({{0, 2}, {5, 3}}), 8},
         {testRemaining{8, 5}, testRead{3, "ab\x00"sv, nullptr}, testRead{10, "\x00\x00" "cde"sv, io::EOF_},
          testRemaining{0, 0}}},
        {makeSparse{makeReg{"abcde", 5}, S({{0, 2}, {5, 3}}), 8},
         {testRemaining{8, 5}, testWriteTo{{"ab", int64(3), "cde"}, 8, nullptr}, testRemaining{0, 0}}},
        {makeSparse{makeReg{"abcde", 5}, S({{0, 2}, {5, 3}}), 10},
         {testRemaining{10, 5}, testRead{100, "ab\x00\x00\x00" "cde\x00\x00"sv, io::EOF_}, testRemaining{0, 0}}},
        {makeSparse{makeReg{"abc", 5}, S({{0, 2}, {5, 3}}), 10},
         {testRemaining{10, 5}, testRead{100, "ab\x00\x00\x00" "c"sv, io::ErrUnexpectedEOF}, testRemaining{4, 2}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 2}}), 8},
         {testRemaining{8, 5}, testRead{8, "\x00" "abc\x00\x00" "de"sv, io::EOF_}, testRemaining{0, 0}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 0}, {6, 0}, {6, 2}}), 8},
         {testRemaining{8, 5}, testRead{8, "\x00" "abc\x00\x00" "de"sv, io::EOF_}, testRemaining{0, 0}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 0}, {6, 0}, {6, 2}}), 8},
         {testRemaining{8, 5}, testWriteTo{{int64(1), "abc", int64(2), "de"}, 8, nullptr}, testRemaining{0, 0}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 2}}), 10},
         {testRead{100, "\x00" "abc\x00\x00" "de\x00\x00"sv, io::EOF_}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 2}}), 10},
         {testWriteTo{{int64(1), "abc", int64(2), "de", int64(1), std::string("\x00", 1)}, 10, nullptr}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 2}, {8, 0}, {8, 0}, {8, 0}, {8, 0}}), 10},
         {testRead{100, "\x00" "abc\x00\x00" "de\x00\x00"sv, io::EOF_}}},
        {makeSparse{makeReg{"", 0}, S({}), 2}, {testRead{100, "\x00\x00"sv, io::EOF_}}},
        {makeSparse{makeReg{"", 8}, S({{1, 3}, {6, 5}}), 15}, {testRead{100, "\x00"sv, io::ErrUnexpectedEOF}}},
        {makeSparse{makeReg{"ab", 2}, S({{1, 3}, {6, 5}}), 15}, {testRead{100, "\x00" "ab"sv, errMissData}}},
        {makeSparse{makeReg{"ab", 8}, S({{1, 3}, {6, 5}}), 15}, {testRead{100, "\x00" "ab"sv, io::ErrUnexpectedEOF}}},
        {makeSparse{makeReg{"abc", 3}, S({{1, 3}, {6, 5}}), 15}, {testRead{100, "\x00" "abc\x00\x00"sv, errMissData}}},
        {makeSparse{makeReg{"abc", 8}, S({{1, 3}, {6, 5}}), 15},
         {testRead{100, "\x00" "abc\x00\x00"sv, io::ErrUnexpectedEOF}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 5}}), 15},
         {testRead{100, "\x00" "abc\x00\x00" "de"sv, errMissData}}},
        {makeSparse{makeReg{"abcde", 5}, S({{1, 3}, {6, 5}}), 15},
         {testWriteTo{{int64(1), "abc", int64(2), "de"}, 8, errMissData}}},
        {makeSparse{makeReg{"abcde", 8}, S({{1, 3}, {6, 5}}), 15},
         {testRead{100, "\x00" "abc\x00\x00" "de"sv, io::ErrUnexpectedEOF}}},
        {makeSparse{makeReg{"abcdefghEXTRA", 13}, S({{1, 3}, {6, 5}}), 15},
         {testRemaining{15, 13}, testRead{100, "\x00" "abc\x00\x00" "defgh\x00\x00\x00\x00"sv, errUnrefData},
          testWriteTo{{}, 0, errUnrefData}, testRemaining{0, 5}}},
        {makeSparse{makeReg{"abcdefghEXTRA", 13}, S({{1, 3}, {6, 5}}), 15},
         {testRemaining{15, 13}, testWriteTo{{int64(1), "abc", int64(2), "defgh", int64(4)}, 15, errUnrefData},
          testRead{100, "", errUnrefData}, testRemaining{0, 5}}},
    };

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        ptr<fileReader> fr;
        if (auto* maker = std::get_if<makeReg>(&v.maker)) {
            auto r = make_ptr<testNonEmptyReader>(strings::NewReader(string(maker->str)));
            fr = make_ptr<regFileReader>(r, maker->size);
        } else {
            auto& ms = std::get<makeSparse>(v.maker);
            ASSERT_TRUE(validateSparseEntries(ms.spd, ms.size)) << "invalid sparse map: " << fmtSparse(ms.spd);
            auto sph = invertSparseEntries(slice<sparseEntry>::of(ms.spd), ms.size);
            auto r = make_ptr<testNonEmptyReader>(strings::NewReader(string(ms.reg.str)));
            fr = make_ptr<regFileReader>(r, ms.reg.size);
            fr = make_ptr<sparseFileReader>(fr, sph, 0);
        }

        for (std::size_t j = 0; j < v.tests.size(); j++) {
            auto& tf = v.tests[j];
            if (auto* t = std::get_if<testRead>(&tf)) {
                std::string b(std::size_t(t->cnt), '\0');
                auto [n, err] = fr->Read(std::span<byte>(reinterpret_cast<byte*>(b.data()), b.size()));
                std::string got = b.substr(0, std::size_t(n));
                if (got != t->wantStr || err != t->wantErr) {
                    ADD_FAILURE() << "test " << i << "." << j << ", Read(" << t->cnt << "):\ngot  ("
                                  << strconv::Quote(got) << ", " << err << ")\nwant (" << strconv::Quote(t->wantStr)
                                  << ", " << t->wantErr << ")";
                }
            } else if (auto* t = std::get_if<testWriteTo>(&tf)) {
                auto f = make_ptr<testFile>(t->ops);
                auto [got, err] = fr->WriteTo(*f);
                if (isTestError(err)) {
                    ADD_FAILURE() << "test " << i << "." << j << ", WriteTo(): " << err;
                } else if (got != t->wantCnt || err != t->wantErr) {
                    ADD_FAILURE() << "test " << i << "." << j << ", WriteTo() = (" << got << ", " << err << "), want ("
                                  << t->wantCnt << ", " << t->wantErr << ")";
                }
                if (!f->ops.empty()) {
                    ADD_FAILURE() << "test " << i << "." << j << ", expected " << f->ops.size() << " more operations";
                }
            } else {
                auto& r = std::get<testRemaining>(tf);
                if (auto got = fr->logicalRemaining(); got != r.wantLCnt) {
                    ADD_FAILURE() << "test " << i << "." << j << ", logicalRemaining() = " << got << ", want "
                                  << r.wantLCnt;
                }
                if (auto got = fr->physicalRemaining(); got != r.wantPCnt) {
                    ADD_FAILURE() << "test " << i << "." << j << ", physicalRemaining() = " << got << ", want "
                                  << r.wantPCnt;
                }
            }
        }
    }
}

TEST(GoTar, InsecurePaths) {
    os_test::Setenv env("GODEBUG", "tarinsecurepath=0");
    for (auto path : {"../foo", "/foo", "a/b/../../../c"}) {
        auto buf = make_ptr<bytes::Buffer>();
        auto tw = NewWriter(buf);
        tw->WriteHeader(Header{.Name = path});
        constexpr std::string_view securePath = "secure";
        tw->WriteHeader(Header{.Name = securePath});
        tw->Close();

        auto tr = NewReader(buf);
        auto [h, err] = tr->Next();
        if (err != ErrInsecurePath) {
            ADD_FAILURE() << "tr.Next for file " << path << ": got err " << err << ", want ErrInsecurePath";
            continue;
        }
        EXPECT_EQ(h.Name, path) << "tr.Next for file " << path;
        // Error should not be sticky.
        std::tie(h, err) = tr->Next();
        EXPECT_FALSE(err) << "tr.Next for file " << securePath << ": got err " << err << ", want nil";
        EXPECT_EQ(h.Name, securePath) << "tr.Next for file " << securePath;
    }
}

TEST(GoTar, DisableInsecurePathCheck) {
    os_test::Setenv env("GODEBUG", "tarinsecurepath=1");
    auto buf = make_ptr<bytes::Buffer>();
    auto tw = NewWriter(buf);
    constexpr std::string_view name = "/foo";
    tw->WriteHeader(Header{.Name = name});
    tw->Close();
    auto tr = NewReader(buf);
    auto [h, err] = tr->Next();
    ASSERT_FALSE(err) << "tr.Next with tarinsecurepath=1: got err " << err << ", want nil";
    ASSERT_EQ(h.Name, name) << "tr.Next with tarinsecurepath=1";
}

// ---------------------------------------------------------------------------
// writer_test.go

namespace {

std::string bytediff(std::span<const byte> a, std::span<const byte> b) {
    constexpr std::string_view uniqueA = "-  ", uniqueB = "+  ", identity = "   ";
    std::vector<string> ss;
    auto sa = strings::Split(strings::TrimSpace(hex::Dump(a)), "\n");
    auto sb = strings::Split(strings::TrimSpace(hex::Dump(b)), "\n");
    std::size_t i = 0, j = 0;
    for (; i < sa.size() && j < sb.size(); i++, j++) {
        if (sa[i] == sb[j]) {
            ss.push_back(string(identity) + sa[i]);
        } else {
            ss.push_back(string(uniqueA) + sa[i]);
            ss.push_back(string(uniqueB) + sb[j]);
        }
    }
    for (; i < sa.size(); i++) ss.push_back(string(uniqueA) + sa[i]);
    for (; j < sb.size(); j++) ss.push_back(string(uniqueB) + sb[j]);
    return str(strings::Join(ss, "\n"));
}

// io.Discard, as a ptr.
struct discardWriter final : io::Writer {
    std::pair<isize, error> Write(std::span<const byte> p) override { return {isize(p.size()), nullptr}; }
};

bool isHeaderError(const error& err) { return errors::As<headerError>(err) != nullptr; }

// small.txt of Go's testdata, written to a temporary directory, and its
// FileInfoHeader: what Go's tests get from os.Stat("testdata/small.txt").
Header smallTxtHeader() {
    os_test::TempDir dir;
    std::string small = os_test::join(dir.path(), "small.txt");
    if (os::WriteFile(small, testdata("tar/small.txt"), 0644)) panic("write small.txt");
    auto [fi, err] = os::Stat(small);
    if (err) panic("stat small.txt");
    auto [hdr, herr] = FileInfoHeader(*fi, "");
    if (herr) panic("FileInfoHeader of small.txt");
    return hdr;
}

bool containsPaxHeaders(bytes::Buffer& buf) {
    return bytes::Contains(buf.Bytes(), as_bytes("PaxHeaders.0"sv));
}

}  // namespace

TEST(GoTar, Writer) {
    struct testHeader {  // WriteHeader(hdr) == wantErr
        Header hdr;
        error wantErr;
    };
    struct testWrite {  // Write(str) == (wantCnt, wantErr)
        std::string_view str;
        isize wantCnt;
        error wantErr;
    };
    struct testClose {  // Close() == wantErr
        error wantErr;
    };
    using testFnc = std::variant<testHeader, testWrite, testClose>;

    struct vector {
        std::string_view file = {};  // Optional filename of expected output
        bool obscured = false;       // Whether file is obscured
        std::vector<testFnc> tests = {};
    };
    error anyHeaderError = make_ptr<headerError>(std::vector<string>{});
    std::vector<vector> vectors = {
        {
            // The writer test file was produced with this command:
            // tar (GNU tar) 1.26
            //   ln -s small.txt link.txt
            //   tar -b 1 --format=ustar -c -f writer.tar small.txt small2.txt link.txt
            .file = "testdata/writer.tar",
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = "small.txt", .Size = 5, .Mode = 0640, .Uid = 73025,
                            .Gid = 5000, .Uname = "dsymonds", .Gname = "eng", .ModTime = time::Unix(1246508266, 0)},
                           nullptr},
                testWrite{"Kilts", 5, nullptr},

                testHeader{{.Typeflag = TypeReg, .Name = "small2.txt", .Size = 11, .Mode = 0640, .Uid = 73025,
                            .Gid = 5000, .Uname = "dsymonds", .Gname = "eng", .ModTime = time::Unix(1245217492, 0)},
                           nullptr},
                testWrite{"Google.com\n", 11, nullptr},

                testHeader{{.Typeflag = TypeSymlink, .Name = "link.txt", .Linkname = "small.txt", .Mode = 0777,
                            .Uid = 1000, .Gid = 1000, .Uname = "strings", .Gname = "strings",
                            .ModTime = time::Unix(1314603082, 0)},
                           nullptr},
                testWrite{"", 0, nullptr},

                testClose{nullptr},
            },
        },
        {
            // The truncated test file was produced using these commands:
            //   dd if=/dev/zero bs=1048576 count=16384 > /tmp/16gig.txt
            //   tar -b 1 -c -f- /tmp/16gig.txt | dd bs=512 count=8 > writer-big.tar
            .file = "testdata/writer-big.tar",
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = "tmp/16gig.txt", .Size = int64(16) << 30, .Mode = 0640,
                            .Uid = 73025, .Gid = 5000, .Uname = "dsymonds", .Gname = "eng",
                            .ModTime = time::Unix(1254699560, 0), .Format = FormatGNU},
                           nullptr},
            },
        },
        {
            // This truncated file was produced using this library.
            // It was verified to work with GNU tar 1.27.1 and BSD tar 3.1.2.
            //  dd if=/dev/zero bs=1G count=16 >> writer-big-long.tar
            //  gnutar -xvf writer-big-long.tar
            //  bsdtar -xvf writer-big-long.tar
            //
            // This file is in PAX format.
            .file = "testdata/writer-big-long.tar.base64",
            .obscured = true,
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = strings::Repeat("longname/", 15) + "16gig.txt"sv,
                            .Size = int64(16) << 30, .Mode = 0644, .Uid = 1000, .Gid = 1000, .Uname = "guillaume",
                            .Gname = "guillaume", .ModTime = time::Unix(1399583047, 0)},
                           nullptr},
            },
        },
        {
            // This file was produced using GNU tar v1.17.
            //	gnutar -b 4 --format=ustar (longname/)*15 + file.txt
            .file = "testdata/ustar.tar",
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = strings::Repeat("longname/", 15) + "file.txt"sv, .Size = 6,
                            .Mode = 0644, .Uid = 501, .Gid = 20, .Uname = "shane", .Gname = "staff",
                            .ModTime = time::Unix(1360135598, 0)},
                           nullptr},
                testWrite{"hello\n", 6, nullptr},
                testClose{nullptr},
            },
        },
        {
            // This file was produced using GNU tar v1.26:
            //	echo "Slartibartfast" > file.txt
            //	ln file.txt hard.txt
            //	tar -b 1 --format=ustar -c -f hardlink.tar file.txt hard.txt
            .file = "testdata/hardlink.tar",
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = "file.txt", .Size = 15, .Mode = 0644, .Uid = 1000,
                            .Gid = 100, .Uname = "vbatts", .Gname = "users", .ModTime = time::Unix(1425484303, 0)},
                           nullptr},
                testWrite{"Slartibartfast\n", 15, nullptr},

                testHeader{{.Typeflag = TypeLink, .Name = "hard.txt", .Linkname = "file.txt", .Mode = 0644,
                            .Uid = 1000, .Gid = 100, .Uname = "vbatts", .Gname = "users",
                            .ModTime = time::Unix(1425484303, 0)},
                           nullptr},
                testWrite{"", 0, nullptr},

                testClose{nullptr},
            },
        },
        {
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = "bad-null.txt",
                            .Xattrs = {{"null\x00null\x00"sv, "fizzbuzz"}}},
                           anyHeaderError},
            },
        },
        {
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = "null\x00.txt"sv}, anyHeaderError},
            },
        },
        {
            .file = "testdata/pax-records.tar",
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = "file", .Uname = strings::Repeat("long", 10),
                            .PAXRecords = {
                                {"path", "FILE"},          // Should be ignored
                                {"GNU.sparse.map", "0,0"},  // Should be ignored
                                {"comment", "Hello, 世界"},
                                {"GOLANG.pkg", "tar"},
                            }},
                           nullptr},
                testClose{nullptr},
            },
        },
        {
            // Craft a theoretically valid PAX archive with global headers.
            // The GNU and BSD tar tools do not parse these the same way.
            //
            // BSD tar v3.1.2 parses and ignores all global headers;
            // the behavior is verified by researching the source code.
            //
            // GNU tar v1.27.1 applies global headers to subsequent records,
            // but does not do the following properly:
            //	* It does not treat an empty record as deletion.
            //	* It does not use subsequent global headers to update previous ones.
            .file = "testdata/pax-global-records.tar",
            .tests = {
                testHeader{{.Typeflag = TypeXGlobalHeader, .PAXRecords = {{"path", "global1"}, {"mtime", "1500000000.0"}}},
                           nullptr},
                testHeader{{.Typeflag = TypeReg, .Name = "file1"}, nullptr},
                testHeader{{.Typeflag = TypeReg, .Name = "file2", .PAXRecords = {{"path", "file2"}}}, nullptr},
                testHeader{{.Typeflag = TypeXGlobalHeader,
                            .PAXRecords = {{"path", ""}}},  // Should delete "path", but keep "mtime"
                           nullptr},
                testHeader{{.Typeflag = TypeReg, .Name = "file3"}, nullptr},
                testHeader{{.Typeflag = TypeReg, .Name = "file4", .ModTime = time::Unix(1400000000, 0),
                            .PAXRecords = {{"mtime", "1400000000"}}},
                           nullptr},
                testClose{nullptr},
            },
        },
        {
            .file = "testdata/gnu-utf8.tar",
            .tests = {
                testHeader{{.Typeflag = TypeReg,
                            .Name = "☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹☺☻☹",
                            .Mode = 0644, .Uid = 1000, .Gid = 1000, .Uname = "☺", .Gname = "⚹",
                            .ModTime = time::Unix(0, 0), .Format = FormatGNU},
                           nullptr},
                testClose{nullptr},
            },
        },
        {
            .file = "testdata/gnu-not-utf8.tar",
            .tests = {
                testHeader{{.Typeflag = TypeReg, .Name = "hi\x80\x81\x82\x83" "bye", .Mode = 0644, .Uid = 1000,
                            .Gid = 1000, .Uname = "rawr", .Gname = "dsnet", .ModTime = time::Unix(0, 0),
                            .Format = FormatGNU},
                           nullptr},
                testClose{nullptr},
            },
            // Go has the sparse vectors here commented out, until the
            // Writer writes sparse files (golang.org/issue/22735).
        },
        {
            .file = "testdata/trailing-slash.tar",
            .tests = {
                testHeader{{.Name = strings::Repeat("123456789/", 30)}, nullptr},
                testClose{nullptr},
            },
        },
        {
            // Automatically promote zero value of Typeflag depending on the name.
            .file = "testdata/file-and-dir.tar",
            .tests = {
                testHeader{{.Name = "small.txt", .Size = 5}, nullptr},
                testWrite{"Kilts", 5, nullptr},
                testHeader{{.Name = "dir/"}, nullptr},
                testClose{nullptr},
            },
        },
    };

    auto equalError = [](const error& x, const error& y) {
        bool ok1 = isHeaderError(x), ok2 = isHeaderError(y);
        if (ok1 || ok2) return ok1 && ok2;
        return x == y;
    };
    for (auto& v : vectors) {
        std::string name = str(strings::TrimSuffix(path::Base(v.file), ".base64"));
        SCOPED_TRACE(name);
        [&] {
            constexpr int64 maxSize = 10 << 10;  // 10KiB
            auto buf = make_ptr<bytes::Buffer>();
            auto tw = NewWriter(iotest::TruncateWriter(buf, maxSize));

            for (std::size_t i = 0; i < v.tests.size(); i++) {
                auto& tf = v.tests[i];
                if (auto* t = std::get_if<testHeader>(&tf)) {
                    error err = tw->WriteHeader(t->hdr);
                    ASSERT_TRUE(equalError(err, t->wantErr))
                        << "test " << i << ", WriteHeader() = " << err << ", want " << t->wantErr;
                } else if (auto* t = std::get_if<testWrite>(&tf)) {
                    auto [got, err] = tw->Write(as_bytes(t->str));
                    ASSERT_TRUE(got == t->wantCnt && equalError(err, t->wantErr))
                        << "test " << i << ", Write() = (" << got << ", " << err << "), want (" << t->wantCnt << ", "
                        << t->wantErr << ")";
                } else if (auto* t = std::get_if<testClose>(&tf)) {
                    error err = tw->Close();
                    ASSERT_TRUE(equalError(err, t->wantErr))
                        << "test " << i << ", Close() = " << err << ", want " << t->wantErr;
                }
            }

            if (!v.file.empty()) {
                auto want = readTestdata(v.file, v.obscured);
                auto got = buf->Bytes();
                ASSERT_TRUE(bytes::Equal(want, got)) << "incorrect result: (-got +want)\n" << bytediff(got, want);
            }
        }();
    }
}

TEST(GoTar, Pax) {
    // Create an archive with a large name
    Header hdr = smallTxtHeader();
    // Force a PAX long name to be written
    string longName = strings::Repeat("ab", 100);
    std::string contents(std::size_t(hdr.Size), ' ');
    hdr.Name = longName;
    auto buf = make_ptr<bytes::Buffer>();
    auto writer = NewWriter(buf);
    ASSERT_FALSE(writer->WriteHeader(hdr));
    ASSERT_FALSE(writer->Write(as_bytes(contents)).second);
    ASSERT_FALSE(writer->Close());
    // Simple test to make sure PAX extensions are in effect
    ASSERT_TRUE(containsPaxHeaders(*buf)) << "Expected at least one PAX header to be written.";
    // Test that we can get a long name back out of the archive.
    auto reader = NewReader(buf);
    auto [h, err] = reader->Next();
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(h.Name, longName) << "Couldn't recover long file name";
}

TEST(GoTar, PaxSymlink) {
    // Create an archive with a large linkname
    Header hdr = smallTxtHeader();
    hdr.Typeflag = TypeSymlink;
    // Force a PAX long linkname to be written
    string longLinkname = strings::Repeat("1234567890/1234567890", 10);
    hdr.Linkname = longLinkname;

    hdr.Size = 0;
    auto buf = make_ptr<bytes::Buffer>();
    auto writer = NewWriter(buf);
    ASSERT_FALSE(writer->WriteHeader(hdr));
    ASSERT_FALSE(writer->Close());
    // Simple test to make sure PAX extensions are in effect
    ASSERT_TRUE(containsPaxHeaders(*buf)) << "Expected at least one PAX header to be written.";
    // Test that we can get a long name back out of the archive.
    auto reader = NewReader(buf);
    auto [h, err] = reader->Next();
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(h.Linkname, longLinkname) << "Couldn't recover long link name";
}

TEST(GoTar, PaxNonAscii) {
    // Create an archive with non ascii. These should trigger a pax header
    // because pax headers have a defined utf-8 encoding.
    Header hdr = smallTxtHeader();

    // some sample data
    std::string_view chineseFilename = "文件名";
    std::string_view chineseGroupname = "組";
    std::string_view chineseUsername = "用戶名";

    hdr.Name = chineseFilename;
    hdr.Gname = chineseGroupname;
    hdr.Uname = chineseUsername;

    std::string contents(std::size_t(hdr.Size), ' ');

    auto buf = make_ptr<bytes::Buffer>();
    auto writer = NewWriter(buf);
    ASSERT_FALSE(writer->WriteHeader(hdr));
    ASSERT_FALSE(writer->Write(as_bytes(contents)).second);
    ASSERT_FALSE(writer->Close());
    // Simple test to make sure PAX extensions are in effect
    ASSERT_TRUE(containsPaxHeaders(*buf)) << "Expected at least one PAX header to be written.";
    // Test that we can get a long name back out of the archive.
    auto reader = NewReader(buf);
    auto [h, err] = reader->Next();
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(h.Name, chineseFilename) << "Couldn't recover unicode name";
    ASSERT_EQ(h.Gname, chineseGroupname) << "Couldn't recover unicode group";
    ASSERT_EQ(h.Uname, chineseUsername) << "Couldn't recover unicode user";
}

TEST(GoTar, PaxXattrs) {
    strMap xattrs = {{"user.key", "value"}};

    // Create an archive with an xattr
    Header hdr = smallTxtHeader();
    std::string_view contents = "Kilts";
    hdr.Xattrs = xattrs;
    auto buf = make_ptr<bytes::Buffer>();
    auto writer = NewWriter(buf);
    ASSERT_FALSE(writer->WriteHeader(hdr));
    ASSERT_FALSE(writer->Write(as_bytes(contents)).second);
    ASSERT_FALSE(writer->Close());
    // Test that we can get the xattrs back out of the archive.
    auto reader = NewReader(buf);
    auto [h, err] = reader->Next();
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(h.Xattrs, xattrs) << "xattrs did not survive round trip: got " << fmtMap(h.Xattrs) << ", want "
                                << fmtMap(xattrs);
}

TEST(GoTar, PaxHeadersSorted) {
    Header hdr = smallTxtHeader();
    std::string contents(std::size_t(hdr.Size), ' ');

    hdr.Xattrs = {
        {"foo", "foo"},
        {"bar", "bar"},
        {"baz", "baz"},
        {"qux", "qux"},
    };

    auto buf = make_ptr<bytes::Buffer>();
    auto writer = NewWriter(buf);
    ASSERT_FALSE(writer->WriteHeader(hdr));
    ASSERT_FALSE(writer->Write(as_bytes(contents)).second);
    ASSERT_FALSE(writer->Close());
    // Simple test to make sure PAX extensions are in effect
    ASSERT_TRUE(containsPaxHeaders(*buf)) << "Expected at least one PAX header to be written.";

    // xattr bar should always appear before others
    std::vector<isize> indices = {
        bytes::Index(buf->Bytes(), as_bytes("bar=bar"sv)),
        bytes::Index(buf->Bytes(), as_bytes("baz=baz"sv)),
        bytes::Index(buf->Bytes(), as_bytes("foo=foo"sv)),
        bytes::Index(buf->Bytes(), as_bytes("qux=qux"sv)),
    };
    ASSERT_TRUE(std::is_sorted(indices.begin(), indices.end())) << "PAX headers are not sorted";
}

TEST(GoTar, USTARLongName) {
    // Create an archive with a path that failed to split with USTAR extension in previous versions.
    Header hdr = smallTxtHeader();
    hdr.Typeflag = TypeDir;
    // Force a PAX long name to be written. The name was taken from a practical example
    // that fails and replaced ever char through numbers to anonymize the sample.
    std::string_view longName =
        "/0000_0000000/00000-000000000/0000_0000000/00000-0000000000000/0000_0000000/00000-0000000-00000000/"
        "0000_0000000/00000000/0000_0000000/000/0000_0000000/00000000v00/0000_0000000/000000/0000_0000000/0000000/"
        "0000_0000000/00000y-00/0000/0000/00000000/0x000000/";
    hdr.Name = longName;

    hdr.Size = 0;
    auto buf = make_ptr<bytes::Buffer>();
    auto writer = NewWriter(buf);
    ASSERT_FALSE(writer->WriteHeader(hdr));
    ASSERT_FALSE(writer->Close());
    // Test that we can get a long name back out of the archive.
    auto reader = NewReader(buf);
    auto [h, err] = reader->Next();
    ASSERT_TRUE(!err || err == ErrInsecurePath) << err;
    ASSERT_EQ(h.Name, longName) << "Couldn't recover long name";
}

TEST(GoTar, ValidTypeflagWithPAXHeader) {
    auto buffer = make_ptr<bytes::Buffer>();
    auto tw = NewWriter(buffer);

    string fileName = strings::Repeat("ab", 100);

    Header hdr{.Typeflag = 0, .Name = fileName, .Size = 4};
    ASSERT_FALSE(tw->WriteHeader(hdr)) << "Failed to write header";
    ASSERT_FALSE(tw->Write(as_bytes("fooo"sv)).second) << "Failed to write the file's data";
    tw->Close();

    auto tr = NewReader(buffer);

    for (;;) {
        auto [header, err] = tr->Next();
        if (err == io::EOF_) break;
        ASSERT_FALSE(err) << "Failed to read header: " << err;
        ASSERT_EQ(header.Typeflag, TypeReg)
            << "Typeflag should've been " << int(TypeReg) << ", found " << int(header.Typeflag);
    }
}

namespace {

// failOnceWriter fails exactly once and then always reports success.
// (Go's never sets itself: it fails every time, as this one does.)
struct failOnceWriter final : io::Writer {
    std::pair<isize, error> Write(std::span<const byte> b) override {
        if (!failed) return {0, io::ErrShortWrite};
        failed = true;
        return {isize(b.size()), nullptr};
    }
    bool failed = false;
};

}  // namespace

TEST(GoTar, WriterErrors) {
    {
        SCOPED_TRACE("HeaderOnly");
        auto tw = NewWriter(make_ptr<bytes::Buffer>());
        Header hdr{.Typeflag = TypeDir, .Name = "dir/"};
        ASSERT_FALSE(tw->WriteHeader(hdr));
        byte zero[1] = {0};
        ASSERT_EQ(tw->Write(zero).second, ErrWriteTooLong);
    }
    {
        SCOPED_TRACE("NegativeSize");
        auto tw = NewWriter(make_ptr<bytes::Buffer>());
        Header hdr{.Name = "small.txt", .Size = -1};
        ASSERT_TRUE(tw->WriteHeader(hdr)) << "WriteHeader() = nil, want non-nil error";
    }
    {
        SCOPED_TRACE("BeforeHeader");
        auto tw = NewWriter(make_ptr<bytes::Buffer>());
        ASSERT_EQ(tw->Write(as_bytes("Kilts"sv)).second, ErrWriteTooLong);
    }
    {
        SCOPED_TRACE("AfterClose");
        auto tw = NewWriter(make_ptr<bytes::Buffer>());
        Header hdr{.Name = "small.txt"};
        ASSERT_FALSE(tw->WriteHeader(hdr));
        ASSERT_FALSE(tw->Close());
        ASSERT_EQ(tw->Write(as_bytes("Kilts"sv)).second, ErrWriteAfterClose);
        ASSERT_EQ(tw->Flush(), ErrWriteAfterClose);
        ASSERT_FALSE(tw->Close());
    }
    {
        SCOPED_TRACE("PrematureFlush");
        auto tw = NewWriter(make_ptr<bytes::Buffer>());
        Header hdr{.Name = "small.txt", .Size = 5};
        ASSERT_FALSE(tw->WriteHeader(hdr));
        ASSERT_TRUE(tw->Flush()) << "Flush() = nil, want non-nil error";
    }
    {
        SCOPED_TRACE("PrematureClose");
        auto tw = NewWriter(make_ptr<bytes::Buffer>());
        Header hdr{.Name = "small.txt", .Size = 5};
        ASSERT_FALSE(tw->WriteHeader(hdr));
        ASSERT_TRUE(tw->Close()) << "Close() = nil, want non-nil error";
    }
    {
        SCOPED_TRACE("Persistence");
        auto tw = NewWriter(make_ptr<failOnceWriter>());
        ASSERT_EQ(tw->WriteHeader(Header{}), io::ErrShortWrite);
        EXPECT_TRUE(tw->WriteHeader(Header{.Name = "small.txt"})) << "WriteHeader() = got nil, want non-nil error";
        EXPECT_TRUE(tw->Write({}).second) << "Write() = nil, want non-nil error";
        EXPECT_TRUE(tw->Flush()) << "Flush() = nil, want non-nil error";
        EXPECT_TRUE(tw->Close()) << "Close() = nil, want non-nil error";
    }
}

TEST(GoTar, SplitUSTARPath) {
    auto sr = [](std::string_view s, isize n) { return strings::Repeat(s, n); };

    struct vector {
        string input;   // Input path
        string prefix;  // Expected output prefix
        string suffix;  // Expected output suffix
        bool ok;        // Split success?
    };
    std::vector<vector> vectors = {
        {"", "", "", false},
        {"abc", "", "", false},
        {"用戶名", "", "", false},
        {sr("a", nameSize), "", "", false},
        {sr("a", nameSize) + "/"sv, "", "", false},
        {sr("a", nameSize) + "/a"sv, sr("a", nameSize), "a", true},
        {sr("a", prefixSize) + "/"sv, "", "", false},
        {sr("a", prefixSize) + "/a"sv, sr("a", prefixSize), "a", true},
        {sr("a", nameSize + 1), "", "", false},
        {sr("/", nameSize + 1), sr("/", nameSize - 1), "/", true},
        {sr("a", prefixSize) + "/"sv + sr("b", nameSize), sr("a", prefixSize), sr("b", nameSize), true},
        {sr("a", prefixSize) + "//"sv + sr("b", nameSize), "", "", false},
        {sr("a/", nameSize), sr("a/", 77) + "a"sv, sr("a/", 22), true},
    };

    for (auto& v : vectors) {
        auto [prefix, suffix, ok] = splitUSTARPath(v.input);
        if (prefix != v.prefix || suffix != v.suffix || ok != v.ok) {
            ADD_FAILURE() << "splitUSTARPath(" << strconv::Quote(v.input) << "):\ngot  (" << strconv::Quote(prefix)
                          << ", " << strconv::Quote(suffix) << ", " << ok << ")\nwant (" << strconv::Quote(v.prefix)
                          << ", " << strconv::Quote(v.suffix) << ", " << v.ok << ")";
        }
    }
}

// TestIssue12594 tests that the Writer does not attempt to populate the prefix
// field when encoding a header in the GNU format. The prefix field is valid
// in USTAR and PAX, but not GNU.
TEST(GoTar, Issue12594) {
    std::vector<std::string_view> names = {
        "0/1/2/3/4/5/6/7/8/9/10/11/12/13/14/15/16/17/18/19/20/21/22/23/24/25/26/27/28/29/30/file.txt",
        "0/1/2/3/4/5/6/7/8/9/10/11/12/13/14/15/16/17/18/19/20/21/22/23/24/25/26/27/28/29/30/31/32/33/file.txt",
        "0/1/2/3/4/5/6/7/8/9/10/11/12/13/14/15/16/17/18/19/20/21/22/23/24/25/26/27/28/29/30/31/32/333/file.txt",
        "0/1/2/3/4/5/6/7/8/9/10/11/12/13/14/15/16/17/18/19/20/21/22/23/24/25/26/27/28/29/30/31/32/33/34/35/36/37/38/"
        "39/40/file.txt",
        "0000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
        "000000/file.txt",
        "/home/support/.openoffice.org/3/user/uno_packages/cache/registry/"
        "com.sun.star.comp.deployment.executable.PackageRegistryBackend",
    };

    for (std::size_t i = 0; i < names.size(); i++) {
        auto name = names[i];
        auto b = make_ptr<bytes::Buffer>();

        auto tw = NewWriter(b);
        if (error err = tw->WriteHeader(Header{.Name = name, .Uid = 1 << 25}))  // Prevent USTAR format
            ADD_FAILURE() << "test " << i << ", unexpected WriteHeader error: " << err;
        if (error err = tw->Close()) ADD_FAILURE() << "test " << i << ", unexpected Close error: " << err;

        // The prefix field should never appear in the GNU format.
        block blk;
        Copy(blk.bytes(), std::span<const byte>(b->Bytes()));
        auto pf = blk.toUSTAR().prefix();
        std::string_view prefix(reinterpret_cast<const char*>(pf.data()), pf.size());
        prefix = prefix.substr(0, prefix.find('\0'));  // Truncate at the NUL terminator
        if (blk.getFormat() == FormatGNU && !prefix.empty() && name.starts_with(prefix)) {
            ADD_FAILURE() << "test " << i << ", found prefix in GNU format: " << prefix;
        }

        auto tr = NewReader(b);
        auto [hdr, err] = tr->Next();
        if (err && err != ErrInsecurePath) ADD_FAILURE() << "test " << i << ", unexpected Next error: " << err;
        if (hdr.Name != name) ADD_FAILURE() << "test " << i << ", hdr.Name = " << hdr.Name << ", want " << name;
    }
}

TEST(GoTar, WriteLongHeader) {
    struct test {
        std::string_view name;
        Header h;
    };
    std::vector<test> tests = {
        {"name too long", {.Name = strings::Repeat("a", maxSpecialFileSize)}},
        {"linkname too long", {.Linkname = strings::Repeat("a", maxSpecialFileSize)}},
        {"uname too long", {.Uname = strings::Repeat("a", maxSpecialFileSize)}},
        {"gname too long", {.Gname = strings::Repeat("a", maxSpecialFileSize)}},
        {"PAX header too long", {.PAXRecords = {{"GOLANG.x", strings::Repeat("a", maxSpecialFileSize)}}}},
    };
    for (auto& t : tests) {
        auto w = NewWriter(make_ptr<discardWriter>());
        error err = w->WriteHeader(t.h);
        EXPECT_EQ(err, ErrFieldTooLong) << t.name << ": w.WriteHeader() = " << err << ", want ErrFieldTooLong";
    }
}

namespace {

// testNonEmptyWriter wraps an io.Writer and ensures that
// Write is never called with an empty buffer.
struct testNonEmptyWriter final : io::Writer {
    explicit testNonEmptyWriter(ptr<io::Writer> w) : w(std::move(w)) {}
    std::pair<isize, error> Write(std::span<const byte> b) override {
        if (b.empty()) return {0, errors::New("unexpected empty Write call")};
        return w->Write(b);
    }
    ptr<io::Writer> w;
};

}  // namespace

TEST(GoTar, FileWriter) {
    struct testWrite {  // Write(str) == (wantCnt, wantErr)
        std::string_view str;
        isize wantCnt;
        error wantErr;
    };
    struct testReadFrom {  // ReadFrom(testFile{ops}) == (wantCnt, wantErr)
        fileOps ops;
        int64 wantCnt;
        error wantErr;
    };
    struct testRemaining {  // logicalRemaining() == wantLCnt, physicalRemaining() == wantPCnt
        int64 wantLCnt;
        int64 wantPCnt;
    };
    using testFnc = std::variant<testWrite, testReadFrom, testRemaining>;

    struct makeReg {
        int64 size;
        std::string_view wantStr;
    };
    struct makeSparse {
        makeReg reg;
        slice<sparseEntry> sph;
        int64 size;
    };
    using fileMaker = std::variant<makeReg, makeSparse>;

    struct vector {
        fileMaker maker;
        std::vector<testFnc> tests;
    };
    auto S = [](std::initializer_list<sparseEntry> es) { return sparse(es); };
    std::vector<vector> vectors = {
        {makeReg{0, ""},
         {testRemaining{0, 0}, testWrite{"", 0, nullptr}, testWrite{"a", 0, ErrWriteTooLong},
          testReadFrom{{""}, 0, nullptr}, testReadFrom{{"a"}, 0, ErrWriteTooLong}, testRemaining{0, 0}}},
        {makeReg{1, "a"},
         {testRemaining{1, 1}, testWrite{"", 0, nullptr}, testWrite{"a", 1, nullptr},
          testWrite{"bcde", 0, ErrWriteTooLong}, testWrite{"", 0, nullptr}, testReadFrom{{""}, 0, nullptr},
          testReadFrom{{"a"}, 0, ErrWriteTooLong}, testRemaining{0, 0}}},
        {makeReg{5, "hello"}, {testRemaining{5, 5}, testWrite{"hello", 5, nullptr}, testRemaining{0, 0}}},
        {makeReg{5, "\x00\x00\x00\x00\x00"sv},
         {testRemaining{5, 5}, testReadFrom{{"\x00\x00\x00\x00\x00"s}, 5, nullptr}, testRemaining{0, 0}}},
        {makeReg{5, "\x00\x00\x00\x00\x00"sv},
         {testRemaining{5, 5}, testReadFrom{{"\x00\x00\x00\x00\x00" "extra"s}, 5, ErrWriteTooLong},
          testRemaining{0, 0}}},
        {makeReg{5, "abc\x00\x00"sv},
         {testRemaining{5, 5}, testWrite{"abc", 3, nullptr}, testRemaining{2, 2},
          testReadFrom{{"\x00\x00"s}, 2, nullptr}, testRemaining{0, 0}}},
        {makeReg{5, "\x00\x00" "abc"sv},
         {testRemaining{5, 5}, testWrite{"\x00\x00"sv, 2, nullptr}, testRemaining{3, 3}, testWrite{"abc", 3, nullptr},
          testReadFrom{{"z"}, 0, ErrWriteTooLong}, testWrite{"z", 0, ErrWriteTooLong}, testRemaining{0, 0}}},
        {makeSparse{makeReg{5, "abcde"}, S({{2, 3}}), 8},
         {testRemaining{8, 5}, testWrite{"ab\x00\x00\x00" "cde"sv, 8, nullptr}, testWrite{"a", 0, ErrWriteTooLong},
          testRemaining{0, 0}}},
        {makeSparse{makeReg{5, "abcde"}, S({{2, 3}}), 8},
         {testWrite{"ab\x00\x00\x00" "cdez"sv, 8, ErrWriteTooLong}, testRemaining{0, 0}}},
        {makeSparse{makeReg{5, "abcde"}, S({{2, 3}}), 8},
         {testWrite{"ab\x00"sv, 3, nullptr}, testRemaining{5, 3}, testWrite{"\x00\x00" "cde"sv, 5, nullptr},
          testWrite{"a", 0, ErrWriteTooLong}, testRemaining{0, 0}}},
        {makeSparse{makeReg{5, "abcde"}, S({{2, 3}}), 8},
         {testWrite{"ab", 2, nullptr}, testRemaining{6, 3}, testReadFrom{{int64(3), "cde"}, 6, nullptr},
          testRemaining{0, 0}}},
        {makeSparse{makeReg{5, "abcde"}, S({{2, 3}}), 8},
         {testReadFrom{{"ab", int64(3), "cde"}, 8, nullptr}, testRemaining{0, 0}}},
        {makeSparse{makeReg{5, "abcde"}, S({{2, 3}}), 8},
         {testReadFrom{{"ab", int64(3), "cdeX"}, 8, ErrWriteTooLong}, testRemaining{0, 0}}},
        {makeSparse{makeReg{4, "abcd"}, S({{2, 3}}), 8},
         {testReadFrom{{"ab", int64(3), "cd"}, 7, io::ErrUnexpectedEOF}, testRemaining{1, 0}}},
        {makeSparse{makeReg{4, "abcd"}, S({{2, 3}}), 8},
         {testReadFrom{{"ab", int64(3), "cde"}, 7, errMissData}, testRemaining{1, 0}}},
        {makeSparse{makeReg{6, "abcde"}, S({{2, 3}}), 8},
         {testReadFrom{{"ab", int64(3), "cde"}, 8, errUnrefData}, testRemaining{0, 1}}},
        {makeSparse{makeReg{4, "abcd"}, S({{2, 3}}), 8},
         {testWrite{"ab", 2, nullptr}, testRemaining{6, 2}, testWrite{"\x00\x00\x00"sv, 3, nullptr},
          testRemaining{3, 2}, testWrite{"cde", 2, errMissData}, testRemaining{1, 0}}},
        {makeSparse{makeReg{6, "abcde"}, S({{2, 3}}), 8},
         {testWrite{"ab", 2, nullptr}, testRemaining{6, 4}, testWrite{"\x00\x00\x00"sv, 3, nullptr},
          testRemaining{3, 4}, testWrite{"cde", 3, errUnrefData}, testRemaining{0, 1}}},
        {makeSparse{makeReg{3, "abc"}, S({{0, 2}, {5, 2}}), 7},
         {testRemaining{7, 3}, testWrite{"\x00\x00" "abc\x00\x00"sv, 7, nullptr}, testRemaining{0, 0}}},
        {makeSparse{makeReg{3, "abc"}, S({{0, 2}, {5, 2}}), 7},
         {testRemaining{7, 3}, testReadFrom{{int64(2), "abc", int64(1), "\x00"s}, 7, nullptr}, testRemaining{0, 0}}},
        {makeSparse{makeReg{3, ""}, S({{0, 2}, {5, 2}}), 7}, {testWrite{"abcdefg", 0, errWriteHole}}},
        {makeSparse{makeReg{3, "abc"}, S({{0, 2}, {5, 2}}), 7}, {testWrite{"\x00\x00" "abcde"sv, 5, errWriteHole}}},
        {makeSparse{makeReg{3, "abc"}, S({{0, 2}, {5, 2}}), 7},
         {testWrite{"\x00\x00" "abc\x00\x00" "z"sv, 7, ErrWriteTooLong}, testRemaining{0, 0}}},
        {makeSparse{makeReg{3, "abc"}, S({{0, 2}, {5, 2}}), 7},
         {testWrite{"\x00\x00"sv, 2, nullptr}, testRemaining{5, 3}, testWrite{"abc", 3, nullptr}, testRemaining{2, 0},
          testWrite{"\x00\x00"sv, 2, nullptr}, testRemaining{0, 0}}},
        {makeSparse{makeReg{2, "ab"}, S({{0, 2}, {5, 2}}), 7},
         {testWrite{"\x00\x00"sv, 2, nullptr}, testWrite{"abc", 2, errMissData},
          testWrite{"\x00\x00"sv, 0, errMissData}}},
        {makeSparse{makeReg{4, "abc"}, S({{0, 2}, {5, 2}}), 7},
         {testWrite{"\x00\x00"sv, 2, nullptr}, testWrite{"abc", 3, nullptr},
          testWrite{"\x00\x00"sv, 2, errUnrefData}}},
    };

    for (std::size_t i = 0; i < vectors.size(); i++) {
        auto& v = vectors[i];
        std::string_view wantStr;
        auto bb = make_ptr<strings::Builder>();
        auto w = make_ptr<testNonEmptyWriter>(bb);
        ptr<fileWriter> fw;
        if (auto* maker = std::get_if<makeReg>(&v.maker)) {
            fw = make_ptr<regFileWriter>(w, maker->size);
            wantStr = maker->wantStr;
        } else {
            auto& ms = std::get<makeSparse>(v.maker);
            ASSERT_TRUE(validateSparseEntries(ms.sph, ms.size)) << "invalid sparse map: " << fmtSparse(ms.sph);
            auto spd = invertSparseEntries(slice<sparseEntry>::of(ms.sph), ms.size);
            fw = make_ptr<regFileWriter>(w, ms.reg.size);
            fw = make_ptr<sparseFileWriter>(fw, spd, 0);
            wantStr = ms.reg.wantStr;
        }

        for (std::size_t j = 0; j < v.tests.size(); j++) {
            auto& tf = v.tests[j];
            if (auto* t = std::get_if<testWrite>(&tf)) {
                auto [got, err] = fw->Write(as_bytes(t->str));
                if (got != t->wantCnt || err != t->wantErr) {
                    ADD_FAILURE() << "test " << i << "." << j << ", Write(" << strconv::Quote(t->str) << "):\ngot  ("
                                  << got << ", " << err << ")\nwant (" << t->wantCnt << ", " << t->wantErr << ")";
                }
            } else if (auto* t = std::get_if<testReadFrom>(&tf)) {
                auto f = make_ptr<testFile>(t->ops);
                auto [got, err] = fw->ReadFrom(*f);
                if (isTestError(err)) {
                    ADD_FAILURE() << "test " << i << "." << j << ", ReadFrom(): " << err;
                } else if (got != t->wantCnt || err != t->wantErr) {
                    ADD_FAILURE() << "test " << i << "." << j << ", ReadFrom() = (" << got << ", " << err
                                  << "), want (" << t->wantCnt << ", " << t->wantErr << ")";
                }
                if (!f->ops.empty()) {
                    ADD_FAILURE() << "test " << i << "." << j << ", expected " << f->ops.size() << " more operations";
                }
            } else if (auto* t = std::get_if<testRemaining>(&tf)) {
                if (auto got = fw->logicalRemaining(); got != t->wantLCnt) {
                    ADD_FAILURE() << "test " << i << "." << j << ", logicalRemaining() = " << got << ", want "
                                  << t->wantLCnt;
                }
                if (auto got = fw->physicalRemaining(); got != t->wantPCnt) {
                    ADD_FAILURE() << "test " << i << "." << j << ", physicalRemaining() = " << got << ", want "
                                  << t->wantPCnt;
                }
            }
        }

        ASSERT_EQ(bb->String(), wantStr) << "test " << i << ", String() = " << strconv::Quote(bb->String())
                                         << ", want " << strconv::Quote(wantStr);
    }
}

namespace {

slice<byte> bytesOf(std::string_view s) { return slice<byte>::of(as_bytes(s)); }

}  // namespace

TEST(GoTar, WriterAddFS) {
    fstest::MapFS fsys = {
        {"emptyfolder", {.Mode = 0755 | fs::ModeDir}},
        {"file.go", {.Data = bytesOf("hello")}},
        {"subfolder/another.go", {.Data = bytesOf("world")}},
        {"symlink.go", {.Data = bytesOf("file.go"), .Mode = 0777 | fs::ModeSymlink}},
        // Notably missing here is the "subfolder" directory. This makes sure even
        // if we don't have a subfolder directory listed.
    };
    auto buf = make_ptr<bytes::Buffer>();
    auto tw = NewWriter(buf);
    ASSERT_FALSE(tw->AddFS(fsys));
    ASSERT_FALSE(tw->Close());

    // Add subfolder into fsys to match what we'll read from the tar.
    fsys["subfolder"] = fstest::MapFile{.Mode = 0555 | fs::ModeDir};

    // Test that we can get the files back from the archive
    auto tr = NewReader(buf);

    std::vector<std::string> names = {"emptyfolder", "file.go", "subfolder", "subfolder/another.go", "symlink.go"};
    ASSERT_EQ(names.size(), fsys.size());

    std::size_t entriesLeft = fsys.size();
    for (auto& name : names) {
        entriesLeft--;

        auto [entryInfo, lerr] = fsys.Lstat(name);
        ASSERT_FALSE(lerr) << "getting entry info error: " << lerr;
        auto [hdr, err] = tr->Next();
        if (err == io::EOF_) break;  // End of archive
        ASSERT_FALSE(err) << err;

        std::string tmpName = name;
        if (entryInfo->IsDir()) tmpName += "/";
        EXPECT_EQ(hdr.Name, tmpName) << "test fs has filename " << name << "; archive header has " << hdr.Name;

        EXPECT_EQ(entryInfo->Mode(), hdr.FileInfo()->Mode())
            << name << ": test fs has mode " << entryInfo->Mode() << "; archive header has " << hdr.FileInfo()->Mode();

        auto type = entryInfo->Mode().Type();
        if (type == fs::ModeDir) {
            // No additional checks necessary.
        } else if (type == fs::ModeSymlink) {
            std::string_view origtarget = asStringView(fsys[name].Data);
            ASSERT_EQ(hdr.Linkname, origtarget)
                << "test fs has link content " << origtarget << "; archive header " << hdr.Linkname;
        } else {
            auto [data, rerr] = io::ReadAll(*tr);
            ASSERT_FALSE(rerr) << rerr;
            ASSERT_EQ(asStringView(data), asStringView(fsys[name].Data))
                << "test fs has file content " << asStringView(fsys[name].Data) << "; archive header has "
                << asStringView(data);
        }
    }
    ASSERT_EQ(entriesLeft, 0u) << "not all entries are in the archive";
}

TEST(GoTar, WriterAddFSNonRegularFiles) {
    fstest::MapFS fsys = {
        {"device", {.Data = bytesOf("hello"), .Mode = 0755 | fs::ModeDevice}},
        {"symlink", {.Data = bytesOf("world"), .Mode = 0755 | fs::ModeSymlink}},
    };
    auto buf = make_ptr<bytes::Buffer>();
    auto tw = NewWriter(buf);
    ASSERT_TRUE(tw->AddFS(fsys)) << "expected error, got nil";
}

// ---------------------------------------------------------------------------
// strconv_test.go

TEST(GoTar, FitsInBase256) {
    struct vector {
        int64 in;
        int width;
        bool ok;
    };
    std::vector<vector> vectors = {
        {+1, 8, true},
        {0, 8, true},
        {-1, 8, true},
        {int64(1) << 56, 8, false},
        {(int64(1) << 56) - 1, 8, true},
        {-(int64(1) << 56), 8, true},
        {-(int64(1) << 56) - 1, 8, false},
        {121654, 8, true},
        {-9849849, 8, true},
        {maxInt64, 9, true},
        {0, 9, true},
        {minInt64, 9, true},
        {maxInt64, 12, true},
        {0, 12, true},
        {minInt64, 12, true},
    };

    for (auto& v : vectors) {
        bool ok = fitsInBase256(v.width, v.in);
        EXPECT_EQ(ok, v.ok) << "fitsInBase256(" << v.in << ", " << v.width << ")";
    }
}

TEST(GoTar, ParseNumeric) {
    struct vector {
        std::string_view in;
        int64 want;
        bool ok;
    };
    std::vector<vector> vectors = {
        // Test base-256 (binary) encoded values.
        {""sv, 0, true},
        {"\x80"sv, 0, true},
        {"\x80\x00"sv, 0, true},
        {"\x80\x00\x00"sv, 0, true},
        {"\xbf"sv, (1 << 6) - 1, true},
        {"\xbf\xff"sv, (1 << 14) - 1, true},
        {"\xbf\xff\xff"sv, (1 << 22) - 1, true},
        {"\xff"sv, -1, true},
        {"\xff\xff"sv, -1, true},
        {"\xff\xff\xff"sv, -1, true},
        {"\xc0"sv, -1 * (1 << 6), true},
        {"\xc0\x00"sv, -1 * (1 << 14), true},
        {"\xc0\x00\x00"sv, -1 * (1 << 22), true},
        {"\x87\x76\xa2\x22\xeb\x8a\x72\x61"sv, 537795476381659745, true},
        {"\x80\x00\x00\x00\x07\x76\xa2\x22\xeb\x8a\x72\x61"sv, 537795476381659745, true},
        {"\xf7\x76\xa2\x22\xeb\x8a\x72\x61"sv, -615126028225187231, true},
        {"\xff\xff\xff\xff\xf7\x76\xa2\x22\xeb\x8a\x72\x61"sv, -615126028225187231, true},
        {"\x80\x7f\xff\xff\xff\xff\xff\xff\xff"sv, maxInt64, true},
        {"\x80\x80\x00\x00\x00\x00\x00\x00\x00"sv, 0, false},
        {"\xff\x80\x00\x00\x00\x00\x00\x00\x00"sv, minInt64, true},
        {"\xff\x7f\xff\xff\xff\xff\xff\xff\xff"sv, 0, false},
        {"\xf5\xec\xd1\xc7\x7e\x5f\x26\x48\x81\x9f\x8f\x9b"sv, 0, false},

        // Test base-8 (octal) encoded values.
        {"0000000\x00"sv, 0, true},
        {" \x00" "00000\x00"sv, 0, true},
        {" \x00" "00003\x00"sv, 3, true},
        {"00000000227\x00"sv, 0227, true},
        {"032033\x00 "sv, 032033, true},
        {"320330\x00 "sv, 0320330, true},
        {"0000660\x00 "sv, 0660, true},
        {"\x00 0000660\x00 "sv, 0660, true},
        {"0123456789abcdef"sv, 0, false},
        {"0123456789\x00" "abcdef"sv, 0, false},
        {"01234567\x00" "89abcdef"sv, 342391, true},
        {"0123\x7e\x5f\x26" "4123"sv, 0, false},
    };

    for (auto& v : vectors) {
        parser p;
        int64 got = p.parseNumeric(as_bytes(v.in));
        bool ok = !p.err;
        if (ok != v.ok) {
            ADD_FAILURE() << "parseNumeric(" << strconv::Quote(v.in) << "): got parsing "
                          << (v.ok ? "failure, want success" : "success, want failure");
        }
        if (ok && got != v.want) {
            ADD_FAILURE() << "parseNumeric(" << strconv::Quote(v.in) << "): got " << got << ", want " << v.want;
        }
    }
}

TEST(GoTar, FormatNumeric) {
    struct vector {
        int64 in;
        std::string_view want;
        bool ok;
    };
    std::vector<vector> vectors = {
        // Test base-8 (octal) encoded values.
        {0, "0\x00"sv, true},
        {7, "7\x00"sv, true},
        {8, "\x80\x08"sv, true},
        {077, "77\x00"sv, true},
        {0100, "\x80\x00\x40"sv, true},
        {0, "0000000\x00"sv, true},
        {0123, "0000123\x00"sv, true},
        {07654321, "7654321\x00"sv, true},
        {07777777, "7777777\x00"sv, true},
        {010000000, "\x80\x00\x00\x00\x00\x20\x00\x00"sv, true},
        {0, "00000000000\x00"sv, true},
        {000001234567, "00001234567\x00"sv, true},
        {076543210321, "76543210321\x00"sv, true},
        {012345670123, "12345670123\x00"sv, true},
        {077777777777, "77777777777\x00"sv, true},
        {0100000000000, "\x80\x00\x00\x00\x00\x00\x00\x02\x00\x00\x00\x00"sv, true},
        {maxInt64, "777777777777777777777\x00"sv, true},

        // Test base-256 (binary) encoded values.
        {-1, "\xff"sv, true},
        {-1, "\xff\xff"sv, true},
        {-1, "\xff\xff\xff"sv, true},
        {(1 << 0), "0"sv, false},
        {(1 << 8) - 1, "\x80\xff"sv, true},
        {(1 << 8), "0\x00"sv, false},
        {(1 << 16) - 1, "\x80\xff\xff"sv, true},
        {(1 << 16), "00\x00"sv, false},
        {-1 * (1 << 0), "\xff"sv, true},
        {-1 * (1 << 0) - 1, "0"sv, false},
        {-1 * (1 << 8), "\xff\x00"sv, true},
        {-1 * (1 << 8) - 1, "0\x00"sv, false},
        {-1 * (1 << 16), "\xff\x00\x00"sv, true},
        {-1 * (1 << 16) - 1, "00\x00"sv, false},
        {537795476381659745, "0000000\x00"sv, false},
        {537795476381659745, "\x80\x00\x00\x00\x07\x76\xa2\x22\xeb\x8a\x72\x61"sv, true},
        {-615126028225187231, "0000000\x00"sv, false},
        {-615126028225187231, "\xff\xff\xff\xff\xf7\x76\xa2\x22\xeb\x8a\x72\x61"sv, true},
        {maxInt64, "0000000\x00"sv, false},
        {maxInt64, "\x80\x00\x00\x00\x7f\xff\xff\xff\xff\xff\xff\xff"sv, true},
        {minInt64, "0000000\x00"sv, false},
        {minInt64, "\xff\xff\xff\xff\x80\x00\x00\x00\x00\x00\x00\x00"sv, true},
        {maxInt64, "\x80\x7f\xff\xff\xff\xff\xff\xff\xff"sv, true},
        {minInt64, "\xff\x80\x00\x00\x00\x00\x00\x00\x00"sv, true},
    };

    for (auto& v : vectors) {
        formatter f;
        std::vector<byte> got(v.want.size());
        f.formatNumeric(got, v.in);
        bool ok = !f.err;
        if (ok != v.ok) {
            ADD_FAILURE() << "formatNumeric(" << v.in << "): got formatting "
                          << (v.ok ? "failure, want success" : "success, want failure");
        }
        std::string_view g(reinterpret_cast<const char*>(got.data()), got.size());
        if (g != v.want) {
            ADD_FAILURE() << "formatNumeric(" << v.in << "): got " << strconv::Quote(g) << ", want "
                          << strconv::Quote(v.want);
        }
    }
}

TEST(GoTar, FitsInOctal) {
    struct vector {
        int64 input;
        int width;
        bool ok;
    };
    std::vector<vector> vectors = {
        {-1, 1, false},
        {-1, 2, false},
        {-1, 3, false},
        {0, 1, true},
        {0 + 1, 1, false},
        {0, 2, true},
        {07, 2, true},
        {07 + 1, 2, false},
        {0, 4, true},
        {0777, 4, true},
        {0777 + 1, 4, false},
        {0, 8, true},
        {07777777, 8, true},
        {07777777 + 1, 8, false},
        {0, 12, true},
        {077777777777, 12, true},
        {077777777777 + 1, 12, false},
        {maxInt64, 22, true},
        {012345670123, 12, true},
        {01564164, 12, true},
        {-012345670123, 12, false},
        {-01564164, 12, false},
        {-1564164, 30, false},
    };

    for (auto& v : vectors) {
        bool ok = fitsInOctal(v.width, v.input);
        EXPECT_EQ(ok, v.ok) << "checkOctal(" << v.input << ", " << v.width << ")";
    }
}

TEST(GoTar, ParsePAXTime) {
    struct vector {
        std::string_view in;
        time::Time want;
        bool ok;
    };
    std::vector<vector> vectors = {
        {"1350244992.023960108"sv, time::Unix(1350244992, 23960108), true},
        {"1350244992.02396010"sv, time::Unix(1350244992, 23960100), true},
        {"1350244992.0239601089"sv, time::Unix(1350244992, 23960108), true},
        {"1350244992.3"sv, time::Unix(1350244992, 300000000), true},
        {"1350244992"sv, time::Unix(1350244992, 0), true},
        {"-1.000000001"sv, time::Unix(-1, -1 + 0), true},
        {"-1.000001"sv, time::Unix(-1, -1000 + 0), true},
        {"-1.001000"sv, time::Unix(-1, -1000000 + 0), true},
        {"-1"sv, time::Unix(-1, -0 + 0), true},
        {"-1.999000"sv, time::Unix(-1, -1000000000 + 1000000), true},
        {"-1.999999"sv, time::Unix(-1, -1000000000 + 1000), true},
        {"-1.999999999"sv, time::Unix(-1, -1000000000 + 1), true},
        {"0.000000001"sv, time::Unix(0, 1 + 0), true},
        {"0.000001"sv, time::Unix(0, 1000 + 0), true},
        {"0.001000"sv, time::Unix(0, 1000000 + 0), true},
        {"0"sv, time::Unix(0, 0), true},
        {"0.999000"sv, time::Unix(0, 1000000000 - 1000000), true},
        {"0.999999"sv, time::Unix(0, 1000000000 - 1000), true},
        {"0.999999999"sv, time::Unix(0, 1000000000 - 1), true},
        {"1.000000001"sv, time::Unix(+1, +1 - 0), true},
        {"1.000001"sv, time::Unix(+1, +1000 - 0), true},
        {"1.001000"sv, time::Unix(+1, +1000000 - 0), true},
        {"1"sv, time::Unix(+1, +0 - 0), true},
        {"1.999000"sv, time::Unix(+1, +1000000000 - 1000000), true},
        {"1.999999"sv, time::Unix(+1, +1000000000 - 1000), true},
        {"1.999999999"sv, time::Unix(+1, +1000000000 - 1), true},
        {"-1350244992.023960108"sv, time::Unix(-1350244992, -23960108), true},
        {"-1350244992.02396010"sv, time::Unix(-1350244992, -23960100), true},
        {"-1350244992.0239601089"sv, time::Unix(-1350244992, -23960108), true},
        {"-1350244992.3"sv, time::Unix(-1350244992, -300000000), true},
        {"-1350244992"sv, time::Unix(-1350244992, 0), true},
        {""sv, time::Time(), false},
        {"0"sv, time::Unix(0, 0), true},
        {"1."sv, time::Unix(1, 0), true},
        {"0.0"sv, time::Unix(0, 0), true},
        {".5"sv, time::Time(), false},
        {"-1.3"sv, time::Unix(-1, -300000000), true},
        {"-1.0"sv, time::Unix(-1, -0), true},
        {"-0.0"sv, time::Unix(-0, -0), true},
        {"-0.1"sv, time::Unix(-0, -100000000), true},
        {"-0.01"sv, time::Unix(-0, -10000000), true},
        {"-0.99"sv, time::Unix(-0, -990000000), true},
        {"-0.98"sv, time::Unix(-0, -980000000), true},
        {"-1.1"sv, time::Unix(-1, -100000000), true},
        {"-1.01"sv, time::Unix(-1, -10000000), true},
        {"-2.99"sv, time::Unix(-2, -990000000), true},
        {"-5.98"sv, time::Unix(-5, -980000000), true},
        {"-"sv, time::Time(), false},
        {"+"sv, time::Time(), false},
        {"-1.-1"sv, time::Time(), false},
        {"99999999999999999999999999999999999999999999999"sv, time::Time(), false},
        {"0.123456789abcdef"sv, time::Time(), false},
        {"foo"sv, time::Time(), false},
        {"\x00"sv, time::Time(), false},
        {"𝟵𝟴𝟳𝟲𝟱.𝟰𝟯𝟮𝟭𝟬"sv, time::Time(), false},  // Unicode numbers (U+1D7EC to U+1D7F5)
        {"98765﹒43210"sv, time::Time(), false},        // Unicode period (U+FE52)
    };

    for (auto& v : vectors) {
        auto [ts, err] = parsePAXTime(v.in);
        bool ok = !err;
        if (v.ok != ok) {
            ADD_FAILURE() << "parsePAXTime(" << strconv::Quote(v.in) << "): got parsing "
                          << (v.ok ? "failure, want success" : "success, want failure");
        }
        if (ok && !ts.Equal(v.want)) {
            ADD_FAILURE() << "parsePAXTime(" << strconv::Quote(v.in) << "): got (" << ts.Unix() << "s "
                          << ts.Nanosecond() << "ns), want (" << v.want.Unix() << "s " << v.want.Nanosecond()
                          << "ns)";
        }
    }
}

TEST(GoTar, FormatPAXTime) {
    struct vector {
        int64 sec, nsec;
        std::string_view want;
    };
    std::vector<vector> vectors = {
        {1350244992, 0, "1350244992"},
        {1350244992, 300000000, "1350244992.3"},
        {1350244992, 23960100, "1350244992.0239601"},
        {1350244992, 23960108, "1350244992.023960108"},
        {+1, +1000000000 - 1, "1.999999999"},
        {+1, +1000000000 - 1000, "1.999999"},
        {+1, +1000000000 - 1000000, "1.999"},
        {+1, +0 - 0, "1"},
        {+1, +1000000 - 0, "1.001"},
        {+1, +1000 - 0, "1.000001"},
        {+1, +1 - 0, "1.000000001"},
        {0, 1000000000 - 1, "0.999999999"},
        {0, 1000000000 - 1000, "0.999999"},
        {0, 1000000000 - 1000000, "0.999"},
        {0, 0, "0"},
        {0, 1000000 + 0, "0.001"},
        {0, 1000 + 0, "0.000001"},
        {0, 1 + 0, "0.000000001"},
        {-1, -1000000000 + 1, "-1.999999999"},
        {-1, -1000000000 + 1000, "-1.999999"},
        {-1, -1000000000 + 1000000, "-1.999"},
        {-1, -0 + 0, "-1"},
        {-1, -1000000 + 0, "-1.001"},
        {-1, -1000 + 0, "-1.000001"},
        {-1, -1 + 0, "-1.000000001"},
        {-1350244992, 0, "-1350244992"},
        {-1350244992, -300000000, "-1350244992.3"},
        {-1350244992, -23960100, "-1350244992.0239601"},
        {-1350244992, -23960108, "-1350244992.023960108"},
    };

    for (auto& v : vectors) {
        string got = formatPAXTime(time::Unix(v.sec, v.nsec));
        EXPECT_EQ(got, v.want) << "formatPAXTime(" << v.sec << "s, " << v.nsec << "ns)";
    }
}

TEST(GoTar, ParsePAXRecord) {
    string medName = strings::Repeat("CD", 50);
    string longName = strings::Repeat("AB", 100);

    struct vector {
        string in;
        string wantRes;
        string wantKey;
        string wantVal;
        bool ok;
    };
    std::vector<vector> vectors = {
        {"6 k=v\n\n", "\n", "k", "v", true},
        {"19 path=/etc/hosts\n", "", "path", "/etc/hosts", true},
        {string("210 path=") + longName + "\nabc"sv, "abc", "path", longName, true},
        {string("110 path=") + medName + "\n"sv, "", "path", medName, true},
        {"9 foo=ba\n", "", "foo", "ba", true},
        {"11 foo=bar\n\x00"sv, "\x00"sv, "foo", "bar", true},
        {"18 foo=b=\nar=\n==\x00\n"sv, "", "foo", "b=\nar=\n==\x00"sv, true},
        {"27 foo=hello9 foo=ba\nworld\n", "", "foo", "hello9 foo=ba\nworld", true},
        {"27 ☺☻☹=日a本b語ç\nmeow mix", "meow mix", "☺☻☹", "日a本b語ç", true},
        {"17 \x00hello=\x00world\n"sv, "17 \x00hello=\x00world\n"sv, "", "", false},
        {"1 k=1\n", "1 k=1\n", "", "", false},
        {"6 k~1\n", "6 k~1\n", "", "", false},
        {"6_k=1\n", "6_k=1\n", "", "", false},
        {"6 k=1 ", "6 k=1 ", "", "", false},
        {"632 k=1\n", "632 k=1\n", "", "", false},
        {"16 longkeyname=hahaha\n", "16 longkeyname=hahaha\n", "", "", false},
        {"3 somelongkey=\n", "3 somelongkey=\n", "", "", false},
        {"50 tooshort=\n", "50 tooshort=\n", "", "", false},
        {"0000000000000000000000000000000030 mtime=1432668921.098285006\n30 ctime=2147483649.15163319",
         "0000000000000000000000000000000030 mtime=1432668921.098285006\n30 ctime=2147483649.15163319", "mtime",
         "1432668921.098285006", false},
        {"06 k=v\n", "06 k=v\n", "", "", false},
        {"00006 k=v\n", "00006 k=v\n", "", "", false},
        {"000006 k=v\n", "000006 k=v\n", "", "", false},
        {"000000 k=v\n", "000000 k=v\n", "", "", false},
        {"0 k=v\n", "0 k=v\n", "", "", false},
        {"+0000005 x=\n", "+0000005 x=\n", "", "", false},
    };

    for (auto& v : vectors) {
        auto [key, val, res, err] = parsePAXRecord(v.in);
        bool ok = !err;
        if (ok != v.ok) {
            ADD_FAILURE() << "parsePAXRecord(" << strconv::Quote(v.in) << "): got parsing "
                          << (v.ok ? "failure, want success" : "success, want failure");
        }
        if (v.ok && (key != v.wantKey || val != v.wantVal)) {
            ADD_FAILURE() << "parsePAXRecord(" << strconv::Quote(v.in) << "): got (" << strconv::Quote(key) << ": "
                          << strconv::Quote(val) << "), want (" << strconv::Quote(v.wantKey) << ": "
                          << strconv::Quote(v.wantVal) << ")";
        }
        if (res != v.wantRes) {
            ADD_FAILURE() << "parsePAXRecord(" << strconv::Quote(v.in) << "): got residual " << strconv::Quote(res)
                          << ", want residual " << strconv::Quote(v.wantRes);
        }
    }
}

TEST(GoTar, FormatPAXRecord) {
    string medName = strings::Repeat("CD", 50);
    string longName = strings::Repeat("AB", 100);

    struct vector {
        string inKey;
        string inVal;
        string want;
        bool ok;
    };
    std::vector<vector> vectors = {
        {"k", "v", "6 k=v\n", true},
        {"path", "/etc/hosts", "19 path=/etc/hosts\n", true},
        {"path", longName, string("210 path=") + longName + "\n"sv, true},
        {"path", medName, string("110 path=") + medName + "\n"sv, true},
        {"foo", "ba", "9 foo=ba\n", true},
        {"foo", "bar", "11 foo=bar\n", true},
        {"foo", "b=\nar=\n==\x00"sv, "18 foo=b=\nar=\n==\x00\n"sv, true},
        {"foo", "hello9 foo=ba\nworld", "27 foo=hello9 foo=ba\nworld\n", true},
        {"☺☻☹", "日a本b語ç", "27 ☺☻☹=日a本b語ç\n", true},
        {"xhello", "\x00world"sv, "17 xhello=\x00world\n"sv, true},
        {"path", "null\x00"sv, "", false},
        {"null\x00"sv, "value", "", false},
        {string(paxSchilyXattr) + "key"sv, "null\x00"sv, "26 SCHILY.xattr.key=null\x00\n"sv, true},
    };

    for (auto& v : vectors) {
        auto [got, err] = formatPAXRecord(v.inKey, v.inVal);
        bool ok = !err;
        if (ok != v.ok) {
            ADD_FAILURE() << "formatPAXRecord(" << strconv::Quote(v.inKey) << ", " << strconv::Quote(v.inVal)
                          << "): got format " << (v.ok ? "failure, want success" : "success, want failure");
        }
        if (got != v.want) {
            ADD_FAILURE() << "formatPAXRecord(" << strconv::Quote(v.inKey) << ", " << strconv::Quote(v.inVal)
                          << "): got " << strconv::Quote(got) << ", want " << strconv::Quote(v.want);
        }
    }
}
