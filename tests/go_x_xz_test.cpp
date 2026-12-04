// Ported from github.com/ulikunitz/xz v0.5.18's tests (reader_test.go,
// writer_test.go and xz_test.go), with ulikunitz's test names, plus go++'s
// own: each checksum, blocks, truncated input, ValidHeader, and interop
// with the xz tool.
//
// ulikunitz's fox.xz and fox-check-none.xz are in tests/testdata/xz,
// embedded. Left out: the tests of its internals (format_test.go,
// bits_test.go, none-check_test.go, the lzma package's), its filter
// reader's dictionary limit (TestFilterReaderDefaultDictionaryLimit) and
// the benchmarks. The dictionary tests don't check how much of the input
// the reader had read when it failed, as liblzma's decoder reads ahead;
// randtxt's text is replaced by generated words.
#include <gopp/bytes.hpp>
#include <gopp/encoding/hex.hpp>
#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/hash/crc32.hpp>
#include <gopp/io.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/xz.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace gopp;

namespace {

constexpr unsigned char foxXzData[] = {
#embed "testdata/xz/fox.xz" suffix(,)
    0};
constexpr unsigned char foxCheckNoneXzData[] = {
#embed "testdata/xz/fox-check-none.xz" suffix(,)
    0};

slice<byte> foxXz() { return slice<byte>::of(std::span<const byte>(foxXzData, sizeof foxXzData - 1)); }
slice<byte> foxCheckNoneXz() { return slice<byte>::of(std::span<const byte>(foxCheckNoneXzData, sizeof foxCheckNoneXzData - 1)); }

const std::string fox = "The quick brown fox jumps over the lazy dog.\n";

std::string str(std::span<const byte> b) { return std::string(asStringView(b)); }

// n bytes of words (randtxt's stand-in), or random bytes.
slice<byte> testData(std::size_t n, bool text, uint64 seed) {
    uint64 s = seed * 0x9E3779B97F4A7C15ull + 1;
    auto next = [&] {
        s ^= s >> 12, s ^= s << 25, s ^= s >> 27;
        return s * 0x2545F4914F6CDD1Dull;
    };
    auto b = slice<byte>::make(n);
    if (!text) {
        for (auto& c : b) c = byte(next() >> 56);
        return b;
    }
    static const std::string_view words[] = {"the ", "dictionary ", "stream ", "block ", "\n", "LZMA2 ", "index "};
    for (std::size_t i = 0; i < n;) {
        auto w = words[next() % std::size(words)];
        for (std::size_t j = 0; j < w.size() && i < n; j++) b[i++] = byte(w[j]);
    }
    return b;
}

std::pair<slice<byte>, error> compress(const xz::WriterConfig& c, std::span<const byte> data) {
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, err] = c.NewWriter(buf);
    if (err) return {{}, err};
    if (auto [_, werr] = w->Write(data); werr) return {{}, werr};
    if (auto cerr = w->Close()) return {{}, cerr};
    return {buf->Bytes(), nullptr};
}

std::pair<slice<byte>, error> decompress(std::span<const byte> data, xz::ReaderConfig c = {}) {
    auto [r, err] = c.NewReader(bytes::NewReader(slice<byte>::of(data)));
    if (err) return {{}, err};
    return io::ReadAll(*r);
}

// The LZMA2 dictionary property byte for a capacity: the smallest
// dictionary the block header can declare that holds it.
byte dictProperty(int64 dictCap) {
    for (int i = 0; i < 40; i++) {
        if ((int64(2 | (i & 1)) << (i / 2 + 11)) >= dictCap) return byte(i);
    }
    return 40;  // 4 GiB - 1
}

// setReaderTestDict: the block header at offset, as liblzma writes it
// (12 bytes: no sizes, one LZMA2 filter), made to declare dictCap.
void setReaderTestDict(slice<byte>& data, std::size_t offset, int64 dictCap) {
    ASSERT_EQ(data[offset], byte(2)) << "a block header of 12 bytes";
    ASSERT_EQ(data[offset + 2], byte(0x21)) << "the LZMA2 filter";
    data[offset + 4] = dictProperty(dictCap);
    uint32 sum = crc32::ChecksumIEEE(std::span<const byte>(data.data() + offset, 8));
    for (int i = 0; i < 4; i++) data[offset + 8 + i] = byte(sum >> (8 * i));
}

// readerTestStream: "sample", in a stream whose block declares dictCap.
slice<byte> readerTestStream(int64 dictCap) {
    auto [data, err] = compress(xz::WriterConfig{.DictCap = 4096}, toBytes("sample"));
    if (err) panic(err.Error().view());
    setReaderTestDict(data, xz::HeaderLen, dictCap);
    return data;
}

struct switchableErrorWriter final : io::Writer {
    bytes::Buffer buf;
    error err;
    std::pair<isize, error> Write(std::span<const byte> p) override {
        if (err) return {0, err};
        return buf.Write(p);
    }
};

}  // namespace

TEST(GoXz, TestReaderConfigVerifyDoesNotChangeConfig) {
    struct test {
        xz::ReaderConfig config;
        bool valid;
    };
    for (const auto& tc : {test{{}, true}, test{{.DictCap = 4096, .SingleStream = true}, true}, test{{.DictCap = 1, .SingleStream = true}, false}}) {
        auto config = tc.config;
        auto err = config.Verify();
        EXPECT_EQ(!err, tc.valid) << "Verify(" << tc.config.DictCap << ") returned " << err;
        EXPECT_TRUE(config == tc.config);
    }
}

TEST(GoXz, TestReaderDefaultDictionaryLimit) {
    constexpr int64 limit = 128 << 20;
    struct test {
        int64 dictCap;
        bool reject;
    };
    for (auto tc : {test{64 << 20, false}, test{limit, false}, test{192 << 20, true}}) {
        SCOPED_TRACE(fmt::Sprint("dictionary={}", tc.dictCap).str());
        auto [r, err] = xz::NewReader(bytes::NewReader(readerTestStream(tc.dictCap)));
        ASSERT_FALSE(err) << err;
        auto [data, rerr] = io::ReadAll(*r);
        if (!tc.reject) {
            EXPECT_FALSE(rerr) << rerr;
            EXPECT_EQ(str(data), "sample");
            continue;
        }
        auto* dictErr = errors::As<xz::ErrDictSize>(rerr);
        ASSERT_TRUE(dictErr) << rerr;
        EXPECT_EQ(dictErr->ConfigDictCap, limit);
        EXPECT_EQ(dictErr->HeaderDictSize, uint32(tc.dictCap));
        EXPECT_EQ(data.size(), 0u);
    }
}

TEST(GoXz, TestReaderDictionaryLimit) {
    struct test {
        int64 dictCap;
        int64 limit;
        bool reject;
    };
    const test tests[] = {
        {4096, 0, false},     {8 << 20, 0, false},  {16 << 20, 0, false},  {xz::MaxDictCap, 0, true},
        {4096, 8192, false},  {8192, 8192, false},  {12288, 8192, true},   {16 << 20, 16 << 20, false},
    };
    for (const auto& tc : tests) {
        SCOPED_TRACE(fmt::Sprint("dictionary={}/limit={}", tc.dictCap, tc.limit).str());
        auto [r, err] = xz::ReaderConfig{.DictCap = tc.limit}.NewReader(bytes::NewReader(readerTestStream(tc.dictCap)));
        ASSERT_FALSE(err) << err;
        int64 limit = tc.limit == 0 ? 128 << 20 : tc.limit;
        EXPECT_EQ(r->DictCap, limit);
        auto [data, rerr] = io::ReadAll(*r);
        if (tc.reject) {
            auto* dictErr = errors::As<xz::ErrDictSize>(rerr);
            ASSERT_TRUE(dictErr) << rerr;
            EXPECT_EQ(dictErr->ConfigDictCap, limit);
            EXPECT_EQ(uint64(dictErr->HeaderDictSize), uint64(tc.dictCap));
            EXPECT_EQ(data.size(), 0u);
            continue;
        }
        EXPECT_FALSE(rerr) << rerr;
        EXPECT_EQ(str(data), "sample");
    }
}

TEST(GoXz, TestReaderDictionaryLimitMultipleStreams) {
    auto first = readerTestStream(4096);
    auto second = readerTestStream(8192);
    auto [r, err] = xz::ReaderConfig{.DictCap = 4096}.NewReader(bytes::NewReader(appendSpan(first, std::span<const byte>(second))));
    ASSERT_FALSE(err);
    auto [data, rerr] = io::ReadAll(*r);
    auto* dictErr = errors::As<xz::ErrDictSize>(rerr);
    ASSERT_TRUE(dictErr) << rerr;
    EXPECT_EQ(dictErr->ConfigDictCap, 4096);
    EXPECT_EQ(dictErr->HeaderDictSize, 8192u);
    EXPECT_EQ(str(data), "sample");
}

TEST(GoXz, TestReaderDictionaryLimitMultipleBlocks) {
    auto encoded = make_ptr<bytes::Buffer>();
    auto [w, err] = xz::WriterConfig{.DictCap = 4096, .BlockSize = 6}.NewWriter(encoded);
    ASSERT_FALSE(err);
    ASSERT_FALSE(w->Write(toBytes("sample")).second);
    // The first block has ended: the second's header comes next.
    std::size_t secondHeader = std::size_t(encoded->Len());
    ASSERT_FALSE(w->Write(toBytes("second")).second);
    ASSERT_FALSE(w->Close());
    auto data0 = encoded->Bytes();
    setReaderTestDict(data0, secondHeader, 8192);
    auto [r, rerr0] = xz::ReaderConfig{.DictCap = 4096}.NewReader(bytes::NewReader(data0));
    ASSERT_FALSE(rerr0);
    auto [data, rerr] = io::ReadAll(*r);
    auto* dictErr = errors::As<xz::ErrDictSize>(rerr);
    ASSERT_TRUE(dictErr) << rerr;
    EXPECT_EQ(dictErr->ConfigDictCap, 4096);
    EXPECT_EQ(dictErr->HeaderDictSize, 8192u);
    EXPECT_EQ(str(data), "sample");
}

TEST(GoXz, TestReaderRejectsOversizedDictionaryBeforePayload) {
    auto [data, err] = hex::DecodeString("fd377a585a000000ff12d9410200210128000000e6a011b300");
    ASSERT_FALSE(err);
    auto [r, rerr0] = xz::NewReader(bytes::NewReader(data));
    ASSERT_FALSE(rerr0) << rerr0;
    byte b[1];
    auto [n, rerr] = r->Read(b);
    auto* dictErr = errors::As<xz::ErrDictSize>(rerr);
    EXPECT_EQ(n, 0);
    ASSERT_TRUE(dictErr) << rerr;
    EXPECT_EQ(dictErr->ConfigDictCap, 128 << 20);
    EXPECT_EQ(int64(dictErr->HeaderDictSize), xz::MaxDictCap);
}

TEST(GoXz, TestReaderUsesBlockDictionary) {
    auto first = testData(6000, false, 42);
    auto data = appendSpan(first, std::span<const byte>(first));
    auto [encoded, err] = compress(xz::WriterConfig{.DictCap = 8192}, data);
    ASSERT_FALSE(err);
    xz::ReaderConfig config{.DictCap = 8192};
    auto [got, rerr] = decompress(encoded, config);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_TRUE(bytes::Equal(got, data));
    setReaderTestDict(encoded, xz::HeaderLen, 4096);
    auto [_, berr] = decompress(encoded, config);
    EXPECT_TRUE(berr) << "accepted a match beyond the declared block dictionary";
}

TEST(GoXz, TestReaderSimple) {
    auto [out, err] = decompress(foxXz());
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(str(out), fox);
}

TEST(GoXz, TestReaderSingleStream) {
    xz::ReaderConfig rc{.SingleStream = true};
    auto [out, err] = decompress(foxXz(), rc);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(str(out), fox);
    auto data = appendSpan(foxXz(), std::span<const byte>(toBytes(std::string_view("\0", 1))));
    auto [_, uerr] = decompress(data, rc);
    ASSERT_TRUE(uerr);
    EXPECT_EQ(uerr.Error(), "xz: unexpected data after stream");
}

TEST(GoXz, TestReaderMultipleStreams) {
    auto data = foxXz();
    const byte zeros[4] = {};
    slice<byte> m;
    m = appendSpan(m, std::span<const byte>(data));
    m = appendSpan(m, std::span<const byte>(data));
    m = appendSpan(m, std::span<const byte>(zeros));
    m = appendSpan(m, std::span<const byte>(data));
    m = appendSpan(m, std::span<const byte>(zeros));
    m = appendSpan(m, std::span<const byte>(zeros));
    m = appendSpan(m, std::span<const byte>(data));
    m = appendSpan(m, std::span<const byte>(zeros));
    auto [out, err] = decompress(m);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(str(out), fox + fox + fox + fox);
}

TEST(GoXz, TestCheckNone) {
    auto [out, err] = decompress(foxCheckNoneXz());
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(str(out), fox);
}

TEST(GoXz, TestPanic) {
    const byte data[] = {253, 55, 122, 88, 90, 0, 0, 0, 255, 18, 217, 65, 0, 189, 191, 239, 189, 191, 239, 48};
    auto [r, err] = xz::NewReader(bytes::NewReader(slice<byte>::of(std::span<const byte>(data))));
    if (err) return;
    auto [_, rerr] = io::ReadAll(*r);
    EXPECT_TRUE(rerr);
}

TEST(GoXz, TestWriterSmallDictionaryRoundTrip) {
    auto data = testData(40000, false, 42);
    auto [encoded, err] = compress(xz::WriterConfig{.DictCap = 32768}, data);
    ASSERT_FALSE(err) << err;
    auto [got, rerr] = decompress(encoded);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_TRUE(bytes::Equal(got, data));
}

TEST(GoXz, TestWriterCloseFlushError) {
    auto dst = make_ptr<switchableErrorWriter>();
    auto [w, err] = xz::NewWriter(dst);
    ASSERT_FALSE(err);
    ASSERT_FALSE(w->Write(toBytes("data")).second);
    auto want = errors::New("underlying write failed");
    dst->err = want;
    EXPECT_TRUE(errors::Is(w->Close(), want));
}

TEST(GoXz, TestWriter) {
    const std::string text = "The quick brown fox jumps over the lazy dog.";
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, err] = xz::NewWriter(buf);
    ASSERT_FALSE(err);
    auto [n, werr] = io::WriteString(*w, text);
    ASSERT_FALSE(werr);
    EXPECT_EQ(n, isize(text.size()));
    ASSERT_FALSE(w->Close());
    auto [out, rerr] = decompress(buf->Bytes());
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(str(out), text);
}

TEST(GoXz, TestIssue12) {
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, err] = xz::NewWriter(buf);
    ASSERT_FALSE(err);
    ASSERT_FALSE(w->Close());
    auto [out, rerr] = decompress(buf->Bytes());
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(str(out), "");
}

TEST(GoXz, TestWriter2) {
    auto txt = testData(1023, true, 41);
    auto [encoded, err] = compress(xz::WriterConfig{}, txt);
    ASSERT_FALSE(err);
    auto [out, rerr] = decompress(encoded);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(out.size(), 1023u);
    EXPECT_TRUE(bytes::Equal(out, txt));
}

TEST(GoXz, TestWriterNoneCheck) {
    auto txt = testData(1023, true, 41);
    auto [encoded, err] = compress(xz::WriterConfig{.NoCheckSum = true}, txt);
    ASSERT_FALSE(err);
    // The stream flags' check type, in the header's byte 7.
    EXPECT_EQ(encoded[7], xz::None);
    auto [out, rerr] = decompress(encoded);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_TRUE(bytes::Equal(out, txt));
}

// Each checksum is written as the stream's flags say, and read back.
TEST(GoXz, CheckSums) {
    auto data = testData(100 << 10, true, 3);
    for (byte check : {xz::CRC32, xz::CRC64, xz::SHA256}) {
        SCOPED_TRACE(int(check));
        auto [encoded, err] = compress(xz::WriterConfig{.CheckSum = check}, data);
        ASSERT_FALSE(err);
        EXPECT_EQ(encoded[7], check);
        auto [out, rerr] = decompress(encoded);
        ASSERT_FALSE(rerr) << rerr;
        EXPECT_TRUE(bytes::Equal(out, data));
        // A flipped byte of the data is caught.
        encoded[encoded.size() / 2] ^= byte(0x55);
        auto [_, cerr] = decompress(encoded);
        EXPECT_TRUE(cerr);
    }
    xz::WriterConfig bad{.CheckSum = 0x3};
    EXPECT_TRUE(bad.Verify());
    xz::WriterConfig zero{};
    ASSERT_FALSE(zero.Verify());
    EXPECT_EQ(zero.CheckSum, xz::CRC64);
    EXPECT_EQ(zero.DictCap, 8 << 20);
}

// With a block size, the stream has several blocks, and reads the same.
TEST(GoXz, Blocks) {
    auto data = testData(300 << 10, true, 5);
    auto [one, err] = compress(xz::WriterConfig{}, data);
    ASSERT_FALSE(err);
    auto [many, merr] = compress(xz::WriterConfig{.BlockSize = 64 << 10}, data);
    ASSERT_FALSE(merr);
    EXPECT_NE(one.size(), many.size());
    auto [out, rerr] = decompress(many);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_TRUE(bytes::Equal(out, data));
    EXPECT_TRUE(xz::WriterConfig{.BlockSize = -1}.Verify());
}

// What isn't xz fails in NewReader; input cut anywhere fails reading,
// with io::ErrUnexpectedEOF where the cut is at a boundary liblzma waits
// at, and what was decoded is a prefix of the data.
TEST(GoXz, NotXzAndTruncated) {
    auto [r0, gerr] = xz::NewReader(bytes::NewReader(toBytes("\x1f\x8b\x08 not xz at all")));
    ASSERT_TRUE(gerr);
    EXPECT_EQ(gerr.Error(), "xz: invalid header magic bytes");
    auto [r1, eerr] = xz::NewReader(bytes::NewReader(slice<byte>{}));
    EXPECT_EQ(eerr, io::ErrUnexpectedEOF);
    EXPECT_FALSE(xz::ValidHeader(toBytes("\x1f\x8b\x08 not xz at all")));
    EXPECT_TRUE(xz::ValidHeader(foxXz()));
    auto data = testData(200 << 10, true, 6);
    auto [encoded, err] = compress(xz::WriterConfig{}, data);
    ASSERT_FALSE(err);
    for (std::size_t cut = xz::HeaderLen; cut < encoded.size(); cut += 101) {
        SCOPED_TRACE(cut);
        auto [out, rerr] = decompress(encoded.Sub(0, cut));
        ASSERT_TRUE(rerr);
        EXPECT_TRUE(bytes::HasPrefix(data, out));
    }
    auto [out, rerr] = decompress(encoded.Sub(0, encoded.size() - 1));
    EXPECT_TRUE(errors::Is(rerr, io::ErrUnexpectedEOF)) << rerr;
}

// The xz tool decodes what the Writer writes, and the Reader what the tool
// writes.
TEST(GoXz, CommandInterop) {
    if (os::exec::LookPath("xz").second) GTEST_SKIP() << "xz not on PATH; ulikunitz's files still are tested";
    auto data = testData(1 << 20, true, 7);
    auto [encoded, err] = compress(xz::WriterConfig{}, data);
    ASSERT_FALSE(err);
    auto cmd = os::exec::Command("xz", "-d", "-c");
    cmd->Stdin = bytes::NewReader(encoded);
    auto [out, cerr] = cmd->Output();
    ASSERT_FALSE(cerr) << cerr;
    EXPECT_TRUE(bytes::Equal(out, data));
    for (std::string args : {"-0", "-6", "-9e", "--check=sha256"}) {
        SCOPED_TRACE(args);
        auto c = os::exec::Command("xz", args, "-c");
        c->Stdin = bytes::NewReader(data);
        auto [stream, ferr] = c->Output();
        ASSERT_FALSE(ferr) << ferr;
        auto [got, rerr] = decompress(stream);
        ASSERT_FALSE(rerr) << rerr;
        EXPECT_TRUE(bytes::Equal(got, data));
    }
}
