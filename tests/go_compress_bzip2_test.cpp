// Ported from Go 1.26.8's compress/bzip2 tests (bzip2_test.go), with Go's
// test names and vectors, plus go++'s own for its Writer, which Go lacks:
// round trips at each level, interop with the bzip2 tool, truncated input
// and write errors.
//
// Go's testdata (pass-random1, pass-random2, pass-sawtooth and
// fail-issue5747.bz2.base64) is in tests/testdata/bzip2, embedded. Left
// out: TestBitReader and TestMTF, which test Go's own decoder's internals
// (go++'s decoder is libbz2), and the benchmarks.
#include <gopp/bytes.hpp>
#include <gopp/compress/bzip2.hpp>
#include <gopp/encoding/base64.hpp>
#include <gopp/encoding/hex.hpp>
#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/io.hpp>
#include <gopp/os/exec.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace gopp;

namespace {

constexpr unsigned char passRandom1Bin[] = {
#embed "testdata/bzip2/pass-random1.bin" suffix(,)
    0};
constexpr unsigned char passRandom1Bz2[] = {
#embed "testdata/bzip2/pass-random1.bz2" suffix(,)
    0};
constexpr unsigned char passRandom2Bin[] = {
#embed "testdata/bzip2/pass-random2.bin" suffix(,)
    0};
constexpr unsigned char passRandom2Bz2[] = {
#embed "testdata/bzip2/pass-random2.bz2" suffix(,)
    0};
constexpr unsigned char passSawtoothBz2[] = {
#embed "testdata/bzip2/pass-sawtooth.bz2" suffix(,)
    0};
constexpr char failIssue5747Base64[] = {
#embed "testdata/bzip2/fail-issue5747.bz2.base64" suffix(,)
    0};

slice<byte> bytesOf(const unsigned char* p, std::size_t n) { return slice<byte>::of(std::span<const byte>(p, n)); }
#define EMBEDDED(a) bytesOf(a, sizeof a - 1)

slice<byte> mustDecodeHex(std::string_view s) {
    auto [b, err] = hex::DecodeString(s);
    if (err) panic(err.Error().view());
    return b;
}

// obscuretestdata.DecodeToTempFile, in memory: the file's base64, without
// its line breaks.
slice<byte> mustDecodeBase64(std::string_view s) {
    std::string text;
    for (char c : s) {
        if (c != '\n' && c != '\r') text += c;
    }
    auto [b, err] = base64::StdEncoding.DecodeString(text);
    if (err) panic(err.Error().view());
    return b;
}

std::string trim(std::span<const byte> b) {
    constexpr std::size_t limit = 1024;
    if (b.size() < limit) return hex::EncodeToString(b).str();
    return hex::EncodeToString(b.subspan(0, limit)).str() + "...";
}

std::pair<slice<byte>, error> readAll(std::span<const byte> input) {
    auto rd = bzip2::NewReader(bytes::NewReader(slice<byte>::of(input)));
    return io::ReadAll(*rd);
}

std::pair<slice<byte>, error> compress(std::span<const byte> data, int level) {
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, err] = bzip2::NewWriterLevel(buf, level);
    if (err) return {{}, err};
    if (auto [_, werr] = w->Write(data); werr) return {{}, werr};
    if (auto cerr = w->Close()) return {{}, cerr};
    return {buf->Bytes(), nullptr};
}

// A small deterministic generator (xorshift64*), for test data.
slice<byte> testData(std::size_t n, uint64 seed) {
    uint64 s = seed * 0x9E3779B97F4A7C15ull + 1;
    auto b = slice<byte>::make(n);
    static const std::string_view words[] = {"bzip2 ", "block ", "Burrows-Wheeler ", "\n", "0123456789", "Huffman "};
    for (std::size_t i = 0; i < n;) {
        s ^= s >> 12, s ^= s << 25, s ^= s >> 27;
        auto w = words[(s * 0x2545F4914F6CDD1Dull) % std::size(words)];
        for (std::size_t j = 0; j < w.size() && i < n; j++) b[i++] = byte(w[j]);
    }
    return b;
}

struct failingWriter final : io::Writer {
    error err;
    explicit failingWriter(error e) : err(std::move(e)) {}
    std::pair<isize, error> Write(std::span<const byte>) override { return {0, err}; }
};

}  // namespace

TEST(GoBzip2, TestReader) {
    struct vector {
        std::string desc;
        slice<byte> input;
        slice<byte> output;
        bool fail = false;
    };
    auto sawtooth = slice<byte>::make(1 << 20);
    for (std::size_t i = 0; i < sawtooth.size(); i++) sawtooth[i] = byte(i);
    std::vector<vector> vectors = {
        {"hello world",
         mustDecodeHex("425a68393141592653594eece83600000251800010400006449080200031064c"
                       "4101a7a9a580bb9431f8bb9229c28482776741b0"),
         toBytes("hello world\n")},
        {"concatenated files",
         mustDecodeHex("425a68393141592653594eece83600000251800010400006449080200031064c"
                       "4101a7a9a580bb9431f8bb9229c28482776741b0425a68393141592653594eec"
                       "e83600000251800010400006449080200031064c4101a7a9a580bb9431f8bb92"
                       "29c28482776741b0"),
         toBytes("hello world\nhello world\n")},
        {"32B zeros",
         mustDecodeHex("425a6839314159265359b5aa5098000000600040000004200021008283177245"
                       "385090b5aa5098"),
         slice<byte>::make(32)},
        {"1MiB zeros",
         mustDecodeHex("425a683931415926535938571ce50008084000c0040008200030cc0529a60806"
                       "c4201e2ee48a70a12070ae39ca"),
         slice<byte>::make(1 << 20)},
        {"random data", EMBEDDED(passRandom1Bz2), EMBEDDED(passRandom1Bin)},
        {"random data - full symbol range", EMBEDDED(passRandom2Bz2), EMBEDDED(passRandom2Bin)},
        {"random data - uses RLE1 stage",
         mustDecodeHex("425a6839314159265359d992d0f60000137dfe84020310091c1e280e100e0428"
                       "01099210094806c0110002e70806402000546034000034000000f28300000320"
                       "00d3403264049270eb7a9280d308ca06ad28f6981bee1bf8160727c7364510d7"
                       "3a1e123083421b63f031f63993a0f40051fbf177245385090d992d0f60"),
         mustDecodeHex("92d5652616ac444a4a04af1a8a3964aca0450d43d6cf233bd03233f4ba92f871"
                       "9e6c2a2bd4f5f88db07ecd0da3a33b263483db9b2c158786ad6363be35d17335"
                       "ba")},
        {"1MiB sawtooth", EMBEDDED(passSawtoothBz2), sawtooth},
        {"RLE2 buffer overrun - issue 5747", mustDecodeBase64(std::string_view(failIssue5747Base64, sizeof failIssue5747Base64 - 1)), {}, true},
        {"out-of-range selector - issue 8363",
         mustDecodeHex("425a68393141592653594eece83600000251800010400006449080200031064c"
                       "4101a7a9a580bb943117724538509000000000"),
         {},
         true},
        {"bad block size - issue 13941",
         mustDecodeHex("425a683131415926535936dc55330063ffc0006000200020a40830008b0008b8"
                       "bb9229c28481b6e2a998"),
         {},
         true},
        {"bad huffman delta",
         mustDecodeHex("425a6836314159265359b1f7404b000000400040002000217d184682ee48a70a"
                       "12163ee80960"),
         {},
         true},
    };
    for (std::size_t i = 0; i < vectors.size(); i++) {
        const auto& v = vectors[i];
        auto [buf, err] = readAll(v.input);
        bool fail = bool(err);
        if (fail != v.fail) {
            if (fail) {
                ADD_FAILURE() << "test " << i << " (" << v.desc << "), unexpected failure: " << err;
            } else {
                ADD_FAILURE() << "test " << i << " (" << v.desc << "), unexpected success";
            }
        }
        if (!v.fail && !bytes::Equal(buf, v.output)) {
            ADD_FAILURE() << "test " << i << " (" << v.desc << "), output mismatch:\ngot  " << trim(buf) << "\nwant " << trim(v.output);
        }
    }
}

TEST(GoBzip2, TestZeroRead) {
    auto b = mustDecodeHex("425a6839314159265359b5aa5098000000600040000004200021008283177245385090b5aa5098");
    auto r = bzip2::NewReader(bytes::NewReader(b));
    auto [n, err] = r->Read({});
    EXPECT_EQ(n, 0);
    EXPECT_FALSE(err) << err;
}

// What isn't bzip2 is a StructuralError naming the bad magic value; data
// after the last stream too.
TEST(GoBzip2, BadMagic) {
    auto [_, err] = readAll(toBytes("\x1f\x8b not bzip2 at all"));
    auto* se = errors::As<bzip2::StructuralError>(err);
    ASSERT_TRUE(se) << err;
    EXPECT_EQ(err.Error(), "bzip2 data invalid: bad magic value");
    auto data = mustDecodeHex("425a6839314159265359b5aa5098000000600040000004200021008283177245385090b5aa5098");
    auto trailing = appendSpan(data, std::span<const byte>(reinterpret_cast<const byte*>("junk"), 4));
    auto [out, terr] = readAll(trailing);
    EXPECT_EQ(out.size(), 32u);
    ASSERT_TRUE(terr);
    EXPECT_EQ(terr.Error(), "bzip2 data invalid: bad magic value in continuation file");
}

// Empty input, and input cut anywhere, is io::ErrUnexpectedEOF; what was
// decoded before the cut is a prefix of the data.
TEST(GoBzip2, Truncated) {
    auto [_, eerr] = readAll({});
    EXPECT_EQ(eerr, io::ErrUnexpectedEOF);
    auto data = testData(300 << 10, 1);
    auto [z, err] = compress(data, 1);
    ASSERT_FALSE(err) << err;
    for (std::size_t cut = 1; cut < z.size(); cut += z.size() > 400 ? 997 : 1) {
        SCOPED_TRACE(cut);
        auto [out, rerr] = readAll(z.Sub(0, cut));
        ASSERT_TRUE(rerr);
        EXPECT_TRUE(rerr == io::ErrUnexpectedEOF || errors::As<bzip2::StructuralError>(rerr)) << rerr;
        EXPECT_TRUE(bytes::HasPrefix(data, out));
    }
}

TEST(GoBzip2, WriterRoundTrip) {
    for (auto data : {slice<byte>{}, testData(100, 2), testData(2 << 20, 3)}) {
        for (int level : {bzip2::BestSpeed, 5, bzip2::BestCompression, bzip2::DefaultCompression}) {
            SCOPED_TRACE(fmt::Sprint("{} bytes, level {}", data.size(), level).str());
            auto [z, err] = compress(data, level);
            ASSERT_FALSE(err) << err;
            if (data.size() > 1000) {
                EXPECT_LT(z.size(), data.size() / 2);
            }
            auto [out, rerr] = readAll(z);
            ASSERT_FALSE(rerr) << rerr;
            EXPECT_TRUE(bytes::Equal(out, data));
        }
    }
}

// Reading one byte at a time, which exercises libbz2's pending output.
TEST(GoBzip2, SmallReads) {
    auto data = testData(200 << 10, 4);
    auto [z, err] = compress(data, 9);
    ASSERT_FALSE(err);
    auto r = bzip2::NewReader(bytes::NewReader(z));
    std::string got;
    byte b[7];
    for (;;) {
        auto [n, rerr] = r->Read(b);
        got.append(reinterpret_cast<const char*>(b), std::size_t(n));
        if (rerr == io::EOF_) break;
        ASSERT_FALSE(rerr) << rerr;
    }
    EXPECT_EQ(got, std::string(asStringView(data)));
}

TEST(GoBzip2, WriterLevels) {
    for (int level : {0, 10, -2}) {
        auto [w, err] = bzip2::NewWriterLevel(make_ptr<bytes::Buffer>(), level);
        EXPECT_FALSE(w);
        EXPECT_TRUE(err) << level;
    }
}

TEST(GoBzip2, WriterErrors) {
    auto want = errors::New("underlying write failed");
    auto w = bzip2::NewWriter(make_ptr<failingWriter>(want));
    ASSERT_FALSE(w->Write(testData(1000, 5)).second);
    EXPECT_EQ(w->Close(), want);
    auto ok = bzip2::NewWriter(make_ptr<bytes::Buffer>());
    ASSERT_FALSE(ok->Close());
    EXPECT_FALSE(ok->Close());
    EXPECT_TRUE(ok->Write(testData(10, 6)).second);
}

// The bzip2 tool decodes what the Writer writes, and the reader what the
// tool writes.
TEST(GoBzip2, CommandInterop) {
    if (os::exec::LookPath("bzip2").second) GTEST_SKIP() << "bzip2 not on PATH; Go's vectors still are tested";
    auto data = testData(1 << 20, 7);
    auto [z, err] = compress(data, bzip2::DefaultCompression);
    ASSERT_FALSE(err);
    auto cmd = os::exec::Command("bzip2", "-d", "-c");
    cmd->Stdin = bytes::NewReader(z);
    auto [out, cerr] = cmd->Output();
    ASSERT_FALSE(cerr) << cerr;
    EXPECT_TRUE(bytes::Equal(out, data));
    for (std::string lvl : {"-1", "-9"}) {
        SCOPED_TRACE(lvl);
        auto c = os::exec::Command("bzip2", lvl, "-c");
        c->Stdin = bytes::NewReader(data);
        auto [frame, ferr] = c->Output();
        ASSERT_FALSE(ferr) << ferr;
        auto [got, rerr] = readAll(frame);
        ASSERT_FALSE(rerr) << rerr;
        EXPECT_TRUE(bytes::Equal(got, data));
    }
}
