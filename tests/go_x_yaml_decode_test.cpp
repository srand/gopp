// Ported from go.yaml.in/yaml/v3 v3.0.5's decode_test.go and
// example_embedded_test.go, with Go's test names and tables.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Licensed under the Apache License, Version 2.0 (x/yaml/LICENSE).
//
// Go's interface{} is yaml::Value, Go's int is int (so that the type
// names in messages read as Go's), uint is uint64, and Go's anonymous
// structs are named structs here. Pointers to structs are
// std::shared_ptr. Go's type names in error messages are C++'s
// (yaml::detail::typeName). Go's reflect.DeepEqual is deepEqual below,
// which can't tell a nil slice from an empty one, nor
// map[string]interface{} from map[interface{}]interface{} inside a Value.
//
// Left out:
//  - unmarshalNullTests' case that passes a map by value (Go's
//    Unmarshal(data, m) with m a map): C++ passes a pointer, which is the
//    case before it.
//  - TestUnmarshalNaN checks the float64 as Go does; nothing left out.
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/strings.hpp>
#include <gopp/time.hpp>
#include <gopp/yaml.hpp>

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <meta>
#include <regex>
#include <string>
#include <vector>

using namespace gopp;

namespace {

using V = yaml::Value;
using VMap = yaml::Value::Mapping;
using VSeq = yaml::Value::Sequence;
using SMap = std::map<string, yaml::Value>;
// Go's type M map[string]interface{}.
using M = std::map<string, yaml::Value>;

template <typename T>
constexpr std::string_view typeName() {
    return yaml::detail::typeName<T>();
}

std::string repeat(std::string_view s, std::size_t n) {
    std::string r;
    r.reserve(s.size() * n);
    for (std::size_t i = 0; i < n; i++) r += s;
    return r;
}

// Go's reflect.DeepEqual for the types these tests decode into.
template <typename T>
bool deepEqual(const T& a, const T& b) {
    using namespace yaml::detail;
    if constexpr (std::is_same_v<T, time::Time>) {
        return a.Equal(b);
    } else if constexpr (std::is_same_v<T, yaml::Value> || std::is_same_v<T, string> || std::is_arithmetic_v<T> ||
                         std::is_enum_v<T> || std::is_same_v<T, error>) {
        return a == b;
    } else if constexpr (pointerLike<T>) {
        if (!a || !b) return !a && !b;
        return deepEqual(*a, *b);
    } else if constexpr (isMap<T>::value) {
        if (a.size() != b.size()) return false;
        for (const auto& [k, v] : a) {
            auto it = b.find(k);
            if (it == b.end() || !deepEqual(v, it->second)) return false;
        }
        return true;
    } else if constexpr (isVector<T>::value || isStdArray<T>::value || isSlice<T>::value) {
        if (a.size() != b.size()) return false;
        for (std::size_t i = 0; i < a.size(); i++)
            if (!deepEqual(a[i], b[i])) return false;
        return true;
    } else if constexpr (std::is_class_v<T>) {
        bool eq = true;
        template for (constexpr std::meta::info m : yaml::detail::fieldsOf<T>()) {
            if (eq && !deepEqual(a.[:m:], b.[:m:])) eq = false;
        }
        return eq;
    } else {
        static_assert(sizeof(T) == 0, "deepEqual: unsupported type");
    }
}

bool isTypeError(const error& err) { return dynamic_cast<const yaml::TypeError*>(err.get()) != nullptr; }

// ---------------------------------------------------------------------------
// The types of unmarshalTests.

std::map<int64, error> unmarshalerResult;

struct unmarshalerType {
    yaml::Value value;
    error UnmarshalYAML(yaml::Node* node) {
        if (error err = node->Decode(&value)) return err;
        if (value.IsInt()) {
            if (auto it = unmarshalerResult.find(value.AsInt()); it != unmarshalerResult.end()) return it->second;
        }
        return nullptr;
    }
};

struct unmarshalerPointer {
    [[=yaml::tag("_")]] std::shared_ptr<unmarshalerType> Field;
};

struct unmarshalerValue {
    [[=yaml::tag("_")]] unmarshalerType Field;
};

struct unmarshalerInlined {
    [[=yaml::tag("_")]] std::shared_ptr<unmarshalerType> Field;
    [[=yaml::tag(",inline")]] unmarshalerType Inlined;
};

struct unmarshalerInlinedTwice {
    [[=yaml::tag(",inline")]] unmarshalerInlined InlinedTwice;
};

struct obsoleteUnmarshalerType {
    yaml::Value value;
    error UnmarshalYAML(const yaml::UnmarshalFunc& unmarshal) {
        if (error err = unmarshal(&value)) return err;
        if (value.IsInt()) {
            if (auto it = unmarshalerResult.find(value.AsInt()); it != unmarshalerResult.end()) return it->second;
        }
        return nullptr;
    }
};

struct obsoleteUnmarshalerPointer {
    [[=yaml::tag("_")]] std::shared_ptr<obsoleteUnmarshalerType> Field;
};

struct obsoleteUnmarshalerValue {
    [[=yaml::tag("_")]] obsoleteUnmarshalerType Field;
};

struct inlineC {
    int C = 0;
};

struct inlineB {
    int B = 0;
    [[=yaml::tag(",inline")]] inlineC InlineC;
};

struct inlineD {
    [[=yaml::tag(",inline")]] std::shared_ptr<inlineC> C;
    int D = 0;
};

struct textUnmarshaler {
    string S;
    error UnmarshalText(std::span<const byte> s) {
        S = string(asStringView(s));
        return nullptr;
    }
};

struct emptyStruct {};
struct hello {
    string Hello;
};
struct structB {
    string B;
};
struct structAStruct {
    structB A;
};
struct structAPtr {
    std::shared_ptr<structB> A;
};
struct structAUnmarshaler {
    std::shared_ptr<unmarshalerType> A;
};
struct structAMap {
    std::map<string, string> A;
};
struct structAMapPtr {
    std::shared_ptr<std::map<string, string>> A;
};
struct structAInt {
    int A = 0;
};
struct structAFloat {
    double A = 0;
};
struct structAUint {
    uint64 A = 0;
};
struct structASlice {
    std::vector<int> A;
};
struct structAArray {
    std::array<int, 2> A{};
};
struct structBInt {
    int B = 0;
};
struct structBTagged {
    [[=yaml::tag("a")]] int B = 0;
};
struct structABool {
    bool A = false;
};
struct structABCD {
    int A = 0, B = 0, C = 0, D = 0;
};
struct structC {
    int C = 0;
};
struct structABStructs {
    structC A, B;
};
struct structBSlice {
    std::vector<int> B;
};
struct structIgnored {
    int A = 0;
    [[=yaml::tag("-")]] int B = 0;
};
struct structInlineB {
    int A = 0;
    [[=yaml::tag(",inline")]] inlineB C;
};
struct structInlineBPtr {
    int A = 0;
    [[=yaml::tag(",inline")]] std::shared_ptr<inlineB> C;
};
struct structInlineDPtr {
    int A = 0;
    [[=yaml::tag(",inline")]] std::shared_ptr<inlineD> C;
};
struct structInlineMap {
    int A = 0;
    [[=yaml::tag(",inline")]] std::map<string, int> C;
};
struct structBIface {
    yaml::Value B;
};

struct unmarshalTest {
    std::string data;
    // Decodes data (with Unmarshal, or a Decoder) and checks the result.
    std::function<void(const std::string& data, bool decoder)> check;
};

// A case of Go's table: data decoded into a new value of value's type must
// equal value.
template <typename T>
unmarshalTest U(std::string data, T value) {
    return {std::move(data), [value](const std::string& data, bool decoder) {
                T got{};
                error err;
                if (decoder) {
                    auto r = strings::NewReader(string(data));
                    auto dec = yaml::NewDecoder(*r);
                    err = dec.Decode(&got);
                } else {
                    err = yaml::Unmarshal(std::string_view(data), &got);
                }
                if (err && !isTypeError(err)) {
                    ADD_FAILURE() << (decoder ? "Decode" : "Unmarshal") << "() returned error: " << err;
                    return;
                }
                EXPECT_TRUE(deepEqual(got, value)) << (decoder ? "Decode" : "Unmarshal") << "() returned an unexpected value";
            }};
}

const int unmarshalIntTest = 123;

time::Time date(int y, int mo, int d, int h, int mi, int s, int ns) {
    return time::Date(y, time::Month(mo), d, h, mi, s, ns, time::UTC);
}

std::vector<unmarshalTest> unmarshalTests() {
    const double inf = std::numeric_limits<double>::infinity();
    return {
        U("", std::shared_ptr<emptyStruct>()),
        U("{}", std::make_shared<emptyStruct>()),
        U("v: hi", std::map<string, string>{{"v", "hi"}}),
        U("v: hi", SMap{{"v", "hi"}}),
        U("v: true", std::map<string, string>{{"v", "true"}}),
        U("v: true", SMap{{"v", true}}),
        U("v: 10", SMap{{"v", 10}}),
        U("v: 0b10", SMap{{"v", 2}}),
        U("v: 0xA", SMap{{"v", 10}}),
        U("v: 4294967296", std::map<string, int64>{{"v", 4294967296}}),
        U("v: 0.1", SMap{{"v", 0.1}}),
        U("v: .1", SMap{{"v", 0.1}}),
        U("v: .Inf", SMap{{"v", inf}}),
        U("v: -.Inf", SMap{{"v", -inf}}),
        U("v: -10", SMap{{"v", -10}}),
        U("v: -.1", SMap{{"v", -0.1}}),

        // Simple values.
        U("123", std::make_shared<int>(unmarshalIntTest)),

        // Floats from spec
        U("canonical: 6.8523e+5", SMap{{"canonical", 6.8523e+5}}),
        U("expo: 685.230_15e+03", SMap{{"expo", 685.23015e+03}}),
        U("fixed: 685_230.15", SMap{{"fixed", 685230.15}}),
        U("neginf: -.inf", SMap{{"neginf", -inf}}),
        U("fixed: 685_230.15", std::map<string, double>{{"fixed", 685230.15}}),
        //{"sexa: 190:20:30.15", map[string]interface{}{"sexa": 0}}, // Unsupported
        //{"notanum: .NaN", map[string]interface{}{"notanum": math.NaN()}}, // Equality of NaN fails.

        // Bools are per 1.2 spec.
        U("canonical: true", SMap{{"canonical", true}}),
        U("canonical: false", SMap{{"canonical", false}}),
        U("bool: True", SMap{{"bool", true}}),
        U("bool: False", SMap{{"bool", false}}),
        U("bool: TRUE", SMap{{"bool", true}}),
        U("bool: FALSE", SMap{{"bool", false}}),
        // For backwards compatibility with 1.1, decoding old strings into typed values still works.
        U("option: on", std::map<string, bool>{{"option", true}}),
        U("option: y", std::map<string, bool>{{"option", true}}),
        U("option: Off", std::map<string, bool>{{"option", false}}),
        U("option: No", std::map<string, bool>{{"option", false}}),
        U("option: other", std::map<string, bool>{}),
        // Ints from spec
        U("canonical: 685230", SMap{{"canonical", 685230}}),
        U("decimal: +685_230", SMap{{"decimal", 685230}}),
        U("octal: 02472256", SMap{{"octal", 685230}}),
        U("octal: -02472256", SMap{{"octal", -685230}}),
        U("octal: 0o2472256", SMap{{"octal", 685230}}),
        U("octal: -0o2472256", SMap{{"octal", -685230}}),
        U("hexa: 0x_0A_74_AE", SMap{{"hexa", 685230}}),
        U("bin: 0b1010_0111_0100_1010_1110", SMap{{"bin", 685230}}),
        U("bin: -0b101010", SMap{{"bin", -42}}),
        U("bin: -0b1000000000000000000000000000000000000000000000000000000000000000",
          SMap{{"bin", std::numeric_limits<int64>::min()}}),
        U("decimal: +685_230", std::map<string, int>{{"decimal", 685230}}),

        //{"sexa: 190:20:30", map[string]interface{}{"sexa": 0}}, // Unsupported

        // Nulls from spec
        U("empty:", SMap{{"empty", nullptr}}),
        U("canonical: ~", SMap{{"canonical", nullptr}}),
        U("english: null", SMap{{"english", nullptr}}),
        U("~: null key", std::map<V, string, V::keyLess>{{nullptr, "null key"}}),
        U("empty:", std::map<string, std::shared_ptr<bool>>{{"empty", nullptr}}),

        // Flow sequence
        U("seq: [A,B]", SMap{{"seq", VSeq{"A", "B"}}}),
        U("seq: [A,B,C,]", std::map<string, std::vector<string>>{{"seq", {"A", "B", "C"}}}),
        U("seq: [A,1,C]", std::map<string, std::vector<string>>{{"seq", {"A", "1", "C"}}}),
        U("seq: [A,1,C]", std::map<string, std::vector<int>>{{"seq", {1}}}),
        U("seq: [A,1,C]", SMap{{"seq", VSeq{"A", 1, "C"}}}),
        // Block sequence
        U("seq:\n - A\n - B", SMap{{"seq", VSeq{"A", "B"}}}),
        U("seq:\n - A\n - B\n - C", std::map<string, std::vector<string>>{{"seq", {"A", "B", "C"}}}),
        U("seq:\n - A\n - 1\n - C", std::map<string, std::vector<string>>{{"seq", {"A", "1", "C"}}}),
        U("seq:\n - A\n - 1\n - C", std::map<string, std::vector<int>>{{"seq", {1}}}),
        U("seq:\n - A\n - 1\n - C", SMap{{"seq", VSeq{"A", 1, "C"}}}),

        // Literal block scalar
        U("scalar: | # Comment\n\n literal\n\n \ttext\n\n", std::map<string, string>{{"scalar", "\nliteral\n\n\ttext\n"}}),

        // Folded block scalar
        U("scalar: > # Comment\n\n folded\n line\n \n next\n line\n  * one\n  * two\n\n last\n line\n\n",
          std::map<string, string>{{"scalar", "\nfolded line\nnext line\n * one\n * two\n\nlast line\n"}}),

        // Map inside interface with no type hints.
        U("a: {b: c}", VMap{{"a", VMap{{"b", "c"}}}}),
        // Non-string map inside interface with no type hints.
        U("a: {b: c, 1: d}", VMap{{"a", VMap{{"b", "c"}, {1, "d"}}}}),

        // Structs and type conversions.
        U("hello: world", std::make_shared<hello>(hello{"world"})),
        U("a: {b: c}", std::make_shared<structAStruct>(structAStruct{{"c"}})),
        U("a: {b: c}", std::make_shared<structAPtr>(structAPtr{std::make_shared<structB>(structB{"c"})})),
        U("a: 'null'",
          std::make_shared<structAUnmarshaler>(structAUnmarshaler{std::make_shared<unmarshalerType>(unmarshalerType{"null"})})),
        U("a: {b: c}", std::make_shared<structAMap>(structAMap{{{"b", "c"}}})),
        U("a: {b: c}", std::make_shared<structAMapPtr>(
                           structAMapPtr{std::make_shared<std::map<string, string>>(std::map<string, string>{{"b", "c"}})})),
        U("a:", std::make_shared<structAMap>()),
        U("a: 1", std::make_shared<structAInt>(structAInt{1})),
        U("a: 1", std::make_shared<structAFloat>(structAFloat{1})),
        U("a: 1.0", std::make_shared<structAInt>(structAInt{1})),
        U("a: 1.0", std::make_shared<structAUint>(structAUint{1})),
        U("a: [1, 2]", std::make_shared<structASlice>(structASlice{{1, 2}})),
        U("a: [1, 2]", std::make_shared<structAArray>(structAArray{{1, 2}})),
        U("a: 1", std::make_shared<structBInt>(structBInt{0})),
        U("a: 1", std::make_shared<structBTagged>(structBTagged{1})),
        // Some limited backwards compatibility with the 1.1 spec.
        U("a: YES", std::make_shared<structABool>(structABool{true})),

        // Some cross type conversions
        U("v: 42", std::map<string, uint64>{{"v", 42}}),
        U("v: -42", std::map<string, uint64>{}),
        U("v: 4294967296", std::map<string, uint64>{{"v", 4294967296}}),
        U("v: -4294967296", std::map<string, uint64>{}),

        // int
        U("int_max: 2147483647", std::map<string, int>{{"int_max", std::numeric_limits<int32>::max()}}),
        U("int_min: -2147483648", std::map<string, int>{{"int_min", std::numeric_limits<int32>::min()}}),
        U("int_overflow: 9223372036854775808",  // math.MaxInt64 + 1
          std::map<string, int>{}),

        // int64
        U("int64_max: 9223372036854775807", std::map<string, int64>{{"int64_max", std::numeric_limits<int64>::max()}}),
        U("int64_max_base2: 0b111111111111111111111111111111111111111111111111111111111111111",
          std::map<string, int64>{{"int64_max_base2", std::numeric_limits<int64>::max()}}),
        U("int64_min: -9223372036854775808", std::map<string, int64>{{"int64_min", std::numeric_limits<int64>::min()}}),
        U("int64_neg_base2: -0b111111111111111111111111111111111111111111111111111111111111111",
          std::map<string, int64>{{"int64_neg_base2", -std::numeric_limits<int64>::max()}}),
        U("int64_overflow: 9223372036854775808",  // math.MaxInt64 + 1
          std::map<string, int64>{}),

        // uint
        U("uint_min: 0", std::map<string, uint64>{{"uint_min", 0}}),
        U("uint_max: 4294967295", std::map<string, uint64>{{"uint_max", std::numeric_limits<uint32>::max()}}),
        U("uint_underflow: -1", std::map<string, uint64>{}),

        // uint64
        U("uint64_min: 0", std::map<string, uint64>{{"uint64_min", 0}}),
        U("uint64_max: 18446744073709551615", std::map<string, uint64>{{"uint64_max", std::numeric_limits<uint64>::max()}}),
        U("uint64_max_base2: 0b1111111111111111111111111111111111111111111111111111111111111111",
          std::map<string, uint64>{{"uint64_max_base2", std::numeric_limits<uint64>::max()}}),
        U("uint64_maxint64: 9223372036854775807",
          std::map<string, uint64>{{"uint64_maxint64", uint64(std::numeric_limits<int64>::max())}}),
        U("uint64_underflow: -1", std::map<string, uint64>{}),

        // float32
        U("float32_max: 3.40282346638528859811704183484516925440e+38",
          std::map<string, float>{{"float32_max", std::numeric_limits<float>::max()}}),
        U("float32_nonzero: 1.401298464324817070923729583289916131280e-45",
          std::map<string, float>{{"float32_nonzero", std::numeric_limits<float>::denorm_min()}}),
        U("float32_maxuint64: 18446744073709551615",
          std::map<string, float>{{"float32_maxuint64", float(18446744073709551615.0)}}),
        U("float32_maxuint64+1: 18446744073709551616",
          std::map<string, float>{{"float32_maxuint64+1", float(18446744073709551616.0)}}),

        // float64
        U("float64_max: 1.797693134862315708145274237317043567981e+308",
          std::map<string, double>{{"float64_max", std::numeric_limits<double>::max()}}),
        U("float64_nonzero: 4.940656458412465441765687928682213723651e-324",
          std::map<string, double>{{"float64_nonzero", std::numeric_limits<double>::denorm_min()}}),
        U("float64_maxuint64: 18446744073709551615",
          std::map<string, double>{{"float64_maxuint64", double(std::numeric_limits<uint64>::max())}}),
        U("float64_maxuint64+1: 18446744073709551616",
          std::map<string, double>{{"float64_maxuint64+1", 18446744073709551616.0}}),

        // Overflow cases.
        U("v: 4294967297", std::map<string, int32>{}),
        U("v: 128", std::map<string, int8>{}),

        // Quoted values.
        U("'1': '\"2\"'", VMap{{"1", "\"2\""}}),
        U("v:\n- A\n- 'B\n\n  C'\n", std::map<string, std::vector<string>>{{"v", {"A", "B\nC"}}}),

        // Explicit tags.
        U("v: !!float '1.1'", SMap{{"v", 1.1}}),
        U("v: !!float 0", SMap{{"v", 0.0}}),
        U("v: !!float -1", SMap{{"v", -1.0}}),
        U("v: !!null ''", SMap{{"v", nullptr}}),
        U("%TAG !y! tag:yaml.org,2002:\n---\nv: !y!int '1'", SMap{{"v", 1}}),

        // Non-specific tag (Issue #75)
        U("v: ! test", SMap{{"v", "test"}}),

        // Anchors and aliases.
        U("a: &x 1\nb: &y 2\nc: *x\nd: *y\n", std::make_shared<structABCD>(structABCD{1, 2, 1, 2})),
        U("a: &a {c: 1}\nb: *a", std::make_shared<structABStructs>(structABStructs{{1}, {1}})),
        U("a: &a [1, 2]\nb: *a", std::make_shared<structBSlice>(structBSlice{{1, 2}})),

        // Bug #1133337
        U("foo: ''", std::map<string, std::shared_ptr<string>>{{"foo", std::make_shared<string>()}}),
        U("foo: null", std::map<string, std::shared_ptr<string>>{{"foo", nullptr}}),
        U("foo: null", std::map<string, string>{{"foo", ""}}),
        U("foo: null", SMap{{"foo", nullptr}}),

        // Support for ~
        U("foo: ~", std::map<string, std::shared_ptr<string>>{{"foo", nullptr}}),
        U("foo: ~", std::map<string, string>{{"foo", ""}}),
        U("foo: ~", SMap{{"foo", nullptr}}),

        // Ignored field
        U("a: 1\nb: 2\n", std::make_shared<structIgnored>(structIgnored{1, 0})),

        // Bug #1191981
        U(std::string("") + "%YAML 1.1\n" + "--- !!str\n" + R"("Generic line break (no glyph)\n\)" + "\n" +
              R"( Generic line break (glyphed)\n\)" + "\n" + R"( Line separator\u2028\)" + "\n" +
              R"( Paragraph separator\u2029")" + "\n",
          string(std::string("") + "Generic line break (no glyph)\n" + "Generic line break (glyphed)\n" +
                 "Line separator\u2028Paragraph separator\u2029")),

        // Struct inlining
        U("a: 1\nb: 2\nc: 3\n", std::make_shared<structInlineB>(structInlineB{1, inlineB{2, inlineC{3}}})),

        // Struct inlining as a pointer.
        U("a: 1\nb: 2\nc: 3\n",
          std::make_shared<structInlineBPtr>(structInlineBPtr{1, std::make_shared<inlineB>(inlineB{2, inlineC{3}})})),
        U("a: 1\n", std::make_shared<structInlineBPtr>(structInlineBPtr{1, nullptr})),
        U("a: 1\nc: 3\nd: 4\n", std::make_shared<structInlineDPtr>(structInlineDPtr{
                                    1, std::make_shared<inlineD>(inlineD{std::make_shared<inlineC>(inlineC{3}), 4})})),

        // Map inlining
        U("a: 1\nb: 2\nc: 3\n", std::make_shared<structInlineMap>(structInlineMap{1, {{"b", 2}, {"c", 3}}})),

        // bug 1243827
        U("a: -b_c", SMap{{"a", "-b_c"}}),
        U("a: +b_c", SMap{{"a", "+b_c"}}),
        U("a: 50cent_of_dollar", SMap{{"a", "50cent_of_dollar"}}),

        // issue #295 (allow scalars with colons in flow mappings and sequences)
        U("a: {b: https://github.com/go-yaml/yaml}", SMap{{"a", VMap{{"b", "https://github.com/go-yaml/yaml"}}}}),
        U("a: [https://github.com/go-yaml/yaml]", SMap{{"a", VSeq{"https://github.com/go-yaml/yaml"}}}),

        // Duration
        U("a: 3s", std::map<string, time::Duration>{{"a", time::Duration(3 * 1000000000LL)}}),

        // Issue #24.
        U("a: <foo>", std::map<string, string>{{"a", "<foo>"}}),

        // Base 60 floats are obsolete and unsupported.
        U("a: 1:1\n", std::map<string, string>{{"a", "1:1"}}),

        // Binary data.
        U("a: !!binary gIGC\n", std::map<string, string>{{"a", "\x80\x81\x82"}}),
        U("a: !!binary |\n  " + repeat("kJCQ", 17) + "kJ\n  CQ\n", std::map<string, string>{{"a", string(repeat("\x90", 54))}}),
        U("a: !!binary |\n  " + repeat("A", 70) + "\n  ==\n",
          std::map<string, string>{{"a", string(std::string(52, '\0'))}}),

        // Issue #39.
        U("a:\n b:\n  c: d\n", std::map<string, structBIface>{{"a", {VMap{{"c", "d"}}}}}),

        // Custom map type.
        U("a: {b: c}", M{{"a", VMap{{"b", "c"}}}}),

        // Support encoding.TextUnmarshaler.
        U("a: 1.2.3.4\n", std::map<string, textUnmarshaler>{{"a", textUnmarshaler{"1.2.3.4"}}}),
        U("a: 2015-02-24T18:19:39Z\n", std::map<string, textUnmarshaler>{{"a", textUnmarshaler{"2015-02-24T18:19:39Z"}}}),

        // Timestamps
        // Date only.
        U("a: 2015-01-01\n", std::map<string, time::Time>{{"a", date(2015, 1, 1, 0, 0, 0, 0)}}),
        // RFC3339
        U("a: 2015-02-24T18:19:39.12Z\n", std::map<string, time::Time>{{"a", date(2015, 2, 24, 18, 19, 39, 120000000)}}),
        // RFC3339 with short dates.
        U("a: 2015-2-3T3:4:5Z", std::map<string, time::Time>{{"a", date(2015, 2, 3, 3, 4, 5, 0)}}),
        // ISO8601 lower case t
        U("a: 2015-02-24t18:19:39Z\n", std::map<string, time::Time>{{"a", date(2015, 2, 24, 18, 19, 39, 0)}}),
        // space separate, no time zone
        U("a: 2015-02-24 18:19:39\n", std::map<string, time::Time>{{"a", date(2015, 2, 24, 18, 19, 39, 0)}}),
        // Some cases not currently handled (commented out in Go too):
        // space separated with time zone, and arbitrary whitespace between
        // fields.
        // explicit string tag
        U("a: !!str 2015-01-01", SMap{{"a", "2015-01-01"}}),
        // explicit timestamp tag on quoted string
        U("a: !!timestamp \"2015-01-01\"", std::map<string, time::Time>{{"a", date(2015, 1, 1, 0, 0, 0, 0)}}),
        // explicit timestamp tag on unquoted string
        U("a: !!timestamp 2015-01-01", std::map<string, time::Time>{{"a", date(2015, 1, 1, 0, 0, 0, 0)}}),
        // quoted string that's a valid timestamp
        U("a: \"2015-01-01\"", SMap{{"a", "2015-01-01"}}),
        // explicit timestamp tag into interface.
        U("a: !!timestamp \"2015-01-01\"", SMap{{"a", date(2015, 1, 1, 0, 0, 0, 0)}}),
        // implicit timestamp tag into interface.
        U("a: 2015-01-01", SMap{{"a", date(2015, 1, 1, 0, 0, 0, 0)}}),

        // Encode empty lists as zero-length slices.
        U("a: []", std::make_shared<structASlice>(structASlice{{}})),

        // UTF-16-LE
        U(std::string("\xff\xfe\xf1\x00o\x00\xf1\x00o\x00:\x00 \x00v\x00"
                      "e\x00r\x00y\x00 \x00y\x00"
                      "e\x00s\x00\n\x00",
                      30),
          M{{"ñoño", "very yes"}}),
        // UTF-16-LE with surrogate.
        U(std::string("\xff\xfe\xf1\x00o\x00\xf1\x00o\x00:\x00 \x00v\x00"
                      "e\x00r\x00y\x00 \x00y\x00"
                      "e\x00s\x00 \x00=\xd8\xd4\xdf\n\x00",
                      36),
          M{{"ñoño", "very yes \U0001F7D4"}}),

        // UTF-16-BE
        U(std::string("\xfe\xff\x00\xf1\x00o\x00\xf1\x00o\x00:\x00 \x00v\x00"
                      "e\x00r\x00y\x00 \x00y\x00"
                      "e\x00s\x00\n",
                      30),
          M{{"ñoño", "very yes"}}),
        // UTF-16-BE with surrogate.
        U(std::string("\xfe\xff\x00\xf1\x00o\x00\xf1\x00o\x00:\x00 \x00v\x00"
                      "e\x00r\x00y\x00 \x00y\x00"
                      "e\x00s\x00 \xd8=\xdf\xd4\x00\n",
                      36),
          M{{"ñoño", "very yes \U0001F7D4"}}),

        // This *is* in fact a float number, per the spec. #171 was a mistake.
        U("a: 123456e1\n", M{{"a", 123456e1}}),
        U("a: 123456E1\n", M{{"a", 123456e1}}),
        // yaml-test-suite 3GZX: Spec Example 7.1. Alias Nodes
        U("First occurrence: &anchor Foo\nSecond occurrence: *anchor\nOverride anchor: &anchor Bar\nReuse anchor: *anchor\n",
          SMap{
              {"First occurrence", "Foo"},
              {"Second occurrence", "Foo"},
              {"Override anchor", "Bar"},
              {"Reuse anchor", "Bar"},
          }),
        // Single document with garbage following it.
        U("---\nhello\n...\n}not yaml", string("hello")),

        // Comment scan exhausting the input buffer (issue #469).
        U("true\n#" + repeat(" ", 512 * 3), string("true")),
        U("true #" + repeat(" ", 512 * 3), string("true")),

        // CRLF
        U("a: b\r\nc:\r\n- d\r\n- e\r\n", SMap{
                                               {"a", "b"},
                                               {"c", VSeq{"d", "e"}},
                                           }),
    };
}

std::string quoted(const std::string& s) { return std::string(strconv::Quote(s).view()); }

}  // namespace

TEST(GoYaml, Unmarshal) {
    auto tests = unmarshalTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        SCOPED_TRACE("test " + std::to_string(i) + ": " + quoted(tests[i].data));
        tests[i].check(tests[i].data, false);
    }
}

TEST(GoYaml, UnmarshalFullTimestamp) {
    // Full timestamp in same format as encoded. This is confirmed to be
    // properly decoded by Python as a timestamp as well.
    std::string str = "2015-02-24T18:19:39.123456789-03:00";
    yaml::Value tm;
    error err = yaml::Unmarshal(str, &tm);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    ASSERT_TRUE(tm.IsTime());
    time::Time expectedTime = time::Date(2015, time::Month(2), 24, 18, 19, 39, 123456789, tm.AsTime().Location());
    EXPECT_TRUE(tm.AsTime().Equal(expectedTime));
    EXPECT_EQ(tm.AsTime().Location(), expectedTime.Location());
    EXPECT_TRUE(tm.AsTime().In(time::UTC).Equal(time::Date(2015, time::Month(2), 24, 21, 19, 39, 123456789, time::UTC)));
}

TEST(GoYaml, DecoderSingleDocument) {
    // Test that Decoder.Decode works as expected on
    // all the unmarshal tests.
    auto tests = unmarshalTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        if (tests[i].data.empty()) {
            // Behaviour differs when there's no YAML.
            continue;
        }
        SCOPED_TRACE("test " + std::to_string(i) + ": " + quoted(tests[i].data));
        tests[i].check(tests[i].data, true);
    }
}

namespace {

struct decoderTest {
    std::string data;
    std::vector<yaml::Value> values;
};

const decoderTest decoderTests[] = {
    {"", {}},
    {"a: b", {VMap{{"a", "b"}}}},
    {"---\na: b\n...\n", {VMap{{"a", "b"}}}},
    {"---\n'hello'\n...\n---\ngoodbye\n...\n", {"hello", "goodbye"}},
};

}  // namespace

TEST(GoYaml, Decoder) {
    for (std::size_t i = 0; i < std::size(decoderTests); i++) {
        const auto& item = decoderTests[i];
        SCOPED_TRACE("test " + std::to_string(i) + ": " + quoted(item.data));
        std::vector<yaml::Value> values;
        auto r = strings::NewReader(string(item.data));
        auto dec = yaml::NewDecoder(*r);
        bool failed = false;
        for (;;) {
            yaml::Value value;
            error err = dec.Decode(&value);
            if (err == io::EOF_) break;
            if (err) {
                ADD_FAILURE() << "Decode() returned error: " << err;
                failed = true;
                break;
            }
            values.push_back(value);
        }
        if (!failed) {
            EXPECT_TRUE(deepEqual(values, item.values));
        }
    }
}

namespace {

struct errReader : io::Reader {
    std::pair<isize, error> Read(std::span<byte>) override { return {0, errors::New("some read error")}; }
};

}  // namespace

TEST(GoYaml, DecoderReadError) {
    errReader r;
    emptyStruct v;
    error err = yaml::NewDecoder(r).Decode(&v);
    ASSERT_TRUE(err);
    EXPECT_NE(err.Error().view().find("yaml: input error: some read error"), std::string_view::npos) << err;
}

TEST(GoYaml, UnmarshalNaN) {
    SMap value;
    error err = yaml::Unmarshal("notanum: .NaN", &value);
    ASSERT_FALSE(err) << err;
    ASSERT_TRUE(value["notanum"].IsFloat());
    EXPECT_TRUE(std::isnan(value["notanum"].AsFloat()));
}

TEST(GoYaml, UnmarshalDurationInt) {
    // Don't accept plain ints as durations as it's unclear (issue #200).
    time::Duration d;
    error err = yaml::Unmarshal("123", &d);
    std::string want = "line 1: cannot unmarshal !!int `123` into " + std::string(typeName<time::Duration>());
    ASSERT_TRUE(err);
    EXPECT_NE(err.Error().view().find(want), std::string_view::npos) << err;
}

namespace {

struct errorTest {
    std::string data, error;
};

std::vector<errorTest> unmarshalErrorTests() {
    return {
        {"v: !!float 'error'", "yaml: cannot decode !!str `error` as a !!float"},
        {"v: [A,", "yaml: line 1: did not find expected node content"},
        {"v:\n- [A,", "yaml: line 2: did not find expected node content"},
        {"a:\n- b: *,", "yaml: line 2: did not find expected alphabetic or numeric character"},
        {"a: *b\n", "yaml: unknown anchor 'b' referenced"},
        {"a: &a\n  b: *a\n", "yaml: anchor 'a' value contains itself"},
        {"value: -", "yaml: block sequence entries are not allowed in this context"},
        {"a: !!binary ==", "yaml: !!binary value contains invalid base64 data"},
        {"{[.]}", R"(yaml: invalid map key: \[\]interface \{\}\{"\."\})"},
        {"{{.}}", R"(yaml: invalid map key: map\[string]interface \{\}\{".":interface \{\}\(nil\)\})"},
        {"b: *a\na: &a {c: 1}", "yaml: unknown anchor 'a' referenced"},
        {"%TAG !%79! tag:yaml.org,2002:\n---\nv: !%79!int '1'", "yaml: did not find expected whitespace"},
        {"a:\n  1:\nb\n  2:", ".*could not find expected ':'"},
        {"a: 1\nb: 2\nc 2\nd: 3\n", "^yaml: line 3: could not find expected ':'$"},
        {"#\n-\n{", "yaml: line 3: could not find expected ':'"},    // Issue #665
        {"0: [:!00 \xef", "yaml: incomplete UTF-8 octet sequence"},  // Issue #666
        {
            "a: &a [00,00,00,00,00,00,00,00,00]\n"
            "b: &b [*a,*a,*a,*a,*a,*a,*a,*a,*a]\n"
            "c: &c [*b,*b,*b,*b,*b,*b,*b,*b,*b]\n"
            "d: &d [*c,*c,*c,*c,*c,*c,*c,*c,*c]\n"
            "e: &e [*d,*d,*d,*d,*d,*d,*d,*d,*d]\n"
            "f: &f [*e,*e,*e,*e,*e,*e,*e,*e,*e]\n"
            "g: &g [*f,*f,*f,*f,*f,*f,*f,*f,*f]\n"
            "h: &h [*g,*g,*g,*g,*g,*g,*g,*g,*g]\n"
            "i: &i [*h,*h,*h,*h,*h,*h,*h,*h,*h]\n",
            "yaml: document contains excessive aliasing",
        },
    };
}

}  // namespace

TEST(GoYaml, UnmarshalErrors) {
    auto tests = unmarshalErrorTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        SCOPED_TRACE("test " + std::to_string(i) + ": " + quoted(item.data));
        yaml::Value value;
        error err = yaml::Unmarshal(item.data, &value);
        if (!err) {
            ADD_FAILURE() << "Unmarshal() expected error, got none. Partial unmarshal: " << value.String();
            continue;
        }
        std::string msg(err.Error().view());
        EXPECT_TRUE(std::regex_search(msg, std::regex(item.error)))
            << "Unmarshal() returned error " << quoted(msg) << ", want match for " << quoted(item.error);
    }
}

TEST(GoYaml, DecoderErrors) {
    auto tests = unmarshalErrorTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        SCOPED_TRACE("test " + std::to_string(i) + ": " + quoted(item.data));
        yaml::Value value;
        auto r = strings::NewReader(string(item.data));
        error err = yaml::NewDecoder(*r).Decode(&value);
        if (!err) {
            ADD_FAILURE() << "Decode() expected error, got none. Partial unmarshal: " << value.String();
            continue;
        }
        std::string msg(err.Error().view());
        EXPECT_TRUE(std::regex_search(msg, std::regex(item.error)))
            << "Decode() returned error " << quoted(msg) << ", want match for " << quoted(item.error);
    }
}

namespace {

struct unmarshalerTest {
    std::string data, tag;
    yaml::Value value;
};

const unmarshalerTest unmarshalerTests[] = {
    {"_: {hi: there}", "!!map", VMap{{"hi", "there"}}},
    {"_: [1,A]", "!!seq", VSeq{1, "A"}},
    {"_: 10", "!!int", 10},
    {"_: null", "!!null", nullptr},
    {"_: BAR!", "!!str", "BAR!"},
    {"_: \"BAR!\"", "!!str", "BAR!"},
    {"_: !!foo 'BAR!'", "!!foo", "BAR!"},
    {"_: \"\"", "!!str", ""},
};

}  // namespace

TEST(GoYaml, UnmarshalerPointerField) {
    for (const auto& item : unmarshalerTests) {
        SCOPED_TRACE(item.data);
        unmarshalerPointer obj;
        error err = yaml::Unmarshal(item.data, &obj);
        ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
        if (item.value.IsNull()) {
            EXPECT_FALSE(obj.Field) << "Unmarshal() returned non-nil, want nil";
        } else {
            ASSERT_TRUE(obj.Field) << "Unmarshal() returned nil, want non-nil. Value: " << item.value.String();
            EXPECT_TRUE(obj.Field->value == item.value) << obj.Field->value.String() << " != " << item.value.String();
        }
    }
    for (const auto& item : unmarshalerTests) {
        SCOPED_TRACE(item.data);
        obsoleteUnmarshalerPointer obj;
        error err = yaml::Unmarshal(item.data, &obj);
        ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
        if (item.value.IsNull()) {
            EXPECT_FALSE(obj.Field) << "Unmarshal() returned non-nil, want nil";
        } else {
            ASSERT_TRUE(obj.Field) << "Unmarshal() returned nil, want non-nil. Value: " << item.value.String();
            EXPECT_TRUE(obj.Field->value == item.value) << obj.Field->value.String() << " != " << item.value.String();
        }
    }
}

TEST(GoYaml, UnmarshalerValueField) {
    for (const auto& item : unmarshalerTests) {
        SCOPED_TRACE(item.data);
        obsoleteUnmarshalerValue obj;
        error err = yaml::Unmarshal(item.data, &obj);
        ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
        EXPECT_TRUE(obj.Field.value == item.value) << obj.Field.value.String() << " != " << item.value.String();
    }
}

TEST(GoYaml, UnmarshalerInlinedField) {
    unmarshalerInlined obj;
    error err = yaml::Unmarshal("_: a\ninlined: b\n", &obj);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    ASSERT_TRUE(obj.Field);
    EXPECT_TRUE(obj.Field->value == V("a"));
    EXPECT_TRUE(obj.Inlined.value == V(VMap{{"_", "a"}, {"inlined", "b"}})) << obj.Inlined.value.String();

    unmarshalerInlinedTwice twc;
    err = yaml::Unmarshal("_: a\ninlined: b\n", &twc);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    ASSERT_TRUE(twc.InlinedTwice.Field);
    EXPECT_TRUE(twc.InlinedTwice.Field->value == V("a"));
    EXPECT_TRUE(twc.InlinedTwice.Inlined.value == V(VMap{{"_", "a"}, {"inlined", "b"}}))
        << twc.InlinedTwice.Inlined.value.String();
}

TEST(GoYaml, UnmarshalerWholeDocument) {
    obsoleteUnmarshalerType obj;
    error err = yaml::Unmarshal(unmarshalerTests[0].data, &obj);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    ASSERT_TRUE(obj.value.IsMapping()) << "obj.value is not a map. Value: " << obj.value.String();
    EXPECT_TRUE(obj.value["_"] == unmarshalerTests[0].value) << obj.value["_"].String();
}

namespace {

// Restores unmarshalerResult at the end of a test, as Go's defer does.
struct unmarshalerResults {
    unmarshalerResults() {
        unmarshalerResult[2] = make_ptr<yaml::TypeError>(std::vector<string>{"foo"});
        unmarshalerResult[4] = make_ptr<yaml::TypeError>(std::vector<string>{"bar"});
    }
    ~unmarshalerResults() {
        unmarshalerResult.erase(2);
        unmarshalerResult.erase(4);
    }
};

template <typename P>
P get(const std::map<string, P>& m, std::string_view k) {
    auto it = m.find(string(k));
    return it == m.end() ? P() : it->second;
}

// Go's anonymous struct of the test, at namespace scope: GCC mixes up
// local classes of different instantiations of a function template.
template <typename U>
struct beforeMAfter {
    int Before = 0;
    int After = 0;
    std::map<string, std::shared_ptr<U>> M;
};

template <typename U>
void checkUnmarshalerTypeError() {
    unmarshalerResults results;
    beforeMAfter<U> v;
    std::string data = "{before: A, m: {abc: 1, def: 2, ghi: 3, jkl: 4}, after: B}";
    error err = yaml::Unmarshal(data, &v);
    std::string expectedError = std::string("") + "yaml: unmarshal errors:\n" + "  line 1: cannot unmarshal !!str `A` into int\n" +
                                "  foo\n" + "  bar\n" + "  line 1: cannot unmarshal !!str `B` into int";
    ASSERT_TRUE(err) << "Unmarshal() expected error, got none.";
    EXPECT_NE(err.Error().view().find(expectedError), std::string_view::npos)
        << "Unmarshal() returned error " << quoted(std::string(err.Error().view())) << ", want match for " << quoted(expectedError);
    ASSERT_TRUE(get(v.M, "abc")) << "v.M[\"abc\"] is nil, want non-nil";
    EXPECT_FALSE(get(v.M, "def")) << "v.M[\"def\"] is not nil, want nil";
    ASSERT_TRUE(get(v.M, "ghi")) << "v.M[\"ghi\"] is nil, want non-nil";
    EXPECT_FALSE(get(v.M, "jkl")) << "v.M[\"jkl\"] is not nil, want nil";

    EXPECT_TRUE(get(v.M, "abc")->value == V(1));
    EXPECT_TRUE(get(v.M, "ghi")->value == V(3));
}

}  // namespace

TEST(GoYaml, UnmarshalerTypeError) { checkUnmarshalerTypeError<unmarshalerType>(); }

TEST(GoYaml, ObsoleteUnmarshalerTypeError) { checkUnmarshalerTypeError<obsoleteUnmarshalerType>(); }

namespace {

struct proxyTypeError {
    error UnmarshalYAML(yaml::Node* node) {
        string s;
        int32 a = 0;
        int64 b = 0;
        if (error err = node->Decode(&s)) panic(err.Error().view());
        if (s == "a") {
            if (!node->Decode(&b)) panic("should have failed");
            return node->Decode(&a);
        }
        if (!node->Decode(&a)) panic("should have failed");
        return node->Decode(&b);
    }
};

struct obsoleteProxyTypeError {
    error UnmarshalYAML(const yaml::UnmarshalFunc& unmarshal) {
        string s;
        int32 a = 0;
        int64 b = 0;
        if (error err = unmarshal(&s)) panic(err.Error().view());
        if (s == "a") {
            if (!unmarshal(&b)) panic("should have failed");
            return unmarshal(&a);
        }
        if (!unmarshal(&a)) panic("should have failed");
        return unmarshal(&b);
    }
};

template <typename P>
void checkTypeErrorProxying() {
    beforeMAfter<P> v;
    std::string data = "{before: A, m: {abc: a, def: b}, after: B}";
    error err = yaml::Unmarshal(data, &v);
    std::string expectedError = std::string("") + "yaml: unmarshal errors:\n" + "  line 1: cannot unmarshal !!str `A` into int\n" +
                                "  line 1: cannot unmarshal !!str `a` into " + std::string(typeName<int32>()) + "\n" +
                                "  line 1: cannot unmarshal !!str `b` into " + std::string(typeName<int64>()) + "\n" +
                                "  line 1: cannot unmarshal !!str `B` into int";
    ASSERT_TRUE(err) << "Unmarshal() expected error, got none.";
    EXPECT_NE(err.Error().view().find(expectedError), std::string_view::npos)
        << "Unmarshal() returned error " << quoted(std::string(err.Error().view())) << ", want match for " << quoted(expectedError);
}

}  // namespace

TEST(GoYaml, UnmarshalerTypeErrorProxying) { checkTypeErrorProxying<proxyTypeError>(); }

TEST(GoYaml, ObsoleteUnmarshalerTypeErrorProxying) { checkTypeErrorProxying<obsoleteProxyTypeError>(); }

namespace {

const error failingErr = errors::New("failingErr");

struct failingUnmarshaler {
    error UnmarshalYAML(yaml::Node*) { return failingErr; }
};

struct obsoleteFailingUnmarshaler {
    error UnmarshalYAML(const yaml::UnmarshalFunc&) { return failingErr; }
};

}  // namespace

TEST(GoYaml, UnmarshalerError) {
    failingUnmarshaler v;
    error err = yaml::Unmarshal("a: b", &v);
    EXPECT_TRUE(err == failingErr) << "Unmarshal() returned " << err << ", want " << failingErr;
}

TEST(GoYaml, ObsoleteUnmarshalerError) {
    obsoleteFailingUnmarshaler v;
    error err = yaml::Unmarshal("a: b", &v);
    EXPECT_TRUE(err == failingErr) << "Unmarshal() returned " << err << ", want " << failingErr;
}

namespace {

// Go's type sliceUnmarshaler []int.
struct sliceUnmarshaler : std::vector<int> {
    error UnmarshalYAML(yaml::Node* node) {
        std::vector<int> slice;
        error err = node->Decode(&slice);
        if (!err) {
            static_cast<std::vector<int>&>(*this) = slice;
            return nullptr;
        }

        int intVal = 0;
        err = node->Decode(&intVal);
        if (!err) {
            static_cast<std::vector<int>&>(*this) = {intVal};
            return nullptr;
        }

        return err;
    }
};

// Go's type obsoleteSliceUnmarshaler []int.
struct obsoleteSliceUnmarshaler : std::vector<int> {
    error UnmarshalYAML(const yaml::UnmarshalFunc& unmarshal) {
        std::vector<int> slice;
        error err = unmarshal(&slice);
        if (!err) {
            static_cast<std::vector<int>&>(*this) = slice;
            return nullptr;
        }

        int intVal = 0;
        err = unmarshal(&intVal);
        if (!err) {
            static_cast<std::vector<int>&>(*this) = {intVal};
            return nullptr;
        }

        return err;
    }
};

}  // namespace

TEST(GoYaml, UnmarshalerRetry) {
    sliceUnmarshaler su;
    error err = yaml::Unmarshal("[1, 2, 3]", &su);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_EQ(static_cast<std::vector<int>&>(su), (std::vector<int>{1, 2, 3}));

    err = yaml::Unmarshal("1", &su);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_EQ(static_cast<std::vector<int>&>(su), (std::vector<int>{1}));
}

TEST(GoYaml, ObsoleteUnmarshalerRetry) {
    obsoleteSliceUnmarshaler su;
    error err = yaml::Unmarshal("[1, 2, 3]", &su);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_EQ(static_cast<std::vector<int>&>(su), (std::vector<int>{1, 2, 3}));

    err = yaml::Unmarshal("1", &su);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_EQ(static_cast<std::vector<int>&>(su), (std::vector<int>{1}));
}

namespace {

// From http://yaml.org/type/merge.html
const std::string mergeTests = R"(
anchors:
  list:
    - &CENTER { "x": 1, "y": 2 }
    - &LEFT   { "x": 0, "y": 2 }
    - &BIG    { "r": 10 }
    - &SMALL  { "r": 1 }

# All the following maps are equal:

plain:
  # Explicit keys
  "x": 1
  "y": 2
  "r": 10
  label: center/big

mergeOne:
  # Merge one map
  << : *CENTER
  "r": 10
  label: center/big

mergeMultiple:
  # Merge multiple maps
  << : [ *CENTER, *BIG ]
  label: center/big

override:
  # Override
  << : [ *BIG, *LEFT, *SMALL ]
  "x": 1
  label: center/big

shortTag:
  # Explicit short merge tag
  !!merge "<<" : [ *CENTER, *BIG ]
  label: center/big

longTag:
  # Explicit merge long tag
  !<tag:yaml.org,2002:merge> "<<" : [ *CENTER, *BIG ]
  label: center/big

inlineMap:
  # Inlined map
  << : {"x": 1, "y": 2, "r": 10}
  label: center/big

inlineSequenceMap:
  # Inlined map in sequence
  << : [ *CENTER, {"r": 10} ]
  label: center/big
)";

}  // namespace

TEST(GoYaml, Merge) {
    V want = VMap{
        {"x", 1},
        {"y", 2},
        {"r", 10},
        {"label", "center/big"},
    };

    VMap wantStringMap;
    for (const auto& [k, v] : want.AsMapping()) wantStringMap[V(k.String())] = v;

    VMap m;
    error err = yaml::Unmarshal(mergeTests, &m);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    for (const auto& [name, test] : m) {
        if (name == V("anchors")) continue;
        if (name == V("plain")) {
            EXPECT_TRUE(test == V(wantStringMap)) << "test " << name.String() << " failed: got " << test.String();
            continue;
        }
        EXPECT_TRUE(test == want) << "test " << name.String() << " failed: got " << test.String() << ", want " << want.String();
    }
}

TEST(GoYaml, MergeStruct) {
    struct Data {
        int X = 0, Y = 0, R = 0;
        string Label;
    };
    Data want{1, 2, 10, "center/big"};

    std::map<string, Data> m;
    error err = yaml::Unmarshal(mergeTests, &m);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    for (const auto& [name, test] : m) {
        if (name == "anchors") continue;
        EXPECT_TRUE(deepEqual(test, want)) << "test " << name << " failed: got {" << test.X << " " << test.Y << " " << test.R
                                           << " " << test.Label << "}";
    }
}

namespace {

const std::string mergeTestsNested = R"(
mergeouter1: &mergeouter1
    d: 40
    e: 50

mergeouter2: &mergeouter2
    e: 5
    f: 6
    g: 70

mergeinner1: &mergeinner1
    <<: *mergeouter1
    inner:
        a: 1
        b: 2

mergeinner2: &mergeinner2
    <<: *mergeouter2
    inner:
        a: -1
        b: -2

outer:
    <<: [*mergeinner1, *mergeinner2]
    f: 60
    inner:
        a: 10
)";

struct mergeInner {
    int A = 0, B = 0, C = 0;
};
struct mergeOuter {
    int D = 0, E = 0;
    mergeInner Inner;
    [[=yaml::tag(",inline")]] std::map<string, int> Inline;
};
struct mergeData {
    mergeOuter Outer;
};

}  // namespace

TEST(GoYaml, MergeNestedStruct) {
    // Issue #818: Merging used to just unmarshal twice on the target
    // value, which worked for maps as these were replaced by the new map,
    // but not on struct values as these are preserved. This resulted in
    // the nested data from the merged map to be mixed up with the data
    // from the map being merged into.
    //
    // This test also prevents two potential bugs from showing up:
    //
    // 1) A simple implementation might just zero out the nested value
    //    before unmarshaling the second time, but this would clobber previous
    //    data that is usually respected ({C: 30} below).
    //
    // 2) A simple implementation might attempt to handle the key skipping
    //    directly by iterating over the merging map without recursion, but
    //    there are more complex cases that require recursion.
    //
    // Quick summary of the fields:
    //
    // - A must come from outer and not overriden
    // - B must not be set as its in the ignored merge
    // - C should still be set as it's preset in the value
    // - D should be set from the recursive merge
    // - E should be set from the first recursive merge, ignored on the second
    // - F should be set in the inlined map from outer, ignored later
    // - G should be set in the inlined map from the second recursive merge
    //
    mergeData test{mergeOuter{0, 0, mergeInner{.C = 30}, {}}};
    mergeData want{mergeOuter{40, 50, mergeInner{.A = 10, .C = 30}, {{"f", 60}, {"g", 70}}}};

    error err = yaml::Unmarshal(mergeTestsNested, &test);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_TRUE(deepEqual(test, want));

    // Repeat test with a map.

    SMap testm;
    V wantm = VMap{
        {"f", 60},
        {"inner", VMap{{"a", 10}}},
        {"d", 40},
        {"e", 50},
        {"g", 70},
    };
    err = yaml::Unmarshal(mergeTestsNested, &testm);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_TRUE(testm["outer"] == wantm) << "Unmarshal() returned " << testm["outer"].String() << ", want " << wantm.String();
}

namespace {

struct nullTest {
    std::string input;
    std::function<void(const std::string& input)> check;
};

template <typename T>
nullTest N(std::string input, T pristine, T expected) {
    return {std::move(input), [pristine, expected](const std::string& input) {
                T v = pristine;
                error err = yaml::Unmarshal(input, &v);
                ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
                EXPECT_TRUE(deepEqual(v, expected));
            }};
}

std::vector<nullTest> unmarshalNullTests() {
    return {
        N<V>("null", V("v"), V(nullptr)),
        N<string>("null", "s", "s"),
        N<std::shared_ptr<string>>("null", std::make_shared<string>("s"), nullptr),
        N<int>("null", 1, 1),
        N<std::shared_ptr<int>>("null", std::make_shared<int>(1), nullptr),
        N<std::map<string, int>>("null", {{"s", 1}}, {}),
        // Go's case of a map passed by value, which Unmarshal leaves alone,
        // is left out: C++ passes a pointer, the case above.
        N<std::map<string, int>>("s2: null\ns3: null", {{"s1", 1}, {"s2", 2}}, {{"s1", 1}, {"s2", 2}, {"s3", 0}}),
        N<SMap>("s2: null\ns3: null", {{"s1", 1}, {"s2", 2}}, {{"s1", 1}, {"s2", nullptr}, {"s3", nullptr}}),
    };
}

}  // namespace

TEST(GoYaml, UnmarshalNull) {
    for (const auto& test : unmarshalNullTests()) {
        SCOPED_TRACE(test.input);
        test.check(test.input);
    }
}

TEST(GoYaml, UnmarshalPreservesData) {
    struct {
        int A = 0, B = 0;
        [[=yaml::tag("-")]] int C = 0;
    } v;
    v.A = 42;
    v.C = 88;
    error err = yaml::Unmarshal("---", &v);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_EQ(v.A, 42);
    EXPECT_EQ(v.B, 0);
    EXPECT_EQ(v.C, 88);

    err = yaml::Unmarshal("b: 21\nc: 99", &v);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_EQ(v.A, 42);
    EXPECT_EQ(v.B, 21);
    EXPECT_EQ(v.C, 88);
}

TEST(GoYaml, UnmarshalSliceOnPreset) {
    // Issue #48.
    struct {
        std::vector<int> A;
    } v{{1}};
    error err = yaml::Unmarshal("a: [2]", &v);
    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
    EXPECT_EQ(v.A, std::vector<int>{2});
}

namespace {

struct strictAB {
    int A = 0, B = 0;
};
struct strictInlineB {
    int A = 0;
    [[=yaml::tag(",inline")]] inlineB InlineB;
};
struct strictInlineMap {
    int A = 0;
    [[=yaml::tag(",inline")]] SMap M;
};

struct strictTest {
    bool known = false;
    bool unique = false;
    std::string data;
    std::string error;
    // Runs Go's TestUnmarshalKnownFields on the case.
    std::function<void(const strictTest&)> run;
};

template <typename T>
strictTest S(bool known, bool unique, std::string data, T value, std::string err) {
    return {known, unique, std::move(data), std::move(err), [value](const strictTest& item) {
                // First test that normal Unmarshal unmarshals to the expected value.
                if (!item.unique) {
                    T v{};
                    error err = yaml::Unmarshal(item.data, &v);
                    ASSERT_FALSE(err) << "Unmarshal() returned error: " << err;
                    EXPECT_TRUE(deepEqual(v, value)) << "Unmarshal() returned an unexpected value";
                }

                // Then test that it fails on the same thing with KnownFields on.
                T v{};
                auto r = strings::NewReader(string(item.data));
                auto dec = yaml::NewDecoder(*r);
                dec.KnownFields(item.known);
                error err = dec.Decode(&v);
                ASSERT_TRUE(err) << "Unmarshal() expected error, got none.";
                EXPECT_NE(err.Error().view().find(item.error), std::string_view::npos)
                    << "Decode() returned error " << quoted(std::string(err.Error().view())) << ", want match for "
                    << quoted(item.error);
            }};
}

std::vector<strictTest> unmarshalStrictTests() {
    return {
        S(true, false, "a: 1\nc: 2\n", strictAB{.A = 1},
          "yaml: unmarshal errors:\n  line 2: field c not found in type " + std::string(typeName<strictAB>())),
        S(false, true, "a: 1\nb: 2\na: 3\n", strictAB{.A = 3, .B = 2},
          "yaml: unmarshal errors:\n  line 3: mapping key \"a\" already defined at line 1"),
        S(false, true, "c: 3\na: 1\nb: 2\nc: 4\n", strictInlineB{.A = 1, .InlineB = inlineB{.B = 2, .InlineC = inlineC{.C = 4}}},
          "yaml: unmarshal errors:\n  line 4: mapping key \"c\" already defined at line 1"),
        S(false, true, "c: 0\na: 1\nb: 2\nc: 1\n", strictInlineB{.A = 1, .InlineB = inlineB{.B = 2, .InlineC = inlineC{.C = 1}}},
          "yaml: unmarshal errors:\n  line 4: mapping key \"c\" already defined at line 1"),
        S(false, true, "c: 1\na: 1\nb: 2\nc: 3\n", strictInlineMap{.A = 1, .M = {{"b", 2}, {"c", 3}}},
          "yaml: unmarshal errors:\n  line 4: mapping key \"c\" already defined at line 1"),
        S(false, true, "a: 1\n9: 2\nnull: 3\n9: 4", VMap{{"a", 1}, {nullptr, 3}, {9, 4}},
          "yaml: unmarshal errors:\n  line 4: mapping key \"9\" already defined at line 2"),
    };
}

}  // namespace

TEST(GoYaml, UnmarshalKnownFields) {
    auto tests = unmarshalStrictTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        SCOPED_TRACE("test " + std::to_string(i) + ": " + quoted(tests[i].data));
        tests[i].run(tests[i]);
    }
}

TEST(GoYaml, FuzzCrashers) {
    const std::string cases[] = {
        // runtime error: index out of range
        "\"\\0\\\r\n",

        // should not happen
        "  0: [\n] 0",
        "? ? \"\n\" 0",
        "    - {\n000}0",
        "0:\n  0: [0\n] 0",
        "    - \"\n000\"0",
        "    - \"\n000\"\"",
        "0:\n    - {\n000}0",
        "0:\n    - \"\n000\"0",
        "0:\n    - \"\n000\"\"",

        // runtime error: index out of range
        " \ufeff\n",
        "? \ufeff\n",
        "? \ufeff:\n",
        "0: \ufeff\n",
        "? \ufeff: \ufeff\n",
    };
    for (const auto& data : cases) {
        yaml::Value v;
        (void)yaml::Unmarshal(data, &v);
    }
}

TEST(GoYaml, Issue117) {
    std::string data = R"(
a:
<<:
-
?
-
)";

    SMap x;
    error err = yaml::Unmarshal(data, &x);
    EXPECT_TRUE(err) << "expected error, got none";
}

// example_embedded_test.go

namespace {

struct StructA {
    [[=yaml::tag("a")]] string A;
};

struct StructB {
    // Embedded structs are not treated as embedded in YAML by default. To do that,
    // add the ",inline" annotation below
    [[=yaml::tag(",inline")]] StructA structA;
    [[=yaml::tag("b")]] string B;
};

const std::string data = R"(
a: a string from struct A
b: a string from struct B
)";

}  // namespace

TEST(GoYaml, ExampleUnmarshal_embedded) {
    StructB b;
    error err = yaml::Unmarshal(data, &b);
    ASSERT_FALSE(err) << "cannot unmarshal data: " << err;
    EXPECT_EQ(b.structA.A, "a string from struct A");
    EXPECT_EQ(b.B, "a string from struct B");
}

// go++'s own: ParserError (go.yaml.in/yaml/v4's name) with the line of v3's
// message and the column go++ adds.

namespace {

struct parserErrorTest {
    std::string data;
    int line, column;
    std::string error;
};

std::vector<parserErrorTest> parserErrorTests() {
    return {
        // Scanner errors: the problem's line and column, from 1.
        {"a: 1\nb: 2\nc 2\nd: 3\n", 3, 1, "yaml: line 3: could not find expected ':'"},
        {"a: 1\nb: [x, @y]\n", 2, 8, "yaml: line 2: found character that cannot start any token"},
        // The context's position, where there is one: the scalar the tab
        // follows, not the tab.
        {"a:\n  b: 1\n\tc: 2\n", 2, 6, "yaml: line 2: found a tab character that violates indentation"},
        {"a:\n  b: 1\n  c: \"x\n", 3, 6, "yaml: line 3: found unexpected end of stream"},
        // A scanner error on the first line names no line, as in v3.
        {"a: @b\n", 0, 0, "yaml: found character that cannot start any token"},
        // A parser error: v3's line, and the column of that position.
        {"v:\n- [A,", 2, 1, "yaml: line 2: did not find expected node content"},
    };
}

}  // namespace

TEST(GoYaml, ParserErrorLineAndColumn) {
    auto tests = parserErrorTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        SCOPED_TRACE("test " + std::to_string(i) + ": " + quoted(item.data));
        for (bool decoder : {false, true}) {
            yaml::Value value;
            error err;
            if (decoder) {
                auto r = strings::NewReader(string(item.data));
                err = yaml::NewDecoder(*r).Decode(&value);
            } else {
                err = yaml::Unmarshal(std::string_view(item.data), &value);
            }
            ASSERT_TRUE(err);
            auto* pe = errors::As<yaml::ParserError>(err);
            ASSERT_NE(pe, nullptr) << err;
            EXPECT_EQ(err.Error().view(), item.error);
            EXPECT_EQ(pe->Line, item.line);
            EXPECT_EQ(pe->Column, item.column);
        }
    }
}

TEST(GoYaml, ParserErrorInALaterDocument) {
    auto r = strings::NewReader(string("a: 1\n---\nb: 2\nc: [x, @y]\n"));
    auto dec = yaml::NewDecoder(*r);
    yaml::Value v;
    ASSERT_FALSE(dec.Decode(&v));
    error err = dec.Decode(&v);
    auto* pe = errors::As<yaml::ParserError>(err);
    ASSERT_NE(pe, nullptr) << err;
    EXPECT_EQ(pe->Line, 4);
    EXPECT_EQ(pe->Column, 8);
    EXPECT_EQ(pe->Message.view(), "found character that cannot start any token");
}

TEST(GoYaml, ParserErrorIntoNode) {
    yaml::Node n;
    error err = yaml::Unmarshal(std::string_view("k:\n  - a\n  - [b, @c]\n"), &n);
    auto* pe = errors::As<yaml::ParserError>(err);
    ASSERT_NE(pe, nullptr) << err;
    EXPECT_EQ(pe->Line, 3);
    EXPECT_EQ(pe->Column, 9);
}
