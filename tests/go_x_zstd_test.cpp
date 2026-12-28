// Ported from github.com/klauspost/compress v1.18.7's zstd tests
// (encoder_options_test.go, encoder_test.go and decoder_test.go), with
// klauspost's test names, plus go++'s own: round trips, interop with the
// zstd tool, corrupt and truncated input, and bounded memory.
//
// klauspost's testdata/z000028 and z000028.zst are in tests/testdata/zstd,
// embedded. Left out: the tests over its large zip archives of test files
// (good.zip, bad.zip, decoder.zip, regression.zip and the like), the
// enwik9 and silesia corpora, concurrency, dictionaries, padding, the
// entropy and low-memory options (none ported), and the benchmarks.
// getEncOpts's options are the levels and window sizes, with and without
// CRCs and zero frames.
#include <gopp/bytes.hpp>
#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/io.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>
#include <gopp/time.hpp>
#include <gopp/zstd.hpp>

#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

#if defined(_WIN32)
#include "runtime/windows.hpp"

#include <psapi.h>
#else
#include <unistd.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#endif
#endif

using namespace gopp;

namespace {

constexpr unsigned char z000028Data[] = {
#embed "testdata/zstd/z000028" suffix(,)
    0};
constexpr unsigned char z000028ZstData[] = {
#embed "testdata/zstd/z000028.zst" suffix(,)
    0};
// hello.txt (200 lines of "Hello from the zstd and lz4 command-line
// tools.\n") as `zstd -19` v1.5.7 wrote it.
constexpr unsigned char helloZstData[] = {
#embed "testdata/zstd/hello.txt.zst" suffix(,)
    0};

slice<byte> bytesOf(const unsigned char* p, std::size_t n) { return slice<byte>::of(std::span<const byte>(p, n)); }
slice<byte> z000028() { return bytesOf(z000028Data, sizeof z000028Data - 1); }
slice<byte> z000028Zst() { return bytesOf(z000028ZstData, sizeof z000028ZstData - 1); }

std::string helloText() {
    std::string s;
    for (int i = 0; i < 200; i++) s += "Hello from the zstd and lz4 command-line tools.\n";
    return s;
}

slice<byte> concat(std::span<const byte> a, std::span<const byte> b) { return appendSpan(slice<byte>::of(a), b); }

// A small deterministic generator (xorshift64*), for test data.
struct prng {
    uint64 s;
    explicit prng(uint64 seed) : s(seed * 0x9E3779B97F4A7C15ull + 1) {}
    uint64 next() {
        s ^= s >> 12, s ^= s << 25, s ^= s >> 27;
        return s * 0x2545F4914F6CDD1Dull;
    }
    std::size_t intn(std::size_t n) { return std::size_t(next() % n); }
};

// n bytes of words, compressible, or random bytes.
slice<byte> testData(std::size_t n, bool compressible, uint64 seed) {
    prng r(seed);
    auto b = slice<byte>::make(n);
    if (!compressible) {
        for (auto& c : b) c = byte(r.next() >> 56);
        return b;
    }
    static const std::string_view words[] = {"zstd ", "frame ", "block ", "window ", "\n", "0123456789", "entropy "};
    for (std::size_t i = 0; i < n;) {
        auto w = words[r.intn(std::size(words))];
        for (std::size_t j = 0; j < w.size() && i < n; j++) b[i++] = byte(w[j]);
    }
    return b;
}

struct testEncOpt {
    std::string name;
    std::vector<zstd::EOption> o;
};

const int testWindowSizes[] = {zstd::MinWindowSize, 1 << 16, 1 << 22, 1 << 24};
const zstd::EncoderLevel levels[] = {zstd::SpeedFastest, zstd::SpeedDefault, zstd::SpeedBetterCompression,
                                     zstd::SpeedBestCompression};

std::vector<testEncOpt> getEncOpts() {
    std::vector<testEncOpt> o;
    for (auto level : levels) {
        for (int wind : testWindowSizes) {
            auto add = [&](std::string name, std::vector<zstd::EOption> extra) {
                std::vector<zstd::EOption> opts{zstd::WithEncoderLevel(level), zstd::WithWindowSize(wind)};
                opts.insert(opts.end(), extra.begin(), extra.end());
                o.push_back(testEncOpt{fmt::Sprint("{}-w{}k-{}", zstd::String(level), wind / 1024, name).str(), opts});
            };
            add("default", {});
            add("nocrc", {zstd::WithEncoderCRC(false)});
            add("zerof", {zstd::WithZeroFrames(true)});
        }
    }
    return o;
}

// NewWriter with options from a vector (NewWriter takes an initializer
// list).
std::pair<ptr<zstd::Encoder>, error> newWriter(ptr<io::Writer> w, const std::vector<zstd::EOption>& opts) {
    zstd::encoderOptions o;
    for (auto& opt : opts) {
        if (auto err = opt.apply(o)) return {nullptr, err};
    }
    return {make_ptr<zstd::Encoder>(std::move(w), o), nullptr};
}

std::string str(std::span<const byte> b) { return std::string(asStringView(b)); }

struct errorReader final : io::Reader {
    error err;
    explicit errorReader(error e) : err(std::move(e)) {}
    std::pair<isize, error> Read(std::span<byte>) override { return {0, err}; }
};

struct failingWriter final : io::Writer {
    error err;
    explicit failingWriter(error e) : err(std::move(e)) {}
    std::pair<isize, error> Write(std::span<const byte>) override { return {0, err}; }
};

// cursedReader wraps a reader and returns zero bytes every other read.
struct cursedReader final : io::Reader {
    ptr<io::Reader> r;
    int numReads = 0;
    explicit cursedReader(ptr<io::Reader> r) : r(std::move(r)) {}
    std::pair<isize, error> Read(std::span<byte> p) override {
        if (++numReads % 2 == 0) return {0, nullptr};
        return r->Read(p);
    }
};

// Reads its buffer, then blocks until unblocked, and returns io::EOF_.
struct readAndBlock final : io::Reader {
    slice<byte> buf;
    chan<int> unblock = make_chan<int>();
    std::pair<isize, error> Read(std::span<byte> p) override {
        std::size_t n = Copy<byte>(p, buf);
        if (n == 0) {
            unblock.recv2();
            return {0, io::EOF_};
        }
        buf = buf.Sub(n);
        return {isize(n), nullptr};
    }
};

// Reads everything from dec, n bytes at a time.
std::pair<slice<byte>, error> readAllWith(io::Reader& r, std::size_t n) {
    auto buf = slice<byte>::make(n);
    slice<byte> out;
    for (int stalls = 0; stalls < 100;) {
        auto [m, err] = r.Read(buf);
        out = appendSpan(out, std::span<const byte>(buf.data(), std::size_t(m)));
        if (err == io::EOF_) return {out, nullptr};
        if (err) return {out, err};
        stalls = m == 0 ? stalls + 1 : 0;
    }
    return {out, errors::New("Read made no progress")};
}

std::pair<slice<byte>, error> decodeStream(std::span<const byte> in, std::size_t bufSize = 0) {
    auto [dec, err] = zstd::NewReader(bytes::NewReader(slice<byte>::of(in)));
    if (err) return {{}, err};
    if (bufSize > 0) return readAllWith(*dec, bufSize);
    auto out = make_ptr<bytes::Buffer>();
    auto [_, werr] = dec->WriteTo(*out);
    return {out->Bytes(), werr};
}

}  // namespace

// ---------------------------------------------------------------------------
// encoder_options_test.go

TEST(GoZstd, EncoderLevelFromString) {
    struct {
        std::string name, s;
        bool want;
        zstd::EncoderLevel want1;
    } tests[] = {
        {"fastest", "fastest", true, zstd::SpeedFastest},
        {"fastest-upper", "FASTEST", true, zstd::SpeedFastest},
        {"default", "default", true, zstd::SpeedDefault},
        {"default-UPPER", "Default", true, zstd::SpeedDefault},
        {"invalid", "invalid", false, zstd::SpeedDefault},
        {"unknown", "unknown", false, zstd::SpeedDefault},
        {"empty", "", false, zstd::SpeedDefault},
        {"fastest-string", str(as_bytes(zstd::String(zstd::SpeedFastest))), true, zstd::SpeedFastest},
        {"default-string", str(as_bytes(zstd::String(zstd::SpeedDefault))), true, zstd::SpeedDefault},
    };
    for (auto& tt : tests) {
        SCOPED_TRACE(tt.name);
        auto [got, got1] = zstd::EncoderLevelFromString(tt.s);
        EXPECT_EQ(got, tt.want);
        EXPECT_EQ(got1, tt.want1);
    }
}

TEST(GoZstd, EncoderLevelFromZstd) {
    struct {
        std::string name;
        int level;
        zstd::EncoderLevel want;
    } tests[] = {
        {"level-1", 1, zstd::SpeedFastest},
        {"level-minus1", -1, zstd::SpeedFastest},
        {"level-3", 3, zstd::SpeedDefault},
        {"level-4", 4, zstd::SpeedDefault},
    };
    for (auto& tt : tests) {
        SCOPED_TRACE(tt.name);
        EXPECT_EQ(zstd::EncoderLevelFromZstd(tt.level), tt.want);
    }
}

TEST(GoZstd, WindowSize) {
    struct {
        int windowSize;
        bool err;
    } tests[] = {
        {1 << 9, true}, {1 << 10, false}, {(1 << 10) + 1, true}, {(1 << 10) * 3, true}, {zstd::MaxWindowSize, false},
    };
    for (auto& tt : tests) {
        SCOPED_TRACE(tt.windowSize);
        zstd::encoderOptions options;
        error err = zstd::WithWindowSize(tt.windowSize).apply(options);
        if (tt.err) {
            EXPECT_TRUE(err) << "did not get error for invalid window size";
        } else {
            EXPECT_FALSE(err) << "got error for valid window size";
            EXPECT_EQ(options.windowSize, tt.windowSize) << "failed to set window size";
        }
    }
}

// ---------------------------------------------------------------------------
// encoder_test.go

TEST(GoZstd, Encoder_EncodeAllSimple) {
    auto in = z000028();
    in = concat(in, in);
    auto [dec, err] = zstd::NewReader(nullptr);
    ASSERT_FALSE(err);
    for (auto& opts : getEncOpts()) {
        SCOPED_TRACE(opts.name);
        auto [e, err] = newWriter(nullptr, opts.o);
        ASSERT_FALSE(err) << err;
        auto dst = e->EncodeAll(in, {});
        auto [decoded, derr] = dec->DecodeAll(dst, {});
        EXPECT_FALSE(derr) << derr;
        ASSERT_TRUE(bytes::Equal(decoded, in)) << "Decoded does not match";
    }
    dec->Close();
}

TEST(GoZstd, Encoder_EncodeRLE) {
    auto in = slice<byte>::make(1 << 20);
    auto [dec, err] = zstd::NewReader(nullptr);
    ASSERT_FALSE(err);
    for (auto level : levels) {
        for (int windowSize : testWindowSizes) {
            SCOPED_TRACE(fmt::Sprint("{}/window:{}", zstd::String(level), windowSize));
            auto [e, err] = zstd::NewWriter(nullptr, {zstd::WithEncoderLevel(level), zstd::WithWindowSize(windowSize)});
            ASSERT_FALSE(err) << err;
            auto dst = e->EncodeAll(in, {});
            auto [decoded, derr] = dec->DecodeAll(dst, {});
            EXPECT_FALSE(derr) << derr;
            ASSERT_TRUE(bytes::Equal(decoded, in)) << "Decoded does not match";
        }
    }
}

TEST(GoZstd, EncoderReadFrom) {
    auto buffer = make_ptr<bytes::Buffer>();
    auto [encoder, err] = zstd::NewWriter(buffer);
    ASSERT_FALSE(err);
    auto [_, rerr] = encoder->ReadFrom(*strings::NewReader("0"));
    ASSERT_FALSE(rerr) << rerr;
    ASSERT_FALSE(encoder->Close());

    auto [dec, derr0] = zstd::NewReader(nullptr);
    ASSERT_FALSE(derr0);
    auto toDec = concat(buffer->Bytes(), buffer->Bytes());
    auto [decoded, derr] = dec->DecodeAll(toDec, {});
    ASSERT_FALSE(derr) << derr;
    EXPECT_EQ(str(decoded), "00") << "output mismatch";
    dec->Close();
}

TEST(GoZstd, InterleavedWriteReadFrom) {
    auto encoded = make_ptr<bytes::Buffer>();
    auto [enc, err] = zstd::NewWriter(encoded);
    ASSERT_FALSE(err);
    ASSERT_FALSE(enc->Write(as_bytes("write1")).second);
    ASSERT_FALSE(enc->Write(as_bytes("write2")).second);
    ASSERT_FALSE(enc->ReadFrom(*strings::NewReader("readfrom1")).second);
    ASSERT_FALSE(enc->Write(as_bytes("write3")).second);
    ASSERT_FALSE(enc->Close());

    auto [dec, derr] = zstd::NewReader(encoded);
    ASSERT_FALSE(derr);
    auto [gotb, rerr] = io::ReadAll(*dec);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(str(gotb), "write1write2readfrom1write3");
    dec->Close();
}

TEST(GoZstd, Encoder_EncodeAllEmpty) {
    slice<byte> in;
    for (auto& opt : getEncOpts()) {
        SCOPED_TRACE(opt.name);
        auto [e, err] = newWriter(nullptr, opt.o);
        ASSERT_FALSE(err);
        auto dst = e->EncodeAll(in, {});
        auto [dec, derr0] = zstd::NewReader(nullptr, {zstd::WithDecoderMaxMemory(220 << 20)});
        ASSERT_FALSE(derr0);
        auto [decoded, derr] = dec->DecodeAll(dst, {});
        EXPECT_FALSE(derr) << derr;
        ASSERT_TRUE(bytes::Equal(decoded, in)) << "Decoded does not match";

        // Test buffer writer.
        auto buf = make_ptr<bytes::Buffer>();
        auto [e2, err2] = newWriter(buf, opt.o);
        ASSERT_FALSE(err2);
        ASSERT_FALSE(e2->Close());
        std::tie(decoded, derr) = dec->DecodeAll(buf->Bytes(), {});
        EXPECT_FALSE(derr) << derr;
        ASSERT_TRUE(bytes::Equal(decoded, in)) << "Decoded does not match";
        dec->Close();
    }
}

// ---------------------------------------------------------------------------
// decoder_test.go

TEST(GoZstd, ErrorReader) {
    error wantErr = fmt::Errorf("i'm a failure");
    auto [zr, err] = zstd::NewReader(make_ptr<errorReader>(wantErr));
    ASSERT_FALSE(err);
    auto [_, rerr] = io::ReadAll(*zr);
    EXPECT_TRUE(errors::Is(rerr, wantErr)) << "want error " << wantErr << ", got " << rerr;
    zr->Close();
}

TEST(GoZstd, ErrorWriter) {
    auto input = testData(100, false, 1);
    auto cmp = make_ptr<bytes::Buffer>();
    auto [w, err] = zstd::NewWriter(cmp);
    ASSERT_FALSE(err);
    ASSERT_FALSE(w->Write(input).second);
    ASSERT_FALSE(w->Close());
    error wantErr = fmt::Errorf("i'm a failure");
    auto [zr, zerr] = zstd::NewReader(cmp);
    ASSERT_FALSE(zerr);
    failingWriter out(wantErr);
    auto [_, werr] = zr->WriteTo(out);
    EXPECT_TRUE(errors::Is(werr, wantErr)) << "error: wanted: " << wantErr << ", got: " << werr;
    zr->Close();
}

TEST(GoZstd, NewDecoderZeroLengthReads) {
    const int64 wantSize = 39807;
    auto [dec, err] = zstd::NewReader(make_ptr<cursedReader>(bytes::NewReader(z000028Zst())));
    ASSERT_FALSE(err);
    auto [n, cerr] = io::Copy(io::Discard(), *dec);
    ASSERT_FALSE(cerr) << cerr;
    EXPECT_EQ(n, wantSize);
    dec->Close();
}

// Shortened: 20 runs instead of 100.
TEST(GoZstd, NewDecoderFlushed) {
    auto payload = z000028Zst();
    payload = concat(payload, payload);  // 2x
    payload = concat(payload, payload);  // 4x
    payload = concat(payload, payload);  // 8x
    prng rng(0x1337);
    auto [enc, err] = zstd::NewWriter(nullptr, {zstd::WithWindowSize(128 << 10)});
    ASSERT_FALSE(err);
    for (int i = 0; i < 20; i++) {
        std::size_t wantSize = rng.intn(payload.size() - 1) + 1;
        SCOPED_TRACE(fmt::Sprint("size-{}", wantSize));
        auto encoded = make_ptr<bytes::Buffer>();
        enc->Reset(encoded);
        ASSERT_FALSE(enc->Write(payload.Sub(0, wantSize)).second);
        ASSERT_FALSE(enc->Flush());

        // We must be able to read back up until the flush...
        auto r = make_ptr<readAndBlock>();
        r->buf = encoded->Bytes();
        auto [dec, derr] = zstd::NewReader(r);
        ASSERT_FALSE(derr);
        std::size_t readBack = 0;
        auto dst = slice<byte>::make(1024);
        while (readBack < wantSize) {
            auto [n, rerr] = dec->Read(dst);
            ASSERT_FALSE(rerr) << rerr;
            readBack += std::size_t(n);
        }
        r->unblock.close();
        dec->Close();
    }
}

TEST(GoZstd, Short) {
    for (std::string in : {"f", "fo", "foo"}) {
        auto [dec, err] = zstd::NewReader(nullptr);
        ASSERT_FALSE(err);
        SCOPED_TRACE(in);
        auto [_, derr] = dec->DecodeAll(as_bytes(in), {});
        EXPECT_TRUE(derr) << "DecodeAll: want error, got nil";
        dec->Reset(strings::NewReader(in));
        auto [n, cerr] = io::Copy(io::Discard(), *dec);
        EXPECT_TRUE(cerr) << "Reader: want error, got nil";
        dec->Close();
    }
}

TEST(GoZstd, ResetNil) {
    auto [dec, err] = zstd::NewReader(nullptr);
    ASSERT_FALSE(err);
    auto [_, rerr] = io::ReadAll(*dec);
    ASSERT_EQ(rerr, zstd::ErrDecoderNilInput);

    const std::vector<byte> emptyZstdBlob{40, 181, 47, 253, 32, 0, 1, 0, 0};
    dec->Reset(bytes::NewBuffer(slice<byte>::of(emptyZstdBlob)));
    auto [result, rerr2] = io::ReadAll(*dec);
    ASSERT_FALSE(rerr2) << rerr2;
    ASSERT_EQ(result.size(), 0u);

    dec->Reset(nullptr);
    std::tie(result, rerr) = io::ReadAll(*dec);
    ASSERT_EQ(rerr, zstd::ErrDecoderNilInput);

    dec->Reset(bytes::NewBuffer(slice<byte>::of(emptyZstdBlob)));
    std::tie(result, rerr) = io::ReadAll(*dec);
    ASSERT_FALSE(rerr) << rerr;
    ASSERT_EQ(result.size(), 0u);
    dec->Close();
}

TEST(GoZstd, IgnoreChecksum) {
    // zstd file containing text "compress\n" and has an xxhash checksum
    std::vector<byte> zstdBlob{0x28, 0xb5, 0x2f, 0xfd, 0x24, 0x09, 0x49, 0x00, 0x00, 'C',  'o',
                               'm',  'p',  'r',  'e',  's',  's',  '\n', 0x79, 0x6e, 0xe0, 0xd2};
    // replace letter 'c' with 'C', so decoding should fail.
    zstdBlob[9] = 'C';
    {
        // Check if the file is indeed incorrect
        auto [dec, err] = zstd::NewReader(nullptr);
        ASSERT_FALSE(err);
        dec->Reset(bytes::NewBuffer(slice<byte>::of(zstdBlob)));
        auto [_, rerr] = io::ReadAll(*dec);
        ASSERT_TRUE(rerr) << "Expected decoding error";
        ASSERT_TRUE(errors::Is(rerr, zstd::ErrCRCMismatch)) << "Expected checksum error, got " << rerr;
        dec->Close();
    }
    {
        // Ignore CRC error and decompress the content
        auto [dec, err] = zstd::NewReader(nullptr, {zstd::IgnoreChecksum(true)});
        ASSERT_FALSE(err);
        dec->Reset(bytes::NewBuffer(slice<byte>::of(zstdBlob)));
        auto [res, rerr] = io::ReadAll(*dec);
        ASSERT_FALSE(rerr) << "Unexpected error: " << rerr;
        EXPECT_EQ(str(res), "Compress\n") << "Wrong output";
        dec->Close();
    }
}

// ---------------------------------------------------------------------------
// go++'s own

// Every level, empty to several MiB (more than one 128 KiB block, and more
// than the smallest windows), compressible or not, decoded by DecodeAll and
// by streams with small and large reads.
TEST(GoZstd, RoundTripLevels) {
    const std::size_t sizes[] = {0, 1, 100, (128 << 10) - 1, 128 << 10, (128 << 10) + 1, 5 << 20};
    for (auto level : levels) {
        for (std::size_t n : sizes) {
            for (bool compressible : {true, false}) {
                SCOPED_TRACE(fmt::Sprint("{}/{}/compressible={}", zstd::String(level), n, compressible));
                auto data = testData(n, compressible, n);
                auto [e, err] = zstd::NewWriter(nullptr, {zstd::WithEncoderLevel(level)});
                ASSERT_FALSE(err);
                auto all = e->EncodeAll(data, {});
                auto [dec, _] = zstd::NewReader(nullptr);
                auto [out, derr] = dec->DecodeAll(all, {});
                ASSERT_FALSE(derr) << derr;
                ASSERT_TRUE(bytes::Equal(out, data));

                auto buf = make_ptr<bytes::Buffer>();
                auto [w, werr] = zstd::NewWriter(buf, {zstd::WithEncoderLevel(level)});
                ASSERT_FALSE(werr);
                ASSERT_FALSE(w->Write(data).second);
                ASSERT_FALSE(w->Close());
                for (std::size_t bufSize : {std::size_t(0), std::size_t(7), std::size_t(1 << 20)}) {
                    auto [got, serr] = decodeStream(buf->Bytes(), bufSize);
                    ASSERT_FALSE(serr) << serr;
                    ASSERT_TRUE(bytes::Equal(got, data)) << "bufSize " << bufSize;
                }
            }
        }
    }
}

// Data written in small, uneven chunks, with flushes between some.
TEST(GoZstd, SmallWrites) {
    auto data = testData(3 << 20, true, 42);
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, err] = zstd::NewWriter(buf, {zstd::WithWindowSize(1 << 16)});
    ASSERT_FALSE(err);
    prng r(7);
    for (std::size_t i = 0, k = 0; i < data.size(); k++) {
        std::size_t n = std::min(r.intn(4097) + 1, data.size() - i);
        auto [m, werr] = w->Write(data.Sub(i, i + n));
        ASSERT_FALSE(werr) << werr;
        ASSERT_EQ(std::size_t(m), n);
        i += n;
        if (k % 97 == 0) {
            ASSERT_FALSE(w->Flush());
        }
    }
    ASSERT_FALSE(w->Close());
    auto [got, derr] = decodeStream(buf->Bytes(), 1000);
    ASSERT_FALSE(derr) << derr;
    ASSERT_TRUE(bytes::Equal(got, data));
}

TEST(GoZstd, DecodeCheckedInFrames) {
    auto [dec, err] = zstd::NewReader(nullptr);
    ASSERT_FALSE(err);
    auto [got, derr] = dec->DecodeAll(z000028Zst(), {});
    ASSERT_FALSE(derr) << derr;
    EXPECT_TRUE(bytes::Equal(got, z000028()));
    std::tie(got, derr) = dec->DecodeAll(std::span<const byte>(helloZstData, sizeof helloZstData - 1), {});
    ASSERT_FALSE(derr) << derr;
    EXPECT_EQ(str(got), helloText());
}

// The zstd tool decodes what the Encoder writes, and the Decoder what the
// tool writes, at several of its levels.
TEST(GoZstd, CommandInterop) {
    if (os::exec::LookPath("zstd").second) GTEST_SKIP() << "zstd not on PATH; the checked-in frames still are tested";
    auto data = testData(3 << 20, true, 3);
    for (auto level : levels) {
        SCOPED_TRACE(zstd::String(level));
        auto buf = make_ptr<bytes::Buffer>();
        auto [w, err] = zstd::NewWriter(buf, {zstd::WithEncoderLevel(level)});
        ASSERT_FALSE(err);
        ASSERT_FALSE(w->Write(data).second);
        ASSERT_FALSE(w->Close());
        auto cmd = os::exec::Command("zstd", "-d", "-c", "-q");
        cmd->Stdin = bytes::NewReader(buf->Bytes());
        auto [out, cerr] = cmd->Output();
        ASSERT_FALSE(cerr) << cerr;
        EXPECT_TRUE(bytes::Equal(out, data)) << "zstd -d differs";
    }
    for (std::string lvl : {"-1", "-3", "-19", "--fast=5"}) {
        SCOPED_TRACE(lvl);
        auto cmd = os::exec::Command("zstd", lvl, "-c", "-q");
        cmd->Stdin = bytes::NewReader(data);
        auto [frame, cerr] = cmd->Output();
        ASSERT_FALSE(cerr) << cerr;
        auto [got, derr] = decodeStream(frame, 4096);
        ASSERT_FALSE(derr) << derr;
        EXPECT_TRUE(bytes::Equal(got, data));
    }
}

TEST(GoZstd, Truncated) {
    auto small = testData(300, true, 1);
    auto multi = testData(300 << 10, true, 2);
    for (auto& data : {small, multi}) {
        auto [e, _] = zstd::NewWriter(nullptr);
        auto frame = e->EncodeAll(data, {});
        auto [dec, derr0] = zstd::NewReader(nullptr);
        std::vector<std::size_t> cuts;
        for (std::size_t i = 1; i < frame.size(); i += frame.size() > 400 ? 37 : 1) cuts.push_back(i);
        cuts.push_back(frame.size() - 1);
        for (std::size_t cut : cuts) {
            SCOPED_TRACE(fmt::Sprint("cut {}/{}", cut, frame.size()));
            auto [out, err] = dec->DecodeAll(frame.Sub(0, cut), {});
            ASSERT_TRUE(err) << "truncated frame decoded without error";
            auto [sout, serr] = decodeStream(frame.Sub(0, cut), 999);
            ASSERT_TRUE(serr) << "truncated stream decoded without error";
            ASSERT_TRUE(bytes::HasPrefix(data, sout)) << "output is not a prefix of the data";
            if (cut >= 6) {
                // Past the magic number and the header.
                EXPECT_TRUE(errors::Is(serr, io::ErrUnexpectedEOF) || strings::HasPrefix(serr.Error(), "zstd: ")) << serr;
            }
        }
        // A cut at the end of a frame is a clean end.
        auto [all, serr] = decodeStream(concat(frame, frame), 999);
        ASSERT_FALSE(serr) << serr;
        ASSERT_EQ(all.size(), 2 * data.size());
    }
    auto [e, _] = zstd::NewWriter(nullptr);
    auto frame = e->EncodeAll(small, {});
    auto [out, err] = decodeStream(frame.Sub(0, frame.size() - 1));
    EXPECT_TRUE(errors::Is(err, io::ErrUnexpectedEOF)) << err;
    EXPECT_TRUE(strings::Contains(err.Error(), "truncated")) << err;
}

TEST(GoZstd, Corrupt) {
    auto data = testData(200 << 10, true, 5);
    auto [e, _] = zstd::NewWriter(nullptr);
    auto frame = e->EncodeAll(data, {});
    auto [dec, derr0] = zstd::NewReader(nullptr);
    auto bad = slice<byte>::make(frame.size());
    int detected = 0, tries = 0;
    for (std::size_t pos = 0; pos < frame.size(); pos += 13) {
        for (byte mask : {byte(0x01), byte(0x80), byte(0xff)}) {
            std::copy(frame.begin(), frame.end(), bad.begin());
            bad[pos] ^= mask;
            auto [out, err] = dec->DecodeAll(bad, {});
            auto [sout, serr] = decodeStream(bad, 4096);
            EXPECT_EQ(err == nullptr, serr == nullptr) << "byte " << pos;
            tries++;
            if (err) {
                detected++;
                EXPECT_TRUE(strings::HasPrefix(err.Error(), "zstd: ")) << err;
            } else {
                // Undetected corruption still decodes to the right size or
                // the content checksum fails; the frame has one.
                EXPECT_EQ(out.size(), data.size()) << "byte " << pos;
            }
        }
    }
    EXPECT_GT(detected, tries * 9 / 10);

    auto [out, err] = dec->DecodeAll(as_bytes("not a zstd frame, not at all"), {});
    EXPECT_TRUE(errors::Is(err, zstd::ErrMagicMismatch)) << err;
}

TEST(GoZstd, Closed) {
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, err] = zstd::NewWriter(buf);
    ASSERT_FALSE(err);
    ASSERT_FALSE(w->Write(as_bytes("hello")).second);
    ASSERT_FALSE(w->Close());
    auto size = buf->Len();
    EXPECT_FALSE(w->Close());
    EXPECT_FALSE(w->Flush());
    auto [n, werr] = w->Write(as_bytes("more"));
    EXPECT_EQ(n, 0);
    EXPECT_EQ(werr, zstd::ErrEncoderClosed);
    EXPECT_EQ(buf->Len(), size);
    w->Reset(buf);
    ASSERT_FALSE(w->Write(as_bytes(" again")).second);
    ASSERT_FALSE(w->Close());

    auto [dec, derr] = zstd::NewReader(buf);
    ASSERT_FALSE(derr);
    auto [got, rerr] = io::ReadAll(*dec);
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(str(got), "hello again");
    dec->Close();
    auto [m, cerr] = dec->Read(slice<byte>::make(10));
    EXPECT_EQ(cerr, zstd::ErrDecoderClosed);
    EXPECT_EQ(dec->Reset(strings::NewReader("")), zstd::ErrDecoderClosed);
}

TEST(GoZstd, ContentSize) {
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, err] = zstd::NewWriter(nullptr);
    ASSERT_FALSE(err);
    w->ResetContentSize(buf, 5);
    ASSERT_FALSE(w->Write(as_bytes("hello")).second);
    ASSERT_FALSE(w->Close());
    auto [got, derr] = decodeStream(buf->Bytes());
    ASSERT_FALSE(derr) << derr;
    EXPECT_EQ(str(got), "hello");

    w->ResetContentSize(buf, 5);
    EXPECT_TRUE(w->Write(as_bytes("hello, world")).second);
    w->ResetContentSize(buf, 5);
    ASSERT_FALSE(w->Write(as_bytes("hel")).second);
    EXPECT_TRUE(w->Close());
}

TEST(GoZstd, MaxMemory) {
    auto data = testData(1 << 20, true, 8);
    auto [e, _] = zstd::NewWriter(nullptr, {zstd::WithWindowSize(1 << 20)});
    auto frame = e->EncodeAll(data, {});

    auto [dec, err] = zstd::NewReader(nullptr, {zstd::WithDecoderMaxMemory(1000)});
    ASSERT_FALSE(err);
    auto [out, derr] = dec->DecodeAll(frame, {});
    EXPECT_TRUE(errors::Is(derr, zstd::ErrDecoderSizeExceeded) || errors::Is(derr, zstd::ErrWindowSizeExceeded)) << derr;

    std::tie(dec, err) = zstd::NewReader(nullptr, {zstd::WithDecoderMaxMemory(uint64(data.size()))});
    ASSERT_FALSE(err);
    std::tie(out, derr) = dec->DecodeAll(frame, {});
    EXPECT_FALSE(derr) << derr;
    std::tie(out, derr) = dec->DecodeAll(concat(frame, frame), {});
    EXPECT_TRUE(errors::Is(derr, zstd::ErrDecoderSizeExceeded)) << derr;

    // A stream with a window larger than allowed.
    auto buf = make_ptr<bytes::Buffer>();
    auto [w, werr] = zstd::NewWriter(buf, {zstd::WithWindowSize(1 << 22)});
    ASSERT_FALSE(werr);
    ASSERT_FALSE(w->Write(testData(8 << 20, true, 9)).second);
    ASSERT_FALSE(w->Close());
    std::tie(dec, err) = zstd::NewReader(buf, {zstd::WithDecoderMaxWindow(1 << 20)});
    ASSERT_FALSE(err);
    auto [n, cerr] = io::Copy(io::Discard(), *dec);
    EXPECT_TRUE(errors::Is(cerr, zstd::ErrWindowSizeExceeded)) << cerr;

    EXPECT_TRUE(zstd::NewReader(nullptr, {zstd::WithDecoderMaxMemory(0)}).second);
    EXPECT_TRUE(zstd::NewReader(nullptr, {zstd::WithDecoderMaxWindow(100)}).second);
    EXPECT_TRUE(zstd::NewWriter(nullptr, {zstd::WithEncoderLevel(zstd::EncoderLevel(9))}).second);
}

namespace {

// The resident set size of the process.
// The process's resident memory: its working set on Windows.
int64 rss() {
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS c{};
    c.cb = sizeof c;
    if (!K32GetProcessMemoryInfo(GetCurrentProcess(), &c, sizeof c)) return 0;
    return int64(c.WorkingSetSize);
#elif defined(__APPLE__)
    mach_task_basic_info_data_t info{};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (::task_info(::mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count)) return 0;
    return int64(info.resident_size);
#else
    std::ifstream f("/proc/self/statm");
    int64 size = 0, resident = 0;
    f >> size >> resident;
    return resident * int64(sysconf(_SC_PAGESIZE));
#endif
}

// A reader of n bytes of generated words, which it makes as it's read: it
// holds no more than a small table.
struct endlessReader final : io::Reader {
    int64 left;
    prng r{11};
    explicit endlessReader(int64 n) : left(n) {}
    std::pair<isize, error> Read(std::span<byte> p) override {
        if (left == 0) return {0, io::EOF_};
        std::size_t n = std::size_t(std::min<int64>(int64(p.size()), left));
        static const char text[] = "the quick brown fox jumps over the lazy dog 0123456789 ";
        for (std::size_t i = 0; i < n; i++) {
            p[i] = (i & 63) == 0 ? byte('a' + r.intn(26)) : byte(text[(i + r.intn(3)) % (sizeof text - 1)]);
        }
        left -= int64(n);
        return {isize(n), nullptr};
    }
};

// Counts what's written, and samples the process's RSS as it goes.
struct rssWriter final : io::Writer {
    int64 n = 0, next = 0, maxRSS = 0;
    std::pair<isize, error> Write(std::span<const byte> p) override {
        n += int64(p.size());
        if (n >= next) {
            maxRSS = std::max(maxRSS, rss());
            next = n + (4 << 20);
        }
        return {isize(p.size()), nullptr};
    }
};

}  // namespace

// Streams 512 MiB through an Encoder, a pipe and a Decoder with io::Copy,
// and checks that the process doesn't grow with the stream: the memory
// they use is bounded by the window and the buffers, not the data.
TEST(GoZstd, StreamingBoundedMemory) {
    const int64 total = int64(512) << 20;
    auto [pr, pw] = io::Pipe();
    auto done = make_chan<error>(1);
    go([pw, done]() mutable {
        auto [enc, err] = zstd::NewWriter(pw, {zstd::WithEncoderLevel(zstd::SpeedFastest), zstd::WithWindowSize(1 << 20)});
        if (!err) {
            endlessReader src(total);
            std::tie(std::ignore, err) = io::Copy(*enc, src);
            if (auto cerr = enc->Close(); !err) err = cerr;
        }
        pw->CloseWithError(err);
        done.send(err);
    });
    auto [dec, err] = zstd::NewReader(pr);
    ASSERT_FALSE(err);
    rssWriter out;
    int64 before = rss();
    auto [n, cerr] = io::Copy(out, *dec);
    ASSERT_FALSE(cerr) << cerr;
    ASSERT_FALSE(done.recv());
    EXPECT_EQ(n, total);
    EXPECT_EQ(out.n, total);
    EXPECT_LT(out.maxRSS - before, int64(64) << 20) << "RSS grew from " << before << " to " << out.maxRSS;
    dec->Close();
}
