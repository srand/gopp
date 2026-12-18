// The yaml package: YAML 1.2 (and much of 1.1) for go++, ported from
// go.yaml.in/yaml/v3 v3.0.5 (the maintained gopkg.in/yaml.v3), with C++26
// reflection in place of Go's, as encoding/json has.
//
// Structs map to YAML mappings without extra code: their public data
// members are the fields, keyed by the member's name in lower case, as in
// Go. Go's struct tags are annotations:
//
//     struct config {
//         string name;
//         [[=yaml::tag("addr,omitempty")]] string address;
//         [[=yaml::tag("tags,flow")]] std::vector<string> tags;
//         [[=yaml::tag(",inline")]] base common;
//         [[=yaml::tag("-")]] string secret;
//     };
//
//     auto [data, err] = yaml::Marshal(cfg);
//     config c;
//     err = yaml::Unmarshal(data, &c);
//
// Supported: bool, integers, floating point, strings, enums (as their
// integers), sequences (std::vector, gopp::slice, std::array), maps
// (std::map, std::unordered_map; encoded sorted by key, as Go's are),
// std::optional, gopp::ptr, std::shared_ptr and std::unique_ptr (null when
// empty, like Go's *T), structs, yaml::Node, yaml::Value (Go's interface{}
// after decoding: null, bool, int, uint64, float64, string, time.Time, a
// sequence or a mapping), time::Time and time::Duration, and types with
// UnmarshalYAML/MarshalYAML (yaml.Unmarshaler and yaml.Marshaler),
// UnmarshalText/MarshalText (encoding.TextUnmarshaler and TextMarshaler),
// or IsZero (yaml.IsZeroer).
//
// Where go++ differs from Go:
//  - Go's interface{} is yaml::Value. Decoded mappings are Value mappings
//    whatever their keys, where Go makes map[string]interface{} when all
//    keys are strings and map[interface{}]interface{} otherwise.
//  - Type names in error messages are C++'s ("int", "gopp::string").
//  - A struct's base classes aren't fields: use a member with ",inline".
//  - Go's obsolete Unmarshaler, UnmarshalYAML(func(interface{}) error), is
//    UnmarshalYAML(yaml::UnmarshalFunc).
//  - Errors in a struct's tags (an unknown flag, a duplicated key, ",inline"
//    on a field that isn't a struct or a map) make Marshal and Unmarshal
//    panic, as in Go, but go++'s panic can't be recovered.
//  - A yaml::Node passed by value to Marshal or Encode is treated as Go's
//    *yaml.Node: a DocumentNode is written as that document.
//  - Node.Alias and Node.Content hold gopp::ptr<Node>. An anchor whose own
//    content refers to it (&a [*a]) makes a cycle of references, which
//    isn't freed.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>
#include <gopp/time.hpp>

#include <algorithm>
#include <array>
#include <compare>
#include <concepts>
#include <cstdint>
#include <format>
#include <limits>
#include <map>
#include <memory>
#include <meta>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>
#endif

namespace gopp::yaml {

class Node;
class Value;

// ---------------------------------------------------------------------------
// Errors

// yaml.TypeError: returned by Unmarshal when one or more fields in the YAML
// document can't be decoded into the requested types. The value is still
// decoded partially.
struct TypeError : errorInterface {
    std::vector<string> Errors;
    TypeError() = default;
    explicit TypeError(std::vector<string> errs) : Errors(std::move(errs)) {}
    string Error() const override;
};

// yaml.ParserError, from go.yaml.in/yaml/v4 (v4.0.0-rc.2): what Unmarshal,
// Decoder.Decode and Node decoding return when the text isn't valid YAML.
// Its Error() is v3's message, "yaml: line N: problem" ("yaml: problem"
// when Line is 0). go++ adds Column, which v4.0.0-rc.2 doesn't have.
//
// Line is the line v3's message names, 0 when it names none: the line of
// the problem's context (the token being scanned, the block being parsed)
// if it isn't on the first line, otherwise of the problem itself. Column
// is the 1-based column of that same position, 0 when Line is 0. Scanner
// errors (a character that can't start a token, a tab in indentation)
// count lines from 1; parser errors (a missing key or node), as in v3,
// name the line before the one Column is on.
struct ParserError : errorInterface {
    string Message;
    int Line = 0;
    int Column = 0;
    ParserError() = default;
    ParserError(string message, int line, int column) : Message(std::move(message)), Line(line), Column(column) {}
    string Error() const override;
};

// ---------------------------------------------------------------------------
// Annotations

// A field's YAML options, as in a Go struct tag `yaml:"..."`: "key",
// "key,omitempty", ",flow", ",inline", or "-" to skip the field.
struct tag {
    char spec[128]{};
    consteval tag(const char* s) {
        std::size_t n = 0;
        while (s[n]) {
            if (n + 1 >= sizeof(spec)) throw "yaml::tag too long";
            spec[n] = s[n];
            n++;
        }
    }
};

// ---------------------------------------------------------------------------
// Value: Go's interface{} as Unmarshal fills it.

class Value {
public:
    struct keyLess {
        bool operator()(const Value& a, const Value& b) const;
    };
    using Sequence = std::vector<Value>;
    using Mapping = std::map<Value, Value, keyLess>;
    enum class kind { null, boolean, integer, unsignedInteger, floating, string, time, sequence, mapping };

    Value() noexcept = default;
    Value(std::nullptr_t) noexcept {}
    Value(bool b) noexcept : v_(b) {}
    template <typename N>
        requires(std::is_integral_v<N> && std::is_signed_v<N> && !std::is_same_v<N, bool> && !std::is_same_v<N, char>)
    Value(N n) noexcept : v_(static_cast<int64>(n)) {}
    template <typename N>
        requires(std::is_integral_v<N> && std::is_unsigned_v<N> && !std::is_same_v<N, bool>)
    Value(N n) noexcept : v_(static_cast<uint64>(n)) {}
    Value(double f) noexcept : v_(f) {}
    Value(float f) noexcept : v_(static_cast<double>(f)) {}
    Value(const char* s) : v_(gopp::string(s)) {}
    Value(gopp::string s) : v_(std::move(s)) {}
    Value(std::string_view s) : v_(gopp::string(s)) {}
    Value(const std::string& s) : v_(gopp::string(s)) {}
    Value(time::Time t) : v_(t) {}
    Value(Sequence s) : v_(std::move(s)) {}
    Value(Mapping m) : v_(std::move(m)) {}
    // A mapping of the given key and value pairs.
    Value(std::initializer_list<std::pair<const Value, Value>> m) : v_(Mapping(m)) {}

    kind type() const noexcept { return static_cast<kind>(v_.index()); }
    bool IsNull() const noexcept { return v_.index() == 0; }
    bool IsBool() const noexcept { return v_.index() == 1; }
    bool IsInt() const noexcept { return v_.index() == 2; }
    bool IsUint() const noexcept { return v_.index() == 3; }
    bool IsFloat() const noexcept { return v_.index() == 4; }
    bool IsString() const noexcept { return v_.index() == 5; }
    bool IsTime() const noexcept { return v_.index() == 6; }
    bool IsSequence() const noexcept { return v_.index() == 7; }
    bool IsMapping() const noexcept { return v_.index() == 8; }

    // Accessors panic if the value has another kind.
    bool AsBool() const { return get<bool>(); }
    int64 AsInt() const { return get<int64>(); }
    uint64 AsUint() const { return get<uint64>(); }
    double AsFloat() const { return get<double>(); }
    const gopp::string& AsString() const { return get<gopp::string>(); }
    const time::Time& AsTime() const { return get<time::Time>(); }
    const Sequence& AsSequence() const { return get<Sequence>(); }
    Sequence& AsSequence() { return get<Sequence>(); }
    const Mapping& AsMapping() const { return get<Mapping>(); }
    Mapping& AsMapping() { return get<Mapping>(); }

    // The value of key in a mapping; a null value if missing or not a
    // mapping.
    const Value& operator[](const Value& key) const;
    // Element i of a sequence; panics when out of range.
    const Value& operator[](std::size_t i) const;
    // Elements of a sequence or entries of a mapping; 0 otherwise.
    std::size_t size() const noexcept;

    // Go's reflect.DeepEqual for the values Unmarshal makes: kinds must
    // match (an int isn't a uint64), times are equal instants, NaN isn't
    // equal to itself.
    friend bool operator==(const Value& a, const Value& b);

    // A Go-like rendering for messages: "map[a:1]", "[1 2]", "<nil>".
    string String() const;

private:
    template <typename T>
    T& get() {
        if (auto* p = std::get_if<T>(&v_)) return *p;
        panic("yaml::Value: wrong kind");
    }
    template <typename T>
    const T& get() const {
        if (auto* p = std::get_if<T>(&v_)) return *p;
        panic("yaml::Value: wrong kind");
    }

    std::variant<std::nullptr_t, bool, int64, uint64, double, gopp::string, time::Time, Sequence, Mapping> v_;
};

// ---------------------------------------------------------------------------
// Node

// yaml.Kind
enum Kind : uint32 {
    DocumentNode = 1 << 0,
    SequenceNode = 1 << 1,
    MappingNode = 1 << 2,
    ScalarNode = 1 << 3,
    AliasNode = 1 << 4,
};

// yaml.Style
enum Style : uint32 {
    TaggedStyle = 1 << 0,
    DoubleQuotedStyle = 1 << 1,
    SingleQuotedStyle = 1 << 2,
    LiteralStyle = 1 << 3,
    FoldedStyle = 1 << 4,
    FlowStyle = 1 << 5,
};
constexpr Style operator|(Style a, Style b) noexcept { return Style(uint32(a) | uint32(b)); }
constexpr Style operator&(Style a, Style b) noexcept { return Style(uint32(a) & uint32(b)); }
constexpr Style operator~(Style a) noexcept { return Style(~uint32(a)); }
constexpr Style& operator|=(Style& a, Style b) noexcept { return a = a | b; }
constexpr Style& operator&=(Style& a, Style b) noexcept { return a = a & b; }

// yaml.Node: an element in the YAML document hierarchy. While documents
// are typically decoded into and encoded from higher level types, such as
// structs and maps, Node is an intermediate representation that allows
// detailed control over the content being decoded or encoded.
//
// Values use Node as they would any other type:
//
//     struct person { string name; yaml::Node address; };
//     err = yaml::Unmarshal(data, &p);
//
// or by itself: yaml::Node n; err = yaml::Unmarshal(data, &n);
class Node : public object {
public:
    // Whether the node is a document, a mapping, a sequence, a scalar
    // value, or an alias to another node.
    yaml::Kind Kind{};
    // The node's appearance in the tree.
    yaml::Style Style{};
    // The YAML tag defining the data type for the value. When decoding, it
    // is always the resolved tag, even when it wasn't explicitly provided
    // in the YAML content. When encoding, if unset the value type is implied
    // from the node's properties, and if set it is only written if
    // TaggedStyle is used or the implicit tag differs from it.
    string Tag;
    // The unescaped and unquoted representation of the value.
    string Value;
    // The anchor name for this node, which allows aliases to point to it.
    string Anchor;
    // The node that this alias points to. Only valid when Kind is
    // AliasNode.
    ptr<Node> Alias;
    // The contained nodes for documents, mappings, and sequences.
    std::vector<ptr<Node>> Content;
    // Comments in the lines preceding the node and not separated by an
    // empty line.
    string HeadComment;
    // Comments at the end of the line where the node is.
    string LineComment;
    // Comments following the node and before empty lines.
    string FootComment;
    // The node's position in the decoded YAML text; not used when encoding.
    int Line = 0;
    int Column = 0;

    // Whether the node has all of its fields unset.
    bool IsZero() const noexcept;
    // The long form of the tag that indicates the data type for the node.
    // If Tag isn't set, one is computed from the node's properties.
    string LongTag() const;
    // The short form of the tag that indicates the data type for the node.
    // If Tag isn't set, one is computed from the node's properties.
    string ShortTag() const;
    // Sets the node to a string value, with a style that suits its content.
    void SetString(std::string_view s);

    // Decodes the node into *v (Go's Node.Decode).
    template <typename T>
    error Decode(T* v);
    // Encodes v and stores its representation in the node (Go's
    // Node.Encode).
    template <typename T>
    error Encode(const T& v);

    // Internal: Go's indicatedString.
    bool indicatedString() const;
};

// ---------------------------------------------------------------------------
// Interfaces, as concepts

class UnmarshalFunc;

// yaml.Unmarshaler: types that decode themselves from a node.
template <typename T>
concept Unmarshaler = requires(T& t, Node* n) {
    { t.UnmarshalYAML(n) } -> std::convertible_to<error>;
};

// Go's obsoleteUnmarshaler: UnmarshalYAML(unmarshal func(interface{}) error).
template <typename T>
concept obsoleteUnmarshaler = !Unmarshaler<T> && requires(T& t, const UnmarshalFunc& f) {
    { t.UnmarshalYAML(f) } -> std::convertible_to<error>;
};

// yaml.Marshaler: types that return the value to marshal in their place.
// MarshalYAML returns {value, err}; a null pointer or a null Value is
// written as null.
template <typename T>
concept Marshaler = requires(const T& t) {
    { std::get<1>(t.MarshalYAML()) } -> std::convertible_to<error>;
};

// yaml.IsZeroer: decides omitempty.
template <typename T>
concept IsZeroer = requires(const T& t) {
    { t.IsZero() } -> std::convertible_to<bool>;
};

// encoding.TextMarshaler and TextUnmarshaler.
template <typename T>
concept textMarshaler = requires(const T& t) {
    { t.MarshalText() } -> std::convertible_to<std::pair<slice<byte>, error>>;
};
template <typename T>
concept textUnmarshaler = requires(T& t, std::span<const byte> b) {
    { t.UnmarshalText(b) } -> std::convertible_to<error>;
};

// ---------------------------------------------------------------------------
// Implementation details used by the templates below.

namespace detail {

// The panic of Go's fail and failf, caught by handleErr.
struct yamlError {
    error err;
};
[[noreturn]] void fail(error err);
// Fails with "yaml: " + msg.
[[noreturn]] void failf(std::string_view msg);

inline constexpr std::string_view nullTag = "!!null";
inline constexpr std::string_view boolTag = "!!bool";
inline constexpr std::string_view strTag = "!!str";
inline constexpr std::string_view intTag = "!!int";
inline constexpr std::string_view floatTag = "!!float";
inline constexpr std::string_view timestampTag = "!!timestamp";
inline constexpr std::string_view seqTag = "!!seq";
inline constexpr std::string_view mapTag = "!!map";
inline constexpr std::string_view binaryTag = "!!binary";
inline constexpr std::string_view mergeTag = "!!merge";

string shortTag(std::string_view tag);
string longTag(std::string_view tag);
// resolve: the tag and value of a scalar with the given tag (or none).
std::pair<string, Value> resolve(std::string_view tag, std::string_view in);
bool isMerge(const Node* n);

template <typename T>
consteval std::string_view typeName() {
    return std::define_static_string(std::meta::display_string_of(^^T));
}

// The libyaml parser that builds nodes, Go's parser in decode.go.
class parser;
struct parserDeleter {
    void operator()(parser* p) const noexcept;
};
using parserPtr = std::unique_ptr<parser, parserDeleter>;
parserPtr newParser(std::span<const byte> b);
parserPtr newParserFromReader(io::Reader& r);
// The next node of the stream, or null at its end.
ptr<Node> parse(parser& p);

// ---------------------------------------------------------------------------
// Type categories

template <typename T>
struct isSlice : std::false_type {};
template <typename T>
struct isSlice<gopp::slice<T>> : std::true_type {};
template <typename T>
struct isVector : std::false_type {};
template <typename T, typename A>
struct isVector<std::vector<T, A>> : std::true_type {};
template <typename T>
struct isStdArray : std::false_type {};
template <typename T, std::size_t N>
struct isStdArray<std::array<T, N>> : std::true_type {};
template <typename T>
struct isMap : std::false_type {};
template <typename K, typename V, typename C, typename A>
struct isMap<std::map<K, V, C, A>> : std::true_type {};
template <typename K, typename V, typename H, typename E, typename A>
struct isMap<std::unordered_map<K, V, H, E, A>> : std::true_type {};
template <typename T>
struct isOptional : std::false_type {};
template <typename T>
struct isOptional<std::optional<T>> : std::true_type {};
// Pointers: gopp::ptr, std::shared_ptr and std::unique_ptr, like Go's *T.
template <typename T>
struct isPtr : std::false_type {};
template <typename T>
struct isPtr<gopp::ptr<T>> : std::true_type {};
template <typename T>
struct isPtr<std::shared_ptr<T>> : std::true_type {};
template <typename T, typename D>
struct isPtr<std::unique_ptr<T, D>> : std::true_type {};

template <typename T>
concept pointerLike = isPtr<T>::value || isOptional<T>::value;

template <typename T>
concept stringLike = std::is_same_v<T, gopp::string> || std::is_same_v<T, std::string>;

template <typename T>
concept sequenceLike = isSlice<T>::value || isVector<T>::value || isStdArray<T>::value;

template <typename P>
void allocate(P& p) {
    if constexpr (isOptional<P>::value) {
        p.emplace();
    } else {
        using E = typename P::element_type;
        if constexpr (std::is_same_v<P, gopp::ptr<E>>) p = make_ptr<E>();
        else if constexpr (std::is_same_v<P, std::shared_ptr<E>>) p = std::make_shared<E>();
        else p = P(new E());
    }
}

// The pointee of a pointer or optional.
template <typename P>
using pointee = std::remove_cvref_t<decltype(*std::declval<P&>())>;

// The pointee of a pointer or optional, or T itself.
template <typename T>
struct derefType {
    using type = T;
};
template <typename T>
    requires(isPtr<T>::value || isOptional<T>::value)
struct derefType<T> {
    using type = pointee<T>;
};

template <typename T>
concept structLike = std::is_class_v<T> && !pointerLike<T> && !sequenceLike<T> && !isMap<T>::value && !stringLike<T> &&
                     !std::is_same_v<T, std::string_view> &&
                     !std::is_same_v<T, Value> && !std::is_same_v<T, Node> && !std::is_same_v<T, time::Time> &&
                     !std::is_same_v<T, time::Duration>;

// ---------------------------------------------------------------------------
// Struct fields by reflection: Go's getStructInfo, built once per type at
// run time from what reflection finds at compile time, so that errors in
// tags are reported as Go reports them.

class decoder;
class encoder;

// A step from a struct to one of its fields; for an inlined pointer, alloc
// says whether to allocate it if null (decoding) or return null (encoding).
using fieldStep = void* (*)(void* s, bool alloc);

struct fieldInfo {
    string Key;
    int Num = 0;
    bool OmitEmpty = false;
    bool Flow = false;
    // Id holds the unique field identifier, so we can cheaply check for
    // field duplicates without maintaining an extra map.
    int Id = 0;
    // The path from the struct to the field: one step unless the field is
    // part of an inlined struct (Go's Inline).
    std::vector<fieldStep> path;
    bool (*unmarshal)(decoder& d, Node* n, void* field) = nullptr;
    void (*marshal)(encoder& e, const void* field) = nullptr;
    bool (*isZero)(const void* field) = nullptr;
};

struct inlineUnmarshaler {
    std::vector<fieldStep> path;
    void (*prepare)(decoder& d, Node* n, void* field) = nullptr;
};

struct structInfo {
    std::unordered_map<string, fieldInfo> FieldsMap;
    std::vector<fieldInfo> FieldsList;
    // InlineMap is the number of the field in the struct that contains an
    // ,inline map, or -1 if there's none.
    int InlineMap = -1;
    fieldStep inlineMapField = nullptr;
    // Decodes value into the inline map under key.
    void (*inlineMapSet)(decoder& d, void* m, const string& key, Node* value) = nullptr;
    std::size_t (*inlineMapLen)(const void* m) = nullptr;
    void (*inlineMapMarshal)(encoder& e, const void* m, const structInfo& sinfo) = nullptr;
    // InlineUnmarshalers holds the inlined fields that contain unmarshaler
    // values.
    std::vector<inlineUnmarshaler> InlineUnmarshalers;
};

template <typename T>
consteval auto fieldsOf() {
    return std::define_static_array(std::meta::nonstatic_data_members_of(^^T, std::meta::access_context::unprivileged()));
}

template <std::meta::info M>
consteval std::string_view tagOf() {
    for (std::meta::info a : std::meta::annotations_of_with_type(M, ^^yaml::tag)) {
        yaml::tag t = std::meta::extract<yaml::tag>(a);
        return std::define_static_string(std::string_view(t.spec));
    }
    return "";
}

template <std::meta::info M>
consteval std::string_view nameOf() {
    return std::define_static_string(std::meta::identifier_of(M));
}

template <typename T>
const structInfo& getStructInfo();

template <typename T>
bool unmarshal(decoder& d, Node* n, T& out);
template <typename T>
void marshal(encoder& e, std::string_view tag, const T& in);
template <typename T>
bool isZero(const T& v);
template <typename T>
void prepareInline(decoder& d, Node* n, void* field);

template <typename T, std::meta::info M>
void* memberStep(void* s, bool) {
    return &(static_cast<T*>(s)->[:M:]);
}

template <typename T, std::meta::info M>
void* inlineStep(void* s, bool alloc) {
    auto& f = static_cast<T*>(s)->[:M:];
    using F = std::remove_cvref_t<decltype(f)>;
    if constexpr (pointerLike<F>) {
        if (!f) {
            if (!alloc) return nullptr;
            allocate(f);
        }
        if constexpr (isPtr<F>::value) {
            return f.get();
        } else {
            return &*f;
        }
    } else {
        return &f;
    }
}

template <typename F>
bool unmarshalField(decoder& d, Node* n, void* f) {
    return unmarshal(d, n, *static_cast<F*>(f));
}
template <typename F>
void marshalField(encoder& e, const void* f) {
    marshal(e, "", *static_cast<const F*>(f));
}
template <typename F>
bool isZeroField(const void* f) {
    return isZero(*static_cast<const F*>(f));
}

template <typename M>
void inlineMapSetOf(decoder& d, void* m, const string& key, Node* value);
template <typename M>
std::size_t inlineMapLenOf(const void* m) {
    return static_cast<const M*>(m)->size();
}
template <typename M>
void inlineMapMarshalOf(encoder& e, const void* m, const structInfo& sinfo);

// The run-time part of getStructInfo, shared by all types.
struct structBuilder {
    std::string_view typeName;
    structInfo info;
    // Go's error result, which the callers panic with.
    string err;

    // Parses a field's tag into key and flags; false (with err set) if
    // the tag has an unsupported flag. skip is set for "-".
    bool parseTag(std::string_view member, std::string_view spec, fieldInfo& f, bool& inline_, bool& skip);
    // Adds a field; false (with err set) on a duplicated key.
    bool add(fieldInfo f);
    // Adds the fields of an inlined struct; false on a duplicated key.
    bool addInline(fieldStep step, int num, const structInfo& inner);
};

template <typename T>
structInfo buildStructInfo() {
    structBuilder b{typeName<T>(), {}, {}};
    [[maybe_unused]] int num = 0;
    bool failed = false;
    template for (constexpr std::meta::info m : fieldsOf<T>()) {
        int i = num++;
        if (!failed) {
            using F = std::remove_cvref_t<typename[:std::meta::type_of(m):]>;
            fieldInfo info;
            info.Num = i;
            bool inline_ = false, skip = false;
            if (!b.parseTag(nameOf<m>(), tagOf<m>(), info, inline_, skip)) {
                failed = true;
            } else if (skip) {
                // the field is ignored
            } else if (inline_) {
                if constexpr (isMap<F>::value) {
                    if (b.info.InlineMap >= 0) {
                        b.err = "multiple ,inline maps in struct " + string(b.typeName);
                        failed = true;
                    } else if constexpr (!std::is_same_v<typename F::key_type, gopp::string> &&
                                         !std::is_same_v<typename F::key_type, std::string>) {
                        b.err = "option ,inline needs a map with string keys in struct " + string(b.typeName);
                        failed = true;
                    } else {
                        b.info.InlineMap = i;
                        b.info.inlineMapField = &memberStep<T, m>;
                        b.info.inlineMapSet = &inlineMapSetOf<F>;
                        b.info.inlineMapLen = &inlineMapLenOf<F>;
                        b.info.inlineMapMarshal = &inlineMapMarshalOf<F>;
                    }
                } else {
                    using S = typename derefType<F>::type;
                    if constexpr (!structLike<S>) {
                        b.err = "option ,inline may only be used on a struct or map field";
                        failed = true;
                    } else if constexpr (Unmarshaler<S> || obsoleteUnmarshaler<S>) {
                        inlineUnmarshaler u;
                        u.path.push_back(&inlineStep<T, m>);
                        u.prepare = &prepareInline<S>;
                        b.info.InlineUnmarshalers.push_back(std::move(u));
                    } else {
                        if (!b.addInline(&inlineStep<T, m>, i, getStructInfo<S>())) failed = true;
                    }
                }
            } else {
                info.path = {&memberStep<T, m>};
                info.unmarshal = &unmarshalField<F>;
                info.marshal = &marshalField<F>;
                info.isZero = &isZeroField<F>;
                if (!b.add(std::move(info))) failed = true;
            }
        }
    }
    if (failed) panic(b.err.view());
    return std::move(b.info);
}

// Go's getStructInfo, cached per type. Errors in tags panic, as they do
// in Go's callers.
template <typename T>
const structInfo& getStructInfo() {
    static const structInfo info = buildStructInfo<T>();
    return info;
}

// ---------------------------------------------------------------------------
// Decoding: Go's decoder in decode.go.

class decoder {
public:
    Node* doc = nullptr;
    std::unordered_set<const Node*> aliases;
    std::vector<string> terrors;

    bool knownFields = false;
    bool uniqueKeys = true;
    int decodeCount = 0;
    int aliasCount = 0;
    int aliasDepth = 0;

    // Go's mergedFields map, which is nil outside of merges.
    std::optional<std::set<Value, Value::keyLess>> mergedFields;

    // The counting at the start of Go's unmarshal, which fails on
    // excessive aliasing.
    void count();
    void terror(const Node* n, std::string_view tag, std::string_view type);
    // Go's callUnmarshaler, for the error UnmarshalYAML returned.
    bool unmarshalerResult(error err);
    // The duplicate-key check of Go's mapping; false if any was found.
    bool checkUniqueKeys(const Node* n);
    // The tag and value of a scalar node, with !!binary decoded, as Go's
    // scalar computes them.
    std::pair<string, Value> resolveScalar(const Node* n);
    // Go's failf for the alias that contains itself, and the bookkeeping
    // around decoding an alias.
    void enterAlias(const Node* n);
    void leaveAlias(const Node* n);
    // Whether a key was merged already (and records it): Go's
    // get/setPossiblyUnhashableKey on mergedFields.
    bool mergedKey(const Value& k);
    bool mergedString(const string& k) { return mergedKey(Value(k)); }
};

template <typename T>
bool null(decoder& d, T& out) {
    if constexpr (std::is_same_v<T, Value>) {
        out = Value();
        return true;
    } else if constexpr (pointerLike<T>) {
        out.reset();
        return true;
    } else if constexpr (isMap<T>::value || isVector<T>::value) {
        out.clear();
        return true;
    } else if constexpr (isSlice<T>::value) {
        out = T();
        return true;
    } else {
        return false;
    }
}

template <typename T>
bool callUnmarshaler(decoder& d, Node* n, T& u) {
    return d.unmarshalerResult(u.UnmarshalYAML(n));
}

}  // namespace detail

// The function an obsolete Unmarshaler gets: decodes the node into *v and
// returns a TypeError for what didn't fit, as Go's func(interface{}) error.
class UnmarshalFunc {
public:
    UnmarshalFunc(detail::decoder& d, Node* n) noexcept : d_(&d), n_(n) {}
    template <typename V>
    error operator()(V* v) const;

private:
    detail::decoder* d_;
    Node* n_;
};

namespace detail {

template <typename T>
bool callObsoleteUnmarshaler(decoder& d, Node* n, T& u) {
    return d.unmarshalerResult(u.UnmarshalYAML(UnmarshalFunc(d, n)));
}

// Go's prepare, after the null check: dereferences (allocating) pointers
// and calls UnmarshalYAML. Returns whether it unmarshaled, and if so good.
template <typename T>
std::pair<bool, bool> prepare(decoder& d, Node* n, T& out);

template <typename T>
bool decodeKind(decoder& d, Node* n, T& out);

// Pointers are allocated and followed, and the pointee decoded as Go's
// unmarshal does after prepare.
template <typename T>
bool prepared(decoder& d, Node* n, T& out) {
    if constexpr (std::is_same_v<T, Node>) {
        // A pointer to a Node, which Go's prepare leaves to decodeKind: the
        // node, as for a Node.
        out = *n;
        return true;
    } else if constexpr (pointerLike<T>) {
        if (!out) allocate(out);
        return prepared(d, n, *out);
    } else if constexpr (Unmarshaler<T>) {
        return callUnmarshaler(d, n, out);
    } else if constexpr (obsoleteUnmarshaler<T>) {
        return callObsoleteUnmarshaler(d, n, out);
    } else {
        return decodeKind(d, n, out);
    }
}

// Go's prepare for an inlined field that unmarshals itself.
template <typename T>
void prepareInline(decoder& d, Node* n, void* field) {
    if (n->ShortTag() == nullTag) return;
    T& out = *static_cast<T*>(field);
    if constexpr (Unmarshaler<T>) callUnmarshaler(d, n, out);
    else if constexpr (obsoleteUnmarshaler<T>) callObsoleteUnmarshaler(d, n, out);
}

template <typename T>
bool document(decoder& d, Node* n, T& out) {
    if (n->Content.size() == 1) {
        d.doc = n;
        unmarshal(d, n->Content[0].get(), out);
        return true;
    }
    return false;
}

template <typename T>
bool alias(decoder& d, Node* n, T& out) {
    d.enterAlias(n);
    bool good = unmarshal(d, n->Alias.get(), out);
    d.leaveAlias(n);
    return good;
}

// Go's decoder.unmarshal.
template <typename T>
bool unmarshal(decoder& d, Node* n, T& out) {
    d.count();
    if constexpr (std::is_same_v<T, Node>) {
        out = *n;
        return true;
    } else {
        if (n->Kind == DocumentNode) return document(d, n, out);
        if (n->Kind == AliasNode) return alias(d, n, out);
        if (n->ShortTag() == nullTag) return decodeKind(d, n, out);
        return prepared(d, n, out);
    }
}

template <typename T>
bool scalar(decoder& d, Node* n, T& out);
template <typename T>
bool sequence(decoder& d, Node* n, T& out);
template <typename T>
bool mapping(decoder& d, Node* n, T& out);

template <typename T>
bool decodeKind(decoder& d, Node* n, T& out) {
    switch (n->Kind) {
    case ScalarNode: return scalar(d, n, out);
    case MappingNode: return mapping(d, n, out);
    case SequenceNode: return sequence(d, n, out);
    default:
        if (n->Kind == 0 && n->IsZero()) return null(d, out);
        failf(std::format("cannot decode node with unknown kind {}", uint32(n->Kind)));
    }
}

// Go's conversions of a resolved number to an integer of type I, with its
// overflow checks; false if it doesn't fit.
template <typename I>
bool setInt(const Value& r, I& out) {
    using L = std::numeric_limits<I>;
    if constexpr (std::is_signed_v<I>) {
        int64 x;
        if (r.IsInt()) {
            x = r.AsInt();
        } else if (r.IsUint()) {
            if (r.AsUint() > uint64(std::numeric_limits<int64>::max())) return false;
            x = int64(r.AsUint());
        } else if (r.IsFloat()) {
            double f = r.AsFloat();
            if (!(f <= 9223372036854775807.0)) return false;
            // Go's int64(f) on amd64: out of range is the most negative.
            x = f >= -9223372036854775808.0 ? int64(f) : std::numeric_limits<int64>::min();
        } else {
            return false;
        }
        if (x < int64(L::min()) || x > int64(L::max())) return false;
        out = I(x);
        return true;
    } else {
        uint64 x;
        if (r.IsInt()) {
            if (r.AsInt() < 0) return false;
            x = uint64(r.AsInt());
        } else if (r.IsUint()) {
            x = r.AsUint();
        } else if (r.IsFloat()) {
            double f = r.AsFloat();
            if (!(f <= 18446744073709551615.0)) return false;
            // Go's uint64(f) on amd64.
            if (f < 0) x = f > -9223372036854775808.0 ? uint64(int64(f)) : uint64(1) << 63;
            else if (f >= 9223372036854775808.0) x = f < 18446744073709551616.0 ? uint64(f) : uint64(1) << 63;
            else x = uint64(f);
        } else {
            return false;
        }
        if (x > uint64(L::max())) return false;
        out = I(x);
        return true;
    }
}

template <typename T>
bool scalar(decoder& d, Node* n, T& out) {
    auto [tag, resolved] = d.resolveScalar(n);
    if (resolved.IsNull()) return null(d, out);
    using U = T;
    // We've resolved to exactly the type we want, so use that.
    if constexpr (std::is_same_v<U, Value>) {
        out = std::move(resolved);
        return true;
    } else if constexpr (std::is_same_v<U, time::Time>) {
        if (resolved.IsTime()) {
            out = resolved.AsTime();
            return true;
        }
    }
    // Perhaps we can use the value as a TextUnmarshaler to set its value.
    if constexpr (textUnmarshaler<U>) {
        std::string_view text = (tag == binaryTag) ? resolved.AsString().view() : n->Value.view();
        if (error err = out.UnmarshalText(as_bytes(text))) fail(err);
        return true;
    } else if constexpr (stringLike<U>) {
        if (tag == binaryTag) out = U(resolved.AsString().view());
        else out = U(n->Value.view());
        return true;
    } else if constexpr (std::is_same_v<U, time::Duration>) {
        // Durations decode only from their strings, as in Go.
        if (resolved.IsString()) {
            auto [dur, err] = time::ParseDuration(resolved.AsString().view());
            if (!err) {
                out = dur;
                return true;
            }
        }
    } else if constexpr (std::is_same_v<U, bool>) {
        if (resolved.IsBool()) {
            out = resolved.AsBool();
            return true;
        }
        if (resolved.IsString()) {
            // This offers some compatibility with the 1.1 spec
            // (https://yaml.org/type/bool.html). It only works if
            // explicitly attempting to unmarshal into a typed bool value.
            std::string_view s = resolved.AsString().view();
            for (std::string_view t : {"y", "Y", "yes", "Yes", "YES", "on", "On", "ON"}) {
                if (s == t) {
                    out = true;
                    return true;
                }
            }
            for (std::string_view f : {"n", "N", "no", "No", "NO", "off", "Off", "OFF"}) {
                if (s == f) {
                    out = false;
                    return true;
                }
            }
        }
    } else if constexpr (std::is_enum_v<U>) {
        std::underlying_type_t<U> x{};
        if (setInt(resolved, x)) {
            out = U(x);
            return true;
        }
    } else if constexpr (std::is_integral_v<U>) {
        if (setInt(resolved, out)) return true;
    } else if constexpr (std::is_floating_point_v<U>) {
        double f;
        bool ok = true;
        if (resolved.IsInt()) f = double(resolved.AsInt());
        else if (resolved.IsUint()) f = double(resolved.AsUint());
        else if (resolved.IsFloat()) f = resolved.AsFloat();
        else ok = false;
        if (ok) {
            if constexpr (std::is_same_v<U, float>) {
                // Go's SetFloat rounds to float32, with ±Inf out of range.
                constexpr double maxf = 3.4028235677973366e38;  // halfway past the largest float32
                if (f >= maxf) out = std::numeric_limits<float>::infinity();
                else if (f <= -maxf) out = -std::numeric_limits<float>::infinity();
                else out = float(f);
            } else {
                out = U(f);
            }
            return true;
        }
    }
    d.terror(n, tag.view(), typeName<U>());
    return false;
}

template <typename T>
bool sequence(decoder& d, Node* n, T& out) {
    std::size_t l = n->Content.size();
    if constexpr (std::is_same_v<T, Value>) {
        // No type hints. Will have to use a generic sequence.
        Value::Sequence s;
        s.reserve(l);
        for (std::size_t i = 0; i < l; i++) {
            Value e;
            if (unmarshal(d, n->Content[i].get(), e)) s.push_back(std::move(e));
        }
        out = Value(std::move(s));
        return true;
    } else if constexpr (isVector<T>::value || isSlice<T>::value) {
        using E = typename T::value_type;
        std::vector<E> s;
        s.reserve(l);
        for (std::size_t i = 0; i < l; i++) {
            E e{};
            if (unmarshal(d, n->Content[i].get(), e)) s.push_back(std::move(e));
        }
        if constexpr (isVector<T>::value) {
            out = T(std::make_move_iterator(s.begin()), std::make_move_iterator(s.end()));
        } else {
            auto r = T::make(s.size());
            for (std::size_t i = 0; i < s.size(); i++) r[i] = std::move(s[i]);
            out = std::move(r);
        }
        return true;
    } else if constexpr (isStdArray<T>::value) {
        if (l != out.size()) failf(std::format("invalid array: want {} elements but got {}", out.size(), l));
        std::size_t j = 0;
        for (std::size_t i = 0; i < l; i++) {
            typename T::value_type e{};
            if (unmarshal(d, n->Content[i].get(), e)) out[j++] = std::move(e);
        }
        return true;
    } else {
        d.terror(n, seqTag, typeName<T>());
        return false;
    }
}

// Map keys that have an interface{} value, for merges and sorting.
template <typename K>
concept keyable = std::is_same_v<K, Value> || stringLike<K> || std::is_arithmetic_v<K> || std::is_enum_v<K> ||
                  std::is_same_v<K, time::Time>;

// A map key as an interface{} value; nullopt for keys that have none.
template <typename K>
std::optional<Value> keyValue(const K& k) {
    if constexpr (std::is_enum_v<K>) {
        return Value(static_cast<std::underlying_type_t<K>>(k));
    } else if constexpr (std::is_same_v<K, char>) {
        return Value(int64(k));
    } else if constexpr (keyable<K>) {
        return Value(k);
    } else {
        return std::nullopt;
    }
}

[[noreturn]] void failInvalidMapKey(const Value& k);
// Go's failf for a key it can't hash into mergedFields.
[[noreturn]] void failUnhashable(const Value& k);

template <typename T>
bool mappingStruct(decoder& d, Node* n, T& out);
template <typename T>
void merge(decoder& d, Node* parent, Node* merge, T& out);

// The map part of Go's mapping, for a map or for the mapping a Value
// holds.
template <typename M>
bool mappingMap(decoder& d, Node* n, M& out, bool mapIsNew) {
    std::size_t l = n->Content.size();
    using K = typename M::key_type;
    using E = typename M::mapped_type;
    // Swapped rather than moved: MinGW's GCC 16 warns at -O2 that a moved
    // optional<set> may be uninitialized (-Wmaybe-uninitialized).
    std::optional<std::set<Value, Value::keyLess>> mergedFields;
    mergedFields.swap(d.mergedFields);
    Node* mergeNode = nullptr;
    for (std::size_t i = 0; i < l; i += 2) {
        if (isMerge(n->Content[i].get())) {
            mergeNode = n->Content[i + 1].get();
            continue;
        }
        K k{};
        if (unmarshal(d, n->Content[i].get(), k)) {
            if (mergedFields) {
                if (auto kv = keyValue(k)) {
                    if (kv->IsSequence() || kv->IsMapping()) failUnhashable(*kv);
                    if (mergedFields->contains(*kv)) continue;
                    mergedFields->insert(*kv);
                }
            }
            if constexpr (std::is_same_v<K, Value>) {
                if (k.IsSequence() || k.IsMapping()) failInvalidMapKey(k);
            }
            E e{};
            Node* vn = n->Content[i + 1].get();
            if (unmarshal(d, vn, e) || (vn->ShortTag() == nullTag && (mapIsNew || !out.contains(k))))
                out.insert_or_assign(std::move(k), std::move(e));
        }
    }
    d.mergedFields.swap(mergedFields);
    if (mergeNode) merge(d, n, mergeNode, out);
    return true;
}

template <typename T>
bool mapping(decoder& d, Node* n, T& out) {
    if (d.uniqueKeys && !d.checkUniqueKeys(n)) return false;
    if constexpr (structLike<T>) {
        return mappingStruct(d, n, out);
    } else if constexpr (isMap<T>::value) {
        return mappingMap(d, n, out, out.empty());
    } else if constexpr (std::is_same_v<T, Value>) {
        out = Value(Value::Mapping{});
        return mappingMap(d, n, out.AsMapping(), false);
    } else {
        d.terror(n, mapTag, typeName<T>());
        return false;
    }
}

// Go's fieldByIndex for decoding: follows the path, allocating pointers.
inline void* fieldByIndex(Node* n, void* v, const std::vector<fieldStep>& path) {
    for (fieldStep step : path) v = step(v, true);
    return v;
}

template <typename M>
void inlineMapSetOf(decoder& d, void* m, const string& key, Node* value) {
    auto& mp = *static_cast<M*>(m);
    typename M::mapped_type v{};
    unmarshal(d, value, v);
    mp.insert_or_assign(typename M::key_type(key.view()), std::move(v));
}

string fieldAlreadySet(const Node* ni, const string& name, std::string_view type);
string fieldNotFound(const Node* ni, const string& name, std::string_view type);

template <typename T>
bool mappingStruct(decoder& d, Node* n, T& out) {
    const structInfo& sinfo = getStructInfo<T>();
    void* inlineMap = nullptr;
    if (sinfo.InlineMap != -1) inlineMap = sinfo.inlineMapField(&out, true);
    for (const auto& u : sinfo.InlineUnmarshalers) {
        void* field = fieldByIndex(n, &out, u.path);
        u.prepare(d, n, field);
    }

    // Swapped rather than moved: MinGW's GCC 16 warns at -O2 that a moved
    // optional<set> may be uninitialized (-Wmaybe-uninitialized).
    std::optional<std::set<Value, Value::keyLess>> mergedFields;
    mergedFields.swap(d.mergedFields);
    Node* mergeNode = nullptr;
    std::vector<bool> doneFields;
    if (d.uniqueKeys) doneFields.assign(sinfo.FieldsList.size(), false);
    std::size_t l = n->Content.size();
    for (std::size_t i = 0; i < l; i += 2) {
        Node* ni = n->Content[i].get();
        if (isMerge(ni)) {
            mergeNode = n->Content[i + 1].get();
            continue;
        }
        string name;
        if (!unmarshal(d, ni, name)) continue;
        if (mergedFields) {
            Value k(name);
            if (mergedFields->contains(k)) continue;
            mergedFields->insert(std::move(k));
        }
        if (auto it = sinfo.FieldsMap.find(name); it != sinfo.FieldsMap.end()) {
            const fieldInfo& info = it->second;
            if (d.uniqueKeys) {
                if (doneFields[std::size_t(info.Id)]) {
                    d.terrors.push_back(fieldAlreadySet(ni, name, typeName<T>()));
                    continue;
                }
                doneFields[std::size_t(info.Id)] = true;
            }
            void* field = fieldByIndex(n, &out, info.path);
            info.unmarshal(d, n->Content[i + 1].get(), field);
        } else if (sinfo.InlineMap != -1) {
            sinfo.inlineMapSet(d, inlineMap, name, n->Content[i + 1].get());
        } else if (d.knownFields) {
            d.terrors.push_back(fieldNotFound(ni, name, typeName<T>()));
        }
    }
    d.mergedFields.swap(mergedFields);
    if (mergeNode) merge(d, n, mergeNode, out);
    return true;
}

[[noreturn]] void failWantMap();

template <typename T>
void merge(decoder& d, Node* parent, Node* merge, T& out) {
    // Go's mergedFields is a map, shared by reference: the keys the merge
    // adds stay in the caller's set, and only a set made here is dropped.
    const bool fresh = !d.mergedFields;
    if (fresh) {
        d.mergedFields.emplace();
        for (std::size_t i = 0; i < parent->Content.size(); i += 2) {
            Value k;
            if (unmarshal(d, parent->Content[i].get(), k)) d.mergedKey(k);
        }
    }

    switch (merge->Kind) {
    case MappingNode: unmarshal(d, merge, out); break;
    case AliasNode:
        if (merge->Alias && merge->Alias->Kind != MappingNode) failWantMap();
        unmarshal(d, merge, out);
        break;
    case SequenceNode:
        for (std::size_t i = 0; i < merge->Content.size(); i++) {
            Node* ni = merge->Content[i].get();
            if (ni->Kind == AliasNode) {
                if (ni->Alias && ni->Alias->Kind != MappingNode) failWantMap();
            } else if (ni->Kind != MappingNode) {
                failWantMap();
            }
            unmarshal(d, ni, out);
        }
        break;
    default: failWantMap();
    }

    if (fresh) d.mergedFields.reset();
}

// ---------------------------------------------------------------------------
// Encoding: Go's encoder in encode.go. The emitter's state is in the .cpp.

class encoder {
public:
    encoder();
    explicit encoder(io::Writer& w);
    ~encoder();
    encoder(const encoder&) = delete;
    encoder& operator=(const encoder&) = delete;

    std::string out;
    bool flow = false;
    int indent = 0;

    void init();
    void finish();
    void setCompactSequenceIndent(bool on);

    void documentStart();
    void documentEnd();
    void mappingStart(std::string_view tag);
    void mappingEnd();
    void sequenceStart(std::string_view tag);
    void sequenceEnd();

    void nilv();
    void stringv(std::string_view tag, std::string_view s);
    void boolv(std::string_view tag, bool b);
    void intv(std::string_view tag, int64 i);
    void uintv(std::string_view tag, uint64 u);
    void floatv(std::string_view tag, double f, int precision);
    void timev(std::string_view tag, const time::Time& t);
    void valuev(std::string_view tag, const Value& v);
    void node(const Node* node, std::string_view tail);

    struct state;

private:
    state* s_;
};

// Go's isZero.
template <typename T>
bool isZero(const T& v) {
    if constexpr (IsZeroer<T>) {
        if constexpr (pointerLike<T>) {
            if (!v) return true;
        }
        return v.IsZero();
    } else if constexpr (pointerLike<T>) {
        if constexpr (isPtr<T>::value) {
            if constexpr (IsZeroer<pointee<T>>) {
                // Go: a *T with an IsZero method; nil is zero.
                return !v || v->IsZero();
            }
        }
        return !v;
    } else if constexpr (std::is_same_v<T, Value>) {
        if (v.IsTime()) return v.AsTime().IsZero();
        return v.IsNull();
    } else if constexpr (stringLike<T>) {
        return v.empty();
    } else if constexpr (isSlice<T>::value || isVector<T>::value || isMap<T>::value) {
        return v.empty();
    } else if constexpr (std::is_same_v<T, bool>) {
        return !v;
    } else if constexpr (std::is_arithmetic_v<T> || std::is_enum_v<T>) {
        return v == T{};
    } else if constexpr (std::is_same_v<T, time::Duration>) {
        return v.ns == 0;
    } else if constexpr (structLike<T>) {
        bool zero = true;
        template for (constexpr std::meta::info m : fieldsOf<T>()) {
            if (zero && !isZero(v.[:m:])) zero = false;
        }
        return zero;
    } else {
        return false;
    }
}

template <typename T>
void structv(encoder& e, std::string_view tag, const T& in);
template <typename T>
void mapv(encoder& e, std::string_view tag, const T& in);

// Whether a value MarshalYAML returned is nil.
template <typename V>
bool isNilResult(const V& v) {
    if constexpr (pointerLike<V>) return !v;
    else if constexpr (std::is_same_v<V, Value>) return v.IsNull();
    else if constexpr (std::is_same_v<V, std::nullptr_t>) return true;
    else if constexpr (std::is_pointer_v<V>) return v == nullptr;
    else return false;
}

// Go's encoder.marshal.
template <typename T>
void marshal(encoder& e, std::string_view tag, const T& in) {
    using U = std::remove_cvref_t<T>;
    if constexpr (std::is_same_v<U, Node>) {
        e.node(&in, "");
    } else if constexpr (std::is_same_v<U, ptr<Node>> || std::is_same_v<U, const Node*> || std::is_same_v<U, Node*>) {
        if (!in) e.nilv();
        else e.node(&*in, "");
    } else if constexpr (std::is_same_v<U, const char*> || std::is_same_v<U, char*>) {
        e.stringv(tag, in ? std::string_view(in) : std::string_view());
    } else if constexpr (std::is_pointer_v<U>) {
        if (!in) e.nilv();
        else marshal(e, tag, *in);
    } else if constexpr (pointerLike<U>) {
        if (!in) e.nilv();
        else marshal(e, tag, *in);
    } else if constexpr (std::is_same_v<U, time::Time>) {
        e.timev(tag, in);
    } else if constexpr (std::is_same_v<U, time::Duration>) {
        e.stringv(tag, in.String().view());
    } else if constexpr (Marshaler<U>) {
        auto r = in.MarshalYAML();
        if (error err = std::get<1>(r)) fail(err);
        const auto& v = std::get<0>(r);
        if (isNilResult(v)) e.nilv();
        else marshal(e, tag, v);
    } else if constexpr (textMarshaler<U>) {
        auto [text, err] = in.MarshalText();
        if (err) fail(err);
        e.stringv(tag, asStringView(text));
    } else if constexpr (std::is_same_v<U, std::nullptr_t>) {
        e.nilv();
    } else if constexpr (std::is_same_v<U, Value>) {
        e.valuev(tag, in);
    } else if constexpr (isMap<U>::value) {
        mapv(e, tag, in);
    } else if constexpr (sequenceLike<U>) {
        e.sequenceStart(tag);
        for (const auto& x : in) marshal(e, "", x);
        e.sequenceEnd();
    } else if constexpr (stringLike<U> || std::is_same_v<U, std::string_view>) {
        e.stringv(tag, std::string_view(in));
    } else if constexpr (std::is_same_v<U, bool>) {
        e.boolv(tag, in);
    } else if constexpr (std::is_enum_v<U>) {
        using I = std::underlying_type_t<U>;
        if constexpr (std::is_signed_v<I>) e.intv(tag, int64(in));
        else e.uintv(tag, uint64(in));
    } else if constexpr (std::is_floating_point_v<U>) {
        e.floatv(tag, double(in), std::is_same_v<U, float> ? 32 : 64);
    } else if constexpr (std::is_integral_v<U>) {
        if constexpr (std::is_signed_v<U>) e.intv(tag, int64(in));
        else e.uintv(tag, uint64(in));
    } else if constexpr (structLike<U>) {
        structv(e, tag, in);
    } else {
        static_assert(sizeof(U) == 0, "yaml: cannot marshal type");
    }
}

// Go's keyList: sorts keys as the sorter does.
bool keyListLess(const Value& a, const Value& b);

template <typename M>
std::vector<typename M::const_iterator> sortedKeys(const M& m) {
    std::vector<typename M::const_iterator> its;
    its.reserve(m.size());
    for (auto it = m.begin(); it != m.end(); ++it) its.push_back(it);
    using K = typename M::key_type;
    if constexpr (keyable<K>) {
        std::vector<std::pair<Value, typename M::const_iterator>> kv;
        bool all = true;
        for (auto it : its) {
            auto v = keyValue(it->first);
            if (!v) {
                all = false;
                break;
            }
            kv.emplace_back(std::move(*v), it);
        }
        if (all) {
            std::stable_sort(kv.begin(), kv.end(), [](const auto& a, const auto& b) { return keyListLess(a.first, b.first); });
            for (std::size_t i = 0; i < kv.size(); i++) its[i] = kv[i].second;
        }
    }
    return its;
}

template <typename T>
void mapv(encoder& e, std::string_view tag, const T& in) {
    e.mappingStart(tag);
    for (auto it : sortedKeys(in)) {
        marshal(e, "", it->first);
        marshal(e, "", it->second);
    }
    e.mappingEnd();
}

[[noreturn]] void panicInlineConflict(const string& key);

template <typename M>
void inlineMapMarshalOf(encoder& e, const void* m, const structInfo& sinfo) {
    const auto& mp = *static_cast<const M*>(m);
    for (auto it : sortedKeys(mp)) {
        string k(std::string_view(it->first));
        if (sinfo.FieldsMap.contains(k)) panicInlineConflict(k);
        marshal(e, "", it->first);
        e.flow = false;
        marshal(e, "", it->second);
    }
}

// Go's fieldByIndex for encoding: null when it meets a null pointer.
inline const void* fieldByIndex(const void* v, const std::vector<fieldStep>& path) {
    void* p = const_cast<void*>(v);
    for (fieldStep step : path) {
        p = step(p, false);
        if (!p) return nullptr;
    }
    return p;
}

template <typename T>
void structv(encoder& e, std::string_view tag, const T& in) {
    const structInfo& sinfo = getStructInfo<T>();
    e.mappingStart(tag);
    for (const fieldInfo& info : sinfo.FieldsList) {
        const void* value = fieldByIndex(&in, info.path);
        if (!value) continue;
        if (info.OmitEmpty && info.isZero(value)) continue;
        e.stringv("", info.Key.view());
        e.flow = info.Flow;
        info.marshal(e, value);
    }
    if (sinfo.InlineMap >= 0) {
        const void* m = sinfo.inlineMapField(const_cast<T*>(&in), false);
        if (sinfo.inlineMapLen(m) > 0) {
            e.flow = false;
            sinfo.inlineMapMarshal(e, m, sinfo);
        }
    }
    e.mappingEnd();
}

// Go's marshalDoc.
template <typename T>
void marshalDoc(encoder& e, const T& in) {
    e.init();
    const Node* node = nullptr;
    if constexpr (std::is_same_v<T, Node>) node = &in;
    else if constexpr (std::is_same_v<T, ptr<Node>>) node = in.get();
    if (node && node->Kind == DocumentNode) {
        e.node(node, "");
    } else {
        e.documentStart();
        marshal(e, "", in);
        e.documentEnd();
    }
}

// Go's handleErr: runs f, returning the error of a fail or failf.
template <typename F>
error handleErr(F&& f) {
    try {
        f();
    } catch (yamlError& e) {
        return e.err;
    }
    return nullptr;
}

ptr<Node> parseTextless(std::string_view data);

}  // namespace detail

template <typename V>
error UnmarshalFunc::operator()(V* v) const {
    std::size_t terrlen = d_->terrors.size();
    return detail::handleErr([&] {
        // Go decodes into the pointer: a null node leaves *v alone.
        if (n_->ShortTag() == detail::nullTag && n_->Kind != AliasNode) {
            d_->count();
        } else {
            detail::unmarshal(*d_, n_, *v);
        }
        if (d_->terrors.size() > terrlen) {
            std::vector<string> issues(d_->terrors.begin() + std::ptrdiff_t(terrlen), d_->terrors.end());
            d_->terrors.resize(terrlen);
            detail::fail(make_ptr<TypeError>(std::move(issues)));
        }
    });
}

template <typename T>
error Node::Decode(T* v) {
    detail::decoder d;
    error err = detail::handleErr([&] { detail::unmarshal(d, this, *v); });
    if (err) return err;
    if (!d.terrors.empty()) return make_ptr<TypeError>(std::move(d.terrors));
    return nullptr;
}

template <typename T>
error Node::Encode(const T& v) {
    return detail::handleErr([&] {
        detail::encoder e;
        detail::marshalDoc(e, v);
        e.finish();
        ptr<Node> doc = detail::parseTextless(e.out);
        *this = *doc->Content[0];
    });
}

// ---------------------------------------------------------------------------
// API

// yaml.Unmarshal: decodes the first document found within in and assigns
// decoded values into *out.
//
// Maps and pointers (to a struct, string, int, etc) are accepted as out
// values. If a pointer within a struct is null, it is allocated if
// necessary for the data. If values can't be decoded because of type
// mismatches, decoding continues partially until the end of the YAML
// content, and a TypeError is returned with details for all missed values.
//
// Struct fields are decoded using the member's name lowercased as the
// default key. Custom keys may be defined with yaml::tag: the content
// preceding the first comma is the key, and the following comma-separated
// options tweak the marshalling process (see Marshal).
template <typename T>
error Unmarshal(std::span<const byte> in, T* out) {
    detail::decoder d;
    error err = detail::handleErr([&] {
        auto p = detail::newParser(in);
        ptr<Node> node = detail::parse(*p);
        if (node) detail::unmarshal(d, node.get(), *out);
    });
    if (err) return err;
    if (!d.terrors.empty()) return make_ptr<TypeError>(std::move(d.terrors));
    return nullptr;
}

template <typename T>
error Unmarshal(std::string_view in, T* out) {
    return Unmarshal(as_bytes(in), out);
}

// yaml.Marshal: serializes v into a YAML document. Maps and pointers (to a
// struct, string, int, etc) are accepted.
//
// Struct fields are encoded using the member's name lowercased as the
// default key. Custom keys and options are given with yaml::tag:
//
//     [[=yaml::tag("[<key>][,<flag1>[,<flag2>]]")]]
//
// The flags are:
//
//     omitempty    Only include the field if it's not set to the zero
//                  value for the type or to empty slices or maps.
//                  Zero valued structs will be omitted if all their public
//                  fields are zero, unless they implement an IsZero
//                  method (see IsZeroer), in which case the field will be
//                  excluded if IsZero returns true.
//
//     flow         Marshal using a flow style (useful for structs,
//                  sequences and maps).
//
//     inline       Inline the field, which must be a struct or a map,
//                  causing all of its fields or keys to be processed as if
//                  they were part of the outer struct. For maps, keys must
//                  not conflict with the yaml keys of other struct fields.
//
// In addition, if the key is "-", the field is ignored.
template <typename T>
std::pair<slice<byte>, error> Marshal(const T& v) {
    detail::encoder e;
    error err = detail::handleErr([&] {
        detail::marshalDoc(e, v);
        e.finish();
    });
    if (err) return {slice<byte>(), err};
    return {toBytes(e.out), nullptr};
}

// yaml.Decoder: reads and decodes YAML values from an input stream. It
// buffers, and may read data from r beyond the values requested.
class Decoder {
public:
    explicit Decoder(io::Reader& r) : parser_(detail::newParserFromReader(r)) {}

    // Makes keys in decoded mappings that aren't fields of the struct
    // being decoded into an error.
    void KnownFields(bool enable) noexcept { knownFields_ = enable; }

    // Reads the next YAML document from the input and stores it in *v;
    // io::EOF_ at the end of the stream.
    template <typename T>
    error Decode(T* v) {
        detail::decoder d;
        d.knownFields = knownFields_;
        bool eof = false;
        error err = detail::handleErr([&] {
            ptr<Node> node = detail::parse(*parser_);
            if (!node) {
                eof = true;
                return;
            }
            detail::unmarshal(d, node.get(), *v);
        });
        if (err) return err;
        if (eof) return io::EOF_;
        if (!d.terrors.empty()) return make_ptr<TypeError>(std::move(d.terrors));
        return nullptr;
    }

private:
    detail::parserPtr parser_;
    bool knownFields_ = false;
};

// yaml.NewDecoder
inline Decoder NewDecoder(io::Reader& r) { return Decoder(r); }

// yaml.Encoder: writes YAML values to an output stream. Close it after use
// to flush all data to the writer.
class Encoder {
public:
    explicit Encoder(io::Writer& w) : encoder_(std::make_unique<detail::encoder>(w)) {}

    // Writes the YAML encoding of v to the stream. If several values are
    // encoded, the second and later documents are preceded by a "---"
    // separator, but the first is not.
    template <typename T>
    error Encode(const T& v) {
        return detail::handleErr([&] { detail::marshalDoc(*encoder_, v); });
    }

    // The indentation used when encoding; a negative number panics.
    void SetIndent(int spaces) {
        if (spaces < 0) panic("yaml: cannot indent to a negative number of spaces");
        encoder_->indent = spaces;
    }
    // Makes '- ' part of the indentation of a sequence's items.
    void CompactSeqIndent() { encoder_->setCompactSequenceIndent(true); }
    // Makes '- ' not part of the indentation of a sequence's items.
    void DefaultSeqIndent() { encoder_->setCompactSequenceIndent(false); }

    // Writes any remaining data. It doesn't write a stream terminating
    // "...".
    error Close() {
        return detail::handleErr([&] { encoder_->finish(); });
    }

private:
    std::unique_ptr<detail::encoder> encoder_;
};

// yaml.NewEncoder
inline Encoder NewEncoder(io::Writer& w) { return Encoder(w); }

}  // namespace gopp::yaml
