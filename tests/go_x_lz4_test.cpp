// Ported from github.com/pierrec/lz4/v4 v4.1.34's tests (robustness_test.go,
// writer_test.go and internal/lz4block/block_test.go), with pierrec's test
// names, plus go++'s own: round trips at every level, interop with the lz4
// tool, and bounded memory.
//
// Left out: legacy frames, concurrency, dictionaries, OnBlockDone, the
// CompressingReader and CCompat compressors (none ported); the malformed
// cases with dictionary IDs, which liblz4 accepts; the tests over pierrec's
// testdata corpora (generated data stands in for them in
// CompressUncompressBlock); and the benchmarks. decodeAllModes reads with
// small and large Reads and with WriteTo.
#include <gopp/bytes.hpp>
#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/io.hpp>
#include <gopp/lz4.hpp>
#include <gopp/os/exec.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>

#include <gtest/gtest.h>

#include <bit>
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

// hello.txt (200 lines of "Hello from the zstd and lz4 command-line
// tools.\n") as `lz4 -9` v1.10.0 wrote it.
constexpr unsigned char helloLz4Data[] = {
#embed "testdata/lz4/hello.txt.lz4" suffix(,)
    0};

std::string helloText() {
    std::string s;
    for (int i = 0; i < 200; i++) s += "Hello from the zstd and lz4 command-line tools.\n";
    return s;
}

std::string str(std::span<const byte> b) { return std::string(asStringView(b)); }

using bytesT = std::vector<byte>;

bytesT cat(std::initializer_list<bytesT> parts) {
    bytesT b;
    for (auto& p : parts) b.insert(b.end(), p.begin(), p.end());
    return b;
}
bytesT bv(std::span<const byte> s) { return bytesT(s.begin(), s.end()); }
bytesT bv(std::string_view s) { return bv(as_bytes(s)); }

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

// testData returns n bytes that are compressible, or not.
slice<byte> testData(std::size_t n, bool compressible, uint64 seed) {
    prng r(seed);
    auto b = slice<byte>::make(n);
    if (!compressible) {
        for (auto& c : b) c = byte(r.next() >> 56);
        return b;
    }
    static const std::string_view words[] = {"lz4 ", "frame ", "block ", "boundary ", "\n", "0123456789", "honeycomb "};
    for (std::size_t i = 0; i < n;) {
        auto w = words[r.intn(std::size(words))];
        for (std::size_t j = 0; j < w.size() && i < n; j++) b[i++] = byte(w[j]);
    }
    return b;
}

slice<byte> encode(std::span<const byte> data, std::initializer_list<lz4::Option> opts) {
    auto buf = make_ptr<bytes::Buffer>();
    auto zw = lz4::NewWriter(buf);
    if (auto err = zw->Apply(opts)) ADD_FAILURE() << err;
    if (auto [_, err] = zw->Write(data); err) ADD_FAILURE() << err;
    if (auto err = zw->Close()) ADD_FAILURE() << err;
    return buf->Bytes();
}

// decodeMode is one way of reading a frame.
struct decodeMode {
    std::string name;
    std::size_t bufSize;  // 0 means WriteTo
};
const decodeMode decodeModes[] = {
    {"Read/small", 7},
    {"Read/direct", (4 << 20) + 1},
    {"WriteTo", 0},
};

const error errNoProgress = errors::New("Read made no progress");

std::pair<slice<byte>, error> decodeWith(const decodeMode& m, std::span<const byte> in) {
    auto zr = lz4::NewReader(bytes::NewReader(slice<byte>::of(in)));
    auto out = make_ptr<bytes::Buffer>();
    if (m.bufSize == 0) {
        auto [_, err] = zr->WriteTo(*out);
        return {out->Bytes(), err};
    }
    auto buf = slice<byte>::make(m.bufSize);
    for (int stalls = 0; stalls < 100;) {
        auto [n, err] = zr->Read(buf);
        out->Write(buf.Sub(0, std::size_t(n)));
        if (err == io::EOF_) return {out->Bytes(), nullptr};
        if (err) return {out->Bytes(), err};
        stalls = n == 0 ? stalls + 1 : 0;
    }
    return {out->Bytes(), errNoProgress};
}

// decodeAllModes reads in every way and checks that they agree on success,
// and on output when successful. It returns the result of the first mode.
std::pair<slice<byte>, error> decodeAllModes(std::span<const byte> in) {
    slice<byte> first;
    error firstErr;
    for (std::size_t i = 0; i < std::size(decodeModes); i++) {
        auto& m = decodeModes[i];
        auto [out, err] = decodeWith(m, in);
        if (errors::Is(err, errNoProgress)) ADD_FAILURE() << m.name << ": " << err;
        if (i == 0) {
            first = out, firstErr = err;
            continue;
        }
        if ((err == nullptr) != (firstErr == nullptr)) {
            ADD_FAILURE() << m.name << ": err=" << err << ", but " << decodeModes[0].name << ": err=" << firstErr;
        }
        if (!err && !bytes::Equal(out, first)) ADD_FAILURE() << m.name << ": output differs";
    }
    return {first, firstErr};
}

// xxh32 with seed 0, for frames built by hand.
uint32 xxh32(std::span<const byte> b) {
    constexpr uint32 p1 = 2654435761u, p2 = 2246822519u, p3 = 3266489917u, p4 = 668265263u, p5 = 374761393u;
    auto rd = [&](std::size_t i) { return uint32(b[i]) | uint32(b[i + 1]) << 8 | uint32(b[i + 2]) << 16 | uint32(b[i + 3]) << 24; };
    std::size_t i = 0, n = b.size();
    uint32 h;
    if (n >= 16) {
        uint32 v1 = p1 + p2, v2 = p2, v3 = 0, v4 = 0 - p1;
        for (; i + 16 <= n; i += 16) {
            v1 = std::rotl(v1 + rd(i) * p2, 13) * p1;
            v2 = std::rotl(v2 + rd(i + 4) * p2, 13) * p1;
            v3 = std::rotl(v3 + rd(i + 8) * p2, 13) * p1;
            v4 = std::rotl(v4 + rd(i + 12) * p2, 13) * p1;
        }
        h = std::rotl(v1, 1) + std::rotl(v2, 7) + std::rotl(v3, 12) + std::rotl(v4, 18);
    } else {
        h = p5;
    }
    h += uint32(n);
    for (; i + 4 <= n; i += 4) h = std::rotl(h + rd(i) * p3, 17) * p4;
    for (; i < n; i++) h = std::rotl(h + b[i] * p5, 11) * p1;
    h ^= h >> 15, h *= p2, h ^= h >> 13, h *= p3, h ^= h >> 16;
    return h;
}

// Helpers to build frames by hand.
constexpr byte flgV1 = 0x40, flgIndep = 0x20, flgBlkCk = 0x10, flgSize = 0x08, flgCntCk = 0x04, bd64K = 4 << 4;

bytesT le32(uint32 x) { return {byte(x), byte(x >> 8), byte(x >> 16), byte(x >> 24)}; }
bytesT le64(uint64 x) { return cat({le32(uint32(x)), le32(uint32(x >> 32))}); }

const bytesT magic = le32(0x184D2204);
const bytesT endMark = le32(0);

bytesT skippable(byte n, bytesT data) { return cat({le32(0x184D2A50 + n), le32(uint32(data.size())), data}); }

// desc returns a frame descriptor with a valid checksum.
bytesT desc(byte flg, byte bd, bytesT extra = {}) {
    bytesT b = cat({{flg, bd}, extra});
    b.push_back(byte(xxh32(b) >> 8));
    return b;
}

bytesT rawBlock(bytesT data) { return cat({le32(uint32(data.size()) | 1u << 31), data}); }
bytesT compBlock(bytesT comp) { return cat({le32(uint32(comp.size())), comp}); }
bytesT xxh(bytesT b) { return le32(xxh32(b)); }

bytesT compressBlock(bytesT data) {
    bytesT comp(std::size_t(lz4::CompressBlockBound(isize(data.size()))));
    auto [n, err] = lz4::CompressBlock(data, comp);
    if (err || n == 0) ADD_FAILURE() << "CompressBlock: n=" << n << " err=" << err;
    comp.resize(std::size_t(n));
    return comp;
}

struct malformedCase {
    std::string name;
    bytesT in;
    bytesT want;  // output, or for errors, what the output must be a prefix of
    error wantErr;
};

std::vector<malformedCase> malformedCases() {
    bytesT hello = bv("hello, hello, hello, hello, hello, hello!");
    bytesT comp = compressBlock(hello);
    bytesT hello2 = cat({hello, hello});
    byte F = flgV1 | flgIndep;
    bytesT hdr = cat({magic, desc(F, bd64K)});
    bytesT valid = cat({hdr, compBlock(comp), endMark});
    bytesT allCk = cat({magic, desc(F | flgBlkCk | flgCntCk, bd64K)});
    bytesT max64K = bv(testData(std::size_t(lz4::Block64Kb), false, 8));
    bytesT over64K = compressBlock(bytesT(std::size_t(lz4::Block64Kb) + 1));
    auto withSize = [&](uint64 n) { return cat({magic, desc(F | flgSize, bd64K, le64(n))}); };
    const error eof = io::ErrUnexpectedEOF;

    std::vector<malformedCase> cases = {
        {"empty", {}, {}, nullptr},
        {"valid/raw", cat({hdr, rawBlock(hello), endMark}), hello, nullptr},
        {"valid/compressed", valid, hello, nullptr},
        {"valid/checksums", cat({allCk, compBlock(comp), xxh(comp), endMark, xxh(hello)}), hello, nullptr},
        {"valid/dependent", cat({magic, desc(flgV1, bd64K), compBlock(comp), rawBlock(hello), endMark}), hello2, nullptr},
        {"valid/emptyRawBlock", cat({hdr, rawBlock({}), endMark}), {}, nullptr},
        {"valid/emptyCompressedBlock", cat({hdr, compBlock({0}), endMark}), {}, nullptr},
        {"valid/max64KRawBlock", cat({hdr, rawBlock(max64K), endMark}), max64K, nullptr},
        {"contentSize/ok", cat({withSize(hello.size()), compBlock(comp), endMark}), hello, nullptr},
        {"contentSize/zero", cat({withSize(0), endMark}), {}, nullptr},
        {"contentSize/tooBig", cat({withSize(hello.size() + 1), compBlock(comp), endMark}), hello, lz4::ErrInvalidContentSize},
        {"contentSize/tooSmall", cat({withSize(hello.size() - 1), compBlock(comp), endMark}), hello, lz4::ErrInvalidContentSize},
        {"contentSize/huge", cat({withSize(uint64(1) << 63), compBlock(comp), endMark}), hello, lz4::ErrInvalidContentSize},
        {"contentSize/secondFrame", cat({valid, withSize(1), endMark}), hello, lz4::ErrInvalidContentSize},

        {"magic/bad", le32(0x184D2205), {}, lz4::ErrInvalidFrame},
        {"magic/partial", bytesT(magic.begin(), magic.begin() + 2), {}, eof},
        {"magic/only", magic, {}, eof},
        {"descriptor/partial", cat({magic, {F}}), {}, eof},
        {"descriptor/noChecksum", cat({magic, {F, bd64K}}), {}, eof},
        {"descriptor/partialContentSize", cat({magic, {byte(F | flgSize), bd64K, 1, 2, 3}}), {}, eof},
        {"descriptor/badChecksum", cat({magic, {F, bd64K, byte(desc(F, bd64K)[2] ^ 1)}, endMark}), {}, lz4::ErrInvalidHeaderChecksum},
        {"descriptor/version0", cat({magic, desc(flgIndep, bd64K), endMark}), {}, lz4::ErrInvalidFrameDescriptor},
        {"descriptor/version2", cat({magic, desc(0x80 | flgIndep, bd64K), endMark}), {}, lz4::ErrInvalidFrameDescriptor},
        {"descriptor/version3", cat({magic, desc(0xC0 | flgIndep, bd64K), endMark}), {}, lz4::ErrInvalidFrameDescriptor},
        {"descriptor/reservedFLG", cat({magic, desc(F | 0x02, bd64K), endMark}), {}, lz4::ErrInvalidFrameDescriptor},
        {"descriptor/reservedBDLow", cat({magic, desc(F, bd64K | 0x01), endMark}), {}, lz4::ErrInvalidFrameDescriptor},
        {"descriptor/reservedBDMid", cat({magic, desc(F, bd64K | 0x08), endMark}), {}, lz4::ErrInvalidFrameDescriptor},
        {"descriptor/reservedBDHigh", cat({magic, desc(F, bd64K | 0x80), endMark}), {}, lz4::ErrInvalidFrameDescriptor},

        {"block/tooBigRaw", cat({hdr, le32((uint32(lz4::Block64Kb) + 1) | 1u << 31)}), {}, lz4::ErrOptionInvalidBlockSize},
        {"block/tooBigCompressed", cat({hdr, le32(uint32(lz4::Block64Kb) + 1)}), {}, lz4::ErrOptionInvalidBlockSize},
        {"block/maxSizeField", cat({hdr, le32(0xFFFFFFFF)}), {}, lz4::ErrOptionInvalidBlockSize},
        {"block/decodesTooLarge", cat({hdr, compBlock(over64K), endMark}), {}, lz4::ErrInvalidSourceShortBuffer},
        {"block/garbage", cat({hdr, compBlock({0xF0, 0xFF, 0xFF}), endMark}), {}, lz4::ErrInvalidSourceShortBuffer},
        {"block/badChecksum", cat({allCk, compBlock(comp), le32(xxh32(comp) ^ 1), endMark, xxh(hello)}), {}, lz4::ErrInvalidBlockChecksum},
        {"block/partialSize", cat({hdr, {1, 0}}), {}, eof},
        {"block/partialData", cat({hdr, le32(uint32(comp.size())), bytesT(comp.begin(), comp.begin() + comp.size() / 2)}), {}, eof},
        {"block/noData", cat({hdr, le32(uint32(comp.size()))}), {}, eof},
        {"block/missingChecksum", cat({allCk, compBlock(comp)}), {}, eof},
        {"block/partialChecksum", cat({allCk, compBlock(comp), {1, 2}}), {}, eof},

        {"end/missing", cat({hdr, compBlock(comp)}), hello, eof},
        {"end/missingNoBlocks", hdr, {}, eof},
        {"end/partial", cat({hdr, compBlock(comp), {0, 0}}), hello, eof},
        {"end/missingContentChecksum", cat({allCk, compBlock(comp), xxh(comp), endMark}), hello, eof},
        {"end/partialContentChecksum", cat({allCk, compBlock(comp), xxh(comp), endMark, {1}}), hello, eof},
        {"end/badContentChecksum", cat({allCk, compBlock(comp), xxh(comp), endMark, le32(xxh32(hello) ^ 1)}), hello, lz4::ErrInvalidFrameChecksum},

        {"skippable/thenFrame", cat({skippable(0, bv("abc")), valid}), hello, nullptr},
        {"skippable/afterFrame", cat({valid, skippable(3, {})}), hello, nullptr},
        {"skippable/between", cat({valid, skippable(7, bv("x")), valid}), hello2, nullptr},
        {"skippable/partialSize", cat({le32(0x184D2A50), {1, 0}}), {}, eof},
        {"skippable/partialData", cat({le32(0x184D2A50), le32(10), bv("abc")}), {}, eof},
        {"skippable/hugeSize", cat({le32(0x184D2A5F), le32(0xFFFFFFFF), bv("abc")}), {}, eof},

        {"concatenated", cat({valid, valid}), hello2, nullptr},
        {"trailing/zeros", cat({valid, endMark}), hello, lz4::ErrInvalidFrame},
        {"trailing/partialMagic", cat({valid, bytesT(magic.begin(), magic.begin() + 3)}), hello, eof},
    };
    for (byte i = 0; i < 16; i++) {
        cases.push_back({fmt::Sprint("skippable/only{}", i).str(), skippable(i, bv("skip me")), {}, nullptr});
    }
    for (byte idx = 0; idx < 8; idx++) {
        malformedCase c{fmt::Sprint("blockSizeIndex{}", idx).str(), cat({magic, desc(F, byte(idx << 4)), compBlock(comp), endMark}), hello, nullptr};
        if (idx < 4) c.want = {}, c.wantErr = lz4::ErrOptionInvalidBlockSize;
        cases.push_back(c);
    }
    return cases;
}

std::vector<std::size_t> truncationCuts(std::size_t n) {
    std::vector<std::size_t> cuts;
    if (n <= 2048) {
        for (std::size_t i = 0; i < n; i++) cuts.push_back(i);
        return cuts;
    }
    for (std::size_t i = 0; i < 64; i++) cuts.push_back(i), cuts.push_back(n - 1 - i);
    for (std::size_t i = 64; i < n - 64; i += 997) cuts.push_back(i);
    return cuts;
}

}  // namespace

// ---------------------------------------------------------------------------
// robustness_test.go

TEST(GoLz4, FrameRoundTripBoundaries) {
    for (auto bs : {lz4::Block64Kb, lz4::Block256Kb}) {
        std::size_t B = std::size_t(bs);
        for (std::size_t n : {std::size_t(0), std::size_t(1), std::size_t(15), std::size_t(16), std::size_t(17), B - 1, B, B + 1, 2 * B + 7}) {
            for (bool compressible : {true, false}) {
                auto data = testData(n, compressible, n);
                std::vector<std::pair<std::string, std::vector<lz4::Option>>> configs = {
                    {"default", {}},
                    {"checksums", {lz4::BlockChecksumOption(true), lz4::ChecksumOption(true)}},
                    {"nochecksum", {lz4::ChecksumOption(false)}},
                    {"size", {lz4::SizeOption(n)}},
                };
                if (bs == lz4::Block64Kb) configs.push_back({"hc", {lz4::CompressionLevelOption(lz4::Level1)}});
                for (auto& [cname, opts] : configs) {
                    SCOPED_TRACE(fmt::Sprint("{}/{}/compressible={}/{}", lz4::String(bs), n, compressible, cname));
                    auto buf = make_ptr<bytes::Buffer>();
                    auto zw = lz4::NewWriter(buf);
                    ASSERT_FALSE(zw->Apply({lz4::BlockSizeOption(bs)}));
                    for (auto& o : opts) ASSERT_FALSE(zw->Apply({o}));
                    ASSERT_FALSE(zw->Write(data).second);
                    ASSERT_FALSE(zw->Close());
                    auto [out, err] = decodeAllModes(buf->Bytes());
                    ASSERT_FALSE(err) << err;
                    ASSERT_TRUE(bytes::Equal(out, data)) << "round trip mismatch: got " << out.size() << " bytes, want " << data.size();
                }
            }
        }
    }
}

TEST(GoLz4, FrameTruncated) {
    auto small = testData(300, true, 1);
    auto multi = testData(2 * std::size_t(lz4::Block64Kb) + 100, true, 2);
    auto random = testData(2 * std::size_t(lz4::Block64Kb) + 100, false, 3);
    struct tc {
        std::string name;
        slice<byte> data;
        std::vector<lz4::Option> opts;
    };
    std::vector<tc> cases = {
        {"default", small, {}},
        {"empty", {}, {}},
        {"checksums", small, {lz4::BlockChecksumOption(true), lz4::ChecksumOption(true), lz4::SizeOption(small.size())}},
        {"nochecksum", small, {lz4::ChecksumOption(false)}},
        {"multiblock", multi, {lz4::BlockChecksumOption(true)}},
        {"raw", random, {}},
        {"concatenated", small, {}},
    };
    for (auto& c : cases) {
        SCOPED_TRACE(c.name);
        auto buf = make_ptr<bytes::Buffer>();
        auto zw = lz4::NewWriter(buf);
        ASSERT_FALSE(zw->Apply({lz4::BlockSizeOption(lz4::Block64Kb)}));
        for (auto& o : c.opts) ASSERT_FALSE(zw->Apply({o}));
        ASSERT_FALSE(zw->Write(c.data).second);
        ASSERT_FALSE(zw->Close());
        auto frame = slice<byte>::of(buf->Bytes());
        auto want = c.data;
        if (c.name == "concatenated") {
            frame = appendSpan(frame, std::span<const byte>(slice<byte>::of(frame)));
            want = appendSpan(slice<byte>::of(want), std::span<const byte>(want));
        }
        for (std::size_t cut : truncationCuts(frame.size())) {
            auto [out, err] = decodeAllModes(frame.Sub(0, cut));
            ASSERT_TRUE(bytes::HasPrefix(want, out)) << "cut " << cut << "/" << frame.size() << ": output is not a prefix of the data";
            // An empty input is an empty stream, and a cut between
            // concatenated frames is indistinguishable from the end.
            if (cut == 0 || (c.name == "concatenated" && cut == frame.size() / 2)) {
                ASSERT_FALSE(err) << "cut " << cut << ": " << err;
                continue;
            }
            ASSERT_TRUE(err) << "cut " << cut << "/" << frame.size() << ": truncated frame decoded without error";
        }
    }
}

TEST(GoLz4, FrameCorrupted) {
    auto small = testData(300, true, 5);
    auto multi = testData(2 * std::size_t(lz4::Block64Kb) + 100, true, 6);
    auto random = testData(std::size_t(lz4::Block64Kb) + 100, false, 7);
    struct tc {
        std::string name;
        slice<byte> data;
        std::vector<lz4::Option> opts;
        bool detected;
    };
    std::vector<tc> cases = {
        {"checksums", small, {lz4::BlockChecksumOption(true), lz4::ChecksumOption(true)}, true},
        {"checksums/size", small, {lz4::BlockChecksumOption(true), lz4::ChecksumOption(true), lz4::SizeOption(small.size())}, true},
        {"checksums/multiblock", multi, {lz4::BlockChecksumOption(true), lz4::ChecksumOption(true)}, true},
        {"checksums/raw", random, {lz4::BlockChecksumOption(true), lz4::ChecksumOption(true)}, true},
        {"nochecksum", small, {lz4::ChecksumOption(false)}, false},
    };
    for (auto& c : cases) {
        SCOPED_TRACE(c.name);
        auto buf = make_ptr<bytes::Buffer>();
        auto zw = lz4::NewWriter(buf);
        ASSERT_FALSE(zw->Apply({lz4::BlockSizeOption(lz4::Block64Kb)}));
        for (auto& o : c.opts) ASSERT_FALSE(zw->Apply({o}));
        ASSERT_FALSE(zw->Write(c.data).second);
        ASSERT_FALSE(zw->Close());
        auto frame = buf->Bytes();
        auto bad = slice<byte>::make(frame.size());
        for (std::size_t pos : truncationCuts(frame.size())) {
            std::copy(frame.begin(), frame.end(), bad.begin());
            bad[pos] ^= 0xFF;
            auto [out, err] = decodeAllModes(bad);
            if (c.detected) {
                ASSERT_TRUE(err) << "byte " << pos << ": corruption not detected";
            }
            if (!err) {
                ASSERT_LE(out.size(), 2 * c.data.size() + std::size_t(lz4::Block4Mb)) << "byte " << pos << ": implausible output size";
            }
        }
    }
}

TEST(GoLz4, FrameMalformed) {
    for (auto& tc : malformedCases()) {
        SCOPED_TRACE(tc.name);
        for (auto& m : decodeModes) {
            auto [out, err] = decodeWith(m, tc.in);
            EXPECT_TRUE(bytes::HasPrefix(tc.want, out)) << m.name << ": output " << str(out) << " is not a prefix of " << str(tc.want);
            if (!tc.wantErr && err) {
                ADD_FAILURE() << m.name << ": unexpected error " << err;
            } else if (!tc.wantErr && !bytes::Equal(out, tc.want)) {
                ADD_FAILURE() << m.name << ": got " << str(out) << ", want " << str(tc.want);
            } else if (tc.wantErr && !errors::Is(err, tc.wantErr)) {
                ADD_FAILURE() << m.name << ": got error " << err << ", want " << tc.wantErr;
            }
        }
    }
}

// Once a Reader fails, it must keep failing until Reset, and then work.
TEST(GoLz4, ReaderErrorIsSticky) {
    auto valid = encode(as_bytes("some valid data"), {});
    for (auto& tc : malformedCases()) {
        if (!tc.wantErr) continue;
        SCOPED_TRACE(tc.name);
        auto zr = lz4::NewReader(bytes::NewReader(slice<byte>::of(tc.in)));
        auto [_, err] = io::ReadAll(*zr);
        ASSERT_TRUE(err) << "no error";
        auto buf = slice<byte>::make(16);
        for (int i = 0; i < 3; i++) {
            auto [n, rerr] = zr->Read(buf);
            ASSERT_TRUE(rerr && rerr != io::EOF_) << "Read " << i << " after failure: err=" << rerr;
        }
        ASSERT_TRUE(zr->WriteTo(io::Discard()).second) << "WriteTo after failure: no error";
        zr->Reset(bytes::NewReader(valid));
        auto [out, rerr] = io::ReadAll(*zr);
        ASSERT_FALSE(rerr) << "after Reset: " << rerr;
        ASSERT_EQ(str(out), "some valid data");
    }
}

TEST(GoLz4, OptionErrors) {
    struct {
        std::string name;
        lz4::Option opt;
        error want;
    } tests[] = {
        {"blockSize0", lz4::BlockSizeOption(lz4::BlockSize(0)), lz4::ErrOptionInvalidBlockSize},
        {"blockSize123", lz4::BlockSizeOption(lz4::BlockSize(123)), lz4::ErrOptionInvalidBlockSize},
        {"blockSize8Mb", lz4::BlockSizeOption(lz4::BlockSize(8 << 20)), lz4::ErrOptionInvalidBlockSize},
        {"level3", lz4::CompressionLevelOption(lz4::CompressionLevel(3)), lz4::ErrOptionInvalidCompressionLevel},
        {"level1<<18", lz4::CompressionLevelOption(lz4::CompressionLevel(1 << 18)), lz4::ErrOptionInvalidCompressionLevel},
    };
    for (auto& tc : tests) {
        SCOPED_TRACE(tc.name);
        auto zw = lz4::NewWriter(make_ptr<bytes::Buffer>());
        auto err = zw->Apply({tc.opt});
        EXPECT_TRUE(errors::Is(err, tc.want)) << "got " << err << ", want " << tc.want;
    }
    {
        SCOPED_TRACE("readerNotApplicable");
        auto zr = lz4::NewReader(bytes::NewReader({}));
        auto err = zr->Apply({lz4::BlockSizeOption(lz4::Block64Kb)});
        EXPECT_TRUE(errors::Is(err, lz4::ErrOptionNotApplicable)) << err;
    }
    {
        SCOPED_TRACE("writerAfterWrite");
        auto zw = lz4::NewWriter(make_ptr<bytes::Buffer>());
        ASSERT_FALSE(zw->Write(as_bytes("x")).second);
        auto err = zw->Apply({lz4::ChecksumOption(false)});
        EXPECT_TRUE(errors::Is(err, lz4::ErrOptionClosedOrError)) << err;
    }
}

// Zero length writes, and a Close with nothing written, must produce valid
// empty frames.
TEST(GoLz4, WriterEmpty) {
    auto buf = make_ptr<bytes::Buffer>();
    auto zw = lz4::NewWriter(buf);
    for (int i = 0; i < 3; i++) {
        auto [n, err] = zw->Write({});
        ASSERT_EQ(n, 0);
        ASSERT_FALSE(err);
    }
    ASSERT_FALSE(zw->Flush());
    ASSERT_FALSE(zw->Close());
    auto [out, err] = decodeAllModes(buf->Bytes());
    ASSERT_FALSE(err) << err;
    ASSERT_EQ(out.size(), 0u);
}

// A frame whose data differs from SizeOption cannot be read back, so writing
// one must fail too.
TEST(GoLz4, WriterSizeOption) {
    auto data = testData(100000, true, 9);
    auto write = [&](std::span<const byte> d, uint64 size, bool readFrom) -> std::pair<slice<byte>, error> {
        auto buf = make_ptr<bytes::Buffer>();
        auto zw = lz4::NewWriter(buf);
        if (auto err = zw->Apply({lz4::SizeOption(size), lz4::BlockSizeOption(lz4::Block64Kb)})) return {{}, err};
        error err;
        if (readFrom) {
            err = zw->ReadFrom(*bytes::NewReader(slice<byte>::of(d))).second;
        } else {
            err = zw->Write(d).second;
        }
        if (err) return {{}, err};
        err = zw->Close();
        return {buf->Bytes(), err};
    };
    struct {
        std::string name;
        std::size_t n;
        uint64 size;
        error wantErr;
    } tests[] = {
        {"exact", data.size(), data.size(), nullptr},
        {"exactOneByte", 1, 1, nullptr},
        {"short", data.size() - 1, data.size(), lz4::ErrInvalidContentSize},
        {"long", data.size(), data.size() - 1, lz4::ErrInvalidContentSize},
        {"empty", 0, 1, lz4::ErrInvalidContentSize},
        {"zeroMeansUnset", data.size(), 0, nullptr},
    };
    for (bool readFrom : {false, true}) {
        for (auto& tc : tests) {
            SCOPED_TRACE(std::string(readFrom ? "ReadFrom/" : "Write/") + tc.name);
            auto [frame, err] = write(data.Sub(0, tc.n), tc.size, readFrom);
            ASSERT_TRUE(errors::Is(err, tc.wantErr)) << "got error " << err << ", want " << tc.wantErr;
            if (err) continue;
            auto [out, derr] = decodeAllModes(frame);
            ASSERT_FALSE(derr) << derr;
            ASSERT_TRUE(bytes::Equal(out, data.Sub(0, tc.n)));
        }
    }
}

// ---------------------------------------------------------------------------
// writer_test.go

TEST(GoLz4, WriterAfterClose) {
    std::string inS;
    for (int i = 0; i < 1000; i++) inS += "payload ";
    auto in = slice<byte>::of(as_bytes(inS));
    auto buf = make_ptr<bytes::Buffer>();
    auto zw = lz4::NewWriter(buf);
    ASSERT_FALSE(zw->Write(in).second);
    ASSERT_FALSE(zw->Close());
    auto size = buf->Len();
    ASSERT_FALSE(zw->Close()) << "second Close";
    {
        auto [n, err] = zw->Write(in);
        ASSERT_TRUE(err == lz4::ErrWriterClosed && n == 0) << "Write after Close: n=" << n << " err=" << err;
    }
    {
        auto [n, err] = zw->ReadFrom(*bytes::NewReader(in));
        ASSERT_TRUE(err == lz4::ErrWriterClosed && n == 0) << "ReadFrom after Close: n=" << n << " err=" << err;
    }
    ASSERT_FALSE(zw->Flush()) << "Flush after Close";
    ASSERT_EQ(buf->Len(), size) << "closed writer appended bytes";
    auto [out, err] = io::ReadAll(*lz4::NewReader(buf));
    ASSERT_FALSE(err) << err;
    ASSERT_TRUE(bytes::Equal(out, in)) << "output mismatch";
    // Reset makes the writer usable again.
    buf->Reset();
    zw->Reset(buf);
    ASSERT_FALSE(zw->Write(in).second);
    ASSERT_FALSE(zw->Close());
    std::tie(out, err) = io::ReadAll(*lz4::NewReader(buf));
    ASSERT_FALSE(err) << err;
    ASSERT_TRUE(bytes::Equal(out, in)) << "after Reset";
}

// ---------------------------------------------------------------------------
// internal/lz4block/block_test.go

// pierrec's testdata files are replaced by generated data.
TEST(GoLz4, CompressUncompressBlock) {
    struct testcase {
        std::string name;
        bool compressible;
        slice<byte> src;
    } rawFiles[] = {
        {"words", true, testData(200 << 10, true, 1)},
        {"random", false, testData(100 << 10, false, 2)},
        {"repeat", true, slice<byte>::of(as_bytes(std::string(100 << 10, 'r')))},
        {"tiny", false, slice<byte>::of(as_bytes("abc"))},
    };
    auto run = [](testcase& tc, auto compress) {
        auto& src = tc.src;
        auto zbuf = slice<byte>::make(std::size_t(lz4::CompressBlockBound(isize(src.size()))));
        auto [n, err] = compress(src, zbuf);
        ASSERT_FALSE(err) << err;
        zbuf = zbuf.Sub(0, std::size_t(n));
        if (tc.compressible) {
            ASSERT_TRUE(n > 0 && std::size_t(n) < src.size()) << "data not compressed: " << n << "/" << src.size();
        }
        auto buf = slice<byte>::make(src.size());
        auto [m, uerr] = lz4::UncompressBlock(zbuf, buf);
        ASSERT_FALSE(uerr) << uerr;
        ASSERT_EQ(std::size_t(m), src.size());
        ASSERT_TRUE(bytes::Equal(buf, src)) << "uncompressed compressed data not matching initial input";
    };
    for (auto& tc : rawFiles) {
        SCOPED_TRACE(tc.name);
        run(tc, [](std::span<const byte> s, std::span<byte> d) { return lz4::CompressBlock(s, d); });
        SCOPED_TRACE("HC");
        run(tc, [](std::span<const byte> s, std::span<byte> d) { return lz4::CompressBlockHC(s, d, lz4::CompressionLevel(10)); });
    }
}

// A destination too small for the block gives ErrInvalidSourceShortBuffer
// (pierrec's upperbound.data is replaced by random data).
TEST(GoLz4, CompressCornerCase_CopyDstUpperBound) {
    auto src = testData(64 << 10, false, 3);
    auto zbuf = slice<byte>::make(std::size_t(double(src.size()) * 0.40));
    EXPECT_EQ(lz4::CompressBlock(src, zbuf).second, lz4::ErrInvalidSourceShortBuffer);
    EXPECT_EQ(lz4::CompressBlockHC(src, zbuf, lz4::CompressionLevel(16)).second, lz4::ErrInvalidSourceShortBuffer);
}

TEST(GoLz4, Issue23) {
    auto compressBuf = slice<byte>::make(std::size_t(lz4::CompressBlockBound(1 << 16)));
    for (int j = 1; j < 16; j++) {
        auto buf = slice<byte>::make(1 << 16);
        for (std::size_t i = 0; i < buf.size(); i += std::size_t(j)) buf[i] = 1;
        auto [n, _] = lz4::CompressBlock(buf, compressBuf);
        ASSERT_LE(n, 300) << "not able to compress repeated data";
    }
}

TEST(GoLz4, UncompressBlockErrors) {
    auto src = testData(10000, true, 4);
    auto z = slice<byte>::make(std::size_t(lz4::CompressBlockBound(isize(src.size()))));
    auto [n, err] = lz4::CompressBlock(src, z);
    ASSERT_FALSE(err);
    auto small = slice<byte>::make(src.size() - 1);
    EXPECT_EQ(lz4::UncompressBlock(z.Sub(0, std::size_t(n)), small).second, lz4::ErrInvalidSourceShortBuffer);
    auto out = slice<byte>::make(src.size());
    EXPECT_EQ(lz4::UncompressBlock(z.Sub(0, std::size_t(n) / 2), out).second, lz4::ErrInvalidSourceShortBuffer);
    EXPECT_EQ(lz4::UncompressBlock({}, out).first, 0);
}

// ---------------------------------------------------------------------------
// go++'s own

// Every level and block size, empty to several MiB, written whole and in
// small chunks.
TEST(GoLz4, RoundTripLevels) {
    const lz4::CompressionLevel levels[] = {lz4::Fast,   lz4::Level1, lz4::Level2, lz4::Level3, lz4::Level4,
                                            lz4::Level5, lz4::Level6, lz4::Level7, lz4::Level8, lz4::Level9};
    auto big = testData(5 << 20, true, 10);
    for (auto level : levels) {
        for (auto bs : {lz4::Block64Kb, lz4::Block4Mb}) {
            for (std::size_t n : {std::size_t(0), std::size_t(100), std::size_t(5) << 20}) {
                SCOPED_TRACE(fmt::Sprint("{}/{}/{}", lz4::String(level), lz4::String(bs), n));
                auto data = big.Sub(0, n);
                auto buf = make_ptr<bytes::Buffer>();
                auto zw = lz4::NewWriter(buf);
                ASSERT_FALSE(zw->Apply({lz4::CompressionLevelOption(level), lz4::BlockSizeOption(bs)}));
                // Level9 is slow: whole writes only.
                if (n > 0 && level != lz4::Level9) {
                    prng r(n);
                    for (std::size_t i = 0; i < n;) {
                        std::size_t k = std::min(r.intn(4097) + 1, n - i);
                        ASSERT_FALSE(zw->Write(data.Sub(i, i + k)).second);
                        i += k;
                    }
                } else {
                    ASSERT_FALSE(zw->Write(data).second);
                }
                ASSERT_FALSE(zw->Close());
                auto [out, err] = decodeAllModes(buf->Bytes());
                ASSERT_FALSE(err) << err;
                ASSERT_TRUE(bytes::Equal(out, data));
            }
        }
    }
}

TEST(GoLz4, DecodeCheckedInFrame) {
    auto [out, err] = decodeAllModes(std::span<const byte>(helloLz4Data, sizeof helloLz4Data - 1));
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(str(out), helloText());
}

// The lz4 tool decodes what the Writer writes, and the Reader what the tool
// writes.
TEST(GoLz4, CommandInterop) {
    if (os::exec::LookPath("lz4").second) GTEST_SKIP() << "lz4 not on PATH; the checked-in frame still is tested";
    auto data = testData(3 << 20, true, 3);
    for (auto level : {lz4::Fast, lz4::Level5}) {
        for (bool checksums : {false, true}) {
            SCOPED_TRACE(fmt::Sprint("{}/checksums={}", lz4::String(level), checksums));
            auto buf = make_ptr<bytes::Buffer>();
            auto zw = lz4::NewWriter(buf);
            ASSERT_FALSE(zw->Apply({lz4::CompressionLevelOption(level), lz4::BlockChecksumOption(checksums),
                                    lz4::ChecksumOption(checksums), lz4::SizeOption(checksums ? data.size() : 0)}));
            ASSERT_FALSE(zw->Write(data).second);
            ASSERT_FALSE(zw->Close());
            auto cmd = os::exec::Command("lz4", "-d", "-c", "-q");
            cmd->Stdin = bytes::NewReader(buf->Bytes());
            auto [out, cerr] = cmd->Output();
            ASSERT_FALSE(cerr) << cerr;
            EXPECT_TRUE(bytes::Equal(out, data)) << "lz4 -d differs";
        }
    }
    for (std::string args : {"-1", "-9", "-BD", "-B4", "--content-size"}) {
        SCOPED_TRACE(args);
        auto cmd = os::exec::Command("lz4", args, "-c", "-q");
        cmd->Stdin = bytes::NewReader(data);
        auto [frame, cerr] = cmd->Output();
        ASSERT_FALSE(cerr) << cerr;
        auto [got, derr] = decodeAllModes(frame);
        ASSERT_FALSE(derr) << derr;
        EXPECT_TRUE(bytes::Equal(got, data));
    }
}

TEST(GoLz4, TruncatedText) {
    auto frame = encode(testData(1000, true, 1), {});
    auto [out, err] = decodeAllModes(frame.Sub(0, frame.size() - 1));
    EXPECT_TRUE(errors::Is(err, io::ErrUnexpectedEOF)) << err;
    EXPECT_TRUE(strings::Contains(err.Error(), "lz4: truncated frame")) << err;
}

TEST(GoLz4, ReaderSize) {
    auto frame = encode(as_bytes("hello"), {lz4::SizeOption(5)});
    auto zr = lz4::NewReader(bytes::NewReader(frame));
    EXPECT_EQ(zr->Size(), 0);
    auto buf = slice<byte>::make(2);
    ASSERT_FALSE(zr->Read(buf).second);
    EXPECT_EQ(zr->Size(), 5);
    EXPECT_EQ(lz4::String(lz4::Level3), "Level3");
    EXPECT_EQ(lz4::String(lz4::Fast), "Fast");
    EXPECT_EQ(lz4::String(lz4::Block256Kb), "Block256Kb");
}

namespace {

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

// A reader of n bytes of generated words, made as it's read.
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

// Streams 512 MiB through a Writer, a pipe and a Reader with io::Copy, and
// checks that the process doesn't grow with the stream.
TEST(GoLz4, StreamingBoundedMemory) {
    const int64 total = int64(512) << 20;
    auto [pr, pw] = io::Pipe();
    auto done = make_chan<error>(1);
    go([pw, done]() mutable {
        auto zw = lz4::NewWriter(pw);
        error err = zw->Apply({lz4::BlockSizeOption(lz4::Block4Mb), lz4::BlockChecksumOption(true)});
        if (!err) {
            endlessReader src(total);
            std::tie(std::ignore, err) = io::Copy(*zw, src);
            if (auto cerr = zw->Close(); !err) err = cerr;
        }
        pw->CloseWithError(err);
        done.send(err);
    });
    auto zr = lz4::NewReader(pr);
    rssWriter out;
    int64 before = rss();
    auto [n, cerr] = io::Copy(out, *zr);
    ASSERT_FALSE(cerr) << cerr;
    ASSERT_FALSE(done.recv());
    EXPECT_EQ(n, total);
    EXPECT_EQ(out.n, total);
    EXPECT_LT(out.maxRSS - before, int64(64) << 20) << "RSS grew from " << before << " to " << out.maxRSS;
}
