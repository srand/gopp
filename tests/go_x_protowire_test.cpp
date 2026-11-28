// Ported from google.golang.org/protobuf/encoding/protowire/wire_test.go
// (v1.36.12; BSD-3-Clause, see x/protobuf/LICENSE): TestTag, TestVarint,
// TestFixed32, TestFixed64, TestBytes, TestGroup, TestField and TestZigZag,
// with their tables. Go's ops are interface values told apart by a type
// switch; here a std::variant. Go compares the unexported error values;
// here their messages. BenchmarkSizeVarint is left out.
#include <gopp/encoding/hex.hpp>
#include <gopp/protowire.hpp>

#include <gtest/gtest.h>

#include <climits>
#include <cstdint>
#include <string>
#include <variant>
#include <vector>

using namespace gopp;
namespace pw = gopp::protowire;

namespace {

using bytes = std::vector<byte>;

bytes dhex(std::string_view s) {
    auto [b, err] = hex::DecodeString(s);
    if (err) throw std::runtime_error("bad hex");
    return bytes(b.begin(), b.end());
}
// The bytes of a literal, NULs included, or of a string.
template <std::size_t N>
bytes raw(const char (&s)[N]) {
    return bytes(s, s + N - 1);
}
bytes raw(const std::string& s) { return bytes(s.begin(), s.end()); }
std::string repeat(std::string_view s, int n) {
    std::string out;
    for (int k = 0; k < n; ++k) out += s;
    return out;
}

struct appendTag {
    pw::Number inNum = 0;
    pw::Type inType{};
};
struct appendVarint {
    uint64 inVal = 0;
};
struct appendFixed32 {
    uint32 inVal = 0;
};
struct appendFixed64 {
    uint64 inVal = 0;
};
struct appendBytes {
    bytes inVal = {};
};
struct appendGroup {
    pw::Number inNum = 0;
    bytes inVal = {};
};
struct appendRaw {
    bytes inVal = {};
};
using appendOp = std::variant<appendTag, appendVarint, appendFixed32, appendFixed64, appendBytes, appendGroup, appendRaw>;

struct consumeField {
    pw::Number wantNum = 0;
    pw::Type wantType{};
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
struct consumeFieldValue {
    pw::Number inNum = 0;
    pw::Type inType{};
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
struct consumeTag {
    pw::Number wantNum = 0;
    pw::Type wantType{};
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
struct consumeVarint {
    uint64 wantVal = 0;
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
struct consumeFixed32 {
    uint32 wantVal = 0;
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
struct consumeFixed64 {
    uint64 wantVal = 0;
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
struct consumeBytes {
    bytes wantVal = {};
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
struct consumeGroup {
    pw::Number inNum = 0;
    bytes wantVal = {};
    int wantCnt = 0;
    const char* wantErr = nullptr;
};
using consumeOp = std::variant<consumeField, consumeFieldValue, consumeTag, consumeVarint, consumeFixed32, consumeFixed64, consumeBytes, consumeGroup>;

struct testOps {
    std::vector<appendOp> appendOps = {};
    std::optional<bytes> wantRaw = {};
    std::vector<consumeOp> consumeOps = {};
};

bytes toBytes(std::span<const byte> s) { return bytes(s.begin(), s.end()); }

void runTests(const std::vector<testOps>& tests) {
    int i = 0;
    for (const auto& tt : tests) {
        SCOPED_TRACE(i++);
        slice<byte> b;
        for (const auto& op : tt.appendOps) {
            std::size_t before = b.size();
            auto check = [&](const char* label, int want) {
                EXPECT_EQ(static_cast<int>(b.size() - before), want) << "len(Append" << label << ") and Size" << label << " mismatch";
            };
            std::visit([&](const auto& o) {
                using T = std::decay_t<decltype(o)>;
                if constexpr (std::is_same_v<T, appendTag>) {
                    b = pw::AppendTag(std::move(b), o.inNum, o.inType);
                    check("Tag", pw::SizeTag(o.inNum));
                } else if constexpr (std::is_same_v<T, appendVarint>) {
                    b = pw::AppendVarint(std::move(b), o.inVal);
                    check("Varint", pw::SizeVarint(o.inVal));
                } else if constexpr (std::is_same_v<T, appendFixed32>) {
                    b = pw::AppendFixed32(std::move(b), o.inVal);
                    check("Fixed32", pw::SizeFixed32());
                } else if constexpr (std::is_same_v<T, appendFixed64>) {
                    b = pw::AppendFixed64(std::move(b), o.inVal);
                    check("Fixed64", pw::SizeFixed64());
                } else if constexpr (std::is_same_v<T, appendBytes>) {
                    b = pw::AppendBytes(std::move(b), o.inVal);
                    check("Bytes", pw::SizeBytes(static_cast<int>(o.inVal.size())));
                } else if constexpr (std::is_same_v<T, appendGroup>) {
                    b = pw::AppendGroup(std::move(b), o.inNum, o.inVal);
                    check("Group", pw::SizeGroup(o.inNum, static_cast<int>(o.inVal.size())));
                } else {
                    b = appendSpan(std::move(b), std::span<const byte>(o.inVal));
                }
            }, op);
        }
        if (tt.wantRaw) {
            EXPECT_EQ(toBytes(b), *tt.wantRaw) << "raw output mismatch";
        }

        std::span<const byte> rest(b.data(), b.size());
        for (const auto& op : tt.consumeOps) {
            auto check = [&](const char* label, int gotCnt, int wantCnt, const char* wantErr) {
                error gotErr = pw::ParseError(gotCnt);
                if (gotCnt < 0) gotCnt = 0;
                EXPECT_EQ(gotCnt, wantCnt) << "Consume" << label << "(): consumed bytes";
                if (wantErr) {
                    EXPECT_TRUE(gotErr) << "Consume" << label << "(): want " << wantErr;
                    if (gotErr) {
                        EXPECT_EQ(gotErr.Error().str(), wantErr);
                    }
                } else {
                    EXPECT_FALSE(gotErr) << "Consume" << label << "(): got " << gotErr.Error().str();
                }
                rest = rest.subspan(static_cast<std::size_t>(gotCnt));
            };
            std::visit([&](const auto& o) {
                using T = std::decay_t<decltype(o)>;
                if constexpr (std::is_same_v<T, consumeField>) {
                    auto [num, typ, n] = pw::ConsumeField(rest);
                    EXPECT_EQ(num, o.wantNum);
                    EXPECT_EQ(typ, o.wantType);
                    check("Field", n, o.wantCnt, o.wantErr);
                } else if constexpr (std::is_same_v<T, consumeFieldValue>) {
                    check("FieldValue", pw::ConsumeFieldValue(o.inNum, o.inType, rest), o.wantCnt, o.wantErr);
                } else if constexpr (std::is_same_v<T, consumeTag>) {
                    auto [num, typ, n] = pw::ConsumeTag(rest);
                    EXPECT_EQ(num, o.wantNum);
                    EXPECT_EQ(typ, o.wantType);
                    check("Tag", n, o.wantCnt, o.wantErr);
                } else if constexpr (std::is_same_v<T, consumeVarint>) {
                    auto [v, n] = pw::ConsumeVarint(rest);
                    EXPECT_EQ(v, o.wantVal);
                    check("Varint", n, o.wantCnt, o.wantErr);
                } else if constexpr (std::is_same_v<T, consumeFixed32>) {
                    auto [v, n] = pw::ConsumeFixed32(rest);
                    EXPECT_EQ(v, o.wantVal);
                    check("Fixed32", n, o.wantCnt, o.wantErr);
                } else if constexpr (std::is_same_v<T, consumeFixed64>) {
                    auto [v, n] = pw::ConsumeFixed64(rest);
                    EXPECT_EQ(v, o.wantVal);
                    check("Fixed64", n, o.wantCnt, o.wantErr);
                } else if constexpr (std::is_same_v<T, consumeBytes>) {
                    auto [v, n] = pw::ConsumeBytes(rest);
                    EXPECT_EQ(toBytes(v), o.wantVal);
                    check("Bytes", n, o.wantCnt, o.wantErr);
                } else {
                    auto [v, n] = pw::ConsumeGroup(o.inNum, rest);
                    EXPECT_EQ(toBytes(v), o.wantVal);
                    check("Group", n, o.wantCnt, o.wantErr);
                }
            }, op);
        }
    }
}

}  // namespace

TEST(GoProtowire, Tag) {
    runTests({{
        .appendOps = {appendRaw{dhex("")}},
        .consumeOps = {consumeTag{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendTag{.inNum = 0, .inType = pw::Fixed32Type}},
        .wantRaw = dhex("05"),
        .consumeOps = {consumeTag{.wantErr = "invalid field number"}},
    }, {
        .appendOps = {appendTag{.inNum = 1, .inType = pw::Fixed32Type}},
        .wantRaw = dhex("0d"),
        .consumeOps = {consumeTag{.wantNum = 1, .wantType = pw::Fixed32Type, .wantCnt = 1}},
    }, {
        .appendOps = {appendTag{.inNum = pw::FirstReservedNumber, .inType = pw::BytesType}},
        .wantRaw = dhex("c2a309"),
        .consumeOps = {consumeTag{.wantNum = pw::FirstReservedNumber, .wantType = pw::BytesType, .wantCnt = 3}},
    }, {
        .appendOps = {appendTag{.inNum = pw::LastReservedNumber, .inType = pw::StartGroupType}},
        .wantRaw = dhex("fbe109"),
        .consumeOps = {consumeTag{.wantNum = pw::LastReservedNumber, .wantType = pw::StartGroupType, .wantCnt = 3}},
    }, {
        .appendOps = {appendTag{.inNum = pw::MaxValidNumber, .inType = pw::VarintType}},
        .wantRaw = dhex("f8ffffff0f"),
        .consumeOps = {consumeTag{.wantNum = pw::MaxValidNumber, .wantType = pw::VarintType, .wantCnt = 5}},
    }, {
        .appendOps = {appendVarint{.inVal = ((uint64(INT32_MAX) + 1) << 3)}},
        .wantRaw = dhex("8080808040"),
        .consumeOps = {consumeTag{.wantErr = "invalid field number"}},
    }});
}

TEST(GoProtowire, Varint) {
    runTests({{
        .appendOps = {appendRaw{dhex("")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("80")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("8080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("808080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("80808080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("8080808080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("808080808080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("80808080808080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("8080808080808080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("808080808080808080")}},
        .consumeOps = {consumeVarint{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("80808080808080808080")}},
        .consumeOps = {consumeVarint{.wantErr = "variable length integer overflow"}},
    }, {
        // Test varints at various boundaries where the length changes.
        .appendOps = {appendVarint{.inVal = 0x0}},
        .wantRaw = dhex("00"),
        .consumeOps = {consumeVarint{.wantVal = 0, .wantCnt = 1}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x1}},
        .wantRaw = dhex("01"),
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 1}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x7f}},
        .wantRaw = dhex("7f"),
        .consumeOps = {consumeVarint{.wantVal = 0x7f, .wantCnt = 1}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x7f + 1}},
        .wantRaw = dhex("8001"),
        .consumeOps = {consumeVarint{.wantVal = 0x7f + 1, .wantCnt = 2}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x3fff}},
        .wantRaw = dhex("ff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0x3fff, .wantCnt = 2}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x3fff + 1}},
        .wantRaw = dhex("808001"),
        .consumeOps = {consumeVarint{.wantVal = 0x3fff + 1, .wantCnt = 3}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x1fffff}},
        .wantRaw = dhex("ffff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0x1fffff, .wantCnt = 3}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x1fffff + 1}},
        .wantRaw = dhex("80808001"),
        .consumeOps = {consumeVarint{.wantVal = 0x1fffff + 1, .wantCnt = 4}},
    }, {
        .appendOps = {appendVarint{.inVal = 0xfffffff}},
        .wantRaw = dhex("ffffff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0xfffffff, .wantCnt = 4}},
    }, {
        .appendOps = {appendVarint{.inVal = 0xfffffff + 1}},
        .wantRaw = dhex("8080808001"),
        .consumeOps = {consumeVarint{.wantVal = 0xfffffff + 1, .wantCnt = 5}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x7ffffffff}},
        .wantRaw = dhex("ffffffff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0x7ffffffff, .wantCnt = 5}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x7ffffffff + 1}},
        .wantRaw = dhex("808080808001"),
        .consumeOps = {consumeVarint{.wantVal = 0x7ffffffff + 1, .wantCnt = 6}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x3ffffffffff}},
        .wantRaw = dhex("ffffffffff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0x3ffffffffff, .wantCnt = 6}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x3ffffffffff + 1}},
        .wantRaw = dhex("80808080808001"),
        .consumeOps = {consumeVarint{.wantVal = 0x3ffffffffff + 1, .wantCnt = 7}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x1ffffffffffff}},
        .wantRaw = dhex("ffffffffffff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0x1ffffffffffff, .wantCnt = 7}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x1ffffffffffff + 1}},
        .wantRaw = dhex("8080808080808001"),
        .consumeOps = {consumeVarint{.wantVal = 0x1ffffffffffff + 1, .wantCnt = 8}},
    }, {
        .appendOps = {appendVarint{.inVal = 0xffffffffffffff}},
        .wantRaw = dhex("ffffffffffffff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0xffffffffffffff, .wantCnt = 8}},
    }, {
        .appendOps = {appendVarint{.inVal = 0xffffffffffffff + 1}},
        .wantRaw = dhex("808080808080808001"),
        .consumeOps = {consumeVarint{.wantVal = 0xffffffffffffff + 1, .wantCnt = 9}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x7fffffffffffffff}},
        .wantRaw = dhex("ffffffffffffffff7f"),
        .consumeOps = {consumeVarint{.wantVal = 0x7fffffffffffffff, .wantCnt = 9}},
    }, {
        .appendOps = {appendVarint{.inVal = 0x7fffffffffffffffULL + 1}},
        .wantRaw = dhex("80808080808080808001"),
        .consumeOps = {consumeVarint{.wantVal = 0x7fffffffffffffffULL + 1, .wantCnt = 10}},
    }, {
        .appendOps = {appendVarint{.inVal = UINT64_MAX}},
        .wantRaw = dhex("ffffffffffffffffff01"),
        .consumeOps = {consumeVarint{.wantVal = UINT64_MAX, .wantCnt = 10}},
    }, {
        .appendOps = {appendRaw{dhex("ffffffffffffffffff02")}},
        .consumeOps = {consumeVarint{.wantErr = "variable length integer overflow"}},
    }, {
        // Test denormalized varints; where the encoding, while valid, is
        // larger than necessary.
        .appendOps = {appendRaw{dhex("01")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 1}},
    }, {
        .appendOps = {appendRaw{dhex("8100")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 2}},
    }, {
        .appendOps = {appendRaw{dhex("818000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 3}},
    }, {
        .appendOps = {appendRaw{dhex("81808000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 4}},
    }, {
        .appendOps = {appendRaw{dhex("8180808000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 5}},
    }, {
        .appendOps = {appendRaw{dhex("818080808000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 6}},
    }, {
        .appendOps = {appendRaw{dhex("81808080808000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 7}},
    }, {
        .appendOps = {appendRaw{dhex("8180808080808000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 8}},
    }, {
        .appendOps = {appendRaw{dhex("818080808080808000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 9}},
    }, {
        .appendOps = {appendRaw{dhex("81808080808080808000")}},
        .consumeOps = {consumeVarint{.wantVal = 1, .wantCnt = 10}},
    }, {
        .appendOps = {appendRaw{dhex("8180808080808080808000")}},
        .consumeOps = {consumeVarint{.wantErr = "variable length integer overflow"}},
    }});
}

TEST(GoProtowire, Fixed32) {
    runTests({{
        .appendOps = {appendRaw{dhex("")}},
        .consumeOps = {consumeFixed32{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("000000")}},
        .consumeOps = {consumeFixed32{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendFixed32{0}},
        .wantRaw = dhex("00000000"),
        .consumeOps = {consumeFixed32{.wantVal = 0, .wantCnt = 4}},
    }, {
        .appendOps = {appendFixed32{UINT32_MAX}},
        .wantRaw = dhex("ffffffff"),
        .consumeOps = {consumeFixed32{.wantVal = UINT32_MAX, .wantCnt = 4}},
    }, {
        .appendOps = {appendFixed32{0xf0e1d2c3}},
        .wantRaw = dhex("c3d2e1f0"),
        .consumeOps = {consumeFixed32{.wantVal = 0xf0e1d2c3, .wantCnt = 4}},
    }});
}

TEST(GoProtowire, Fixed64) {
    runTests({{
        .appendOps = {appendRaw{dhex("")}},
        .consumeOps = {consumeFixed64{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("00000000000000")}},
        .consumeOps = {consumeFixed64{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendFixed64{0}},
        .wantRaw = dhex("0000000000000000"),
        .consumeOps = {consumeFixed64{.wantVal = 0, .wantCnt = 8}},
    }, {
        .appendOps = {appendFixed64{UINT64_MAX}},
        .wantRaw = dhex("ffffffffffffffff"),
        .consumeOps = {consumeFixed64{.wantVal = UINT64_MAX, .wantCnt = 8}},
    }, {
        .appendOps = {appendFixed64{0xf0e1d2c3b4a59687}},
        .wantRaw = dhex("8796a5b4c3d2e1f0"),
        .consumeOps = {consumeFixed64{.wantVal = 0xf0e1d2c3b4a59687, .wantCnt = 8}},
    }});
}

TEST(GoProtowire, Bytes) {
    runTests({{
        .appendOps = {appendRaw{dhex("")}},
        .consumeOps = {consumeBytes{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendRaw{dhex("01")}},
        .consumeOps = {consumeBytes{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendVarint{0}, appendRaw{raw("")}},
        .wantRaw = dhex("00"),
        .consumeOps = {consumeBytes{.wantVal = dhex(""), .wantCnt = 1}},
    }, {
        .appendOps = {appendBytes{raw("hello")}},
        .wantRaw = raw("\x05hello"),
        .consumeOps = {consumeBytes{.wantVal = raw("hello"), .wantCnt = 6}},
    }, {
        .appendOps = {appendBytes{raw(repeat("hello", 50))}},
        .wantRaw = raw(std::string("\xfa\x01") + repeat("hello", 50)),
        .consumeOps = {consumeBytes{.wantVal = raw(repeat("hello", 50)), .wantCnt = 252}},
    }, {
        .appendOps = {appendRaw{raw("\x85\x80\x00hello")}},
        .consumeOps = {consumeBytes{.wantVal = raw("hello"), .wantCnt = 8}},
    }, {
        .appendOps = {appendRaw{raw("\x85\x80\x00hell")}},
        .consumeOps = {consumeBytes{.wantErr = "unexpected EOF"}},
    }});
}

TEST(GoProtowire, Group) {
    runTests({{
        .appendOps = {appendRaw{dhex("")}},
        .consumeOps = {consumeGroup{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {appendTag{.inNum = 0, .inType = pw::StartGroupType}},
        .consumeOps = {consumeGroup{.inNum = 1, .wantErr = "invalid field number"}},
    }, {
        .appendOps = {appendTag{.inNum = 2, .inType = pw::EndGroupType}},
        .consumeOps = {consumeGroup{.inNum = 1, .wantErr = "mismatching end group marker"}},
    }, {
        .appendOps = {appendTag{.inNum = 1, .inType = pw::EndGroupType}},
        .consumeOps = {consumeGroup{.inNum = 1, .wantCnt = 1}},
    }, {
        .appendOps = {
            appendTag{.inNum = 5, .inType = pw::Fixed32Type},
            appendFixed32{0xf0e1d2c3},
            appendTag{.inNum = 5, .inType = pw::EndGroupType},
        },
        .wantRaw = dhex("2dc3d2e1f02c"),
        .consumeOps = {consumeGroup{.inNum = 5, .wantVal = dhex("2dc3d2e1f0"), .wantCnt = 6}},
    }, {
        .appendOps = {
            appendTag{.inNum = 5, .inType = pw::Fixed32Type},
            appendFixed32{0xf0e1d2c3},
            appendRaw{dhex("ac808000")},
        },
        .consumeOps = {consumeGroup{.inNum = 5, .wantVal = dhex("2dc3d2e1f0"), .wantCnt = 9}},
    }});
}

TEST(GoProtowire, Field) {
    runTests({{
        .appendOps = {appendRaw{dhex("")}},
        .consumeOps = {consumeField{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {
            appendTag{.inNum = 5000, .inType = pw::StartGroupType},
            appendTag{.inNum = 1, .inType = pw::VarintType},
            appendVarint{123456789},
            appendTag{.inNum = 12, .inType = pw::Fixed32Type},
            appendFixed32{123456789},
            appendTag{.inNum = 123, .inType = pw::Fixed64Type},
            appendFixed64{123456789},
            appendTag{.inNum = 1234, .inType = pw::BytesType},
            appendBytes{raw("hello")},
            appendTag{.inNum = 12345, .inType = pw::StartGroupType},
            appendTag{.inNum = 11, .inType = pw::VarintType},
            appendVarint{123456789},
            appendTag{.inNum = 1212, .inType = pw::Fixed32Type},
            appendFixed32{123456789},
            appendTag{.inNum = 123123, .inType = pw::Fixed64Type},
            appendFixed64{123456789},
            appendTag{.inNum = 12341234, .inType = pw::BytesType},
            appendBytes{raw("goodbye")},
            appendTag{.inNum = 12345, .inType = pw::EndGroupType},
            appendTag{.inNum = 5000, .inType = pw::EndGroupType},
        },
        .wantRaw = dhex("c3b80208959aef3a6515cd5b07d90715cd5b0700000000924d0568656c6c6fcb830658959aef3ae54b15cd5b07998f3c15cd5b070000000092ff892f07676f6f64627965cc8306c4b802"),
        .consumeOps = {
            consumeTag{.wantNum = 5000, .wantType = pw::StartGroupType, .wantCnt = 3},
            consumeTag{.wantNum = 1, .wantType = pw::VarintType, .wantCnt = 1},
            consumeVarint{.wantVal = 123456789, .wantCnt = 4},
            consumeTag{.wantNum = 12, .wantType = pw::Fixed32Type, .wantCnt = 1},
            consumeFixed32{.wantVal = 123456789, .wantCnt = 4},
            consumeTag{.wantNum = 123, .wantType = pw::Fixed64Type, .wantCnt = 2},
            consumeFixed64{.wantVal = 123456789, .wantCnt = 8},
            consumeTag{.wantNum = 1234, .wantType = pw::BytesType, .wantCnt = 2},
            consumeBytes{.wantVal = raw("hello"), .wantCnt = 6},
            consumeTag{.wantNum = 12345, .wantType = pw::StartGroupType, .wantCnt = 3},
            consumeTag{.wantNum = 11, .wantType = pw::VarintType, .wantCnt = 1},
            consumeVarint{.wantVal = 123456789, .wantCnt = 4},
            consumeTag{.wantNum = 1212, .wantType = pw::Fixed32Type, .wantCnt = 2},
            consumeFixed32{.wantVal = 123456789, .wantCnt = 4},
            consumeTag{.wantNum = 123123, .wantType = pw::Fixed64Type, .wantCnt = 3},
            consumeFixed64{.wantVal = 123456789, .wantCnt = 8},
            consumeTag{.wantNum = 12341234, .wantType = pw::BytesType, .wantCnt = 4},
            consumeBytes{.wantVal = raw("goodbye"), .wantCnt = 8},
            consumeTag{.wantNum = 12345, .wantType = pw::EndGroupType, .wantCnt = 3},
            consumeTag{.wantNum = 5000, .wantType = pw::EndGroupType, .wantCnt = 3},
        },
    }, {
        .appendOps = {appendRaw{dhex("c3b80208959aef3a6515cd5b07d90715cd5b0700000000924d0568656c6c6fcb830658959aef3ae54b15cd5b07998f3c15cd5b070000000092ff892f07676f6f64627965cc8306c4b802")}},
        .consumeOps = {consumeField{.wantNum = 5000, .wantType = pw::StartGroupType, .wantCnt = 74}},
    }, {
        .appendOps = {appendTag{.inNum = 5, .inType = pw::EndGroupType}},
        .wantRaw = dhex("2c"),
        .consumeOps = {consumeField{.wantErr = "mismatching end group marker"}},
    }, {
        .appendOps = {
            appendTag{.inNum = 1, .inType = pw::StartGroupType},
            appendTag{.inNum = 22, .inType = pw::StartGroupType},
            appendTag{.inNum = 333, .inType = pw::StartGroupType},
            appendTag{.inNum = 4444, .inType = pw::StartGroupType},
            appendTag{.inNum = 4444, .inType = pw::EndGroupType},
            appendTag{.inNum = 333, .inType = pw::EndGroupType},
            appendTag{.inNum = 22, .inType = pw::EndGroupType},
            appendTag{.inNum = 1, .inType = pw::EndGroupType},
        },
        .wantRaw = dhex("0bb301eb14e39502e49502ec14b4010c"),
        .consumeOps = {consumeField{.wantNum = 1, .wantType = pw::StartGroupType, .wantCnt = 16}},
    }, {
        .appendOps = {
            appendTag{.inNum = 1, .inType = pw::StartGroupType},
            appendGroup{.inNum = 1, .inVal = dhex("b301eb14e39502e49502ec14b401")},
        },
        .wantRaw = dhex("0bb301eb14e39502e49502ec14b4010c"),
        .consumeOps = {consumeField{.wantNum = 1, .wantType = pw::StartGroupType, .wantCnt = 16}},
    }, {
        .appendOps = {
            appendTag{.inNum = 1, .inType = pw::StartGroupType},
            appendTag{.inNum = 22, .inType = pw::StartGroupType},
            appendTag{.inNum = 333, .inType = pw::StartGroupType},
            appendTag{.inNum = 4444, .inType = pw::StartGroupType},
            appendTag{.inNum = 333, .inType = pw::EndGroupType},
            appendTag{.inNum = 22, .inType = pw::EndGroupType},
            appendTag{.inNum = 1, .inType = pw::EndGroupType},
        },
        .consumeOps = {consumeField{.wantErr = "mismatching end group marker"}},
    }, {
        .appendOps = {
            appendTag{.inNum = 1, .inType = pw::StartGroupType},
            appendTag{.inNum = 22, .inType = pw::StartGroupType},
            appendTag{.inNum = 333, .inType = pw::StartGroupType},
            appendTag{.inNum = 4444, .inType = pw::StartGroupType},
            appendTag{.inNum = 4444, .inType = pw::EndGroupType},
            appendTag{.inNum = 333, .inType = pw::EndGroupType},
            appendTag{.inNum = 22, .inType = pw::EndGroupType},
        },
        .consumeOps = {consumeField{.wantErr = "unexpected EOF"}},
    }, {
        .appendOps = {
            appendTag{.inNum = 1, .inType = pw::StartGroupType},
            appendTag{.inNum = 22, .inType = pw::StartGroupType},
            appendTag{.inNum = 333, .inType = pw::StartGroupType},
            appendTag{.inNum = 4444, .inType = pw::StartGroupType},
            appendTag{.inNum = 0, .inType = pw::VarintType},
            appendTag{.inNum = 4444, .inType = pw::EndGroupType},
            appendTag{.inNum = 333, .inType = pw::EndGroupType},
            appendTag{.inNum = 22, .inType = pw::EndGroupType},
            appendTag{.inNum = 1, .inType = pw::EndGroupType},
        },
        .consumeOps = {consumeField{.wantErr = "invalid field number"}},
    }, {
        .appendOps = {
            appendTag{.inNum = 1, .inType = pw::StartGroupType},
            appendTag{.inNum = 22, .inType = pw::StartGroupType},
            appendTag{.inNum = 333, .inType = pw::StartGroupType},
            appendTag{.inNum = 4444, .inType = pw::StartGroupType},
            appendTag{.inNum = 1, .inType = pw::Type{6}},
            appendTag{.inNum = 4444, .inType = pw::EndGroupType},
            appendTag{.inNum = 333, .inType = pw::EndGroupType},
            appendTag{.inNum = 22, .inType = pw::EndGroupType},
            appendTag{.inNum = 1, .inType = pw::EndGroupType},
        },
        .consumeOps = {consumeField{.wantErr = "cannot parse reserved wire type"}},
    }});
}

TEST(GoProtowire, ZigZag) {
    struct {
        int64 dec;
        uint64 enc;
    } tests[] = {
        {INT64_MIN + 0, UINT64_MAX - 0},
        {INT64_MIN + 1, UINT64_MAX - 2},
        {INT64_MIN + 2, UINT64_MAX - 4},
        {-3, 5},
        {-2, 3},
        {-1, 1},
        {0, 0},
        {+1, 2},
        {+2, 4},
        {+3, 6},
        {INT64_MAX - 2, UINT64_MAX - 5},
        {INT64_MAX - 1, UINT64_MAX - 3},
        {INT64_MAX - 0, UINT64_MAX - 1},
    };
    for (const auto& tt : tests) {
        EXPECT_EQ(pw::EncodeZigZag(tt.dec), tt.enc) << tt.dec;
        EXPECT_EQ(pw::DecodeZigZag(tt.enc), tt.dec) << tt.enc;
    }
}
