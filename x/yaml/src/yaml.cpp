// After go.yaml.in/yaml/v3 v3.0.5's yaml.go and sorter.go, and go++'s
// yaml::Value (Go's interface{}).
//
// Copyright (c) 2011-2019 Canonical Ltd
// Apache License 2.0 (x/yaml/LICENSE).
#include "internal.hpp"

#include <gopp/strings.hpp>
#include <gopp/unicode.hpp>
#include <gopp/unicode/utf8.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <compare>
#include <format>

namespace gopp::yaml {

using namespace detail;

string TypeError::Error() const {
    std::string s = "yaml: unmarshal errors:\n  ";
    for (std::size_t i = 0; i < Errors.size(); i++) {
        if (i > 0) s += "\n  ";
        s += Errors[i].view();
    }
    return string(s);
}

string ParserError::Error() const {
    if (Line != 0) return string(std::format("yaml: line {}: {}", Line, Message.view()));
    return string::concat("yaml: ", Message);
}

// ---------------------------------------------------------------------------
// Node

bool Node::IsZero() const noexcept {
    return Kind == 0 && Style == 0 && Tag.empty() && Value.empty() && Anchor.empty() && !Alias && Content.empty() &&
           HeadComment.empty() && LineComment.empty() && FootComment.empty() && Line == 0 && Column == 0;
}

string Node::LongTag() const { return longTag(ShortTag().view()); }

string Node::ShortTag() const {
    if (indicatedString()) return string::fromStatic(strTag);
    if (Tag.empty() || Tag == "!") {
        switch (uint32(Kind)) {
        case MappingNode: return string::fromStatic(mapTag);
        case SequenceNode: return string::fromStatic(seqTag);
        case AliasNode:
            if (Alias) return Alias->ShortTag();
            break;
        case ScalarNode: return resolve("", Value.view()).first;
        case 0:
            // Special case to make the zero value convenient.
            if (IsZero()) return string::fromStatic(nullTag);
            break;
        default: break;
        }
        return string();
    }
    return shortTag(Tag.view());
}

bool Node::indicatedString() const {
    return Kind == ScalarNode &&
           (shortTag(Tag.view()) == strTag ||
            ((Tag.empty() || Tag == "!") && (Style & (SingleQuotedStyle | DoubleQuotedStyle | LiteralStyle | FoldedStyle)) != 0));
}

void Node::SetString(std::string_view s) {
    Kind = ScalarNode;
    if (utf8::ValidString(s)) {
        Value = string(s);
        Tag = string::fromStatic(strTag);
    } else {
        Value = encodeBase64(s);
        Tag = string::fromStatic(binaryTag);
    }
    if (Value.find('\n') != string::npos) Style = LiteralStyle;
}

// ---------------------------------------------------------------------------
// Value

namespace {

int compareValues(const Value& a, const Value& b);

int cmp3(auto x, auto y) { return x < y ? -1 : (y < x ? 1 : 0); }

int compareValues(const Value& a, const Value& b) {
    if (a.type() != b.type()) return cmp3(int(a.type()), int(b.type()));
    switch (a.type()) {
    case Value::kind::null: return 0;
    case Value::kind::boolean: return cmp3(a.AsBool(), b.AsBool());
    case Value::kind::integer: return cmp3(a.AsInt(), b.AsInt());
    case Value::kind::unsignedInteger: return cmp3(a.AsUint(), b.AsUint());
    case Value::kind::floating: {
        auto o = std::strong_order(a.AsFloat(), b.AsFloat());
        return o < 0 ? -1 : (o > 0 ? 1 : 0);
    }
    case Value::kind::string: return cmp3(a.AsString().view(), b.AsString().view());
    case Value::kind::time: return a.AsTime().Compare(b.AsTime());
    case Value::kind::sequence: {
        const auto& x = a.AsSequence();
        const auto& y = b.AsSequence();
        for (std::size_t i = 0; i < x.size() && i < y.size(); i++) {
            if (int c = compareValues(x[i], y[i])) return c;
        }
        return cmp3(x.size(), y.size());
    }
    case Value::kind::mapping: {
        const auto& x = a.AsMapping();
        const auto& y = b.AsMapping();
        auto i = x.begin();
        auto j = y.begin();
        for (; i != x.end() && j != y.end(); ++i, ++j) {
            if (int c = compareValues(i->first, j->first)) return c;
            if (int c = compareValues(i->second, j->second)) return c;
        }
        return cmp3(x.size(), y.size());
    }
    }
    return 0;
}

}  // namespace

bool Value::keyLess::operator()(const Value& a, const Value& b) const { return compareValues(a, b) < 0; }

bool operator==(const Value& a, const Value& b) {
    if (a.type() != b.type()) return false;
    switch (a.type()) {
    case Value::kind::null: return true;
    case Value::kind::boolean: return a.AsBool() == b.AsBool();
    case Value::kind::integer: return a.AsInt() == b.AsInt();
    case Value::kind::unsignedInteger: return a.AsUint() == b.AsUint();
    case Value::kind::floating: return a.AsFloat() == b.AsFloat();
    case Value::kind::string: return a.AsString() == b.AsString();
    case Value::kind::time: return a.AsTime().Equal(b.AsTime());
    case Value::kind::sequence: return a.AsSequence() == b.AsSequence();
    case Value::kind::mapping: {
        const auto& x = a.AsMapping();
        const auto& y = b.AsMapping();
        if (x.size() != y.size()) return false;
        for (const auto& [k, v] : x) {
            auto it = y.find(k);
            if (it == y.end() || !(it->second == v)) return false;
        }
        return true;
    }
    }
    return false;
}

const Value& Value::operator[](const Value& key) const {
    static const Value null;
    if (!IsMapping()) return null;
    const auto& m = AsMapping();
    auto it = m.find(key);
    return it == m.end() ? null : it->second;
}

const Value& Value::operator[](std::size_t i) const {
    const auto& s = AsSequence();
    if (i >= s.size()) panic("yaml::Value: index out of range");
    return s[i];
}

std::size_t Value::size() const noexcept {
    if (IsSequence()) return std::get<Sequence>(v_).size();
    if (IsMapping()) return std::get<Mapping>(v_).size();
    return 0;
}

namespace {

std::string formatFloat(double f) { return std::string(strconv::FormatFloat(f, 'g', -1, 64).view()); }

// The keys of a mapping in the order Go's fmt prints them: numbers and
// strings ordered, nil first.
std::vector<const std::pair<const Value, Value>*> fmtSorted(const Value::Mapping& m) {
    std::vector<const std::pair<const Value, Value>*> kv;
    for (const auto& p : m) kv.push_back(&p);
    return kv;  // std::map's order: by kind, then value, as fmt's sort does
}

void writeV(std::string& out, const Value& v) {
    switch (v.type()) {
    case Value::kind::null: out += "<nil>"; break;
    case Value::kind::boolean: out += v.AsBool() ? "true" : "false"; break;
    case Value::kind::integer: out += std::to_string(v.AsInt()); break;
    case Value::kind::unsignedInteger: out += std::to_string(v.AsUint()); break;
    case Value::kind::floating: out += formatFloat(v.AsFloat()); break;
    case Value::kind::string: out += v.AsString().view(); break;
    case Value::kind::time: out += v.AsTime().String().view(); break;
    case Value::kind::sequence: {
        out += '[';
        bool first = true;
        for (const auto& x : v.AsSequence()) {
            if (!first) out += ' ';
            first = false;
            writeV(out, x);
        }
        out += ']';
        break;
    }
    case Value::kind::mapping: {
        out += "map[";
        bool first = true;
        for (auto* p : fmtSorted(v.AsMapping())) {
            if (!first) out += ' ';
            first = false;
            writeV(out, p->first);
            out += ':';
            writeV(out, p->second);
        }
        out += ']';
        break;
    }
    }
}

bool allStringKeys(const Value::Mapping& m) {
    for (const auto& [k, v] : m)
        if (!k.IsString()) return false;
    return true;
}

// Go's %#v of a value in an interface{}: its type and value.
void writeGoSyntax(std::string& out, const Value& v, bool inInterface) {
    switch (v.type()) {
    case Value::kind::null: out += "interface {}(nil)"; break;
    case Value::kind::boolean: out += v.AsBool() ? "true" : "false"; break;
    case Value::kind::integer: out += std::to_string(v.AsInt()); break;
    case Value::kind::unsignedInteger: out += std::format("0x{:x}", v.AsUint()); break;
    case Value::kind::floating: out += formatFloat(v.AsFloat()); break;
    case Value::kind::string: out += strconv::Quote(v.AsString().view()).view(); break;
    case Value::kind::time: out += v.AsTime().GoString().view(); break;
    case Value::kind::sequence: {
        out += "[]interface {}{";
        bool first = true;
        for (const auto& x : v.AsSequence()) {
            if (!first) out += ", ";
            first = false;
            writeGoSyntax(out, x, true);
        }
        out += '}';
        break;
    }
    case Value::kind::mapping: {
        out += allStringKeys(v.AsMapping()) ? "map[string]interface {}{" : "map[interface {}]interface {}{";
        bool first = true;
        for (auto* p : fmtSorted(v.AsMapping())) {
            if (!first) out += ", ";
            first = false;
            writeGoSyntax(out, p->first, true);
            out += ':';
            writeGoSyntax(out, p->second, true);
        }
        out += '}';
        break;
    }
    }
    (void)inInterface;
}

}  // namespace

string Value::String() const {
    std::string out;
    writeV(out, *this);
    return string(out);
}

namespace detail {

string goSyntax(const Value& v) {
    std::string out;
    writeGoSyntax(out, v, false);
    return string(out);
}

string goTypeName(const Value& v) {
    if (v.IsSequence()) return "[]interface {}";
    if (v.IsMapping()) return allStringKeys(v.AsMapping()) ? "map[string]interface {}" : "map[interface {}]interface {}";
    return "interface {}";
}

// ---------------------------------------------------------------------------
// sorter.go

namespace {

// reflect.Kind's numbers, which order keys of different kinds.
int reflectKind(const Value& v) {
    switch (v.type()) {
    case Value::kind::boolean: return 1;           // Bool
    case Value::kind::integer: return 2;           // Int
    case Value::kind::unsignedInteger: return 11;  // Uint64
    case Value::kind::floating: return 14;         // Float64
    case Value::kind::null: return 20;             // Interface (nil)
    case Value::kind::mapping: return 21;          // Map
    case Value::kind::sequence: return 23;         // Slice
    case Value::kind::string: return 24;           // String
    case Value::kind::time: return 25;             // Struct
    }
    return 0;
}

// keyFloat returns a float value for v if it is a number/bool
// and whether it is a number/bool or not.
std::pair<double, bool> keyFloat(const Value& v) {
    switch (v.type()) {
    case Value::kind::integer: return {double(v.AsInt()), true};
    case Value::kind::floating: return {v.AsFloat(), true};
    case Value::kind::unsignedInteger: return {double(v.AsUint()), true};
    case Value::kind::boolean: return {v.AsBool() ? 1.0 : 0.0, true};
    default: return {0, false};
    }
}

// numLess returns whether a < b.
// a and b must necessarily have the same kind.
bool numLess(const Value& a, const Value& b) {
    switch (a.type()) {
    case Value::kind::integer: return a.AsInt() < b.AsInt();
    case Value::kind::floating: return a.AsFloat() < b.AsFloat();
    case Value::kind::unsignedInteger: return a.AsUint() < b.AsUint();
    case Value::kind::boolean: return !a.AsBool() && b.AsBool();
    default: break;
    }
    panic("not a number");
}

std::vector<rune> runes(std::string_view s) {
    std::vector<rune> r;
    while (!s.empty()) {
        auto [c, size] = utf8::DecodeRuneInString(s);
        r.push_back(c);
        s.remove_prefix(std::size_t(size));
    }
    return r;
}

}  // namespace

bool keyListLess(const Value& a, const Value& b) {
    int ak = reflectKind(a);
    int bk = reflectKind(b);
    auto [af, aok] = keyFloat(a);
    auto [bf, bok] = keyFloat(b);
    if (aok && bok) {
        if (af != bf) return af < bf;
        if (ak != bk) return ak < bk;
        return numLess(a, b);
    }
    if (ak != 24 || bk != 24) return ak < bk;
    std::vector<rune> ar = runes(a.AsString().view()), br = runes(b.AsString().view());
    bool digits = false;
    for (std::size_t i = 0; i < ar.size() && i < br.size(); i++) {
        if (ar[i] == br[i]) {
            digits = unicode::IsDigit(ar[i]);
            continue;
        }
        bool al = unicode::IsLetter(ar[i]);
        bool bl = unicode::IsLetter(br[i]);
        if (al && bl) return ar[i] < br[i];
        if (al || bl) {
            if (digits) return al;
            else return bl;
        }
        std::size_t ai, bi;
        int64 an = 0, bn = 0;
        if (ar[i] == '0' || br[i] == '0') {
            for (std::ptrdiff_t j = std::ptrdiff_t(i) - 1; j >= 0 && unicode::IsDigit(ar[std::size_t(j)]); j--) {
                if (ar[std::size_t(j)] != '0') {
                    an = 1;
                    bn = 1;
                    break;
                }
            }
        }
        for (ai = i; ai < ar.size() && unicode::IsDigit(ar[ai]); ai++) an = an * 10 + int64(ar[ai] - '0');
        for (bi = i; bi < br.size() && unicode::IsDigit(br[bi]); bi++) bn = bn * 10 + int64(br[bi] - '0');
        if (an != bn) return an < bn;
        if (ai != bi) return ai < bi;
        return ar[i] < br[i];
    }
    return ar.size() < br.size();
}

// ---------------------------------------------------------------------------
// The run-time part of getStructInfo.

bool structBuilder::parseTag(std::string_view member, std::string_view tag, fieldInfo& info, bool& inline_, bool& skip) {
    if (tag == "-") {
        skip = true;
        return true;
    }
    std::string_view key = tag;
    if (auto comma = tag.find(','); comma != std::string_view::npos) {
        key = tag.substr(0, comma);
        std::string_view rest = tag.substr(comma + 1);
        while (true) {
            auto next = rest.find(',');
            std::string_view flag = rest.substr(0, next);
            if (flag == "omitempty") {
                info.OmitEmpty = true;
            } else if (flag == "flow") {
                info.Flow = true;
            } else if (flag == "inline") {
                inline_ = true;
            } else {
                err = string(std::format("unsupported flag {} in tag {} of type {}", strconv::Quote(flag).view(),
                                         strconv::Quote(tag).view(), typeName));
                return false;
            }
            if (next == std::string_view::npos) break;
            rest = rest.substr(next + 1);
        }
    }
    if (!key.empty()) {
        info.Key = string(key);
    } else {
        std::string lower(member);
        for (char& c : lower) c = char(std::tolower(static_cast<unsigned char>(c)));
        info.Key = string(lower);
    }
    return true;
}

bool structBuilder::add(fieldInfo f) {
    if (info.FieldsMap.contains(f.Key)) {
        err = "duplicated key '" + f.Key + "' in struct " + string(typeName);
        return false;
    }
    f.Id = int(info.FieldsList.size());
    info.FieldsMap[f.Key] = f;
    info.FieldsList.push_back(std::move(f));
    return true;
}

bool structBuilder::addInline(fieldStep step, int num, const structInfo& inner) {
    (void)num;
    for (const auto& u : inner.InlineUnmarshalers) {
        inlineUnmarshaler v = u;
        v.path.insert(v.path.begin(), step);
        info.InlineUnmarshalers.push_back(std::move(v));
    }
    for (fieldInfo finfo : inner.FieldsList) {
        if (info.FieldsMap.contains(finfo.Key)) {
            err = "duplicated key '" + finfo.Key + "' in struct " + string(typeName);
            return false;
        }
        finfo.path.insert(finfo.path.begin(), step);
        finfo.Id = int(info.FieldsList.size());
        info.FieldsMap[finfo.Key] = finfo;
        info.FieldsList.push_back(std::move(finfo));
    }
    return true;
}

}  // namespace detail

}  // namespace gopp::yaml
