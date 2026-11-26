// Ported from Go 1.27.3's archive/zip tests (reader_test.go, writer_test.go,
// zip_test.go, zip64_test.go and zip64_sparse_test.go), with Go's test names
// and tables. Go's testdata is in tests/testdata/archive/zip, embedded, and
// written to a temporary directory for the tests that open files; the
// obscured file (.base64) is decoded with encoding/base64 as Go's
// internal/obscuretestdata does. Left out: the benchmarks, the fuzz test and
// the examples. TestWriterComment checks Writer.closed through a second
// Close, as it's private. Go's slow tests (TestOver65kFiles, the Zip64 ones
// that write 4 GiB) run as Go runs them without -short.
#include "archive/zip/internal.hpp"

#include "go_archive_testdata.hpp"
#include "go_os_test_util.hpp"

#include <gopp/archive/zip.hpp>
#include <gopp/bytes.hpp>
#include <gopp/compress/flate.hpp>
#include <gopp/compress/gzip.hpp>
#include <gopp/crypto/rand.hpp>
#include <gopp/encoding/base64.hpp>
#include <gopp/encoding/binary.hpp>
#include <gopp/encoding/hex.hpp>
#include <gopp/fmt.hpp>
#include <gopp/hash/crc32.hpp>
#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/path.hpp>
#include <gopp/slices.hpp>
#include <gopp/strings.hpp>
#include <gopp/sync.hpp>
#include <gopp/testing/fstest.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

using namespace gopp;
using namespace gopp::zip;
using namespace std::literals;
using go_archive_testdata::testdata;

namespace {

std::string str(std::string_view s) { return std::string(s); }

std::string_view view(std::span<const byte> b) { return {reinterpret_cast<const char*>(b.data()), b.size()}; }

slice<byte> bytesOf(std::string_view s) { return slice<byte>::of(as_bytes(s)); }

// The contents of Go's testdata file name ("test.zip"), decoded from base64
// if obscured, as obscuretestdata.DecodeToTempFile does.
slice<byte> readTestdata(std::string_view name, bool obscured = false) {
    auto data = testdata("zip/" + str(name));
    if (obscured) {
        auto [dec, err] = base64::StdEncoding.DecodeString(view(data));
        if (err) panic("bad base64 testdata");
        return dec;
    }
    return data;
}

// Writes Go's testdata file name into dir, decoded if obscured, as Go's
// tests find it under testdata/, and returns its path.
std::string writeTestdata(const os_test::TempDir& dir, std::string_view name, bool obscured = false) {
    std::string p = os_test::join(dir.path(), std::string(path::Base(name)));
    if (os::WriteFile(p, readTestdata(name, obscured), 0644)) panic("write testdata");
    return p;
}

ptr<io::ReaderAt> bytesReader(slice<byte> b) { return bytes::NewReader(std::move(b)); }

std::pair<ptr<Reader>, error> newReaderOf(const slice<byte>& b) { return NewReader(bytesReader(b), int64(b.len())); }

struct discardWriter final : io::Writer {
    std::pair<isize, error> Write(std::span<const byte> p) override { return {isize(p.size()), nullptr}; }
};

// zeros: an endless reader of zeros.
struct zeros final : io::Reader {
    std::pair<isize, error> Read(std::span<byte> p) override {
        std::memset(p.data(), 0, p.size());
        return {isize(p.size()), nullptr};
    }
};

// Go compares Times with ==: the same instant and Location.
bool sameTime(const time::Time& a, const time::Time& b) { return a.Equal(b) && a.Location() == b.Location(); }

std::string fmtNames(const std::vector<std::string>& v) {
    std::string s = "[";
    for (std::size_t i = 0; i < v.size(); i++) s += (i ? " " : "") + str(strconv::Quote(v[i]));
    return s + "]";
}

// A hex dump in the layout of Go's tests: an offset, then bytes in hex.
slice<byte> decodeDump(std::string_view s) {
    std::string hexs;
    for (auto line : strings::Split(s, "\n")) {
        auto fields = strings::Fields(line);
        for (std::size_t i = 1; i < fields.size(); i++) hexs += str(fields[i]);
    }
    auto [b, err] = hex::DecodeString(hexs);
    if (err) panic(str(err.Error()));
    return b;
}

}  // namespace

// ---------------------------------------------------------------------------
// reader_test.go

namespace {

using zipSource = std::function<std::pair<ptr<io::ReaderAt>, int64>()>;

struct ZipTestFile {
    std::string_view Name = {};
    fs::FileMode Mode = {};
    bool NonUTF8 = false;
    time::Time ModTime = {};
    time::Time Modified = {};

    // Information describing expected zip file content.
    // First, reading the entire content should produce the error ContentErr.
    // Second, if ContentErr==nil, the content should match Content.
    // If content is large, an alternative to setting Content is to set File,
    // which names a file in the testdata/ directory containing the
    // uncompressed expected content.
    // If content is very large, an alternative to setting Content or File
    // is to set Size, which will then be checked against the header-reported size
    // but will bypass the decompressing of the actual data.
    // This last option is used for testing very large (multi-GB) compressed files.
    error ContentErr = nullptr;
    std::optional<std::string> Content = std::nullopt;
    std::string_view File = {};
    uint64 Size = 0;
};

struct ZipTest {
    std::string_view Name = {};
    zipSource Source = nullptr;  // if non-nil, used instead of testdata/<Name> file
    std::string_view Comment = {};
    std::optional<std::vector<ZipTestFile>> File = std::nullopt;
    bool Obscured = false;   // needed for Apple notarization (golang.org/issue/34986)
    error Error = nullptr;   // the error that Opening this file should return
};

std::pair<ptr<io::ReaderAt>, int64> messWith(std::string_view fileName, const std::function<void(slice<byte>&)>& corrupter) {
    auto data = slice<byte>::of(std::span<const byte>(readTestdata(fileName)));
    corrupter(data);
    return {bytesReader(data), int64(data.len())};
}

std::pair<ptr<io::ReaderAt>, int64> returnCorruptCRC32Zip() {
    return messWith("go-with-datadesc-sig.zip", [](slice<byte>& b) {
        // Corrupt one of the CRC32s in the data descriptor:
        b[0x2d]++;
    });
}

std::pair<ptr<io::ReaderAt>, int64> returnCorruptNotStreamedZip() {
    return messWith("crc32-not-streamed.zip", [](slice<byte>& b) {
        // Corrupt foo.txt's final crc32 byte, in both
        // the file header and TOC. (0x7e -> 0x7f)
        b[0x11]++;
        b[0x9d]++;
    });
}

// rZipBytes returns the bytes of a recursive zip file, without
// putting it on disk and triggering certain virus scanners.
slice<byte> rZipBytes() {
    return decodeDump(
        "0000000 50 4b 03 04 14 00 00 00 08 00 08 03 64 3c f9 f4\n"
        "0000010 89 64 48 01 00 00 b8 01 00 00 07 00 00 00 72 2f\n"
        "0000020 72 2e 7a 69 70 00 25 00 da ff 50 4b 03 04 14 00\n"
        "0000030 00 00 08 00 08 03 64 3c f9 f4 89 64 48 01 00 00\n"
        "0000040 b8 01 00 00 07 00 00 00 72 2f 72 2e 7a 69 70 00\n"
        "0000050 2f 00 d0 ff 00 25 00 da ff 50 4b 03 04 14 00 00\n"
        "0000060 00 08 00 08 03 64 3c f9 f4 89 64 48 01 00 00 b8\n"
        "0000070 01 00 00 07 00 00 00 72 2f 72 2e 7a 69 70 00 2f\n"
        "0000080 00 d0 ff c2 54 8e 57 39 00 05 00 fa ff c2 54 8e\n"
        "0000090 57 39 00 05 00 fa ff 00 05 00 fa ff 00 14 00 eb\n"
        "00000a0 ff c2 54 8e 57 39 00 05 00 fa ff 00 05 00 fa ff\n"
        "00000b0 00 14 00 eb ff 42 88 21 c4 00 00 14 00 eb ff 42\n"
        "00000c0 88 21 c4 00 00 14 00 eb ff 42 88 21 c4 00 00 14\n"
        "00000d0 00 eb ff 42 88 21 c4 00 00 14 00 eb ff 42 88 21\n"
        "00000e0 c4 00 00 00 00 ff ff 00 00 00 ff ff 00 34 00 cb\n"
        "00000f0 ff 42 88 21 c4 00 00 00 00 ff ff 00 00 00 ff ff\n"
        "0000100 00 34 00 cb ff 42 e8 21 5e 0f 00 00 00 ff ff 0a\n"
        "0000110 f0 66 64 12 61 c0 15 dc e8 a0 48 bf 48 af 2a b3\n"
        "0000120 20 c0 9b 95 0d c4 67 04 42 53 06 06 06 40 00 06\n"
        "0000130 00 f9 ff 6d 01 00 00 00 00 42 e8 21 5e 0f 00 00\n"
        "0000140 00 ff ff 0a f0 66 64 12 61 c0 15 dc e8 a0 48 bf\n"
        "0000150 48 af 2a b3 20 c0 9b 95 0d c4 67 04 42 53 06 06\n"
        "0000160 06 40 00 06 00 f9 ff 6d 01 00 00 00 00 50 4b 01\n"
        "0000170 02 14 00 14 00 00 00 08 00 08 03 64 3c f9 f4 89\n"
        "0000180 64 48 01 00 00 b8 01 00 00 07 00 00 00 00 00 00\n"
        "0000190 00 00 00 00 00 00 00 00 00 00 00 72 2f 72 2e 7a\n"
        "00001a0 69 70 50 4b 05 06 00 00 00 00 01 00 01 00 35 00\n"
        "00001b0 00 00 6d 01 00 00 00 00\n");
}

std::string rZipString() { return str(view(rZipBytes())); }

std::pair<ptr<io::ReaderAt>, int64> returnRecursiveZip() {
    auto b = rZipBytes();
    return {bytesReader(b), int64(b.len())};
}

// biggestZipBytes returns the bytes of a zip file biggest.zip
// that contains a zip file bigger.zip that contains a zip file
// big.zip that contains big.file, which contains 2³²-1 zeros.
// The big.zip file is interesting because it has no zip64 header,
// much like the innermost zip files in the well-known 42.zip.
//
// (Go's comment has the program that made it.) It's here in hex for the
// same reason as rZipBytes above: to avoid problems with on-disk virus
// scanners or other zip processors.
slice<byte> biggestZipBytes() {
    return decodeDump(
        "0000000 50 4b 03 04 14 00 08 00 08 00 00 00 00 00 00 00\n"
        "0000010 00 00 00 00 00 00 00 00 00 00 0a 00 00 00 62 69\n"
        "0000020 67 67 65 72 2e 7a 69 70 ec dc 6b 4c 53 67 18 07\n"
        "0000030 f0 16 c5 ca 65 2e cb b8 94 20 61 1f 44 33 c7 cd\n"
        "0000040 c0 86 4a b5 c0 62 8a 61 05 c6 cd 91 b2 54 8c 1b\n"
        "0000050 63 8b 03 9c 1b 95 52 5a e3 a0 19 6c b2 05 59 44\n"
        "0000060 64 9d 73 83 71 11 46 61 14 b9 1d 14 09 4a c3 60\n"
        "0000070 2e 4c 6e a5 60 45 02 62 81 95 b6 94 9e 9e 77 e7\n"
        "0000080 d0 43 b6 f8 71 df 96 3c e7 a4 69 ce bf cf e9 79\n"
        "0000090 ce ef 79 3f bf f1 31 db b6 bb 31 76 92 e7 f3 07\n"
        "00000a0 8b fc 9c ca cc 08 cc cb cc 5e d2 1c 88 d9 7e bb\n"
        "00000b0 4f bb 3a 3f 75 f1 5d 7f 8f c2 68 67 77 8f 25 ff\n"
        "00000c0 84 e2 93 2d ef a4 95 3d 71 4e 2c b9 b0 87 c3 be\n"
        "00000d0 3d f8 a7 60 24 61 c5 ef ae 9e c8 6c 6d 4e 69 c8\n"
        "00000e0 67 65 34 f8 37 76 2d 76 5c 54 f3 95 65 49 c7 0f\n"
        "00000f0 18 71 4b 7e 5b 6a d1 79 47 61 41 b0 4e 2a 74 45\n"
        "0000100 43 58 12 b2 5a a5 c6 7d 68 55 88 d4 98 75 18 6d\n"
        "0000110 08 d1 1f 8f 5a 9e 96 ee 45 cf a4 84 4e 4b e8 50\n"
        "0000120 a7 13 d9 06 de 52 81 97 36 b2 d7 b8 fc 2b 5f 55\n"
        "0000130 23 1f 32 59 cf 30 27 fb e2 8a b9 de 45 dd 63 9c\n"
        "0000140 4b b5 8b 96 4c 7a 62 62 cc a1 a7 cf fa f1 fe dd\n"
        "0000150 54 62 11 bf 36 78 b3 c7 b1 b5 f2 61 4d 4e dd 66\n"
        "0000160 32 2e e6 70 34 5f f4 c9 e6 6c 43 6f da 6b c6 c3\n"
        "0000170 09 2c ce 09 57 7f d2 7e b4 23 ba 7c 1b 99 bc 22\n"
        "0000180 3e f1 de 91 2f e3 9c 1b 82 cc c2 84 39 aa e6 de\n"
        "0000190 b4 69 fc cc cb 72 a6 61 45 f0 d3 1d 26 19 7c 8d\n"
        "00001a0 29 c8 66 02 be 77 6a f9 3d 34 79 17 19 c8 96 24\n"
        "00001b0 a3 ac e4 dd 3b 1a 8e c6 fe 96 38 6b bf 67 5a 23\n"
        "00001c0 f4 16 f4 e6 8a b4 fc c2 cd bf 95 66 1d bb 35 aa\n"
        "00001d0 92 7d 66 d8 08 8d a5 1f 54 2a af 09 cf 61 ff d2\n"
        "00001e0 85 9d 8f b6 d7 88 07 4a 86 03 db 64 f3 d9 92 73\n"
        "00001f0 df ec a7 fc 23 4c 8d 83 79 63 2a d9 fd 8d b3 c8\n"
        "0000200 8f 7e d4 19 85 e6 8d 1c 76 f0 8b 58 32 fd 9a d6\n"
        "0000210 85 e2 48 ad c3 d5 60 6f 7e 22 dd ef 09 49 7c 7f\n"
        "0000220 3a 45 c3 71 b7 df f3 4c 63 fb b5 d9 31 5f 6e d6\n"
        "0000230 24 1d a4 4a fe 32 a7 5c 16 48 5c 3e 08 6b 8a d3\n"
        "0000240 25 1d a2 12 a5 59 24 ea 20 5f 52 6d ad 94 db 6b\n"
        "0000250 94 b9 5d eb 4b a7 5c 44 bb 1e f2 3c 6b cf 52 c9\n"
        "0000260 e9 e5 ba 06 b9 c4 e5 0a d0 00 0d d0 00 0d d0 00\n"
        "0000270 0d d0 00 0d d0 00 0d d0 00 0d d0 00 0d d0 00 0d\n"
        "0000280 d0 00 0d d0 00 0d d0 00 0d d0 00 0d d0 00 0d d0\n"
        "0000290 00 0d d0 00 0d d0 00 0d d0 00 0d d0 00 0d d0 00\n"
        "00002a0 0d d0 00 cd ff 9e 46 86 fa a7 7d 3a 43 d7 8e 10\n"
        "00002b0 52 e9 be e6 6e cf eb 9e 85 4d 65 ce cc 30 c1 44\n"
        "00002c0 c0 4e af bc 9c 6c 4b a0 d7 54 ff 1d d5 5c 89 fb\n"
        "00002d0 b5 34 7e c4 c2 9e f5 a0 f6 5b 7e 6e ca 73 c7 ef\n"
        "00002e0 5d be de f9 e8 81 eb a5 0a a5 63 54 2c d7 1c d1\n"
        "00002f0 89 17 85 f8 16 94 f2 8a b2 a3 f5 b6 6d df 75 cd\n"
        "0000300 90 dd 64 bd 5d 55 4e f2 55 19 1b b7 cc ef 1b ea\n"
        "0000310 2e 05 9c f4 aa 1e a8 cd a6 82 c7 59 0f 5e 9d e0\n"
        "0000320 bb fc 6c d6 99 23 eb 36 ad c6 c5 e1 d8 e1 e2 3e\n"
        "0000330 d9 90 5a f7 91 5d 6f bc 33 6d 98 47 d2 7c 2e 2f\n"
        "0000340 99 a4 25 72 85 49 2c be 0b 5b af 8f e5 6e 81 a6\n"
        "0000350 a3 5a 6f 39 53 3a ab 7a 8b 1e 26 f7 46 6c 7d 26\n"
        "0000360 53 b3 22 31 94 d3 83 f2 18 4d f5 92 33 27 53 97\n"
        "0000370 0f d3 e6 55 9c a6 c5 31 87 6f d3 f3 ae 39 6f 56\n"
        "0000380 10 7b ab 7e d0 b4 ca f2 b8 05 be 3f 0e 6e 5a 75\n"
        "0000390 ab 0c f5 37 0e ba 8e 75 71 7a aa ed 7a dd 6a 63\n"
        "00003a0 be 9b a0 97 27 6a 6f e7 d3 8b c4 7c ec d3 91 56\n"
        "00003b0 d9 ac 5e bf 16 42 2f 00 1f 93 a2 23 87 bd e2 59\n"
        "00003c0 a0 de 1a 66 c8 62 eb 55 8f 91 17 b4 61 42 7a 50\n"
        "00003d0 40 03 34 40 03 34 40 03 34 40 03 34 40 03 34 40\n"
        "00003e0 03 34 40 03 34 40 03 34 40 03 34 40 03 34 40 03\n"
        "00003f0 34 40 03 34 40 03 34 ff 85 86 90 8b ea 67 90 0d\n"
        "0000400 e1 42 1b d2 61 d6 79 ec fd 3e 44 28 a4 51 6c 5c\n"
        "0000410 fc d2 72 ca ba 82 18 46 16 61 cd 93 a9 0f d1 24\n"
        "0000420 17 99 e2 2c 71 16 84 0c c8 7a 13 0f 9a 5e c5 f0\n"
        "0000430 79 64 e2 12 4d c8 82 a1 81 19 2d aa 44 6d 87 54\n"
        "0000440 84 71 c1 f6 d4 ca 25 8c 77 b9 08 c7 c8 5e 10 8a\n"
        "0000450 8f 61 ed 8c ba 30 1f 79 9a c7 60 34 2b b9 8c f8\n"
        "0000460 18 a6 83 1b e3 9f ad 79 fe fd 1b 8b f1 fc 41 6f\n"
        "0000470 d4 13 1f e3 b8 83 ba 64 92 e7 eb e4 77 05 8f ba\n"
        "0000480 fa 3b 00 00 ff ff 50 4b 07 08 a6 18 b1 91 5e 04\n"
        "0000490 00 00 e4 47 00 00 50 4b 01 02 14 00 14 00 08 00\n"
        "00004a0 08 00 00 00 00 00 a6 18 b1 91 5e 04 00 00 e4 47\n"
        "00004b0 00 00 0a 00 00 00 00 00 00 00 00 00 00 00 00 00\n"
        "00004c0 00 00 00 00 62 69 67 67 65 72 2e 7a 69 70 50 4b\n"
        "00004d0 05 06 00 00 00 00 01 00 01 00 38 00 00 00 96 04\n"
        "00004e0 00 00 00 00\n");
}

std::pair<ptr<io::ReaderAt>, int64> returnBigZipBytes() {
    auto b = biggestZipBytes();
    for (int i = 0; i < 2; i++) {
        auto [r, err] = newReaderOf(b);
        if (err) panic(str(err.Error()));
        auto [f, oerr] = r->File[0]->Open();
        if (oerr) panic(str(oerr.Error()));
        auto [data, rerr] = io::ReadAll(*f);
        if (rerr) panic(str(rerr.Error()));
        b = data;
    }
    return {bytesReader(b), int64(b.len())};
}

std::vector<ZipTest> tests() {
    return
{
    {.Name = "test.zip"sv, .Comment = "This is a zipfile comment."sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 12, 12, 1, 0, timeZone(10 * time::Hour)), .Content = std::string("This is a test text file.\n"sv)}, {.Name = "gophercolor16x16.png"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 15, 52, 58, 0, timeZone(10 * time::Hour)), .File = "gophercolor16x16.png"sv}}},
    {.Name = "test-trailing-junk.zip"sv, .Comment = "This is a zipfile comment."sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 12, 12, 1, 0, timeZone(10 * time::Hour)), .Content = std::string("This is a test text file.\n"sv)}, {.Name = "gophercolor16x16.png"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 15, 52, 58, 0, timeZone(10 * time::Hour)), .File = "gophercolor16x16.png"sv}}},
    {.Name = "test-prefix.zip"sv, .Comment = "This is a zipfile comment."sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 12, 12, 1, 0, timeZone(10 * time::Hour)), .Content = std::string("This is a test text file.\n"sv)}, {.Name = "gophercolor16x16.png"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 15, 52, 58, 0, timeZone(10 * time::Hour)), .File = "gophercolor16x16.png"sv}}},
    {.Name = "test-baddirsz.zip"sv, .Comment = "This is a zipfile comment."sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 12, 12, 1, 0, timeZone(10 * time::Hour)), .Content = std::string("This is a test text file.\n"sv)}, {.Name = "gophercolor16x16.png"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 15, 52, 58, 0, timeZone(10 * time::Hour)), .File = "gophercolor16x16.png"sv}}},
    {.Name = "test-badbase.zip"sv, .Comment = "This is a zipfile comment."sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 12, 12, 1, 0, timeZone(10 * time::Hour)), .Content = std::string("This is a test text file.\n"sv)}, {.Name = "gophercolor16x16.png"sv, .Mode = 0644, .Modified = time::Date(2010, time::Month(9), 5, 15, 52, 58, 0, timeZone(10 * time::Hour)), .File = "gophercolor16x16.png"sv}}},
    {.Name = "r.zip"sv, .Source = returnRecursiveZip, .File = std::vector<ZipTestFile>{{.Name = "r/r.zip"sv, .Mode = 0666, .Modified = time::Date(2010, time::Month(3), 4, 0, 24, 16, 0, time::UTC), .Content = rZipString()}}},
    {.Name = "symlink.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "symlink"sv, .Mode = 0777 | fs::ModeSymlink, .Modified = time::Date(2012, time::Month(2), 3, 19, 56, 48, 0, timeZone(-2 * time::Hour)), .Content = std::string("../target"sv)}}},
    {.Name = "readme.zip"sv},
    {.Name = "readme.notzip"sv, .Error = ErrFormat},
    {.Name = "dd.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "filename"sv, .Mode = 0666, .Modified = time::Date(2011, time::Month(2), 2, 13, 6, 20, 0, time::UTC), .Content = std::string("This is a test textfile.\n"sv)}}},
    {.Name = "winxp.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "hello"sv, .Mode = 0666, .Modified = time::Date(2011, time::Month(12), 8, 10, 4, 24, 0, time::UTC), .Content = std::string("world \r\n"sv)}, {.Name = "dir/bar"sv, .Mode = 0666, .Modified = time::Date(2011, time::Month(12), 8, 10, 4, 50, 0, time::UTC), .Content = std::string("foo \r\n"sv)}, {.Name = "dir/empty/"sv, .Mode = fs::ModeDir | 0777, .Modified = time::Date(2011, time::Month(12), 8, 10, 8, 6, 0, time::UTC), .Content = ""s}, {.Name = "readonly"sv, .Mode = 0444, .Modified = time::Date(2011, time::Month(12), 8, 10, 6, 8, 0, time::UTC), .Content = std::string("important \r\n"sv)}}},
    {.Name = "unix.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "hello"sv, .Mode = 0666, .Modified = time::Date(2011, time::Month(12), 8, 10, 4, 24, 0, timeZone(time::Duration(0))), .Content = std::string("world \r\n"sv)}, {.Name = "dir/bar"sv, .Mode = 0666, .Modified = time::Date(2011, time::Month(12), 8, 10, 4, 50, 0, timeZone(time::Duration(0))), .Content = std::string("foo \r\n"sv)}, {.Name = "dir/empty/"sv, .Mode = fs::ModeDir | 0777, .Modified = time::Date(2011, time::Month(12), 8, 10, 8, 6, 0, timeZone(time::Duration(0))), .Content = ""s}, {.Name = "readonly"sv, .Mode = 0444, .Modified = time::Date(2011, time::Month(12), 8, 10, 6, 8, 0, timeZone(time::Duration(0))), .Content = std::string("important \r\n"sv)}}},
    {.Name = "go-no-datadesc-sig.zip.base64"sv, .File = std::vector<ZipTestFile>{{.Name = "foo.txt"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(3), 8, 16, 59, 10, 0, timeZone(-8 * time::Hour)), .Content = std::string("foo\n"sv)}, {.Name = "bar.txt"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(3), 8, 16, 59, 12, 0, timeZone(-8 * time::Hour)), .Content = std::string("bar\n"sv)}}, .Obscured = true},
    {.Name = "go-with-datadesc-sig.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "foo.txt"sv, .Mode = 0666, .Modified = time::Date(1979, time::Month(11), 30, 0, 0, 0, 0, time::UTC), .Content = std::string("foo\n"sv)}, {.Name = "bar.txt"sv, .Mode = 0666, .Modified = time::Date(1979, time::Month(11), 30, 0, 0, 0, 0, time::UTC), .Content = std::string("bar\n"sv)}}},
    {.Name = "Bad-CRC32-in-data-descriptor"sv, .Source = returnCorruptCRC32Zip, .File = std::vector<ZipTestFile>{{.Name = "foo.txt"sv, .Mode = 0666, .Modified = time::Date(1979, time::Month(11), 30, 0, 0, 0, 0, time::UTC), .ContentErr = ErrChecksum, .Content = std::string("foo\n"sv)}, {.Name = "bar.txt"sv, .Mode = 0666, .Modified = time::Date(1979, time::Month(11), 30, 0, 0, 0, 0, time::UTC), .Content = std::string("bar\n"sv)}}},
    {.Name = "crc32-not-streamed.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "foo.txt"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(3), 8, 16, 59, 10, 0, timeZone(-8 * time::Hour)), .Content = std::string("foo\n"sv)}, {.Name = "bar.txt"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(3), 8, 16, 59, 12, 0, timeZone(-8 * time::Hour)), .Content = std::string("bar\n"sv)}}},
    {.Name = "crc32-not-streamed.zip"sv, .Source = returnCorruptNotStreamedZip, .File = std::vector<ZipTestFile>{{.Name = "foo.txt"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(3), 8, 16, 59, 10, 0, timeZone(-8 * time::Hour)), .ContentErr = ErrChecksum, .Content = std::string("foo\n"sv)}, {.Name = "bar.txt"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(3), 8, 16, 59, 12, 0, timeZone(-8 * time::Hour)), .Content = std::string("bar\n"sv)}}},
    {.Name = "zip64.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "README"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(8), 10, 14, 33, 32, 0, time::UTC), .Content = std::string("This small file is in ZIP64 format.\n"sv)}}},
    {.Name = "zip64-2.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "README"sv, .Mode = 0644, .Modified = time::Date(2012, time::Month(8), 10, 14, 33, 32, 0, timeZone(-4 * time::Hour)), .Content = std::string("This small file is in ZIP64 format.\n"sv)}}},
    {.Name = "big.zip"sv, .Source = returnBigZipBytes, .File = std::vector<ZipTestFile>{{.Name = "big.file"sv, .Mode = 0666, .Modified = time::Date(1979, time::Month(11), 30, 0, 0, 0, 0, time::UTC), .Content = std::nullopt, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "utf8-7zip.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "世界"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(11), 6, 13, 9, 27, 867862500, timeZone(-8 * time::Hour)), .Content = ""s}}},
    {.Name = "utf8-infozip.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "世界"sv, .Mode = 0644, .NonUTF8 = true, .Modified = time::Date(2017, time::Month(11), 6, 13, 9, 27, 0, timeZone(-8 * time::Hour)), .Content = ""s}}},
    {.Name = "utf8-osx.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "世界"sv, .Mode = 0644, .NonUTF8 = true, .Modified = time::Date(2017, time::Month(11), 6, 13, 9, 27, 0, timeZone(-8 * time::Hour)), .Content = ""s}}},
    {.Name = "utf8-winrar.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "世界"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(11), 6, 13, 9, 27, 867862500, timeZone(-8 * time::Hour)), .Content = ""s}}},
    {.Name = "utf8-winzip.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "世界"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(11), 6, 13, 9, 27, 867000000, timeZone(-8 * time::Hour)), .Content = ""s}}},
    {.Name = "time-7zip.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 57, 244817900, timeZone(-7 * time::Hour)), .Content = ""s, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "time-infozip.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0644, .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 57, 0, timeZone(-7 * time::Hour)), .Content = ""s, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "time-osx.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0644, .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 57, 0, timeZone(-7 * time::Hour)), .Content = ""s, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "time-win7.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 58, 0, time::UTC), .Content = ""s, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "time-winrar.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 57, 244817900, timeZone(-7 * time::Hour)), .Content = ""s, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "time-winzip.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 57, 244000000, timeZone(-7 * time::Hour)), .Content = ""s, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "time-go.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "test.txt"sv, .Mode = 0666, .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 57, 0, timeZone(-7 * time::Hour)), .Content = ""s, .Size = (uint64(1) << 32) - 1}}},
    {.Name = "time-22738.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "file"sv, .Mode = 0666, .ModTime = time::Date(1999, time::Month(12), 31, 19, 0, 0, 0, time::UTC), .Modified = time::Date(1999, time::Month(12), 31, 19, 0, 0, 0, timeZone(-5 * time::Hour)), .Content = ""s}}},
    {.Name = "dupdir.zip"sv, .File = std::vector<ZipTestFile>{{.Name = "a/"sv, .Mode = fs::ModeDir | 0666, .Modified = time::Date(2021, time::Month(12), 29, 0, 0, 0, 0, timeZone(time::Duration(0))), .Content = ""s}, {.Name = "a/b"sv, .Mode = 0666, .Modified = time::Date(2021, time::Month(12), 29, 0, 0, 0, 0, timeZone(time::Duration(0))), .Content = ""s}, {.Name = "a/b/"sv, .Mode = fs::ModeDir | 0666, .Modified = time::Date(2021, time::Month(12), 29, 0, 0, 0, 0, timeZone(time::Duration(0))), .Content = ""s}, {.Name = "a/b/c"sv, .Mode = 0666, .Modified = time::Date(2021, time::Month(12), 29, 0, 0, 0, 0, timeZone(time::Duration(0))), .Content = ""s}}},
    {.Name = "comment-truncated.zip"sv, .Error = ErrFormat}};
}

bool equalTimeAndZone(const time::Time& t1, const time::Time& t2) {
    auto [name1, offset1] = t1.Zone();
    auto [name2, offset2] = t2.Zone();
    return t1.Equal(t2) && name1 == name2 && offset1 == offset2;
}

void testFileMode(const File& f, fs::FileMode want) {
    auto mode = f.Mode();
    if (want == fs::FileMode(0)) {
        ADD_FAILURE() << f.Name << " mode: got " << mode.String() << ", want none";
    } else if (mode != want) {
        ADD_FAILURE() << f.Name << " mode: want " << want.String() << ", got " << mode.String();
    }
}

void readTestFile(const ZipTest& zt, const ZipTestFile& ft, const File& f, const slice<byte>& raw) {
    (void)zt;
    if (f.Name != ft.Name) ADD_FAILURE() << "name=" << strconv::Quote(f.Name) << ", want " << strconv::Quote(ft.Name);
    if (!ft.Modified.IsZero() && !equalTimeAndZone(f.Modified, ft.Modified)) {
        ADD_FAILURE() << f.Name << ": Modified=" << f.Modified.String() << ", want " << ft.Modified.String();
    }
    if (!ft.ModTime.IsZero() && !equalTimeAndZone(f.ModTime(), ft.ModTime)) {
        ADD_FAILURE() << f.Name << ": ModTime=" << f.ModTime().String() << ", want " << ft.ModTime.String();
    }

    testFileMode(f, ft.Mode);

    uint64 size = uint64(f.UncompressedSize);
    if (size == uint32max) {
        size = f.UncompressedSize64;
    } else if (size != f.UncompressedSize64) {
        ADD_FAILURE() << f.Name << ": UncompressedSize=" << size << " does not match UncompressedSize64="
                      << f.UncompressedSize64;
    }

    // Check that OpenRaw returns the correct byte segment
    auto [rw, err] = f.OpenRaw();
    if (err) {
        ADD_FAILURE() << f.Name << ": OpenRaw error=" << err;
        return;
    }
    auto [start, derr] = f.DataOffset();
    if (derr) {
        ADD_FAILURE() << f.Name << ": DataOffset error=" << derr;
        return;
    }
    auto [got, rerr] = io::ReadAll(*rw);
    if (rerr) {
        ADD_FAILURE() << f.Name << ": OpenRaw ReadAll error=" << rerr;
        return;
    }
    uint64 end = uint64(start) + f.CompressedSize64;
    auto want = raw.Sub(std::size_t(start), std::size_t(end));
    if (!bytes::Equal(got, want)) {
        ADD_FAILURE() << f.Name << ": OpenRaw returned unexpected bytes";
        return;
    }

    auto [r, oerr] = f.Open();
    if (oerr) {
        ADD_FAILURE() << oerr;
        return;
    }

    // For very large files, just check that the size is correct.
    // The content is expected to be all zeros.
    // Don't bother uncompressing: too big.
    if (!ft.Content && ft.File.empty() && ft.Size > 0) {
        if (size != ft.Size) ADD_FAILURE() << ft.Name << ": uncompressed size " << size << ", want " << ft.Size;
        r->Close();
        return;
    }

    bytes::Buffer b;
    auto [_, cerr] = io::Copy(b, *r);
    if (cerr != ft.ContentErr) ADD_FAILURE() << "copying contents: " << cerr << " (want " << ft.ContentErr << ")";
    if (cerr) return;
    r->Close();

    if (auto g = uint64(b.Len()); g != size) {
        ADD_FAILURE() << f.Name << ": read " << g << " bytes but f.UncompressedSize == " << size;
    }

    std::string c;
    if (ft.Content) {
        c = *ft.Content;
    } else {
        c = str(view(readTestdata(ft.File)));
    }

    if (std::size_t(b.Len()) != c.size()) {
        ADD_FAILURE() << f.Name << ": len=" << b.Len() << ", want " << c.size();
        return;
    }

    auto bb = b.Bytes();
    for (std::size_t i = 0; i < bb.len(); i++) {
        if (char(bb[i]) != c[i]) {
            ADD_FAILURE() << f.Name << ": content[" << i << "]=" << int(bb[i]) << " want " << int(byte(c[i]));
            return;
        }
    }
}

void readTestZip(const ZipTest& zt) {
    ptr<Reader> z;
    error err;
    slice<byte> raw;
    os_test::TempDir dir;
    ptr<ReadCloser> rc;
    if (zt.Source) {
        auto [rat, size] = zt.Source();
        std::tie(z, err) = NewReader(rat, size);
        raw = slice<byte>::make(std::size_t(size));
        if (auto [_, rerr] = rat->ReadAt(raw, 0); rerr) {
            ADD_FAILURE() << "ReadAt error=" << rerr;
            return;
        }
    } else {
        std::string p = writeTestdata(dir, zt.Name, zt.Obscured);
        std::tie(rc, err) = OpenReader(p);
        if (!err) z = rc;
        auto [data, err2] = os::ReadFile(p);
        if (err2) {
            ADD_FAILURE() << "ReadFile(" << p << ") error=" << err2;
            return;
        }
        raw = data;
    }
    struct closer {
        ptr<ReadCloser>& rc;
        ~closer() {
            if (rc) rc->Close();
        }
    } closeRC{rc};
    if (err != zt.Error) {
        ADD_FAILURE() << "error=" << err << ", want " << zt.Error;
        return;
    }

    // bail if file is not zip
    if (err == ErrFormat) return;

    // bail here if no Files expected to be tested
    // (there may actually be files in the zip, but we don't care)
    if (!zt.File) return;
    auto& files = *zt.File;

    if (z->Comment != zt.Comment) {
        ADD_FAILURE() << "comment=" << strconv::Quote(z->Comment) << ", want " << strconv::Quote(zt.Comment);
    }
    ASSERT_EQ(z->File.size(), files.size()) << "file count";

    // test read of each file
    for (std::size_t i = 0; i < files.size(); i++) readTestFile(zt, files[i], *z->File[i], raw);
    if (::testing::Test::HasFailure()) return;

    // test simultaneous reads
    sync::WaitGroup wg;
    for (int i = 0; i < 5; i++) {
        for (std::size_t j = 0; j < files.size(); j++) {
            wg.Add(1);
            go([&, j] {
                readTestFile(zt, files[j], *z->File[j], raw);
                wg.Done();
            });
        }
    }
    wg.Wait();
}

}  // namespace

TEST(GoZip, Reader) {
    for (auto& zt : tests()) {
        SCOPED_TRACE(str(zt.Name));
        readTestZip(zt);
    }
}

TEST(GoZip, InvalidFiles) {
    constexpr int64 size = 1024 * 70;  // 70kb
    auto b = slice<byte>::make(size);

    // zeroes
    auto [_, err] = NewReader(bytesReader(b), size);
    EXPECT_EQ(err, ErrFormat) << "zeroes: error=" << err;

    // repeated directoryEndSignatures
    byte sig[4];
    binary::LittleEndian.PutUint32(sig, directoryEndSignature);
    for (int64 i = 0; i < size - 4; i += 4) std::memcpy(&b[std::size_t(i)], sig, 4);
    std::tie(_, err) = NewReader(bytesReader(b), size);
    EXPECT_EQ(err, ErrFormat) << "sigs: error=" << err;

    // negative size
    std::tie(_, err) = NewReader(bytesReader(bytesOf("foobar")), -1);
    EXPECT_TRUE(err) << "archive/zip.NewReader: expected error when negative size is passed";
}

TEST(GoZip, Issue8186) {
    // Directory headers & data found in the TOC of a JAR file.
    std::vector<std::string_view> dirEnts = {
        "PK\x01\x02\n\x00\n\x00\x00\b\x00\x00" "4\x9d" "3?\xaa\x1b\x06\xf0\x81\x02\x00\x00\x81\x02\x00\x00-\x00\x05\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00res/drawable-xhdpi-v4/ic_actionbar_accept.png\xfe\xca\x00\x00\x00"sv,
        "PK\x01\x02\n\x00\n\x00\x00\b\x00\x00" "4\x9d" "3?\x90K\x89\xc7t\n\x00\x00t\n\x00\x00\x0e\x00\x03\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xd1\x02\x00\x00resources.arsc\x00\x00\x00"sv,
        "PK\x01\x02\x14\x00\x14\x00\b\b\b\x00" "4\x9d" "3?\xff$\x18\xed" "3\x03\x00\x00\xb4\b\x00\x00\x13\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00t\r\x00\x00" "AndroidManifest.xml"sv,
        "PK\x01\x02\x14\x00\x14\x00\b\b\b\x00" "4\x9d" "3?\x14\xc5K\xab\x19" "2\x02\x00\xc8\xcd\x04\x00\v\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xe8\x10\x00\x00" "classes.dex"sv,
        "PK\x01\x02\x14\x00\x14\x00\b\b\b\x00" "4\x9d" "3?E\x96\nD\xac\x01\x00\x00P\x03\x00\x00&\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00:C\x02\x00res/layout/actionbar_set_wallpaper.xml"sv,
        "PK\x01\x02\x14\x00\x14\x00\b\b\b\x00" "4\x9d" "3?Ļ\x14\xe3\xd8\x01\x00\x00\xd8\x03\x00\x00 \x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00:E\x02\x00res/layout/wallpaper_cropper.xml"sv,
        "PK\x01\x02\x14\x00\x14\x00\b\b\b\x00" "4\x9d" "3?}\xc1\x15\x9eZ\x01\x00\x00!\x02\x00\x00\x14\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00`G\x02\x00META-INF/MANIFEST.MF"sv,
        "PK\x01\x02\x14\x00\x14\x00\b\b\b\x00" "4\x9d" "3?\xe6\x98Ьo\x01\x00\x00\x84\x02\x00\x00\x10\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xfcH\x02\x00META-INF/CERT.SF"sv,
        "PK\x01\x02\x14\x00\x14\x00\b\b\b\x00" "4\x9d" "3?\xbfP\x96" "b\x86\x04\x00\x00\xb2\x06\x00\x00\x11\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\xa9J\x02\x00META-INF/CERT.RSA"sv,
    };
    for (std::size_t i = 0; i < dirEnts.size(); i++) {
        auto f = make_ptr<File>(nullptr, nullptr);
        auto r = strings::NewReader(dirEnts[i]);
        if (error err = readDirectoryHeader(*f, *r)) ADD_FAILURE() << "error reading #" << i << ": " << err;
    }
}

// Verify we return ErrUnexpectedEOF when length is short.
TEST(GoZip, Issue10957) {
    auto data = bytesOf(
        "PK\x03\x04" "0000000PK\x01\x02" "00000"
        "0000000000000000000\x00"
        "\x00\x00\x00\x00\x00" "000000000000PK\x01"
        "\x02" "0000000000000000000"
        "00000\v\x00\x00\x00\x00\x00" "000000000"
        "00000000000000PK\x01\x02" "00"
        "00000000000000000000"
        "00\v\x00\x00\x00\x00\x00" "000000000000"
        "00000000000PK\x01\x02" "0000<"
        "0\x00\x00" "00000000000000\v\x00\v"
        "\x00\x00\x00\x00\x00" "00000000\x00\x00\x00\x00" "000"
        "00000000PK\x01\x02" "00000000"
        "0000000000000000\v\x00\x00\x00"
        "\x00\x00" "00PK\x05\x06" "000000\x05\x00\xfd\x00\x00\x00"
        "\v\x00\x00\x00\x00\x00"sv);
    auto [z, err] = newReaderOf(data);
    ASSERT_FALSE(err) << err;
    for (std::size_t i = 0; i < z->File.size(); i++) {
        auto& f = z->File[i];
        auto [r, oerr] = f->Open();
        if (oerr) continue;
        if (f->UncompressedSize64 < 1000000) {
            discardWriter discard;
            auto [n, cerr] = io::Copy(discard, *r);
            if (i == 3 && cerr != io::ErrUnexpectedEOF) {
                ADD_FAILURE() << "File[3] error = " << cerr << "; want io.ErrUnexpectedEOF";
            }
            if (!cerr && uint64(n) != f->UncompressedSize64) {
                ADD_FAILURE() << "file " << i << ": bad size: copied=" << n << "; want=" << f->UncompressedSize64;
            }
        }
        r->Close();
    }
}

// Verify that this particular malformed zip file is rejected.
TEST(GoZip, Issue10956) {
    auto data = bytesOf(
        "PK\x06\x06PK\x06\a0000\x00\x00\x00\x00\x00\x00\x00\x00"
        "0000PK\x05\x06" "000000000000"
        "0000\v\x00" "000\x00\x00\x00\x00\x00\x00\x00" "0"sv);
    auto [r, err] = newReaderOf(data);
    EXPECT_TRUE(err) << "got nil error, want ErrFormat";
    EXPECT_FALSE(r) << "got non-nil Reader, want nil";
}

// Verify we return ErrUnexpectedEOF when reading truncated data descriptor.
TEST(GoZip, Issue11146) {
    auto data = bytesOf(
        "PK\x03\x04" "0000000000000000"
        "000000\x01\x00\x00\x00" "0\x01\x00\x00\xff\xff" "0000"
        "0000000000000000PK\x01\x02"
        "0000\b0\b\x00" "000000000000"
        "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00" "0000PK\x05\x06\x00\x00"
        "\x00\x00" "00\x01\x00\x26\x00\x00\x00" "8\x00\x00\x00\x00\x00"sv);
    auto [z, err] = newReaderOf(data);
    ASSERT_FALSE(err) << err;
    auto [r, oerr] = z->File[0]->Open();
    ASSERT_FALSE(oerr) << oerr;
    auto [_, rerr] = io::ReadAll(*r);
    EXPECT_EQ(rerr, io::ErrUnexpectedEOF) << "File[0] error = " << rerr << "; want io.ErrUnexpectedEOF";
    r->Close();
}

// Verify we do not treat non-zip64 archives as zip64
TEST(GoZip, Issue12449) {
    const byte data[] = {
        0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x08, 0x00,
        0x00, 0x00, 0x6b, 0xb4, 0xba, 0x46, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x03, 0x00, 0x18, 0x00, 0xca, 0x64,
        0x55, 0x75, 0x78, 0x0b, 0x00, 0x50, 0x4b, 0x05,
        0x06, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
        0x00, 0x49, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00,
        0x00, 0x31, 0x31, 0x31, 0x32, 0x32, 0x32, 0x0a,
        0x50, 0x4b, 0x07, 0x08, 0x1d, 0x88, 0x77, 0xb0,
        0x07, 0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00,
        0x50, 0x4b, 0x01, 0x02, 0x14, 0x03, 0x14, 0x00,
        0x08, 0x00, 0x00, 0x00, 0x6b, 0xb4, 0xba, 0x46,
        0x1d, 0x88, 0x77, 0xb0, 0x07, 0x00, 0x00, 0x00,
        0x07, 0x00, 0x00, 0x00, 0x03, 0x00, 0x18, 0x00,
        0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xa0, 0x81, 0x00, 0x00, 0x00, 0x00, 0xca, 0x64,
        0x55, 0x75, 0x78, 0x0b, 0x00, 0x50, 0x4b, 0x05,
        0x06, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01,
        0x00, 0x49, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00,
        0x00, 0x97, 0x2b, 0x49, 0x23, 0x05, 0xc5, 0x0b,
        0xa7, 0xd1, 0x52, 0xa2, 0x9c, 0x50, 0x4b, 0x06,
        0x07, 0xc8, 0x19, 0xc1, 0xaf, 0x94, 0x9c, 0x61,
        0x44, 0xbe, 0x94, 0x19, 0x42, 0x58, 0x12, 0xc6,
        0x5b, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x01, 0x00, 0x69, 0x00, 0x00,
        0x00, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    // Read in the archive.
    auto [_, err] = newReaderOf(slice<byte>::of(std::span<const byte>(data)));
    EXPECT_FALSE(err) << "Error reading the archive: " << err;
}

TEST(GoZip, FS) {
    struct test {
        std::string_view file;
        std::vector<std::string_view> want;
    };
    for (auto& t : std::vector<test>{
             {"testdata/unix.zip", {"hello", "dir/bar", "readonly"}},
             {"testdata/subdir.zip", {"a/b/c"}},
         }) {
        SCOPED_TRACE(str(t.file));
        os_test::TempDir dir;
        auto [z, err] = OpenReader(writeTestdata(dir, t.file.substr("testdata/"sv.size())));
        ASSERT_FALSE(err) << err;
        if (error terr = fstest::TestFS(z, t.want)) ADD_FAILURE() << terr;
        z->Close();
    }
}

TEST(GoZip, FSWalk) {
    struct test {
        std::string_view file;
        std::optional<std::vector<std::string>> want = std::nullopt;
        bool wantErr = false;
    };
    for (auto& t : std::vector<test>{
             {.file = "testdata/unix.zip",
              .want = std::vector<std::string>{".", "dir", "dir/bar", "dir/empty", "hello", "readonly"}},
             {.file = "testdata/subdir.zip", .want = std::vector<std::string>{".", "a", "a/b", "a/b/c"}},
             {.file = "testdata/dupdir.zip", .wantErr = true},
         }) {
        SCOPED_TRACE(str(t.file));
        os_test::TempDir dir;
        auto [z, err] = OpenReader(writeTestdata(dir, t.file.substr("testdata/"sv.size())));
        ASSERT_FALSE(err) << err;
        std::vector<std::string> files;
        bool sawErr = false;
        err = fs::WalkDir(*z, ".", [&](std::string_view p, const ptr<fs::DirEntry>&, error werr) -> error {
            if (werr) {
                if (!t.wantErr) ADD_FAILURE() << p << ": " << werr;
                sawErr = true;
                return nullptr;
            }
            files.push_back(str(p));
            return nullptr;
        });
        EXPECT_FALSE(err) << "fs.WalkDir error: " << err;
        if (t.wantErr && !sawErr) {
            ADD_FAILURE() << "succeeded but want error";
        } else if (!t.wantErr && sawErr) {
            ADD_FAILURE() << "unexpected error";
        }
        if (t.want && files != *t.want) ADD_FAILURE() << "got " << fmtNames(files) << " want " << fmtNames(*t.want);
        z->Close();
    }
}

TEST(GoZip, FSWalkBadFile) {
    auto buf = make_ptr<bytes::Buffer>();
    auto zw = NewWriter(buf);
    FileHeader hdr{.Name = "."};
    hdr.SetMode(fs::ModeDir | 0755);
    auto [w, err] = zw->CreateHeader(hdr);
    ASSERT_FALSE(err) << "create zip header: " << err;
    std::tie(std::ignore, err) = w->Write(as_bytes("some data"sv));
    ASSERT_FALSE(err) << "write zip contents: " << err;
    err = zw->Close();
    ASSERT_FALSE(err) << "close zip writer: " << err;

    auto [zr, rerr] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(rerr) << "create zip reader: " << rerr;
    int count = 0;
    error errRepeat = errors::New("repeated call to path");
    err = fs::WalkDir(*zr, ".", [&](std::string_view, const ptr<fs::DirEntry>&, error werr) -> error {
        count++;
        if (count > 2) return errRepeat;  // once for directory read, once for the error
        return werr;
    });
    ASSERT_TRUE(err) << "expected error from invalid file name";
    ASSERT_FALSE(errors::Is(err, errRepeat)) << err;
}

TEST(GoZip, FSModTime) {
    os_test::TempDir dir;
    auto [z, err] = OpenReader(writeTestdata(dir, "subdir.zip"));
    ASSERT_FALSE(err) << err;

    struct test {
        std::string_view name;
        time::Time want;
    };
    for (auto& t : std::vector<test>{
             {"a", time::Date(2021, time::Month(4), 19, 12, 29, 56, 0, timeZone(-7 * time::Hour)).UTC()},
             {"a/b/c", time::Date(2021, time::Month(4), 19, 12, 29, 59, 0, timeZone(-7 * time::Hour)).UTC()},
         }) {
        auto [fi, serr] = fs::Stat(*z, t.name);
        if (serr) {
            ADD_FAILURE() << t.name << ": " << serr;
            continue;
        }
        if (auto got = fi->ModTime(); !got.Equal(t.want)) {
            ADD_FAILURE() << t.name << ": got modtime " << got.String() << ", want " << t.want.String();
        }
    }
    z->Close();
}

namespace {

// Archive containing only the file "../test.txt"
const byte insecureZip[] = {
        0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x08, 0x00,
        0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x0b, 0x00, 0x00, 0x00, 0x2e, 0x2e,
        0x2f, 0x74, 0x65, 0x73, 0x74, 0x2e, 0x74, 0x78,
        0x74, 0x0a, 0xc9, 0xc8, 0x2c, 0x56, 0xc8, 0x2c,
        0x56, 0x48, 0x54, 0x28, 0x49, 0x2d, 0x2e, 0x51,
        0x28, 0x49, 0xad, 0x28, 0x51, 0x48, 0xcb, 0xcc,
        0x49, 0xd5, 0xe3, 0x02, 0x04, 0x00, 0x00, 0xff,
        0xff, 0x50, 0x4b, 0x07, 0x08, 0xc0, 0xd7, 0xed,
        0xc3, 0x20, 0x00, 0x00, 0x00, 0x1a, 0x00, 0x00,
        0x00, 0x50, 0x4b, 0x01, 0x02, 0x14, 0x00, 0x14,
        0x00, 0x08, 0x00, 0x08, 0x00, 0x00, 0x00, 0x00,
        0x00, 0xc0, 0xd7, 0xed, 0xc3, 0x20, 0x00, 0x00,
        0x00, 0x1a, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2e,
        0x2e, 0x2f, 0x74, 0x65, 0x73, 0x74, 0x2e, 0x74,
        0x78, 0x74, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x39, 0x00,
        0x00, 0x00, 0x59, 0x00, 0x00, 0x00, 0x00, 0x00,
};

}  // namespace

TEST(GoZip, CVE202127919) {
    os_test::Setenv env("GODEBUG", "zipinsecurepath=0");
    auto [r, err] = newReaderOf(slice<byte>::of(std::span<const byte>(insecureZip)));
    ASSERT_EQ(err, ErrInsecurePath) << "Error reading the archive: " << err;
    auto [_, oerr] = r->Open("test.txt");
    EXPECT_FALSE(oerr) << "Error reading file: " << oerr;
    ASSERT_EQ(r->File.size(), 1u) << "No entries in the file list";
    EXPECT_EQ(r->File[0]->Name, "../test.txt") << "Unexpected entry name: " << r->File[0]->Name;
    auto [__, ferr] = r->File[0]->Open();
    EXPECT_FALSE(ferr) << "Error opening file: " << ferr;
}

TEST(GoZip, OpenReaderInsecurePath) {
    os_test::Setenv env("GODEBUG", "zipinsecurepath=0");
    // Read in the archive with the OpenReader interface
    os_test::TempDir dir;
    std::string name = os_test::join(dir.path(), "test.zip");
    ASSERT_FALSE(os::WriteFile(name, std::span<const byte>(insecureZip), 0644))
        << "Unable to write out the bugos zip entry";
    auto [r, err] = OpenReader(name);
    struct closer {
        ptr<ReadCloser>& r;
        ~closer() {
            if (r) r->Close();
        }
    } closeR{r};

    ASSERT_EQ(err, ErrInsecurePath) << "Error reading the archive, we expected ErrInsecurePath but got: " << err;
    auto [_, oerr] = r->Open("test.txt");
    EXPECT_FALSE(oerr) << "Error reading file: " << oerr;
    ASSERT_EQ(r->File.size(), 1u) << "No entries in the file list";
    EXPECT_EQ(r->File[0]->Name, "../test.txt") << "Unexpected entry name: " << r->File[0]->Name;
    auto [__, ferr] = r->File[0]->Open();
    EXPECT_FALSE(ferr) << "Error opening file: " << ferr;
}

TEST(GoZip, CVE202133196) {
    // Archive that indicates it has 1 << 128 -1 files,
    // this would previously cause a panic due to attempting
    // to allocate a slice with 1 << 128 -1 elements.
    const byte data[] = {
        0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x08, 0x08,
        0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x01, 0x02,
        0x03, 0x62, 0x61, 0x65, 0x03, 0x04, 0x00, 0x00,
        0xff, 0xff, 0x50, 0x4b, 0x07, 0x08, 0xbe, 0x20,
        0x5c, 0x6c, 0x09, 0x00, 0x00, 0x00, 0x03, 0x00,
        0x00, 0x00, 0x50, 0x4b, 0x01, 0x02, 0x14, 0x00,
        0x14, 0x00, 0x08, 0x08, 0x08, 0x00, 0x00, 0x00,
        0x00, 0x00, 0xbe, 0x20, 0x5c, 0x6c, 0x09, 0x00,
        0x00, 0x00, 0x03, 0x00, 0x00, 0x00, 0x03, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x01, 0x02, 0x03, 0x50, 0x4b, 0x06, 0x06, 0x2c,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x2d,
        0x00, 0x2d, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0x31, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x3a, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x50, 0x4b, 0x06, 0x07, 0x00,
        0x00, 0x00, 0x00, 0x6b, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x50,
        0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0x00, 0x00,
    };
    auto [_, err] = newReaderOf(slice<byte>::of(std::span<const byte>(data)));
    ASSERT_EQ(err, ErrFormat) << "unexpected error, got: " << err << ", want: " << ErrFormat;

    // Also check that an archive containing a handful of empty
    // files doesn't cause an issue
    auto b = make_ptr<bytes::Buffer>();
    auto w = NewWriter(b);
    for (int i = 0; i < 5; i++) {
        auto [__, cerr] = w->Create("");
        ASSERT_FALSE(cerr) << "Writer.Create failed: " << cerr;
    }
    ASSERT_FALSE(w->Close()) << "Writer.Close failed";
    auto [r, rerr] = newReaderOf(b->Bytes());
    ASSERT_FALSE(rerr) << "NewReader failed: " << rerr;
    EXPECT_EQ(r->File.size(), 5u) << "Archive has unexpected number of files";
}

TEST(GoZip, CVE202139293) {
    // directory size is so large, that the check in Reader.init
    // overflows when subtracting from the archive size, causing
    // the pre-allocation check to be bypassed.
    const byte data[] = {
        0x50, 0x4b, 0x06, 0x06, 0x05, 0x06, 0x31, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x4b,
        0x06, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x1a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x4b,
        0x06, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x31, 0x00, 0x00, 0x00, 0x00, 0xff, 0xff,
        0xff, 0x50, 0xfe, 0x00, 0xff, 0x00, 0x3a, 0x00, 0x00, 0x00, 0xff,
    };
    auto [_, err] = newReaderOf(slice<byte>::of(std::span<const byte>(data)));
    ASSERT_EQ(err, ErrFormat) << "unexpected error, got: " << err << ", want: " << ErrFormat;
}

TEST(GoZip, CVE202141772) {
    os_test::Setenv env("GODEBUG", "zipinsecurepath=0");
    // Archive contains a file whose name is exclusively made up of '/', '\'
    // characters, or "../", "..\" paths, which would previously cause a panic.
    //
    //  Length   Method    Size  Cmpr    Date    Time   CRC-32   Name
    // --------  ------  ------- ---- ---------- ----- --------  ----
    //        0  Stored        0   0% 08-05-2021 18:32 00000000  /
    //        0  Stored        0   0% 09-14-2021 12:59 00000000  //
    //        0  Stored        0   0% 09-14-2021 12:59 00000000  \ (a backslash)
    //       11  Stored       11   0% 09-14-2021 13:04 0d4a1185  /test.txt
    // --------          -------  ---                            -------
    //       11               11   0%                            4 files
    const byte data[] = {
        0x50, 0x4b, 0x03, 0x04, 0x0a, 0x00, 0x00, 0x08,
        0x00, 0x00, 0x06, 0x94, 0x05, 0x53, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x2f, 0x50,
        0x4b, 0x03, 0x04, 0x0a, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x78, 0x67, 0x2e, 0x53, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x02, 0x00, 0x00, 0x00, 0x2f, 0x2f, 0x50,
        0x4b, 0x03, 0x04, 0x0a, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x78, 0x67, 0x2e, 0x53, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x01, 0x00, 0x00, 0x00, 0x5c, 0x50, 0x4b,
        0x03, 0x04, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x91, 0x68, 0x2e, 0x53, 0x85, 0x11, 0x4a, 0x0d,
        0x0b, 0x00, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x00,
        0x09, 0x00, 0x00, 0x00, 0x2f, 0x74, 0x65, 0x73,
        0x74, 0x2e, 0x74, 0x78, 0x74, 0x68, 0x65, 0x6c,
        0x6c, 0x6f, 0x20, 0x77, 0x6f, 0x72, 0x6c, 0x64,
        0x50, 0x4b, 0x01, 0x02, 0x14, 0x03, 0x0a, 0x00,
        0x00, 0x08, 0x00, 0x00, 0x06, 0x94, 0x05, 0x53,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00,
        0xed, 0x41, 0x00, 0x00, 0x00, 0x00, 0x2f, 0x50,
        0x4b, 0x01, 0x02, 0x3f, 0x00, 0x0a, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x78, 0x67, 0x2e, 0x53, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x24, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00,
        0x00, 0x1f, 0x00, 0x00, 0x00, 0x2f, 0x2f, 0x0a,
        0x00, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x18, 0x00, 0x93, 0x98, 0x25, 0x57, 0x25,
        0xa9, 0xd7, 0x01, 0x93, 0x98, 0x25, 0x57, 0x25,
        0xa9, 0xd7, 0x01, 0x93, 0x98, 0x25, 0x57, 0x25,
        0xa9, 0xd7, 0x01, 0x50, 0x4b, 0x01, 0x02, 0x3f,
        0x00, 0x0a, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78,
        0x67, 0x2e, 0x53, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x24, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x20, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00,
        0x00, 0x5c, 0x0a, 0x00, 0x20, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x01, 0x00, 0x18, 0x00, 0x93, 0x98,
        0x25, 0x57, 0x25, 0xa9, 0xd7, 0x01, 0x93, 0x98,
        0x25, 0x57, 0x25, 0xa9, 0xd7, 0x01, 0x93, 0x98,
        0x25, 0x57, 0x25, 0xa9, 0xd7, 0x01, 0x50, 0x4b,
        0x01, 0x02, 0x3f, 0x00, 0x0a, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x91, 0x68, 0x2e, 0x53, 0x85, 0x11,
        0x4a, 0x0d, 0x0b, 0x00, 0x00, 0x00, 0x0b, 0x00,
        0x00, 0x00, 0x09, 0x00, 0x24, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x00,
        0x5e, 0x00, 0x00, 0x00, 0x2f, 0x74, 0x65, 0x73,
        0x74, 0x2e, 0x74, 0x78, 0x74, 0x0a, 0x00, 0x20,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x18,
        0x00, 0xa9, 0x80, 0x51, 0x01, 0x26, 0xa9, 0xd7,
        0x01, 0x31, 0xd1, 0x57, 0x01, 0x26, 0xa9, 0xd7,
        0x01, 0xdf, 0x48, 0x85, 0xf9, 0x25, 0xa9, 0xd7,
        0x01, 0x50, 0x4b, 0x05, 0x06, 0x00, 0x00, 0x00,
        0x00, 0x04, 0x00, 0x04, 0x00, 0x31, 0x01, 0x00,
        0x00, 0x90, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    auto [r, err] = newReaderOf(slice<byte>::of(std::span<const byte>(data)));
    ASSERT_EQ(err, ErrInsecurePath) << "Error reading the archive: " << err;
    std::vector<std::string> entryNames = {"/", "//", "\\", "/test.txt"};
    std::vector<std::string> names;
    for (auto& f : r->File) {
        names.push_back(str(f->Name));
        auto [_, ferr] = f->Open();
        EXPECT_FALSE(ferr) << "Error opening " << strconv::Quote(f->Name) << ": " << ferr;
        auto [__, oerr] = r->Open(f->Name);
        EXPECT_TRUE(oerr) << "Opening " << strconv::Quote(f->Name) << " with fs.FS API succeeded";
    }
    EXPECT_EQ(names, entryNames) << "Unexpected file entries: " << fmtNames(names);
    {
        auto [_, oerr] = r->Open("");
        EXPECT_TRUE(oerr) << "Opening \"\" with fs.FS API succeeded";
    }
    {
        auto [_, oerr] = r->Open("test.txt");
        EXPECT_FALSE(oerr) << "Error opening \"test.txt\" with fs.FS API: " << oerr;
    }
    auto [dirEntries, derr] = fs::ReadDir(*r, ".");
    ASSERT_FALSE(derr) << "Error reading the root directory: " << derr;
    if (dirEntries.size() != 1 || dirEntries[0]->Name() != "test.txt") {
        for (auto& dirEntry : dirEntries) {
            auto [_, oerr] = r->Open(dirEntry->Name());
            ADD_FAILURE() << strconv::Quote(dirEntry->Name()) << " (Open error: " << oerr << ")";
        }
        FAIL() << "Unexpected directory entries";
    }
    auto [info, ierr] = dirEntries[0]->Info();
    ASSERT_FALSE(ierr) << "Error reading info entry: " << ierr;
    EXPECT_EQ(info->Name(), "test.txt") << "Inconsistent name in info entry: " << info->Name();
}

TEST(GoZip, UnderSize) {
    os_test::TempDir dir;
    auto [z, err] = OpenReader(writeTestdata(dir, "readme.zip"));
    ASSERT_FALSE(err) << err;

    for (auto& f : z->File) f->UncompressedSize64 = 1;

    for (auto& f : z->File) {
        SCOPED_TRACE(str(f->Name));
        auto [rd, oerr] = f->Open();
        ASSERT_FALSE(oerr) << oerr;
        discardWriter discard;
        auto [_, cerr] = io::Copy(discard, *rd);
        EXPECT_EQ(cerr, ErrFormat) << "Error mismatch\n\tGot:  " << cerr << "\n\tWant: " << ErrFormat;
        rd->Close();
    }
    z->Close();
}

TEST(GoZip, Issue54801) {
    for (auto input : {"testdata/readme.zip"sv, "testdata/dd.zip"sv}) {
        os_test::TempDir dir;
        auto [z, err] = OpenReader(writeTestdata(dir, input.substr("testdata/"sv.size())));
        ASSERT_FALSE(err) << err;

        for (auto& f : z->File) {
            // Make file a directory
            f->Name = f->Name + "/"sv;

            SCOPED_TRACE(str(f->Name));
            auto [rd, oerr] = f->Open();
            ASSERT_FALSE(oerr) << oerr;
            discardWriter discard;
            auto [n, got] = io::Copy(discard, *rd);
            EXPECT_TRUE(n == 0 && got == ErrFormat)
                << "Error mismatch, got: " << n << ", " << got << ", want: " << ErrFormat;
            rd->Close();
        }
        z->Close();
    }
}

TEST(GoZip, InsecurePaths) {
    os_test::Setenv env("GODEBUG", "zipinsecurepath=0");
    for (auto p : {"../foo"sv, "/foo"sv, "a/b/../../../c"sv, "a\\b"sv}) {
        auto buf = make_ptr<bytes::Buffer>();
        auto zw = NewWriter(buf);
        auto [_, err] = zw->Create(p);
        if (err) {
            ADD_FAILURE() << "zw.Create(" << strconv::Quote(p) << ") = " << err;
            continue;
        }
        zw->Close();

        auto [zr, rerr] = newReaderOf(buf->Bytes());
        if (rerr != ErrInsecurePath) {
            ADD_FAILURE() << "NewReader for archive with file " << strconv::Quote(p) << ": got err " << rerr
                          << ", want ErrInsecurePath";
            continue;
        }
        std::vector<std::string> gotPaths;
        for (auto& f : zr->File) gotPaths.push_back(str(f->Name));
        EXPECT_EQ(gotPaths, std::vector<std::string>{str(p)})
            << "NewReader for archive with file " << strconv::Quote(p) << ": got files " << fmtNames(gotPaths);
    }
}

TEST(GoZip, DisableInsecurePathCheck) {
    os_test::Setenv env("GODEBUG", "zipinsecurepath=1");
    auto buf = make_ptr<bytes::Buffer>();
    auto zw = NewWriter(buf);
    constexpr std::string_view name = "/foo";
    auto [_, err] = zw->Create(name);
    ASSERT_FALSE(err) << "zw.Create(" << name << ") = " << err;
    zw->Close();
    auto [zr, rerr] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(rerr) << "NewReader with zipinsecurepath=1: got err " << rerr << ", want nil";
    std::vector<std::string> gotPaths;
    for (auto& f : zr->File) gotPaths.push_back(str(f->Name));
    std::vector<std::string> want = {str(name)};
    EXPECT_EQ(gotPaths, want) << "NewReader with zipinsecurepath=1: got files " << fmtNames(gotPaths) << ", want "
                              << fmtNames(want);
}

TEST(GoZip, CompressedDirectory) {
    // Empty Java JAR, with a compressed directory with uncompressed size 0
    // which should not fail.
    //
    // Length   Method    Size  Cmpr    Date    Time   CRC-32   Name
    // --------  ------  ------- ---- ---------- ----- --------  ----
    //        0  Defl:N        2   0% 12-01-2022 16:50 00000000  META-INF/
    //       60  Defl:N       59   2% 12-01-2022 16:50 af937e93  META-INF/MANIFEST.MF
    // --------          -------  ---                            -------
    //       60               61  -2%                            2 files
    const byte data[] = {
        0x50, 0x4b, 0x03, 0x04, 0x14, 0x00, 0x08, 0x08,
        0x08, 0x00, 0x49, 0x86, 0x81, 0x55, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x09, 0x00, 0x04, 0x00, 0x4d, 0x45,
        0x54, 0x41, 0x2d, 0x49, 0x4e, 0x46, 0x2f, 0xfe,
        0xca, 0x00, 0x00, 0x03, 0x00, 0x50, 0x4b, 0x07,
        0x08, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x50, 0x4b, 0x03,
        0x04, 0x14, 0x00, 0x08, 0x08, 0x08, 0x00, 0x49,
        0x86, 0x81, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14,
        0x00, 0x00, 0x00, 0x4d, 0x45, 0x54, 0x41, 0x2d,
        0x49, 0x4e, 0x46, 0x2f, 0x4d, 0x41, 0x4e, 0x49,
        0x46, 0x45, 0x53, 0x54, 0x2e, 0x4d, 0x46, 0xf3,
        0x4d, 0xcc, 0xcb, 0x4c, 0x4b, 0x2d, 0x2e, 0xd1,
        0x0d, 0x4b, 0x2d, 0x2a, 0xce, 0xcc, 0xcf, 0xb3,
        0x52, 0x30, 0xd4, 0x33, 0xe0, 0xe5, 0x72, 0x2e,
        0x4a, 0x4d, 0x2c, 0x49, 0x4d, 0xd1, 0x75, 0xaa,
        0x04, 0x0a, 0x00, 0x45, 0xf4, 0x0c, 0x8d, 0x15,
        0x34, 0xdc, 0xf3, 0xf3, 0xd3, 0x73, 0x52, 0x15,
        0x3c, 0xf3, 0x92, 0xf5, 0x34, 0x79, 0xb9, 0x78,
        0xb9, 0x00, 0x50, 0x4b, 0x07, 0x08, 0x93, 0x7e,
        0x93, 0xaf, 0x3b, 0x00, 0x00, 0x00, 0x3c, 0x00,
        0x00, 0x00, 0x50, 0x4b, 0x01, 0x02, 0x14, 0x00,
        0x14, 0x00, 0x08, 0x08, 0x08, 0x00, 0x49, 0x86,
        0x81, 0x55, 0x00, 0x00, 0x00, 0x00, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00,
        0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x4d, 0x45, 0x54, 0x41, 0x2d, 0x49, 0x4e, 0x46,
        0x2f, 0xfe, 0xca, 0x00, 0x00, 0x50, 0x4b, 0x01,
        0x02, 0x14, 0x00, 0x14, 0x00, 0x08, 0x08, 0x08,
        0x00, 0x49, 0x86, 0x81, 0x55, 0x93, 0x7e, 0x93,
        0xaf, 0x3b, 0x00, 0x00, 0x00, 0x3c, 0x00, 0x00,
        0x00, 0x14, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3d,
        0x00, 0x00, 0x00, 0x4d, 0x45, 0x54, 0x41, 0x2d,
        0x49, 0x4e, 0x46, 0x2f, 0x4d, 0x41, 0x4e, 0x49,
        0x46, 0x45, 0x53, 0x54, 0x2e, 0x4d, 0x46, 0x50,
        0x4b, 0x05, 0x06, 0x00, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x02, 0x00, 0x7d, 0x00, 0x00, 0x00, 0xba,
        0x00, 0x00, 0x00, 0x00, 0x00,
    };
    auto [r, err] = newReaderOf(slice<byte>::of(std::span<const byte>(data)));
    ASSERT_FALSE(err) << "unexpected error: " << err;
    for (auto& f : r->File) {
        auto [rc, oerr] = f->Open();
        ASSERT_FALSE(oerr) << "unexpected error: " << oerr;
        discardWriter discard;
        auto [_, cerr] = io::Copy(discard, *rc);
        ASSERT_FALSE(cerr) << "unexpected error: " << cerr;
    }
}

TEST(GoZip, BaseOffsetPlusOverflow) {
    // directoryOffset > maxInt64 && size-directoryOffset < 0
    const byte data[] = {
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0xff, 0xff, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x50, 0x4b, 0x06, 0x06, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20,
        0x20, 0xff, 0xff, 0x20, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x20, 0x08, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x80, 0x50, 0x4b, 0x06, 0x07, 0x00,
        0x00, 0x00, 0x00, 0x6b, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x50,
        0x4b, 0x05, 0x06, 0x20, 0x20, 0x20, 0x20, 0xff,
        0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
        0xff, 0xff, 0xff, 0x20, 0x00,
    };
    // Previously, this would trigger a panic as we attempt to read from
    // an io.SectionReader which would access a slice at a negative offset
    // as the section reader offset & size were < 0.
    NewReader(bytesReader(slice<byte>::of(std::span<const byte>(data))), int64(sizeof data) + 1875);
}

// ---------------------------------------------------------------------------
// writer_test.go

namespace {

struct WriteTest {
    std::string Name = {};
    slice<byte> Data = {};
    uint16 Method = 0;
    fs::FileMode Mode = {};
};

std::vector<WriteTest> writeTests() {
    return {
        {.Name = "foo",
         .Data = bytesOf("Rabbits, guinea pigs, gophers, marsupial rats, and quolls."),
         .Method = Store,
         .Mode = 0666},
        {.Name = "bar", .Data = {}, .Method = Deflate, .Mode = 0644},  // large data set in the test
        {.Name = "setuid", .Data = bytesOf("setuid file"), .Method = Deflate, .Mode = 0755 | fs::ModeSetuid},
        {.Name = "setgid", .Data = bytesOf("setgid file"), .Method = Deflate, .Mode = 0755 | fs::ModeSetgid},
        {.Name = "symlink", .Data = bytesOf("../link/target"), .Method = Deflate, .Mode = 0755 | fs::ModeSymlink},
        {.Name = "device", .Data = bytesOf("device file"), .Method = Deflate, .Mode = 0755 | fs::ModeDevice},
        {.Name = "chardevice",
         .Data = bytesOf("char device file"),
         .Method = Deflate,
         .Mode = 0755 | fs::ModeDevice | fs::ModeCharDevice},
    };
}

// writeTests with writeTests[1].Data set to large random data.
std::vector<WriteTest> writeTestsWithLargeData() {
    auto tests = writeTests();
    auto largeData = slice<byte>::make(1 << 17);
    auto [_, err] = rand::Read(largeData);
    if (err) panic("rand.Read failed");
    tests[1].Data = largeData;
    return tests;
}

void testCreate(Writer& w, const WriteTest& wt) {
    FileHeader header{.Name = wt.Name, .Method = wt.Method};
    if (wt.Mode != fs::FileMode(0)) header.SetMode(wt.Mode);
    auto [f, err] = w.CreateHeader(header);
    ASSERT_FALSE(err) << err;
    auto [_, werr] = f->Write(wt.Data);
    ASSERT_FALSE(werr) << werr;
}

void testReadFile(const File& f, const WriteTest& wt) {
    ASSERT_EQ(f.Name, wt.Name) << "File name";
    testFileMode(f, wt.Mode);
    auto [rc, err] = f.Open();
    ASSERT_FALSE(err) << "opening " << f.Name << ": " << err;
    auto [b, rerr] = io::ReadAll(*rc);
    ASSERT_FALSE(rerr) << "reading " << f.Name << ": " << rerr;
    ASSERT_FALSE(rc->Close()) << "closing " << f.Name;
    EXPECT_TRUE(bytes::Equal(b, wt.Data)) << "File contents " << strconv::Quote(view(b)) << ", want "
                                          << strconv::Quote(view(wt.Data));
}

ptr<fs::FS> writeTestsToFS(const std::vector<WriteTest>& tests) {
    auto fsys = make_ptr<fstest::MapFS>();
    for (auto& wt : tests) (*fsys)[wt.Name] = fstest::MapFile{.Data = wt.Data, .Mode = wt.Mode};
    return fsys;
}

}  // namespace

TEST(GoZip, Writer) {
    auto writeTests = writeTestsWithLargeData();

    // write a zip file
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);

    for (auto& wt : writeTests) testCreate(*w, wt);

    ASSERT_FALSE(w->Close());

    // read it back
    auto [r, err] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(err) << err;
    for (std::size_t i = 0; i < writeTests.size(); i++) testReadFile(*r->File[i], writeTests[i]);
}

// TestWriterComment is test for EOCD comment read/write.
TEST(GoZip, WriterComment) {
    struct test {
        string comment;
        bool ok;
    };
    std::vector<test> tests = {
        {"hi, hello", true},
        {"hi, こんにちわ", true},
        {strings::Repeat("a", uint16max), true},
        {strings::Repeat("a", uint16max + 1), false},
    };

    for (auto& t : tests) {
        // write a zip file
        auto buf = make_ptr<bytes::Buffer>();
        auto w = NewWriter(buf);
        if (error err = w->SetComment(t.comment)) {
            ASSERT_FALSE(t.ok) << "SetComment: unexpected error " << err;
            continue;
        } else {
            ASSERT_TRUE(t.ok) << "SetComment: unexpected success, want error";
        }

        error err = w->Close();
        ASSERT_NE(t.ok, bool(err)) << err;

        // Go checks w.closed == test.ok here, which is private: a closed
        // Writer fails a second Close.
        ASSERT_TRUE(w->Close()) << "Writer.closed: got false, want true";

        // read it back
        auto [r, rerr] = newReaderOf(buf->Bytes());
        ASSERT_FALSE(rerr) << rerr;
        ASSERT_EQ(r->Comment, t.comment) << "Reader.Comment";
    }
}

TEST(GoZip, WriterUTF8) {
    struct test {
        std::string_view name;
        std::string_view comment;
        bool nonUTF8 = false;
        uint16 flags = 0;
    };
    std::vector<test> utf8Tests = {
        {.name = "hi, hello", .comment = "in the world", .flags = 0x8},
        {.name = "hi, こんにちわ", .comment = "in the world", .flags = 0x808},
        {.name = "hi, こんにちわ", .comment = "in the world", .nonUTF8 = true, .flags = 0x8},
        {.name = "hi, hello", .comment = "in the 世界", .flags = 0x808},
        {.name = "hi, こんにちわ", .comment = "in the 世界", .flags = 0x808},
        {.name = "the replacement rune is �", .comment = "the replacement rune is �", .flags = 0x808},
        // Name is Japanese encoded in Shift JIS.
        {.name = "\x93\xfa\x96{\x8c\xea.txt", .comment = "in the 世界", .flags = 0x008},  // UTF-8 must not be set
    };

    // write a zip file
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);

    for (auto& t : utf8Tests) {
        FileHeader h{.Name = t.name, .Comment = t.comment, .NonUTF8 = t.nonUTF8, .Method = Deflate};
        auto [fw, err] = w->CreateHeader(h);
        ASSERT_FALSE(err) << err;
        fw->Write({});
    }

    ASSERT_FALSE(w->Close());

    // read it back
    auto [r, err] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(err) << err;
    for (std::size_t i = 0; i < utf8Tests.size(); i++) {
        auto& t = utf8Tests[i];
        auto flags = r->File[i]->Flags;
        EXPECT_EQ(flags, t.flags) << "CreateHeader(name=" << strconv::Quote(t.name) << " comment="
                                  << strconv::Quote(t.comment) << " nonUTF8=" << t.nonUTF8 << ")";
    }
}

TEST(GoZip, WriterTime) {
    auto buf = make_ptr<bytes::Buffer>();
    FileHeader h{
        .Name = "test.txt",
        .Modified = time::Date(2017, time::Month(10), 31, 21, 11, 57, 0, timeZone(-7 * time::Hour)),
    };
    auto w = NewWriter(buf);
    auto [_, err] = w->CreateHeader(h);
    ASSERT_FALSE(err) << "unexpected CreateHeader error: " << err;
    ASSERT_FALSE(w->Close()) << "unexpected Close error";

    auto want = readTestdata("time-go.zip");
    auto got = buf->Bytes();
    EXPECT_TRUE(bytes::Equal(got, want)) << "contents of time-go.zip differ\n"
                                         << hex::EncodeToString(got) << "\n"
                                         << hex::EncodeToString(want);
}

TEST(GoZip, WriterOffset) {
    auto writeTests = writeTestsWithLargeData();

    // write a zip file
    auto buf = make_ptr<bytes::Buffer>();
    const byte existingData[] = {1, 2, 3, 1, 2, 3, 1, 2, 3};
    auto [n, _] = buf->Write(existingData);
    auto w = NewWriter(buf);
    w->SetOffset(int64(n));

    for (auto& wt : writeTests) testCreate(*w, wt);

    ASSERT_FALSE(w->Close());

    // read it back
    auto [r, err] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(err) << err;
    for (std::size_t i = 0; i < writeTests.size(); i++) testReadFile(*r->File[i], writeTests[i]);
}

namespace {

// struct{ io.Writer }: hides the Buffer's other methods.
struct plainWriter final : io::Writer {
    explicit plainWriter(ptr<io::Writer> w) : w(std::move(w)) {}
    std::pair<isize, error> Write(std::span<const byte> p) override { return w->Write(p); }
    ptr<io::Writer> w;
};

}  // namespace

TEST(GoZip, WriterFlush) {
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(make_ptr<plainWriter>(buf));
    auto [_, err] = w->Create("foo");
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(buf->Len(), 0) << "Unexpected bytes already in buffer";
    ASSERT_FALSE(w->Flush());
    ASSERT_NE(buf->Len(), 0) << "No bytes written after Flush";
}

TEST(GoZip, WriterDir) {
    auto w = NewWriter(make_ptr<discardWriter>());
    auto [dw, err] = w->Create("dir/");
    ASSERT_FALSE(err) << err;
    {
        auto [_, werr] = dw->Write({});
        EXPECT_FALSE(werr) << "Write(nil) to directory: got " << werr << ", want nil";
    }
    {
        auto [_, werr] = dw->Write(as_bytes("hello"sv));
        EXPECT_TRUE(werr) << "Write(\"hello\") to directory: got nil error, want non-nil";
    }
}

TEST(GoZip, WriterDirAttributes) {
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);
    auto [_, err] = w->CreateHeader(FileHeader{
        .Name = "dir/",
        .Method = Deflate,
        .CompressedSize64 = 1234,
        .UncompressedSize64 = 5678,
    });
    ASSERT_FALSE(err) << err;
    ASSERT_FALSE(w->Close());
    std::span<const byte> b = buf->Bytes();

    byte sig[4];
    binary::LittleEndian.PutUint32(sig, uint32(fileHeaderSignature));

    auto idx = bytes::Index(b, sig);
    ASSERT_NE(idx, -1) << "file header not found";
    b = b.subspan(std::size_t(idx));

    const byte zero4[4] = {};
    EXPECT_TRUE(bytes::Equal(b.subspan(6, 4), zero4)) << "unexpected method and flags";  // FileHeader.Flags: 0, FileHeader.Method: 0

    const byte zero12[12] = {};
    EXPECT_TRUE(bytes::Equal(b.subspan(14, 12), zero12))  // FileHeader.{CRC32,CompressSize,UncompressedSize} all zero.
        << "unexpected crc, compress and uncompressed size to be 0";

    binary::LittleEndian.PutUint32(sig, uint32(dataDescriptorSignature));
    EXPECT_FALSE(bytes::Contains(b, sig)) << "there should be no data descriptor";
}

TEST(GoZip, WriterCopy) {
    auto tests = writeTests();
    // make a zip file
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);
    for (auto& wt : tests) testCreate(*w, wt);
    ASSERT_FALSE(w->Close());

    // read it back
    auto [src, err] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(err) << err;
    for (std::size_t i = 0; i < tests.size(); i++) testReadFile(*src->File[i], tests[i]);

    // make a new zip file copying the old compressed data.
    auto buf2 = make_ptr<bytes::Buffer>();
    auto dst = NewWriter(buf2);
    for (auto& f : src->File) ASSERT_FALSE(dst->Copy(*f));
    ASSERT_FALSE(dst->Close());

    // read the new one back
    auto [r, rerr] = newReaderOf(buf2->Bytes());
    ASSERT_FALSE(rerr) << rerr;
    for (std::size_t i = 0; i < tests.size(); i++) testReadFile(*r->File[i], tests[i]);
}

TEST(GoZip, WriterCreateRaw) {
    struct file {
        std::string name;
        slice<byte> content;
        uint16 method = 0;
        uint16 flags = 0;
        uint32 crc32 = 0;
        uint64 uncompressedSize = 0;
        uint64 compressedSize = 0;
    };
    std::vector<file> files = {
        {.name = "small store w desc", .content = bytesOf("gophers"), .method = Store, .flags = 0x8},
        {.name = "small deflate wo desc", .content = bytes::Repeat(as_bytes("abcdefg"sv), 2048), .method = Deflate},
    };

    // write a zip file
    auto archive = make_ptr<bytes::Buffer>();
    auto w = NewWriter(archive);

    for (auto& f : files) {
        f.crc32 = crc32::ChecksumIEEE(f.content);
        uint64 size = uint64(f.content.len());
        f.uncompressedSize = size;
        f.compressedSize = size;

        slice<byte> compressedContent;
        if (f.method == Deflate) {
            auto buf = make_ptr<bytes::Buffer>();
            auto [fw, err] = flate::NewWriter(buf, flate::BestSpeed);
            ASSERT_FALSE(err) << "flate.NewWriter err = " << err;
            std::tie(std::ignore, err) = fw->Write(f.content);
            ASSERT_FALSE(err) << "flate Write err = " << err;
            err = fw->Close();
            ASSERT_FALSE(err) << "flate Writer.Close err = " << err;
            compressedContent = buf->Bytes();
            f.compressedSize = uint64(compressedContent.len());
        }

        FileHeader h{
            .Name = f.name,
            .Flags = f.flags,
            .Method = f.method,
            .CRC32 = f.crc32,
            .CompressedSize64 = f.compressedSize,
            .UncompressedSize64 = f.uncompressedSize,
        };
        auto [rw, err] = w->CreateRaw(h);
        ASSERT_FALSE(err) << err;
        if (!compressedContent.isNil()) {
            std::tie(std::ignore, err) = rw->Write(compressedContent);
        } else {
            std::tie(std::ignore, err) = rw->Write(f.content);
        }
        ASSERT_FALSE(err) << f.name << " Write got " << err << "; want nil";
    }

    ASSERT_FALSE(w->Close());

    // read it back
    auto [r, err] = newReaderOf(archive->Bytes());
    ASSERT_FALSE(err) << err;
    for (std::size_t i = 0; i < files.size(); i++) {
        auto& want = files[i];
        auto& got = *r->File[i];
        EXPECT_EQ(got.Name, want.name) << "Name";
        EXPECT_EQ(got.Method, want.method) << want.name << ": Method";
        EXPECT_EQ(got.Flags, want.flags) << want.name << ": Flags";
        EXPECT_EQ(got.CRC32, want.crc32) << want.name << ": CRC32";
        EXPECT_EQ(got.CompressedSize64, want.compressedSize) << want.name << ": CompressedSize64";
        EXPECT_EQ(got.UncompressedSize64, want.uncompressedSize) << want.name << ": UncompressedSize64";

        auto [rc, oerr] = got.Open();
        if (oerr) {
            ADD_FAILURE() << got.Name << ": Open err = " << oerr;
            continue;
        }

        auto [buf, rerr] = io::ReadAll(*rc);
        if (rerr) {
            ADD_FAILURE() << got.Name << ": ReadAll err = " << rerr;
            continue;
        }

        EXPECT_TRUE(bytes::Equal(buf, want.content)) << got.Name << ": ReadAll returned unexpected bytes";
    }
}

TEST(GoZip, WriterAddFS) {
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);
    std::vector<WriteTest> tests = {
        {.Name = "emptyfolder", .Mode = 0755 | fs::ModeDir},
        {.Name = "file.go", .Data = bytesOf("hello"), .Mode = 0644},
        {.Name = "subfolder/another.go", .Data = bytesOf("world"), .Mode = 0644},
        // Notably missing here is the "subfolder" directory. This makes sure even
        // if we don't have a subfolder directory listed.
    };
    auto fsys = writeTestsToFS(tests);
    ASSERT_FALSE(w->AddFS(*fsys));
    ASSERT_FALSE(w->Close());

    // Add subfolder into fsys to match what we'll read from the zip.
    tests.insert(tests.begin() + 2, WriteTest{.Name = "subfolder", .Mode = 0555 | fs::ModeDir});

    // read it back
    auto [r, err] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(r->File.size(), tests.size());
    for (std::size_t i = 0; i < tests.size(); i++) {
        auto wt = tests[i];
        if (wt.Mode.IsDir()) wt.Name += "/";
        testReadFile(*r->File[i], wt);
    }
}

TEST(GoZip, Issue61875) {
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);
    std::vector<WriteTest> tests = {
        {.Name = "symlink", .Data = bytesOf("../link/target"), .Method = Deflate, .Mode = 0755 | fs::ModeSymlink},
        {.Name = "device", .Data = bytesOf(""), .Method = Deflate, .Mode = 0755 | fs::ModeDevice},
    };
    auto fsys = writeTestsToFS(tests);
    EXPECT_TRUE(w->AddFS(*fsys)) << "expected error, got nil";
}

// ---------------------------------------------------------------------------
// zip_test.go

TEST(GoZip, Over65kFiles) {
    auto buf = make_ptr<strings::Builder>();
    auto w = NewWriter(buf);
    constexpr int nFiles = (1 << 16) + 42;
    for (int i = 0; i < nFiles; i++) {
        auto [_, err] = w->CreateHeader(FileHeader{
            .Name = fmt::Sprint("{}.dat", i),
            .Method = Store,  // Deflate is too slow when it is compiled with -race flag
        });
        ASSERT_FALSE(err) << "creating file " << i << ": " << err;
    }
    ASSERT_FALSE(w->Close()) << "Writer.Close";
    string s = buf->String();
    auto [zr, err] = NewReader(strings::NewReader(s), int64(s.size()));
    ASSERT_FALSE(err) << "NewReader: " << err;
    ASSERT_EQ(zr->File.size(), std::size_t(nFiles)) << "File contains wrong number of files";
    for (int i = 0; i < nFiles; i++) {
        string want = fmt::Sprint("{}.dat", i);
        ASSERT_EQ(zr->File[i]->Name, want) << "File(" << i << ")";
    }
}

TEST(GoZip, ModTime) {
    auto testTime = time::Date(2009, time::November, 10, 23, 45, 58, 0, time::UTC);
    FileHeader fh;
    fh.SetModTime(testTime);
    auto outTime = fh.ModTime();
    EXPECT_TRUE(outTime.Equal(testTime)) << "times don't match: got " << outTime.String() << ", want "
                                         << testTime.String();
}

namespace {

void testHeaderRoundTrip(const FileHeader& fh, uint32 wantUncompressedSize, uint64 wantUncompressedSize64) {
    auto fi = fh.FileInfo();
    auto [fh2, err] = FileInfoHeader(*fi);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(fh2.Name, fh.Name) << "Name";
    EXPECT_EQ(fh2.UncompressedSize, wantUncompressedSize) << "UncompressedSize";
    EXPECT_EQ(fh2.UncompressedSize64, wantUncompressedSize64) << "UncompressedSize64";
    EXPECT_EQ(fh2.ModifiedTime, fh.ModifiedTime) << "ModifiedTime";
    EXPECT_EQ(fh2.ModifiedDate, fh.ModifiedDate) << "ModifiedDate";

    // go++'s FileInfo holds a copy of the header (Go's test can't fail here).
    auto* sysfh = static_cast<const FileHeader*>(fi->Sys());
    EXPECT_TRUE(sysfh && sysfh->Name == fh.Name) << "Sys didn't return original *FileHeader";
}

}  // namespace

TEST(GoZip, FileHeaderRoundTrip) {
    FileHeader fh{
        .Name = "foo.txt",
        .ModifiedTime = 1234,
        .ModifiedDate = 5678,
        .UncompressedSize = 987654321,
    };
    testHeaderRoundTrip(fh, fh.UncompressedSize, uint64(fh.UncompressedSize));
}

TEST(GoZip, FileHeaderRoundTrip64) {
    FileHeader fh{
        .Name = "foo.txt",
        .ModifiedTime = 1234,
        .ModifiedDate = 5678,
        .UncompressedSize64 = 9876543210,
    };
    testHeaderRoundTrip(fh, uint32(uint32max), fh.UncompressedSize64);
}

TEST(GoZip, FileHeaderRoundTripModified) {
    FileHeader fh{
        .Name = "foo.txt",
        .Modified = time::Now().Local(),
        .ModifiedTime = 1234,
        .ModifiedDate = 5678,
        .UncompressedSize = 987654321,
    };
    auto fi = fh.FileInfo();
    auto [fh2, err] = FileInfoHeader(*fi);
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(sameTime(fh2.Modified, fh.Modified.UTC()))
        << "Modified: got " << fh2.Modified.String() << ", want " << fh.Modified.UTC().String();
    EXPECT_TRUE(sameTime(fi->ModTime(), fh.Modified.UTC()))
        << "Modified: got " << fi->ModTime().String() << ", want " << fh.Modified.UTC().String();
}

TEST(GoZip, FileHeaderRoundTripWithoutModified) {
    FileHeader fh{
        .Name = "foo.txt",
        .ModifiedTime = 1234,
        .ModifiedDate = 5678,
        .UncompressedSize = 987654321,
    };
    auto fi = fh.FileInfo();
    auto [fh2, err] = FileInfoHeader(*fi);
    ASSERT_FALSE(err) << err;
    EXPECT_TRUE(sameTime(fh2.ModTime(), fh.ModTime()))
        << "Modified: got " << fh2.ModTime().String() << ", want " << fh.ModTime().String();
    EXPECT_TRUE(sameTime(fi->ModTime(), fh.ModTime()))
        << "Modified: got " << fi->ModTime().String() << ", want " << fh.ModTime().String();
}

namespace {

struct repeatedByte {
    int64 off;
    byte b;
    int64 n;
};

void memsetBytes(std::span<byte> a, byte b) { std::memset(a.data(), b, a.size()); }

// rleBuffer is a run-length-encoded byte buffer.
// It's an io.Writer (like a bytes.Buffer) and also an io.ReaderAt,
// allowing random-access reads.
struct rleBuffer final : io::Writer, io::ReaderAt {
    std::vector<repeatedByte> buf;

    int64 Size() const {
        if (buf.empty()) return 0;
        auto& last = buf.back();
        return last.off + last.n;
    }

    std::pair<isize, error> Write(std::span<const byte> p) override {
        repeatedByte* rp = nullptr;
        if (!buf.empty()) {
            rp = &buf.back();
            // Fast path, if p is entirely the same byte repeated.
            if (byte lastByte = rp->b; !p.empty() && p[0] == lastByte) {
                if (std::all_of(p.begin(), p.end(), [&](byte c) { return c == lastByte; })) {
                    rp->n += int64(p.size());
                    return {isize(p.size()), nullptr};
                }
            }
        }

        for (byte b : p) {
            if (!rp || rp->b != b) {
                buf.push_back(repeatedByte{Size(), b, 1});
                rp = &buf.back();
            } else {
                rp->n++;
            }
        }
        return {isize(p.size()), nullptr};
    }

    std::pair<isize, error> ReadAt(std::span<byte> p, int64 off) override {
        std::size_t n = 0;
        if (p.empty()) return {0, nullptr};
        auto it = std::lower_bound(buf.begin(), buf.end(), off,
                                   [](const repeatedByte& rb, int64 o) { return rb.off + rb.n < o; });
        if (it != buf.end()) {
            int64 skipBytes = off - it->off;
            for (; it != buf.end(); ++it) {
                auto repeat = std::size_t(std::min(it->n - skipBytes, int64(p.size() - n)));
                memsetBytes(p.subspan(n, repeat), it->b);
                n += repeat;
                if (n == p.size()) return {isize(n), nullptr};
                skipBytes = 0;
            }
        }
        return {isize(n), n != p.size() ? io::ErrUnexpectedEOF : nullptr};
    }
};

// fakeHash32 is a dummy Hash32 that always returns 0.
struct fakeHash32 final : hash::Hash32 {
    std::pair<isize, error> Write(std::span<const byte> p) override { return {isize(p.size()), nullptr}; }
    uint32 Sum32() const override { return 0; }
    slice<byte> Sum(slice<byte> b) const override { return b; }
    void Reset() override {}
    isize Size() const override { return 4; }
    isize BlockSize() const override { return 1; }
};

// Go's f.(*fileWriter): the writer of the file w.CreateHeader returned.
fileWriter& asFileWriter(const ptr<io::Writer>& w) { return dynamic_cast<fileWriter&>(*w); }

}  // namespace

// Just testing the rleBuffer used in the Zip64 test above. Not used by the zip code.
TEST(GoZip, RLEBuffer) {
    rleBuffer b;
    std::string all;
    for (auto w : {"abcdeee"sv, "eeeeeee"sv, "eeeefghaaiii"sv}) {
        b.Write(as_bytes(w));
        all += w;
    }
    ASSERT_EQ(b.buf.size(), 10u) << "len(b.buf)";

    for (std::size_t i = 0; i < all.size(); i++) {
        for (std::size_t j = 0; j < all.size() - i; j++) {
            std::vector<byte> buf(j);
            auto [n, err] = b.ReadAt(buf, int64(i));
            if (err || std::size_t(n) != buf.size()) {
                ADD_FAILURE() << "ReadAt(" << i << ", " << j << ") = " << n << ", " << err << "; want " << buf.size()
                              << ", nil";
            }
            EXPECT_EQ(view(buf), std::string_view(all).substr(i, j)) << "ReadAt(" << i << ", " << j << ")";
        }
    }
}

namespace {

// suffixSaver is an io.Writer & io.ReaderAt that remembers the last 0
// to 'keep' bytes of data written to it. Call Suffix to get the
// suffix bytes.
const error errDiscardedBytes = errors::New("ReadAt of discarded bytes");

struct suffixSaver final : io::Writer, io::ReaderAt {
    explicit suffixSaver(int keep) : keep(keep) {}

    int keep;
    std::vector<byte> buf;
    int start = 0;
    int64 size = 0;

    int64 Size() const { return size; }

    std::pair<isize, error> ReadAt(std::span<byte> p, int64 off) override {
        int64 back = size - off;
        if (back > int64(keep)) return {0, errDiscardedBytes};
        auto suf = Suffix();
        std::size_t n = Copy(p, std::span<const byte>(suf).subspan(suf.size() - std::size_t(back)));
        return {isize(n), n != p.size() ? io::EOF_ : nullptr};
    }

    std::vector<byte> Suffix() const {
        if (int(buf.size()) < keep) return buf;
        auto b = std::vector<byte>(std::size_t(keep));
        std::size_t n = Copy(std::span<byte>(b), std::span<const byte>(buf).subspan(std::size_t(start)));
        Copy(std::span<byte>(b).subspan(n), std::span<const byte>(buf));
        return b;
    }

    std::pair<isize, error> Write(std::span<const byte> p) override {
        isize n = isize(p.size());
        size += int64(p.size());
        if (int(buf.size()) < keep) {
            std::size_t space = std::size_t(keep) - buf.size();
            std::size_t add = std::min(p.size(), space);
            buf.insert(buf.end(), p.begin(), p.begin() + add);
            p = p.subspan(add);
        }
        while (!p.empty()) {
            std::size_t k = Copy(std::span<byte>(buf).subspan(std::size_t(start)), p);
            p = p.subspan(k);
            start += int(k);
            if (start == keep) start = 0;
        }
        return {n, nullptr};
    }
};

// suffixIsZip64: whether the zip in zip, of zip.Size() bytes, ends in a
// zip64 directory end.
template <typename Z>
bool suffixIsZip64(Z& zip) {
    std::vector<byte> d(1024);
    if (auto [_, err] = zip.ReadAt(d, zip.Size() - int64(d.size())); err) {
        ADD_FAILURE() << "ReadAt: " << err;
        return false;
    }

    int sigOff = findSignatureInBlock(d);
    if (sigOff == -1) {
        ADD_FAILURE() << "failed to find signature in block";
        return false;
    }

    auto [dirOff, err] = findDirectory64End(zip, zip.Size() - int64(d.size()) + int64(sigOff));
    if (err) {
        ADD_FAILURE() << "findDirectory64End: " << err;
        return false;
    }
    if (dirOff == -1) return false;

    d.assign(directory64EndLen, 0);
    if (auto [_, rerr] = zip.ReadAt(d, dirOff); rerr) {
        ADD_FAILURE() << "ReadAt(off=" << dirOff << "): " << rerr;
        return false;
    }

    readBuf b{d};
    if (uint32 sig = b.u32(); sig != directory64EndSignature) return false;

    uint64 size = b.u64();
    EXPECT_EQ(size, uint64(directory64EndLen - 12)) << "expected length";
    return true;
}

// generatesZip64 reports whether f wrote a zip64 file.
// f is also responsible for closing w.
bool generatesZip64(const std::function<void(Writer&)>& f) {
    auto ss = make_ptr<suffixSaver>(10 << 20);
    auto w = NewWriter(ss);
    f(*w);
    return suffixIsZip64(*ss);
}

ptr<rleBuffer> testZip64(int64 size) {
    constexpr int64 chunkSize = 1024;
    int64 chunks = size / chunkSize;
    // write size bytes plus "END\n" to a zip file
    auto buf = make_ptr<rleBuffer>();
    auto w = NewWriter(buf);
    auto [f, err] = w->CreateHeader(FileHeader{.Name = "huge.txt", .Method = Store});
    if (err) {
        ADD_FAILURE() << err;
        return buf;
    }
    asFileWriter(f).crc32 = make_ptr<fakeHash32>();
    std::vector<byte> chunk(chunkSize, '.');
    for (int64 i = 0; i < chunks; i++) {
        if (auto [_, werr] = f->Write(chunk); werr) {
            ADD_FAILURE() << "write chunk: " << werr;
            return buf;
        }
    }
    if (int64 frag = size % chunkSize; frag > 0) {
        if (auto [_, werr] = f->Write(std::span<const byte>(chunk).first(std::size_t(frag))); werr) {
            ADD_FAILURE() << "write chunk: " << werr;
            return buf;
        }
    }
    auto end = as_bytes("END\n"sv);
    if (auto [_, werr] = f->Write(end); werr) {
        ADD_FAILURE() << "write end: " << werr;
        return buf;
    }
    if (error cerr = w->Close()) {
        ADD_FAILURE() << cerr;
        return buf;
    }

    // read back zip file and check that we get to the end of it
    auto [r, rerr] = NewReader(buf, buf->Size());
    if (rerr) {
        ADD_FAILURE() << "reader: " << rerr;
        return buf;
    }
    auto& f0 = r->File[0];
    auto [rc, oerr] = f0->Open();
    if (oerr) {
        ADD_FAILURE() << "opening: " << oerr;
        return buf;
    }
    dynamic_cast<checksumReader&>(*rc).hash = make_ptr<fakeHash32>();
    for (int64 i = 0; i < chunks; i++) {
        if (auto [_, ferr] = io::ReadFull(*rc, chunk); ferr) {
            ADD_FAILURE() << "read: " << ferr;
            return buf;
        }
    }
    if (int64 frag = size % chunkSize; frag > 0) {
        if (auto [_, ferr] = io::ReadFull(*rc, std::span<byte>(chunk).first(std::size_t(frag))); ferr) {
            ADD_FAILURE() << "read: " << ferr;
            return buf;
        }
    }
    auto [gotEnd, eerr] = io::ReadAll(*rc);
    if (eerr) {
        ADD_FAILURE() << "read end: " << eerr;
        return buf;
    }
    EXPECT_TRUE(bytes::Equal(gotEnd, end)) << "End of zip64 archive " << strconv::Quote(view(gotEnd)) << ", want "
                                           << strconv::Quote(view(end));
    EXPECT_FALSE(rc->Close()) << "closing";
    if (size + int64(end.size()) >= (int64(1) << 32) - 1) {
        EXPECT_EQ(f0->UncompressedSize, uint32(uint32max)) << "UncompressedSize";
    }

    EXPECT_EQ(f0->UncompressedSize64, uint64(size) + uint64(end.size())) << "UncompressedSize64";

    return buf;
}

// Issue 9857
void testZip64DirectoryRecordLength(rleBuffer& buf) { EXPECT_TRUE(suffixIsZip64(buf)) << "not a zip64"; }

void testValidHeader(const FileHeader& h) {
    auto buf = make_ptr<bytes::Buffer>();
    auto z = NewWriter(buf);

    auto [f, err] = z->CreateHeader(h);
    ASSERT_FALSE(err) << "error creating header: " << err;
    std::tie(std::ignore, err) = f->Write(as_bytes("hi"sv));
    ASSERT_FALSE(err) << "error writing content: " << err;
    ASSERT_FALSE(z->Close()) << "error closing zip writer";

    auto [zf, rerr] = newReaderOf(buf->Bytes());
    ASSERT_FALSE(rerr) << "got " << rerr << ", expected nil";
    const FileHeader& zh = *zf->File[0];
    ASSERT_TRUE(zh.Name == h.Name && zh.Method == h.Method && zh.UncompressedSize64 == 2)
        << "got " << strconv::Quote(zh.Name) << "/" << zh.Method << "/" << zh.UncompressedSize64 << " expected "
        << strconv::Quote(h.Name) << "/" << h.Method << "/2";
}

}  // namespace

TEST(GoZip, Zip64) {
    constexpr int64 size = int64(1) << 32;  // before the "END\n" part
    auto buf = testZip64(size);
    testZip64DirectoryRecordLength(*buf);
}

TEST(GoZip, Zip64EdgeCase) {
    // Test a zip file with uncompressed size 0xFFFFFFFF.
    // That's the magic marker for a 64-bit file, so even though
    // it fits in a 32-bit field we must use the 64-bit field.
    // Go 1.5 and earlier got this wrong,
    // writing an invalid zip file.
    constexpr int64 size = (int64(1) << 32) - 1 - int64("END\n"sv.size());  // before the "END\n" part
    auto buf = testZip64(size);
    testZip64DirectoryRecordLength(*buf);
}

// Tests that we generate a zip64 file if the directory at offset
// 0xFFFFFFFF, but not before.
TEST(GoZip, Zip64DirectoryOffset) {
    constexpr std::string_view filename = "huge.txt";
    auto gen = [&](uint64 wantOff) {
        return [=](Writer& w) {
            w.testHookCloseSizeOffset = [=](uint64, uint64 off) {
                EXPECT_EQ(off, wantOff) << "central directory offset";
            };
            auto [f, err] = w.CreateHeader(FileHeader{.Name = filename, .Method = Store});
            ASSERT_FALSE(err) << err;
            asFileWriter(f).crc32 = make_ptr<fakeHash32>();
            uint64 size = wantOff - fileHeaderLen - uint64(filename.size()) - dataDescriptorLen;
            zeros z;
            auto [_, cerr] = io::CopyN(*f, z, int64(size));
            ASSERT_FALSE(cerr) << cerr;
            ASSERT_FALSE(w.Close());
        };
    };
    {
        SCOPED_TRACE("uint32max-2_NoZip64");
        EXPECT_FALSE(generatesZip64(gen(0xfffffffe))) << "unexpected zip64";
    }
    {
        SCOPED_TRACE("uint32max-1_Zip64");
        EXPECT_TRUE(generatesZip64(gen(0xffffffff))) << "expected zip64";
    }
}

// At 16k records, we need to generate a zip64 file.
TEST(GoZip, Zip64ManyRecords) {
    auto gen = [](int numRec) {
        return [=](Writer& w) {
            for (int i = 0; i < numRec; i++) {
                auto [_, err] = w.CreateHeader(FileHeader{.Name = "a.txt", .Method = Store});
                ASSERT_FALSE(err) << err;
            }
            ASSERT_FALSE(w.Close());
        };
    };
    // 16k-1 records shouldn't make a zip64:
    {
        SCOPED_TRACE("uint16max-1_NoZip64");
        EXPECT_FALSE(generatesZip64(gen(0xfffe))) << "unexpected zip64";
    }
    // 16k records should make a zip64:
    {
        SCOPED_TRACE("uint16max_Zip64");
        EXPECT_TRUE(generatesZip64(gen(0xffff))) << "expected zip64";
    }
}

// Zip64 is required if the total size of the records is uint32max.
TEST(GoZip, Zip64LargeDirectory) {
    // gen returns a func that writes a zip with a wantLen bytes
    // of central directory.
    auto gen = [](int64 wantLen) {
        return [=](Writer& w) {
            w.testHookCloseSizeOffset = [=](uint64 size, uint64) {
                EXPECT_EQ(size, uint64(wantLen)) << "Close central directory size";
            };

            string uint16string = strings::Repeat(".", uint16max);
            int64 remain = wantLen;
            while (remain > 0) {
                int commentLen = int(uint16max) - directoryHeaderLen - 1;
                int thisRecLen = directoryHeaderLen + int(uint16max) + commentLen;
                if (int64(thisRecLen) > remain) {
                    int remove = thisRecLen - int(remain);
                    commentLen -= remove;
                    thisRecLen -= remove;
                }
                remain -= int64(thisRecLen);
                auto [f, err] = w.CreateHeader(FileHeader{
                    .Name = uint16string,
                    .Comment = uint16string.slice(0, std::size_t(commentLen)),  // shares the buffer, as Go's [:n] does
                });
                ASSERT_FALSE(err) << "CreateHeader: " << err;
                asFileWriter(f).crc32 = make_ptr<fakeHash32>();
            }
            ASSERT_FALSE(w.Close()) << "Close";
        };
    };
    {
        SCOPED_TRACE("uint32max-1_NoZip64");
        auto buf = make_ptr<rleBuffer>();
        auto w = NewWriter(buf);
        gen(int64(uint32max) - 1)(*w);
        EXPECT_FALSE(suffixIsZip64(*buf)) << "unexpected zip64";
        auto [_, err] = NewReader(buf, buf->Size());
        EXPECT_FALSE(err) << "NewReader: " << err;
    }
    {
        SCOPED_TRACE("uint32max_HasZip64");
        auto buf = make_ptr<rleBuffer>();
        auto w = NewWriter(buf);
        gen(int64(uint32max))(*w);
        EXPECT_TRUE(suffixIsZip64(*buf)) << "expected zip64";
        // Round-trip through NewReader. With CD size exactly 0xFFFFFFFF,
        // records well below 0xFFFF, and dirOffset == 0, the only EOCD
        // field that holds the placeholder is directorySize.
        auto [_, err] = NewReader(buf, buf->Size());
        EXPECT_FALSE(err) << "NewReader: " << err;
    }
}

// Issue 4302.
TEST(GoZip, HeaderInvalidTagAndSize) {
    constexpr std::string_view timeFormat = "20060102T150405.000.txt";

    auto ts = time::Now();
    string filename = ts.Format(timeFormat);

    FileHeader h{
        .Name = filename,
        .Method = Deflate,
        .Extra = bytesOf(ts.Format(time::RFC3339Nano)),  // missing tag and len, but Extra is best-effort parsing
    };
    h.SetModTime(ts);

    testValidHeader(h);
}

TEST(GoZip, HeaderTooShort) {
    const byte extra[] = {byte(zip64ExtraID)};  // missing size and second half of tag, but Extra is best-effort parsing
    FileHeader h{
        .Name = "foo.txt",
        .Method = Deflate,
        .Extra = slice<byte>::of(std::span<const byte>(extra)),
    };
    testValidHeader(h);
}

TEST(GoZip, HeaderTooLongErr) {
    struct headerTest {
        string name;
        slice<byte> extra;
        error wanterr;
    };
    const byte ff[] = {0xff};
    std::vector<headerTest> headerTests = {
        {strings::Repeat("x", 1 << 16), slice<byte>::make(0), errLongName},
        {"long_extra", bytes::Repeat(ff, 1 << 16), errLongExtra},
    };

    // write a zip file
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);

    for (auto& t : headerTests) {
        FileHeader h{.Name = t.name, .Extra = t.extra};
        auto [_, err] = w->CreateHeader(h);
        EXPECT_EQ(err, t.wanterr) << "error=" << err << ", want " << t.wanterr;
    }

    ASSERT_FALSE(w->Close());
}

TEST(GoZip, HeaderIgnoredSize) {
    const byte extra[] = {
        byte(zip64ExtraID & 0xFF), byte(zip64ExtraID >> 8), 24, 0, 1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, 8,
        1, 2, 3, 4, 5, 6, 7, 8, 1, 2, 3, 4, 5, 6, 7, 8,
    };  // bad size but shouldn't be consulted
    FileHeader h{
        .Name = "foo.txt",
        .Method = Deflate,
        .Extra = slice<byte>::of(std::span<const byte>(extra)),
    };
    testValidHeader(h);
}

// Issue 4393. It is valid to have an extra data header
// which contains no body.
TEST(GoZip, ZeroLengthHeader) {
    const byte extra[] = {
        85, 84, 5, 0, 3, 154, 144, 195, 77,  // tag 21589 size 5
        85, 120, 0, 0,                       // tag 30805 size 0
    };
    FileHeader h{
        .Name = "extadata.txt",
        .Method = Deflate,
        .Extra = slice<byte>::of(std::span<const byte>(extra)),
    };
    testValidHeader(h);
}

TEST(GoZip, SuffixSaver) {
    constexpr int keep = 10;
    suffixSaver ss(keep);
    ss.Write(as_bytes("abc"sv));
    EXPECT_EQ(view(ss.Suffix()), "abc");
    ss.Write(as_bytes("defghijklmno"sv));
    EXPECT_EQ(view(ss.Suffix()), "fghijklmno");
    EXPECT_EQ(ss.Size(), int64("abc"sv.size() + "defghijklmno"sv.size())) << "Size";
    std::vector<byte> buf(std::size_t(ss.Size()));
    for (int64 off = 0; off < ss.Size(); off++) {
        for (int size = 1; size <= int(ss.Size() - off); size++) {
            auto readBuf = std::span<byte>(buf).first(std::size_t(size));
            auto [n, err] = ss.ReadAt(readBuf, off);
            if (off < ss.Size() - keep) {
                if (err != errDiscardedBytes) {
                    ADD_FAILURE() << "off " << off << ", size " << size << " = " << n << ", " << err
                                  << "; want errDiscardedBytes";
                }
                continue;
            }
            auto want = "abcdefghijklmno"sv.substr(std::size_t(off), std::size_t(size));
            auto got = view(readBuf.first(std::size_t(n)));
            if (err || got != want) {
                ADD_FAILURE() << "off " << off << ", size " << size << " = " << n << ", " << err << " ("
                              << strconv::Quote(got) << "); want " << strconv::Quote(want);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// zip64_sparse_test.go

namespace {

const auto& le = binary::LittleEndian;

struct sparseSpan {
    int64 Offset = 0;
    std::vector<byte> Data;
};

// A sparseFile represents an archive as a sequence of non-zero byte spans
// (the LFH headers, the Central Directory, the EOCD records, and any
// non-zero compressed bodies) plus a total length. Bytes outside any span
// are implicitly zero. This is the storage format used for goldens under
// testdata/zip64/ (suffix .zsparse) and the in-memory shape produced by
// the writer-reproduction harness.
//
// On-disk layout (all little-endian):
//
//	uint64 size
//	uint32 numSpans
//	for each span:
//		uint64 offset
//		uint32 dataLen
//		dataLen bytes
//
// Spans are sorted by offset and non-overlapping.
struct sparseFile final : io::ReaderAt {
    int64 Size = 0;
    std::vector<sparseSpan> Spans;

    // ReadAt implements [io.ReaderAt] by serving the underlying spans and
    // synthesizing zero bytes for any gap inside [0, Size).
    std::pair<isize, error> ReadAt(std::span<byte> p, int64 off) override {
        if (off < 0) return {0, errors::New("sparseFile: negative offset")};
        if (off >= Size) return {0, io::EOF_};
        int64 end = std::min(off + int64(p.size()), Size);
        std::size_t n = std::size_t(end - off);
        std::memset(p.data(), 0, n);
        for (auto& s : Spans) {
            int64 sEnd = s.Offset + int64(s.Data.size());
            if (sEnd <= off || s.Offset >= end) continue;
            int64 from = std::max(s.Offset, off);
            int64 to = std::min(sEnd, end);
            std::memcpy(p.data() + (from - off), s.Data.data() + (from - s.Offset), std::size_t(to - from));
        }
        if (n < p.size()) return {isize(n), io::EOF_};
        return {isize(n), nullptr};
    }

    // materializeTail returns the last keep bytes of the conceptual file as a
    // plain byte slice, suitable for [parseCD].
    std::pair<std::vector<byte>, uint64> materializeTail(int64 keep) {
        if (keep > Size) keep = Size;
        int64 base = Size - keep;
        auto buf = std::vector<byte>(std::size_t(keep));
        ReadAt(buf, base);
        return {buf, uint64(base)};
    }
};

constexpr std::size_t sparseChunk = 4096;

// isAllZero reports whether every byte in b is 0.
bool isAllZero(std::span<const byte> b) {
    return std::all_of(b.begin(), b.end(), [](byte c) { return c == 0; });
}

// readSparse parses the on-disk format from r.
std::pair<ptr<sparseFile>, error> readSparse(io::Reader& r) {
    byte hdr[12];
    if (auto [_, err] = io::ReadFull(r, hdr); err) return {nullptr, err};
    auto f = make_ptr<sparseFile>();
    f->Size = int64(le.Uint64(std::span<const byte>(hdr).first(8)));
    uint32 n = le.Uint32(std::span<const byte>(hdr).subspan(8));
    if (n > 1 << 20) return {nullptr, fmt::Errorf("sparseFile: implausible span count {}", n)};
    f->Spans.resize(n);
    for (auto& s : f->Spans) {
        byte b[12];
        if (auto [_, err] = io::ReadFull(r, b); err) return {nullptr, err};
        s.Offset = int64(le.Uint64(std::span<const byte>(b).first(8)));
        uint32 sz = le.Uint32(std::span<const byte>(b).subspan(8));
        s.Data.resize(sz);
        if (auto [_, err] = io::ReadFull(r, s.Data); err) return {nullptr, err};
    }
    if (!std::is_sorted(f->Spans.begin(), f->Spans.end(),
                        [](const sparseSpan& a, const sparseSpan& b) { return a.Offset < b.Offset; })) {
        return {nullptr, errors::New("sparseFile: spans not sorted")};
    }
    return {f, nullptr};
}

// readSparseFile reads a sparse file of Go's testdata (zip64/name). The
// file is expected to be gzip-compressed; the outer gzip wrap shrinks
// goldens that contain non-zero compressed bodies by 100x.
std::pair<ptr<sparseFile>, error> readSparseFile(std::string_view name) {
    auto [zr, err] = gzip::NewReader(bytes::NewReader(readTestdata(name)));
    if (err) return {nullptr, err};
    auto res = readSparse(*zr);
    zr->Close();
    return res;
}

// sparseBuffer accumulates writes into a [sparseFile], dropping any
// chunkSize-byte chunk that is all-zero. This makes capturing the result
// of pushing multi-GiB streams of zeros through the writer almost free —
// the only bytes that end up retained are the LFHs, the Central
// Directory, the EOCD records, and any non-zero compressed body.
struct sparseBuffer final : io::Writer {
    ptr<sparseFile> f = make_ptr<sparseFile>();
    bool cur = false;  // whether the last span is open

    std::pair<isize, error> Write(std::span<const byte> p) override {
        isize n = isize(p.size());
        while (!p.empty()) {
            std::size_t k = std::min(p.size(), sparseChunk);
            auto chunk = p.first(k);
            if (isAllZero(chunk)) {
                cur = false;
            } else {
                if (!cur) {
                    f->Spans.push_back(sparseSpan{.Offset = f->Size, .Data = {}});
                    cur = true;
                }
                auto& d = f->Spans.back().Data;
                d.insert(d.end(), chunk.begin(), chunk.end());
            }
            f->Size += int64(k);
            p = p.subspan(k);
        }
        return {n, nullptr};
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// zip64_test.go

namespace {

// zip64SubID identifies one of the three sub-fields that may appear in a
// Zip64 extended-information extra field, in the spec-defined order.
enum class zip64SubID { z64USize = 1, z64CSize, z64Offset };

std::string fmtSubIDs(const std::vector<zip64SubID>& ids) {
    std::string s = "[";
    for (std::size_t i = 0; i < ids.size(); i++) {
        if (i) s += " ";
        switch (ids[i]) {
            case zip64SubID::z64USize: s += "usize"; break;
            case zip64SubID::z64CSize: s += "csize"; break;
            case zip64SubID::z64Offset: s += "offset"; break;
        }
    }
    return s + "]";
}

struct cdEntry {
    std::string Name;
    uint16 Method = 0;
    uint16 ReaderVersion = 0;

    // Raw 32-bit fields from the CD record. A value of 0xFFFFFFFF indicates
    // the real value is in the Zip64 extended-information extra field.
    uint32 RawCSize = 0;
    uint32 RawUSize = 0;
    uint32 RawOffset = 0;

    // Resolved 64-bit values (from the 32-bit field if not a placeholder,
    // otherwise from the Zip64 extra).
    uint64 CSize64 = 0;
    uint64 USize64 = 0;
    uint64 Offset64 = 0;

    // Sub-fields present in the Zip64 extra, in the order they appear.
    std::vector<zip64SubID> Z64ExtraFields;
};

struct eocdRec {
    uint16 Records = 0;  // 0xFFFF if placeholder
    uint32 Size = 0;     // 0xFFFFFFFF if placeholder
    uint32 Offset = 0;   // 0xFFFFFFFF if placeholder
};

struct eocd64Rec {
    uint64 Records = 0;
    uint64 Size = 0;
    uint64 Offset = 0;
};

struct cdSnapshot {
    std::vector<cdEntry> Entries;
    eocdRec EOCD;
    bool HasEOCD64 = false;
    eocd64Rec EOCD64;
};

bool isPlaceholder32(uint32 v) { return v == uint32max; }
bool isPlaceholder16(uint16 v) { return v == uint16max; }

// findEOCD locates the EOCD record by scanning back from the end of data,
// matching both the signature and the trailing comment-length field.
std::pair<uint64, error> findEOCD(std::span<const byte> data) {
    if (data.size() < std::size_t(directoryEndLen)) return {0, errors::New("zip: too short for EOCD")};
    int64 maxComment = int64(uint16max);
    int64 lo = int64(data.size()) - directoryEndLen;
    int64 hi = lo;
    lo = hi > maxComment ? hi - maxComment : 0;
    for (int64 i = hi; i >= lo; i--) {
        if (le.Uint32(data.subspan(std::size_t(i))) != directoryEndSignature) continue;
        int64 cl = le.Uint16(data.subspan(std::size_t(i) + 20));
        if (i + directoryEndLen + cl == int64(data.size())) return {uint64(i), nullptr};
    }
    return {0, errors::New("zip: EOCD not found")};
}

// parseCD parses the Central Directory and EOCD records of a zip archive
// from its raw bytes. data must be the tail of the archive, with baseOffset
// indicating where data[0] sits in the original archive (0 for whole-archive
// input).
std::pair<cdSnapshot, error> parseCD(std::span<const byte> data, uint64 baseOffset) {
    auto [sigOff, err] = findEOCD(data);
    if (err) return {{}, err};
    cdSnapshot snap;
    snap.EOCD.Records = le.Uint16(data.subspan(sigOff + 10));
    snap.EOCD.Size = le.Uint32(data.subspan(sigOff + 12));
    snap.EOCD.Offset = le.Uint32(data.subspan(sigOff + 16));

    uint64 dirOffset = uint64(snap.EOCD.Offset);
    uint64 nRecords = uint64(snap.EOCD.Records);

    // toData converts an absolute archive offset to a data slice offset,
    // returning false if it lies before our captured tail.
    auto toData = [&](uint64 absOff) -> std::pair<uint64, bool> {
        if (absOff < baseOffset) return {0, false};
        return {absOff - baseOffset, true};
    };

    // Look for an EOCD64 locator immediately preceding the EOCD record.
    if (sigOff >= uint64(directory64LocLen)) {
        uint64 locOff = sigOff - directory64LocLen;
        if (le.Uint32(data.subspan(locOff)) == directory64LocSignature) {
            uint64 eocd64Off = le.Uint64(data.subspan(locOff + 8));
            auto [eocd64DataOff, ok] = toData(eocd64Off);
            if (!ok) {
                return {{}, fmt::Errorf("zip: EOCD64 at {:#x} before captured tail (base {:#x})", eocd64Off, baseOffset)};
            }
            if (eocd64DataOff + directory64EndLen > uint64(data.size())) {
                return {{}, errors::New("zip: EOCD64 offset out of range")};
            }
            if (le.Uint32(data.subspan(eocd64DataOff)) != directory64EndSignature) {
                return {{}, errors::New("zip: EOCD64 signature mismatch")};
            }
            snap.HasEOCD64 = true;
            snap.EOCD64.Records = le.Uint64(data.subspan(eocd64DataOff + 32));
            snap.EOCD64.Size = le.Uint64(data.subspan(eocd64DataOff + 40));
            snap.EOCD64.Offset = le.Uint64(data.subspan(eocd64DataOff + 48));
            dirOffset = snap.EOCD64.Offset;
            nRecords = snap.EOCD64.Records;
        }
    }

    auto [off, ok] = toData(dirOffset);
    if (!ok) return {{}, fmt::Errorf("zip: CD at {:#x} before captured tail (base {:#x})", dirOffset, baseOffset)};
    for (uint64 i = 0; i < nRecords; i++) {
        if (off + directoryHeaderLen > uint64(data.size())) {
            return {{}, fmt::Errorf("zip: CD entry {} out of range", i)};
        }
        auto rec = data.subspan(off);
        if (le.Uint32(rec) != directoryHeaderSignature) {
            return {{}, fmt::Errorf("zip: bad CD signature at offset {}", off)};
        }
        cdEntry e;
        e.ReaderVersion = le.Uint16(rec.subspan(6));
        e.Method = le.Uint16(rec.subspan(10));
        e.RawCSize = le.Uint32(rec.subspan(20));
        e.RawUSize = le.Uint32(rec.subspan(24));
        uint64 nameLen = le.Uint16(rec.subspan(28));
        uint64 extraLen = le.Uint16(rec.subspan(30));
        uint64 commLen = le.Uint16(rec.subspan(32));
        e.RawOffset = le.Uint32(rec.subspan(42));

        uint64 recLen = uint64(directoryHeaderLen) + nameLen + extraLen + commLen;
        if (off + recLen > uint64(data.size())) return {{}, fmt::Errorf("zip: CD entry {} truncated", i)};
        uint64 nameOff = off + directoryHeaderLen;
        uint64 extraOff = nameOff + nameLen;
        e.Name = str(view(data.subspan(nameOff, nameLen)));
        auto extra = data.subspan(extraOff, extraLen);

        e.CSize64 = uint64(e.RawCSize);
        e.USize64 = uint64(e.RawUSize);
        e.Offset64 = uint64(e.RawOffset);

        // Walk extra fields; consume the Zip64 sub-field if present.
        // Per the spec and Info-ZIP convention, the Zip64 extra contains
        // 8-byte values for exactly the size/offset fields whose 32-bit
        // counterpart is 0xFFFFFFFF, in the order: USize, CSize, Offset.
        while (extra.size() >= 4) {
            uint16 tag = le.Uint16(extra);
            uint64 size = le.Uint16(extra.subspan(2));
            if (4 + size > uint64(extra.size())) break;
            auto field = extra.subspan(4, size);
            extra = extra.subspan(4 + size);
            if (tag != zip64ExtraID) continue;
            if (e.RawUSize == uint32max && field.size() >= 8) {
                e.USize64 = le.Uint64(field);
                e.Z64ExtraFields.push_back(zip64SubID::z64USize);
                field = field.subspan(8);
            }
            if (e.RawCSize == uint32max && field.size() >= 8) {
                e.CSize64 = le.Uint64(field);
                e.Z64ExtraFields.push_back(zip64SubID::z64CSize);
                field = field.subspan(8);
            }
            if (e.RawOffset == uint32max && field.size() >= 8) {
                e.Offset64 = le.Uint64(field);
                e.Z64ExtraFields.push_back(zip64SubID::z64Offset);
                field = field.subspan(8);
            }
        }

        snap.Entries.push_back(e);
        off += recLen;
    }
    return {snap, nullptr};
}

// errReporter is the subset of [testing.TB] that [compareCDSnapshots] uses.
// The captureReporter lets the test capture mismatches for expected-failure
// cases instead of propagating them to the test.
struct errReporter {
    virtual ~errReporter() = default;
    virtual void Errorf(const std::string& msg) = 0;
};

struct testReporter final : errReporter {
    void Errorf(const std::string& msg) override { ADD_FAILURE() << msg; }
};

struct captureReporter final : errReporter {
    bool failed = false;
    std::string msg;
    void Errorf(const std::string& m) override {
        failed = true;
        msg += m + "\n";
    }
};

// compareCDSnapshots asserts that got matches want on Zip64-relevant fields.
//
// Per-entry size fields (RawCSize, RawUSize, CSize64, USize64) are compared
// exactly — we feed them in from the golden when reproducing, so the writer
// has no excuse to disagree. Per-entry RawOffset and the EOCD records/size/
// offset fields are compared only as placeholder-or-not: their absolute
// values depend on producer-specific LFH layout and that's not what this
// test is pinning down.
void compareCDSnapshots(errReporter& t, const cdSnapshot& want, const cdSnapshot& got) {
    if (got.Entries.size() != want.Entries.size()) {
        t.Errorf(std::format("entry count = {}, want {}", got.Entries.size(), want.Entries.size()));
        return;
    }
    for (std::size_t i = 0; i < want.Entries.size(); i++) {
        auto &we = want.Entries[i], &ge = got.Entries[i];
        // csize and usize come from the declared FileHeader values, so the
        // raw 32-bit fields must match exactly (real value vs. placeholder
        // choice and, when not placeholder, the value itself).
        if (we.RawCSize != ge.RawCSize) {
            t.Errorf(std::format("entry {} {:?}: RawCSize = {:#08x}, want {:#08x}", i, we.Name, ge.RawCSize, we.RawCSize));
        }
        if (we.RawUSize != ge.RawUSize) {
            t.Errorf(std::format("entry {} {:?}: RawUSize = {:#08x}, want {:#08x}", i, we.Name, ge.RawUSize, we.RawUSize));
        }
        // Resolved csize/usize must match — we fed them in from the golden.
        if (we.CSize64 != ge.CSize64) {
            t.Errorf(std::format("entry {} {:?}: CSize64 = {}, want {}", i, we.Name, ge.CSize64, we.CSize64));
        }
        if (we.USize64 != ge.USize64) {
            t.Errorf(std::format("entry {} {:?}: USize64 = {}, want {}", i, we.Name, ge.USize64, we.USize64));
        }
        // Offset is layout-dependent. Compare placeholder-or-not, not value.
        if (isPlaceholder32(we.RawOffset) != isPlaceholder32(ge.RawOffset)) {
            t.Errorf(std::format("entry {} {:?}: RawOffset placeholder = {:#08x}, want {:#08x}", i, we.Name,
                                 ge.RawOffset, we.RawOffset));
        }

        // Zip64 sub-field presence/order, must match exactly.
        if (we.Z64ExtraFields != ge.Z64ExtraFields) {
            t.Errorf(std::format("entry {} {:?}: Zip64 sub-field order = {}, want {}", i, we.Name,
                                 fmtSubIDs(ge.Z64ExtraFields), fmtSubIDs(we.Z64ExtraFields)));
        }
        // ReaderVersion ≥ 45 whenever a Zip64 extra is present.
        if (!we.Z64ExtraFields.empty() && ge.ReaderVersion < zipVersion45) {
            t.Errorf(std::format("entry {} {:?}: ReaderVersion = {}, want ≥ {} (Zip64 extra present)", i, we.Name,
                                 ge.ReaderVersion, zipVersion45));
        }
    }

    // EOCD: compare placeholder-or-not for each field. Exact values are
    // layout-dependent.
    if (isPlaceholder16(want.EOCD.Records) != isPlaceholder16(got.EOCD.Records)) {
        t.Errorf(std::format("EOCD records placeholder = {:#x}, want {:#x}", got.EOCD.Records, want.EOCD.Records));
    }
    if (isPlaceholder32(want.EOCD.Size) != isPlaceholder32(got.EOCD.Size)) {
        t.Errorf(std::format("EOCD size placeholder = {:#x}, want {:#x}", got.EOCD.Size, want.EOCD.Size));
    }
    if (isPlaceholder32(want.EOCD.Offset) != isPlaceholder32(got.EOCD.Offset)) {
        t.Errorf(std::format("EOCD offset placeholder = {:#x}, want {:#x}", got.EOCD.Offset, want.EOCD.Offset));
    }

    if (got.HasEOCD64 != want.HasEOCD64) {
        t.Errorf(std::format("EOCD64 present = {}, want {}", got.HasEOCD64, want.HasEOCD64));
    }
    if (want.HasEOCD64 && got.HasEOCD64) {
        if (got.EOCD64.Records != want.EOCD64.Records) {
            t.Errorf(std::format("EOCD64 records = {}, want {}", got.EOCD64.Records, want.EOCD64.Records));
        }
        // EOCD64.Size and EOCD64.Offset are layout-dependent.
    }
}

// checkReaderMatchesSnapshot opens the archive backed by the sparseFile
// using the production [NewReader] and asserts that the entry list it
// returns matches the [cdSnapshot] (entry count, names, resolved 64-bit
// sizes).
void checkReaderMatchesSnapshot(std::string_view label, const ptr<sparseFile>& f, const cdSnapshot& snap) {
    auto [zr, err] = NewReader(f, f->Size);
    ASSERT_FALSE(err) << label << ": NewReader: " << err;
    if (zr->File.size() != snap.Entries.size()) {
        ADD_FAILURE() << label << ": NewReader returned " << zr->File.size() << " files, parseCD found "
                      << snap.Entries.size();
        return;
    }
    for (std::size_t i = 0; i < zr->File.size(); i++) {
        auto& zf = *zr->File[i];
        auto& want = snap.Entries[i];
        EXPECT_EQ(zf.Name, want.Name) << label << " entry " << i << ": Name";
        EXPECT_EQ(zf.UncompressedSize64, want.USize64) << label << " entry " << i << ": UncompressedSize64";
        EXPECT_EQ(zf.CompressedSize64, want.CSize64) << label << " entry " << i << ": CompressedSize64";
    }
}

// reproduceCD writes a zip archive with the same logical entries as golden
// into a [sparseBuffer] (which drops all-zero chunks, so pushing multi-GiB
// streams of zeros through the writer is essentially free) and returns the
// resulting [sparseFile].
//
// For entries where compressed == uncompressed (Store, or other 1:1 cases)
// we drive the Writer through [Writer.CreateHeader] so that the data
// descriptor, offset accounting, and Close-time CD emission all exercise
// the production streaming path. The CRC32 hasher is replaced with
// [fakeHash32] to avoid hashing many GiB of zeros.
//
// For entries where compressed ≪ uncompressed (Method=Deflate over zeros),
// actually deflating multi-GiB streams at test time is prohibitively slow,
// so we fall back to [Writer.CreateRaw] and declare the sizes directly.
// The Central Directory output is identical either way.
ptr<sparseFile> reproduceCD(const cdSnapshot& golden) {
    auto sb = make_ptr<sparseBuffer>();
    auto w = NewWriter(sb);
    zeros z;
    for (std::size_t i = 0; i < golden.Entries.size(); i++) {
        auto& e = golden.Entries[i];
        if (e.CSize64 == e.USize64) {
            auto [fw, err] = w->CreateHeader(FileHeader{.Name = e.Name, .Method = e.Method});
            if (err) {
                ADD_FAILURE() << "CreateHeader[" << i << " " << e.Name << "]: " << err;
                return sb->f;
            }
            asFileWriter(fw).crc32 = make_ptr<fakeHash32>();
            if (auto [_, cerr] = io::CopyN(*fw, z, int64(e.USize64)); cerr) {
                ADD_FAILURE() << "CopyN[" << i << " " << e.Name << "]: " << cerr;
                return sb->f;
            }
            continue;
        }
        FileHeader fh{
            .Name = e.Name,
            .Method = e.Method,
            .CompressedSize64 = e.CSize64,
            .UncompressedSize64 = e.USize64,
        };
        auto [fw, err] = w->CreateRaw(fh);
        if (err) {
            ADD_FAILURE() << "CreateRaw[" << i << " " << e.Name << "]: " << err;
            return sb->f;
        }
        if (auto [_, cerr] = io::CopyN(*fw, z, int64(e.CSize64)); cerr) {
            ADD_FAILURE() << "CopyN[" << i << " " << e.Name << "]: " << cerr;
            return sb->f;
        }
    }
    if (error err = w->Close()) ADD_FAILURE() << "Close: " << err;
    return sb->f;
}

// hexDump returns a short hex dump of data for failure messages.
std::string hexDump(std::span<const byte> data) {
    if (data.size() > 4096) data = data.subspan(data.size() - 4096);
    std::string b;
    for (std::size_t i = 0; i < data.size(); i += 16) {
        std::size_t end = std::min(i + 16, data.size());
        b += std::format("{:04x} ", i);
        for (std::size_t j = i; j < end; j++) b += std::format(" {:02x}", data[j]);
        b += "\n";
    }
    return b;
}

}  // namespace

// TestZip64WriterCDGoldens checks that the archive/zip Writer emits a Central
// Directory that matches the Zip64 conventions used by Info-ZIP, libarchive,
// and the pre-CL archive/zip writer (go126-*), for archives at or above 4 GiB,
// except where we intentionally diverged.
//
// For each golden in testdata/zip64/*.zsparse (see [sparseFile] for the
// committed format), the test:
//  1. Parses the golden's CD into a producer-independent snapshot.
//  2. Verifies the production [NewReader] parses the same archive.
//  3. Replays the same entries through a fresh [Writer] into a [sparseBuffer]
//     and parses our own CD.
//  4. Verifies the production [NewReader] parses our reproduced archive too.
//  5. Compares the two snapshots field-by-field, ignoring producer-specific
//     details.
TEST(GoZip, Zip64WriterCDGoldens) {
    auto matches = go_archive_testdata::testdataFiles("zip/zip64");
    ASSERT_FALSE(matches.empty()) << "missing Zip64 goldens in testdata/zip64";

    // Tail materialized for parseCD. Goldens have ≤ 2 entries; their CD
    // plus EOCD records fits in well under 1 MiB.
    constexpr int64 tailKeep = 1 << 20;

    // archive/zip's writer takes the most defensive position on every
    // spec-fuzzy point (Go's comments say which goldens differ and why).
    const std::map<std::string, bool, std::less<>> expectedDiff = {
        // Info-ZIP treats a CD size field of exactly 0xFFFFFFFF as a real
        // value and omits the Zip64 extra; archive/zip defensively emits
        // the Zip64 extra with USize64+CSize64.
        {"infozip-store-4g-minus-1", true},
        // Info-ZIP treats a CD offset field of exactly 0xFFFFFFFF as a real
        // value and omits the Zip64 extra for offset; archive/zip defensively
        // emits the Zip64 extra with the offset sub-field.
        {"infozip-offset-eq-4g", true},
        // libarchive's writer emits EOCD64 only on EOCD-level overflow;
        // archive/zip also emits EOCD64 when any per-entry CD record uses a
        // Zip64 extra, even if the EOCD fields fit in 32 bits.
        {"libarchive-deflate-zeros-5g", true},
        // libarchive's LFH always carries a UT timestamp extra (~9 bytes),
        // so its dirOffset for a body of 4GiB-59 lands just past 0xFFFFFFFF
        // and it emits EOCD64. archive/zip's streaming LFH has no such
        // extras and stays under uint32max.
        {"libarchive-store-just-under-4g", true},
        // The old archive/zip writer differs from the current writer on
        // every Zip64-using entry.
        {"go126-store-5g", true},
        {"go126-deflate-zeros-5g", true},
        {"go126-store-4g-minus-1", true},
        {"go126-store-4g-minus-2", true},
        {"go126-store-exact-4g", true},
        {"go126-offset-past-4g", true},
        {"go126-offset-eq-4g", true},
        {"go126-store-just-under-4g", false},
    };

    for (auto p : matches) {
        if (!p.ends_with(".zsparse")) continue;
        std::string name = str(strings::TrimSuffix(path::Base(p), ".zsparse"));
        SCOPED_TRACE(name);
        [&] {
            auto [goldenSF, err] = readSparseFile(p.substr("zip/"sv.size()));
            ASSERT_FALSE(err) << "read golden: " << err;
            auto [goldenData, goldenBase] = goldenSF->materializeTail(tailKeep);
            auto [golden, perr] = parseCD(goldenData, goldenBase);
            ASSERT_FALSE(perr) << "parse golden CD: " << perr;

            // Verify the production Reader can parse the full golden.
            checkReaderMatchesSnapshot("golden", goldenSF, golden);

            auto oursSF = reproduceCD(golden);
            auto [oursData, oursBase] = oursSF->materializeTail(tailKeep);
            auto [got, gerr] = parseCD(oursData, oursBase);
            ASSERT_FALSE(gerr) << "parse reproduced CD: " << gerr << "\nbytes:\n" << hexDump(oursData);
            // Verify the production Reader can parse archive/zip's own
            // output and gets the same view of the entries.
            checkReaderMatchesSnapshot("reproduced", oursSF, got);

            if (auto it = expectedDiff.find(name); it != expectedDiff.end() && it->second) {
                captureReporter cap;
                compareCDSnapshots(cap, golden, got);
                EXPECT_TRUE(cap.failed) << "expected this golden to fail equivalence, but it passed";
                return;
            }
            testReporter t;
            compareCDSnapshots(t, golden, got);
        }();
    }
}

// TestZip64LFHBothPlaceholders covers the [Writer.CreateRaw] + no-data-
// descriptor path where the entry's uncompressed or compressed size exceeds
// 4 GiB. The Local File Header carries a Zip64 extra with both 8-byte
// USize64 and CSize64 sub-fields (matching Info-ZIP), so per APPNOTE 4.5.3
// both 32-bit size fields in the LFH must be the 0xFFFFFFFF placeholder —
// even if only one of the sizes actually overflows.
TEST(GoZip, Zip64LFHBothPlaceholders) {
    auto buf = make_ptr<bytes::Buffer>();
    auto w = NewWriter(buf);
    FileHeader fh{
        .Name = "x",
        .Method = Deflate,
        .CompressedSize64 = 1024,
        .UncompressedSize64 = uint64(5) << 30,  // > 4 GiB
    };
    auto [fw, err] = w->CreateRaw(fh);
    ASSERT_FALSE(err) << err;
    zeros z;
    auto [_, cerr] = io::CopyN(*fw, z, int64(fh.CompressedSize64));
    ASSERT_FALSE(cerr) << cerr;
    ASSERT_FALSE(w->Close());

    std::span<const byte> b = buf->Bytes();
    EXPECT_EQ(le.Uint32(b.subspan(14, 4)), fh.CRC32) << "LFH CRC32";
    EXPECT_EQ(le.Uint32(b.subspan(18, 4)), uint32(uint32max)) << "LFH CompressedSize (placeholder)";
    EXPECT_EQ(le.Uint32(b.subspan(22, 4)), uint32(uint32max)) << "LFH UncompressedSize (placeholder)";

    // The Zip64 LFH extra should carry both 64-bit sub-fields in
    // USize64-then-CSize64 order.
    uint64 nameLen = le.Uint16(b.subspan(26, 2));
    uint64 extraLen = le.Uint16(b.subspan(28, 2));
    ASSERT_EQ(extraLen, 20u) << "LFH extra length";
    auto extra = b.subspan(30 + nameLen, extraLen);
    EXPECT_EQ(le.Uint16(extra.first(2)), zip64ExtraID) << "Zip64 extra tag";
    EXPECT_EQ(le.Uint16(extra.subspan(2, 2)), 16) << "Zip64 extra data length";
    EXPECT_EQ(le.Uint64(extra.subspan(4, 8)), fh.UncompressedSize64) << "Zip64 USize64";
    EXPECT_EQ(le.Uint64(extra.subspan(12, 8)), fh.CompressedSize64) << "Zip64 CSize64";
}
