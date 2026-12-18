// Ported from go.yaml.in/yaml/v3 v3.0.5's encode_test.go, with its test
// names and tables.
//
// Copyright (c) 2011-2019 Canonical Ltd
// Licensed under the Apache License, Version 2.0 (x/yaml/LICENSE).
//
// Go's interface{} is yaml::Value, and Go's anonymous structs are named
// structs here. Differences in the tables:
//  - map[string]interface{}{"v": float32(0.99)} is a map of floats: a
//    yaml::Value holds float64 only, which would print 0.9900000095367432.
//  - {"v": []interface{}{"A", 1, map[string][]int{...}}}: the inner map is
//    a Value mapping, as a Value holds no typed maps.
//  - &marshalerType{marshalerType{true}} and &marshalerType{&marshalerType{
//    true}}: a Value can't hold a marshalerType, so the outer value is a
//    type whose MarshalYAML returns a marshalerType (or a pointer to one).
//  - map[string]yaml.Marshaler{"a": nil} is a map of null pointers to a
//    Marshaler type.
//  - Unexported fields are private members, which reflection doesn't see.
//  - TestMarshalErrors: Go recovers the panics; go++'s panics can't be
//    recovered, so these are death tests. The struct's name in the message
//    is C++'s.
#include <gopp/bytes.hpp>
#include <gopp/errors.hpp>
#include <gopp/fmt.hpp>
#include <gopp/net.hpp>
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
#include <string>
#include <vector>

using namespace gopp;

namespace yaml_encode_test {

int marshalIntTest = 123;

struct inlineC {
    int C = 0;
};

struct inlineB {
    int B = 0;
    [[=yaml::tag(",inline")]] inlineC c;
};

struct inlineD {
    [[=yaml::tag(",inline")]] std::shared_ptr<inlineC> C;
    int D = 0;
};

struct marshalerType {
    yaml::Value value;
    std::pair<slice<byte>, error> MarshalText() const { panic("MarshalText called on type with MarshalYAML"); }
    std::pair<yaml::Value, error> MarshalYAML() const { return {value, nullptr}; }
};

// &marshalerType{marshalerType{true}}
struct marshalerTypeOfMarshaler {
    marshalerType value;
    std::pair<marshalerType, error> MarshalYAML() const { return {value, nullptr}; }
};

// &marshalerType{&marshalerType{true}}
struct marshalerTypeOfPointer {
    std::shared_ptr<marshalerType> value;
    std::pair<std::shared_ptr<marshalerType>, error> MarshalYAML() const { return {value, nullptr}; }
};

struct marshalerValue {
    [[=yaml::tag("_")]] marshalerType Field;
};

const error failingErr = errors::New("failingErr");

struct failingMarshaler {
    std::pair<yaml::Value, error> MarshalYAML() const { return {yaml::Value(), failingErr}; }
};

struct errorWriter : io::Writer {
    std::pair<isize, error> Write(std::span<const byte>) override { return {0, fmt::Errorf("some write error")}; }
};

// The anonymous structs of marshalTests.
struct empty {};
struct sHello {
    string Hello;
};
struct sB {
    string B;
};
struct sA_B {
    sB A;
};
struct sAptr_B {
    std::shared_ptr<sB> A;
};
struct sAint {
    int A = 0;
};
struct sAslice {
    std::vector<int> A;
};
struct sAarray {
    std::array<int, 2> A{};
};
struct sBtagA {
    [[=yaml::tag("a")]] int B = 0;
};
struct sAbool {
    bool A = false;
};
struct sAstring {
    string A;
};
struct sOmitAB {
    [[=yaml::tag("a,omitempty")]] int A = 0;
    [[=yaml::tag("b,omitempty")]] int B = 0;
};
class xy {
public:
    xy() = default;
    xy(int x, int y_) : X(x), y(y_) {}
    int X = 0;

private:
    [[maybe_unused]] int y = 0;
};
struct sOmitFlowPtr {
    [[=yaml::tag("a,omitempty,flow")]] std::shared_ptr<xy> A;
};
struct sOmitFlow {
    [[=yaml::tag("a,omitempty,flow")]] xy A;
};
struct sOmitFloat {
    [[=yaml::tag("a,omitempty")]] double A = 0;
    [[=yaml::tag("b,omitempty")]] double B = 0;
};
struct sTimes {
    [[=yaml::tag("t1,omitempty")]] time::Time T1;
    [[=yaml::tag("t2,omitempty")]] time::Time T2;
    [[=yaml::tag("t3,omitempty")]] std::shared_ptr<time::Time> T3;
    [[=yaml::tag("t4,omitempty")]] std::shared_ptr<time::Time> T4;
};
struct sFlowSlice {
    [[=yaml::tag("a,flow")]] std::vector<int> A;
};
struct sFlowMap {
    [[=yaml::tag("a,flow")]] std::map<string, string> A;
};
struct sBD {
    string B, D;
};
struct sFlowStruct {
    [[=yaml::tag("a,flow")]] sBD A;
};
struct sFlowString {
    [[=yaml::tag("a,flow")]] string A;
};
class sUnexported {
public:
    sUnexported(int u_, int a) : A(a), u(u_) {}
    int A = 0;

private:
    [[maybe_unused]] int u = 0;
};
struct sIgnored {
    int A = 0;
    [[=yaml::tag("-")]] int B = 0;
};
struct sInline {
    int A = 0;
    [[=yaml::tag(",inline")]] inlineB C;
};
struct sInlinePtr {
    int A = 0;
    [[=yaml::tag(",inline")]] std::shared_ptr<inlineB> C;
};
struct sInlinePtrD {
    int A = 0;
    [[=yaml::tag(",inline")]] std::shared_ptr<inlineD> D;
};
struct sInlineMap {
    int A = 0;
    [[=yaml::tag(",inline")]] std::map<string, int> C;
};
struct sNode {
    yaml::Node Value;
};

yaml::Node scalarNode(yaml::Kind kind, yaml::Style style, std::string_view tag, std::string_view value) {
    yaml::Node n;
    n.Kind = kind;
    n.Style = style;
    n.Tag = string(tag);
    n.Value = string(value);
    return n;
}

sNode nodeField(yaml::Node n) {
    sNode s;
    s.Value = std::move(n);
    return s;
}

std::shared_ptr<time::Time> newTime(time::Time t) { return std::make_shared<time::Time>(t); }

struct marshalTest {
    std::function<std::pair<slice<byte>, error>()> marshal;
    std::function<error(yaml::Encoder&)> encode;
    std::string data;
};

template <typename T>
marshalTest mt(T value, std::string data) {
    auto v = std::make_shared<T>(std::move(value));
    return {[v] { return yaml::Marshal(*v); }, [v](yaml::Encoder& enc) { return enc.Encode(*v); }, std::move(data)};
}

using V = yaml::Value;
using M = std::map<string, yaml::Value>;
using SS = std::map<string, string>;

std::string repeat(std::string_view s, int n) {
    std::string r;
    for (int i = 0; i < n; i++) r += s;
    return r;
}

const std::vector<marshalTest>& marshalTests() {
    static const std::vector<marshalTest> tests = [] {
        const double inf = std::numeric_limits<double>::infinity();
        std::vector<marshalTest> t = {
            mt(nullptr, "null\n"),
            mt(std::shared_ptr<marshalerType>(), "null\n"),
            mt(empty{}, "{}\n"),
            mt(SS{{"v", "hi"}}, "v: hi\n"),
            mt(M{{"v", "hi"}}, "v: hi\n"),
            mt(SS{{"v", "true"}}, "v: \"true\"\n"),
            mt(SS{{"v", "false"}}, "v: \"false\"\n"),
            mt(M{{"v", true}}, "v: true\n"),
            mt(M{{"v", false}}, "v: false\n"),
            mt(M{{"v", 10}}, "v: 10\n"),
            mt(M{{"v", -10}}, "v: -10\n"),
            mt(std::map<string, unsigned>{{"v", 42}}, "v: 42\n"),
            mt(M{{"v", int64(4294967296)}}, "v: 4294967296\n"),
            mt(std::map<string, int64>{{"v", int64(4294967296)}}, "v: 4294967296\n"),
            mt(std::map<string, uint64>{{"v", 4294967296}}, "v: 4294967296\n"),
            mt(M{{"v", "10"}}, "v: \"10\"\n"),
            mt(M{{"v", 0.1}}, "v: 0.1\n"),
            mt(M{{"v", double(0.1)}}, "v: 0.1\n"),
            mt(std::map<string, float>{{"v", 0.99f}}, "v: 0.99\n"),
            mt(M{{"v", -0.1}}, "v: -0.1\n"),
            mt(M{{"v", inf}}, "v: .inf\n"),
            mt(M{{"v", -inf}}, "v: -.inf\n"),
            mt(M{{"v", std::numeric_limits<double>::quiet_NaN()}}, "v: .nan\n"),
            mt(M{{"v", nullptr}}, "v: null\n"),
            mt(M{{"v", ""}}, "v: \"\"\n"),
            mt(std::map<string, std::vector<string>>{{"v", {"A", "B"}}}, "v:\n    - A\n    - B\n"),
            mt(std::map<string, std::vector<string>>{{"v", {"A", "B\nC"}}}, "v:\n    - A\n    - |-\n      B\n      C\n"),
            mt(std::map<string, std::vector<V>>{{"v", {V("A"), V(1), V{{"B", V::Sequence{2, 3}}}}}},
               "v:\n    - A\n    - 1\n    - B:\n        - 2\n        - 3\n"),
            mt(M{{"a", V{{"b", "c"}}}}, "a:\n    b: c\n"),
            mt(M{{"a", "-"}}, "a: '-'\n"),

            // Simple values.
            mt(&marshalIntTest, "123\n"),

            // Structures
            mt(sHello{"world"}, "hello: world\n"),
            mt(sA_B{sB{"c"}}, "a:\n    b: c\n"),
            mt(sAptr_B{std::make_shared<sB>(sB{"c"})}, "a:\n    b: c\n"),
            mt(sAptr_B{}, "a: null\n"),
            mt(sAint{1}, "a: 1\n"),
            mt(sAslice{{1, 2}}, "a:\n    - 1\n    - 2\n"),
            mt(sAarray{{1, 2}}, "a:\n    - 1\n    - 2\n"),
            mt(sBtagA{1}, "a: 1\n"),
            mt(sAbool{true}, "a: true\n"),
            mt(sAstring{"true"}, "a: \"true\"\n"),
            mt(sAstring{"off"}, "a: \"off\"\n"),

            // Conditional flag
            mt(sOmitAB{1, 0}, "a: 1\n"),
            mt(sOmitAB{0, 0}, "{}\n"),
            mt(sOmitFlowPtr{std::make_shared<xy>(1, 2)}, "a: {x: 1}\n"),
            mt(sOmitFlowPtr{nullptr}, "{}\n"),
            mt(sOmitFlowPtr{std::make_shared<xy>()}, "a: {x: 0}\n"),
            mt(sOmitFlow{xy(1, 2)}, "a: {x: 1}\n"),
            mt(sOmitFlow{xy(0, 1)}, "{}\n"),
            mt(sOmitFloat{1, 0}, "a: 1\n"),
            mt(sTimes{{}, time::Date(2018, time::January, 9, 10, 40, 47, 0, time::UTC), nullptr,
                      newTime(time::Date(2098, time::January, 9, 10, 40, 47, 0, time::UTC))},
               "t2: 2018-01-09T10:40:47Z\nt4: 2098-01-09T10:40:47Z\n"),
            // Nil interface that implements Marshaler.
            mt(std::map<string, std::shared_ptr<marshalerType>>{{"a", nullptr}}, "a: null\n"),

            // Flow flag
            mt(sFlowSlice{{1, 2}}, "a: [1, 2]\n"),
            mt(sFlowMap{{{"b", "c"}, {"d", "e"}}}, "a: {b: c, d: e}\n"),
            mt(sFlowStruct{sBD{"c", "e"}}, "a: {b: c, d: e}\n"),
            mt(sFlowString{"b\nc"}, "a: \"b\\nc\"\n"),

            // Unexported field
            mt(sUnexported(0, 1), "a: 1\n"),

            // Ignored field
            mt(sIgnored{1, 2}, "a: 1\n"),

            // Struct inlining
            mt(sInline{1, inlineB{2, inlineC{3}}}, "a: 1\nb: 2\nc: 3\n"),
            // Struct inlining as a pointer
            mt(sInlinePtr{1, std::make_shared<inlineB>(inlineB{2, inlineC{3}})}, "a: 1\nb: 2\nc: 3\n"),
            mt(sInlinePtr{1, nullptr}, "a: 1\n"),
            mt(sInlinePtrD{1, std::make_shared<inlineD>(inlineD{std::make_shared<inlineC>(inlineC{3}), 4})},
               "a: 1\nc: 3\nd: 4\n"),

            // Map inlining
            mt(sInlineMap{1, {{"b", 2}, {"c", 3}}}, "a: 1\nb: 2\nc: 3\n"),

            // Duration
            mt(std::map<string, time::Duration>{{"a", 3 * time::Second}}, "a: 3s\n"),

            // Issue #24: bug in map merging logic.
            mt(SS{{"a", "<foo>"}}, "a: <foo>\n"),

            // Issue #34: marshal unsupported base 60 floats quoted for compatibility
            // with old YAML 1.1 parsers.
            mt(SS{{"a", "1:1"}}, "a: \"1:1\"\n"),

            // Binary data.
            mt(SS{{"a", string(std::string_view("\x00", 1))}}, "a: \"\\0\"\n"),
            mt(SS{{"a", "\x80\x81\x82"}}, "a: !!binary gIGC\n"),
            mt(SS{{"a", string(repeat("\x90", 54))}}, "a: !!binary |\n    " + repeat("kJCQ", 17) + "kJ\n    CQ\n"),

            // Encode unicode as utf-8 rather than in escaped form.
            mt(SS{{"a", "你好"}}, "a: 你好\n"),

            // Support encoding.TextMarshaler.
            mt(std::map<string, net::IP>{{"a", net::IPv4(1, 2, 3, 4)}}, "a: 1.2.3.4\n"),
            // time.Time gets a timestamp tag.
            mt(std::map<string, time::Time>{{"a", time::Date(2015, time::February, 24, 18, 19, 39, 0, time::UTC)}},
               "a: 2015-02-24T18:19:39Z\n"),
            mt(std::map<string, std::shared_ptr<time::Time>>{
                   {"a", newTime(time::Date(2015, time::February, 24, 18, 19, 39, 0, time::UTC))}},
               "a: 2015-02-24T18:19:39Z\n"),
            // This is confirmed to be properly decoded in Python (libyaml) without a timestamp tag.
            mt(std::map<string, time::Time>{
                   {"a", time::Date(2015, time::February, 24, 18, 19, 39, 123456789, time::FixedZone("FOO", -3 * 60 * 60))}},
               "a: 2015-02-24T18:19:39.123456789-03:00\n"),
            // Ensure timestamp-like strings are quoted.
            mt(SS{{"a", "2015-02-24T18:19:39Z"}}, "a: \"2015-02-24T18:19:39Z\"\n"),

            // Ensure strings containing ": " are quoted (reported as PR #43, but not reproducible).
            mt(SS{{"a", "b: c"}}, "a: 'b: c'\n"),

            // Containing hash mark ('#') in string should be quoted
            mt(SS{{"a", "Hello #comment"}}, "a: 'Hello #comment'\n"),
            mt(SS{{"a", "你好 #comment"}}, "a: '你好 #comment'\n"),

            // Ensure MarshalYAML also gets called on the result of MarshalYAML itself.
            mt(marshalerTypeOfMarshaler{marshalerType{true}}, "true\n"),
            mt(marshalerTypeOfPointer{std::make_shared<marshalerType>(marshalerType{true})}, "true\n"),

            // Check indentation of maps inside sequences inside maps.
            mt(M{{"a", V{{"b", V::Sequence{V{{"c", 1}, {"d", 2}}}}}}}, "a:\n    b:\n        - c: 1\n          d: 2\n"),

            // Strings with tabs were disallowed as literals (issue #471).
            mt(SS{{"a", "\tB\n\tC\n"}}, "a: |\n    \tB\n    \tC\n"),

            // Ensure that strings do not wrap
            mt(SS{{"a", "abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ 1234567890 abcdefghijklmnopqrstuvwxyz "
                        "ABCDEFGHIJKLMNOPQRSTUVWXYZ 1234567890 "}},
               "a: 'abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ 1234567890 abcdefghijklmnopqrstuvwxyz "
               "ABCDEFGHIJKLMNOPQRSTUVWXYZ 1234567890 '\n"),

            // yaml.Node
            mt(nodeField(scalarNode(yaml::ScalarNode, yaml::SingleQuotedStyle, "!!str", "foo")), "value: 'foo'\n"),
            mt(scalarNode(yaml::ScalarNode, yaml::SingleQuotedStyle, "!!str", "foo"), "'foo'\n"),

            // Enforced tagging with shorthand notation (issue #616).
            mt(nodeField(scalarNode(yaml::ScalarNode, yaml::TaggedStyle, "!!str", "foo")), "value: !!str foo\n"),
            mt(nodeField(scalarNode(yaml::MappingNode, yaml::TaggedStyle, "!!map", "")), "value: !!map {}\n"),
            mt(nodeField(scalarNode(yaml::SequenceNode, yaml::TaggedStyle, "!!seq", "")), "value: !!seq []\n"),
        };
        return t;
    }();
    return tests;
}

}  // namespace yaml_encode_test

using namespace yaml_encode_test;

TEST(GoYaml, Marshal) {
    const auto& tests = marshalTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        auto [data, err] = item.marshal();
        ASSERT_FALSE(err) << "test " << i << ": Marshal() returned error: " << err;
        EXPECT_EQ(std::string(asStringView(data)), item.data) << "test " << i;
    }
}

TEST(GoYaml, EncoderSingleDocument) {
    const auto& tests = marshalTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        bytes::Buffer buf;
        auto enc = yaml::NewEncoder(buf);
        error err = item.encode(enc);
        ASSERT_FALSE(err) << "test " << i << ": Encode() returned error: " << err;
        err = enc.Close();
        ASSERT_FALSE(err) << "test " << i << ": Close() returned error: " << err;
        EXPECT_EQ(buf.String().str(), item.data) << "test " << i;
    }
}

TEST(GoYaml, EncoderMultipleDocuments) {
    bytes::Buffer buf;
    auto enc = yaml::NewEncoder(buf);
    error err = enc.Encode(SS{{"a", "b"}});
    ASSERT_FALSE(err) << "Encode() returned error: " << err;
    err = enc.Encode(SS{{"c", "d"}});
    ASSERT_FALSE(err) << "Encode() returned error: " << err;
    err = enc.Close();
    ASSERT_FALSE(err) << "Close() returned error: " << err;
    EXPECT_EQ(buf.String().str(), "a: b\n---\nc: d\n");
}

TEST(GoYaml, EncoderWriteError) {
    errorWriter w;
    auto enc = yaml::NewEncoder(w);
    error err = enc.Encode(SS{{"a", "b"}});
    ASSERT_TRUE(err) << "Encode() returned nil";
    EXPECT_TRUE(strings::Contains(err.Error(), "yaml: write error: some write error")) << err;
}

namespace yaml_encode_test {

struct dupInline {
    int B = 0;
    [[=yaml::tag(",inline")]] inlineB b;
};

struct conflictInlineMap {
    int A = 0;
    [[=yaml::tag(",inline")]] std::map<string, int> B;
};

}  // namespace yaml_encode_test

TEST(GoYaml, MarshalErrors) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    // marshalErrorTests: both cases panic in Go.
    EXPECT_DEATH((void)yaml::Marshal(dupInline{1, inlineB{2, inlineC{3}}}), "duplicated key 'b' in struct .*dupInline");
    EXPECT_DEATH((void)yaml::Marshal(conflictInlineMap{1, {{"a", 2}}}),
                 "cannot have key \"a\" in inlined map: conflicts with struct field");
}

TEST(GoYaml, MarshalTypeCache) {
    slice<byte> data;
    error err;
    [&] {
        struct T {
            int A = 0;
        };
        std::tie(data, err) = yaml::Marshal(T{});
        ASSERT_FALSE(err) << "Marshal() returned error: " << err;
    }();
    [&] {
        struct T {
            int B = 0;
        };
        std::tie(data, err) = yaml::Marshal(T{});
        ASSERT_FALSE(err) << "Marshal() returned error: " << err;
    }();
    EXPECT_EQ(std::string(asStringView(data)), "b: 0\n");
}

TEST(GoYaml, Marshaler) {
    struct {
        std::string data;
        yaml::Value value;
    } marshalerTests[] = {
        {"_:\n    hi: there\n", V{{"hi", "there"}}},
        {"_:\n    - 1\n    - A\n", V::Sequence{1, "A"}},
        {"_: 10\n", 10},
        {"_: null\n", nullptr},
        {"_: BAR!\n", "BAR!"},
    };
    for (const auto& item : marshalerTests) {
        marshalerValue obj;
        obj.Field.value = item.value;
        auto [data, err] = yaml::Marshal(obj);
        ASSERT_FALSE(err) << "Marshal() returned error: " << err;
        EXPECT_EQ(std::string(asStringView(data)), item.data);
    }
}

TEST(GoYaml, MarshalerWholeDocument) {
    marshalerType obj;
    obj.value = V{{"hello", "world!"}};
    auto [data, err] = yaml::Marshal(obj);
    ASSERT_FALSE(err) << "Marshal() returned error: " << err;
    EXPECT_EQ(std::string(asStringView(data)), "hello: world!\n");
}

TEST(GoYaml, MarshalerError) {
    auto [_, err] = yaml::Marshal(failingMarshaler{});
    EXPECT_TRUE(err == failingErr) << "Marshal() returned " << err << ", want " << failingErr;
}

TEST(GoYaml, SetIndent) {
    bytes::Buffer buf;
    auto enc = yaml::NewEncoder(buf);
    enc.SetIndent(8);
    error err = enc.Encode(M{{"a", V{{"b", V{{"c", "d"}}}}}});
    ASSERT_FALSE(err) << "Encode() returned error: " << err;
    err = enc.Close();
    ASSERT_FALSE(err) << "Close() returned error: " << err;
    EXPECT_EQ(buf.String().str(), "a:\n        b:\n                c: d\n");
}

TEST(GoYaml, SortedOutput) {
    std::vector<V> order = {
        false,    true,     1,        uint64(1), 1.0,     1.1,     1.2,      2,       uint64(2), 2.0,     2.1,
        "",       ".1",     ".2",     ".a",      "1",     "2",     "a!10",   "a/0001", "a/002",  "a/3",   "a/10",
        "a/11",   "a/0012", "a/100",  "a~10",    "ab/1",  "b/1",   "b/01",   "b/2",    "b/02",   "b/3",   "b/03",
        "b1",     "b01",    "b3",     "c2.10",   "c10.2", "d1",    "d7",     "d7abc",  "d12",    "d12a",  "e2b",
        "e4b",    "e21a",
    };
    std::map<V, int, V::keyLess> m;
    for (const auto& k : order) m[k] = 1;
    auto [data, err] = yaml::Marshal(m);
    ASSERT_FALSE(err) << "Marshal() returned error: " << err;
    std::string out = "\n" + std::string(asStringView(data));
    std::size_t last = 0;
    for (std::size_t i = 0; i < order.size(); i++) {
        const V& k = order[i];
        std::string repr = k.String().str();
        if (k.IsString()) {
            auto [_, perr] = strconv::ParseFloat(repr, 32);
            if (k.AsString().empty() || !perr) repr = "\"" + repr + "\"";
        }
        std::size_t index = out.find("\n" + repr + ":");
        ASSERT_NE(index, std::string::npos) << repr << " is not in the output: " << out;
        ASSERT_GE(index, last) << repr << " was generated before " << order[i - 1].String() << ": " << out;
        last = index;
    }
}

TEST(GoYaml, CompactSeqIndentDefault) {
    bytes::Buffer buf;
    auto enc = yaml::NewEncoder(buf);
    enc.CompactSeqIndent();
    error err = enc.Encode(std::map<string, std::vector<string>>{{"a", {"b", "c"}}});
    ASSERT_FALSE(err) << "Encode() returned error: " << err;
    err = enc.Close();
    ASSERT_FALSE(err) << "Close() returned error: " << err;
    // The default indent is 4, so these sequence elements get 2 indents as before
    EXPECT_EQ(buf.String().str(), "a:\n  - b\n  - c\n");
}

TEST(GoYaml, CompactSequenceWithSetIndent) {
    bytes::Buffer buf;
    auto enc = yaml::NewEncoder(buf);
    enc.CompactSeqIndent();
    enc.SetIndent(2);
    error err = enc.Encode(std::map<string, std::vector<string>>{{"a", {"b", "c"}}});
    ASSERT_FALSE(err) << "Encode() returned error: " << err;
    err = enc.Close();
    ASSERT_FALSE(err) << "Close() returned error: " << err;
    // The sequence indent is 2, so these sequence elements don't get indented at all
    EXPECT_EQ(buf.String().str(), "a:\n- b\n- c\n");
}

// newlinePlusNormalToNewlinePlusCompact maps the normal encoding (prefixed with a newline)
// to the compact encoding (prefixed with a newline), for test cases in marshalTests
const std::map<std::string, std::string> newlinePlusNormalToNewlinePlusCompact = {
    {"\nv:\n    - A\n    - B\n", "\nv:\n  - A\n  - B\n"},
    {"\nv:\n    - A\n    - |-\n      B\n      C\n", "\nv:\n  - A\n  - |-\n    B\n    C\n"},
    {"\nv:\n    - A\n    - 1\n    - B:\n        - 2\n        - 3\n", "\nv:\n  - A\n  - 1\n  - B:\n      - 2\n      - 3\n"},
    {"\na:\n    - 1\n    - 2\n", "\na:\n  - 1\n  - 2\n"},
    {"\na:\n    b:\n        - c: 1\n          d: 2\n", "\na:\n    b:\n      - c: 1\n        d: 2\n"},
};

TEST(GoYaml, EncoderCompactIndents) {
    const auto& tests = marshalTests();
    for (std::size_t i = 0; i < tests.size(); i++) {
        const auto& item = tests[i];
        bytes::Buffer buf;
        auto enc = yaml::NewEncoder(buf);
        enc.CompactSeqIndent();
        error err = item.encode(enc);
        ASSERT_FALSE(err) << "test " << i << ": Encode() returned error: " << err;
        err = enc.Close();
        ASSERT_FALSE(err) << "test " << i << ": Close() returned error: " << err;

        // Default to expecting the item data
        std::string expected = item.data;
        // If there's a different compact representation, use that
        if (auto it = newlinePlusNormalToNewlinePlusCompact.find("\n" + item.data);
            it != newlinePlusNormalToNewlinePlusCompact.end()) {
            expected = it->second.substr(1);
        }
        EXPECT_EQ(buf.String().str(), expected) << "test " << i;
    }
}

TEST(GoYaml, NewLinePreserved) {
    marshalerValue obj;
    obj.Field.value = "a:\n        b:\n                c: d\n";
    auto [data, err] = yaml::Marshal(obj);
    ASSERT_FALSE(err) << "Marshal() returned error: " << err;
    EXPECT_EQ(std::string(asStringView(data)), "_: |\n    a:\n            b:\n                    c: d\n");

    obj.Field.value = "\na:\n        b:\n                c: d\n";
    std::tie(data, err) = yaml::Marshal(obj);
    ASSERT_FALSE(err) << "Marshal() returned error: " << err;
    // the newline at the start of the file should be preserved
    EXPECT_EQ(std::string(asStringView(data)), "_: |4\n\n    a:\n            b:\n                    c: d\n");
}
