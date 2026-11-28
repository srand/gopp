// x/protobuf's protoimpl: what the code protoc-gen-gopp generates calls, as
// Go's generated code calls google.golang.org/protobuf/runtime/protoimpl.
// Not for use by hand: its functions may change with the generator.
//
// The consume functions read one field's value from b and advance b past
// it; the append functions append a field, tag and value; the size
// functions give the size of what the append function appends.
#pragma once

#include <gopp/proto.hpp>
#include <gopp/protowire.hpp>

#include <bit>
#include <concepts>
#include <cstring>
#include <map>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>

namespace gopp::protoimpl {

namespace pw = gopp::protowire;
using Number = pw::Number;
using Type = pw::Type;

// The encodings of scalar fields.
struct Varint {};   // int32, int64, uint32, uint64, bool, enums
struct ZigZag {};   // sint32, sint64
struct Fixed32 {};  // fixed32, sfixed32, float
struct Fixed64 {};  // fixed64, sfixed64, double

template <class E>
constexpr Type wireType() {
    if constexpr (std::is_same_v<E, Varint> || std::is_same_v<E, ZigZag>) return pw::VarintType;
    else if constexpr (std::is_same_v<E, Fixed32>) return pw::Fixed32Type;
    else return pw::Fixed64Type;
}

// A parse error, wrapping proto::Error (errors::Is).
error parseError(int n);
error errorf(std::string_view what);

// ---- scalar values to and from their wire integers

template <class E, class T>
uint64 toWire(T v) {
    if constexpr (std::is_same_v<E, ZigZag>) {
        return pw::EncodeZigZag(static_cast<int64>(v));
    } else if constexpr (std::is_same_v<T, float>) {
        return std::bit_cast<uint32>(v);
    } else if constexpr (std::is_same_v<T, double>) {
        return std::bit_cast<uint64>(v);
    } else if constexpr (std::is_enum_v<T>) {
        return static_cast<uint64>(static_cast<int64>(static_cast<std::underlying_type_t<T>>(v)));
    } else if constexpr (std::is_same_v<T, bool>) {
        return v ? 1 : 0;
    } else if constexpr (std::is_same_v<E, Fixed32>) {
        return static_cast<uint32>(v);
    } else {
        return static_cast<uint64>(static_cast<std::conditional_t<std::is_signed_v<T>, int64, uint64>>(v));
    }
}

template <class E, class T>
T fromWire(uint64 w) {
    if constexpr (std::is_same_v<E, ZigZag>) {
        return static_cast<T>(pw::DecodeZigZag(w));
    } else if constexpr (std::is_same_v<T, float>) {
        return std::bit_cast<float>(static_cast<uint32>(w));
    } else if constexpr (std::is_same_v<T, double>) {
        return std::bit_cast<double>(w);
    } else if constexpr (std::is_enum_v<T>) {
        return static_cast<T>(static_cast<std::underlying_type_t<T>>(static_cast<int32>(w)));
    } else if constexpr (std::is_same_v<T, bool>) {
        return w != 0;
    } else {
        return static_cast<T>(w);
    }
}

template <class E>
int sizeWire(uint64 w) {
    if constexpr (std::is_same_v<E, Fixed32>) return 4;
    else if constexpr (std::is_same_v<E, Fixed64>) return 8;
    else return pw::SizeVarint(w);
}

template <class E>
slice<byte> appendWire(slice<byte> b, uint64 w) {
    if constexpr (std::is_same_v<E, Fixed32>) return pw::AppendFixed32(std::move(b), static_cast<uint32>(w));
    else if constexpr (std::is_same_v<E, Fixed64>) return pw::AppendFixed64(std::move(b), w);
    else return pw::AppendVarint(std::move(b), w);
}

template <class E>
int consumeWire(std::span<const byte> b, uint64& w) {
    if constexpr (std::is_same_v<E, Fixed32>) {
        auto [v, n] = pw::ConsumeFixed32(b);
        w = v;
        return n;
    } else if constexpr (std::is_same_v<E, Fixed64>) {
        auto [v, n] = pw::ConsumeFixed64(b);
        w = v;
        return n;
    } else {
        auto [v, n] = pw::ConsumeVarint(b);
        w = v;
        return n;
    }
}

template <class T>
bool isZero(const T& v) {
    if constexpr (std::is_same_v<T, float> || std::is_same_v<T, double>) return std::bit_cast<std::conditional_t<sizeof(T) == 4, uint32, uint64>>(v) == 0;
    else return v == T{};
}

// ---- appending fields

template <class E, class T>
slice<byte> appendScalar(slice<byte> b, Number num, T v) {
    b = pw::AppendTag(std::move(b), num, wireType<E>());
    return appendWire<E>(std::move(b), toWire<E>(v));
}
template <class E, class T>
int sizeScalar(Number num, T v) {
    return pw::SizeTag(num) + sizeWire<E>(toWire<E>(v));
}

inline slice<byte> appendBytes(slice<byte> b, Number num, std::span<const byte> v) {
    b = pw::AppendTag(std::move(b), num, pw::BytesType);
    return pw::AppendBytes(std::move(b), v);
}
inline slice<byte> appendString(slice<byte> b, Number num, std::string_view v) {
    b = pw::AppendTag(std::move(b), num, pw::BytesType);
    return pw::AppendString(std::move(b), v);
}
inline int sizeBytes(Number num, std::size_t n) { return pw::SizeTag(num) + pw::SizeBytes(static_cast<int>(n)); }

inline slice<byte> appendMessage(slice<byte> b, Number num, const proto::Message& m) {
    b = pw::AppendTag(std::move(b), num, pw::BytesType);
    b = pw::AppendVarint(std::move(b), static_cast<uint64>(m.Size()));
    return m.MarshalAppend(std::move(b));
}
inline int sizeMessage(Number num, const proto::Message& m) { return sizeBytes(num, static_cast<std::size_t>(m.Size())); }

template <class E, class T>
int packedLength(const slice<T>& v) {
    int n = 0;
    for (const auto& x : v) n += sizeWire<E>(toWire<E>(x));
    return n;
}
template <class E, class T>
slice<byte> appendPacked(slice<byte> b, Number num, const slice<T>& v) {
    if (v.empty()) return b;
    b = pw::AppendTag(std::move(b), num, pw::BytesType);
    b = pw::AppendVarint(std::move(b), static_cast<uint64>(packedLength<E>(v)));
    for (const auto& x : v) b = appendWire<E>(std::move(b), toWire<E>(x));
    return b;
}
template <class E, class T>
int sizePacked(Number num, const slice<T>& v) {
    if (v.empty()) return 0;
    return sizeBytes(num, static_cast<std::size_t>(packedLength<E>(v)));
}

// ---- consuming fields

inline error consumed(std::span<const byte>& b, int n) {
    if (n < 0) return parseError(n);
    b = b.subspan(static_cast<std::size_t>(n));
    return nullptr;
}

template <class E, class T>
error consumeScalar(std::span<const byte>& b, T& out) {
    uint64 w = 0;
    int n = consumeWire<E>(b, w);
    if (auto e = consumed(b, n)) return e;
    out = fromWire<E, T>(w);
    return nullptr;
}
template <class E, class T>
error consumeScalar(std::span<const byte>& b, std::optional<T>& out) {
    T v{};
    if (auto e = consumeScalar<E>(b, v)) return e;
    out = v;
    return nullptr;
}

inline error consumeBytesSpan(std::span<const byte>& b, std::span<const byte>& out) {
    auto [v, n] = pw::ConsumeBytes(b);
    if (auto e = consumed(b, n)) return e;
    out = v;
    return nullptr;
}
inline error consumeString(std::span<const byte>& b, string& out) {
    std::span<const byte> v;
    if (auto e = consumeBytesSpan(b, v)) return e;
    out = string(std::string_view(reinterpret_cast<const char*>(v.data()), v.size()));
    return nullptr;
}
inline error consumeString(std::span<const byte>& b, std::optional<string>& out) {
    string s;
    if (auto e = consumeString(b, s)) return e;
    out = std::move(s);
    return nullptr;
}
inline error consumeBytes(std::span<const byte>& b, slice<byte>& out) {
    std::span<const byte> v;
    if (auto e = consumeBytesSpan(b, v)) return e;
    out = appendSpan(slice<byte>(), v);
    return nullptr;
}
inline error consumeBytes(std::span<const byte>& b, std::optional<slice<byte>>& out) {
    slice<byte> s;
    if (auto e = consumeBytes(b, s)) return e;
    out = std::move(s);
    return nullptr;
}
// A message field: merged into the one there, or into a new one.
template <class M>
error consumeMessage(std::span<const byte>& b, ptr<M>& out) {
    std::span<const byte> v;
    if (auto e = consumeBytesSpan(b, v)) return e;
    if (!out) out = make_ptr<M>();
    return out->UnmarshalMerge(v);
}
template <class M>
error consumeMessageValue(std::span<const byte>& b, M& out) {
    std::span<const byte> v;
    if (auto e = consumeBytesSpan(b, v)) return e;
    return out.UnmarshalMerge(v);
}

// A repeated scalar field: packed, or one value.
template <class E, class T>
error consumeRepeated(std::span<const byte>& b, Type typ, slice<T>& out) {
    if (typ == pw::BytesType) {
        std::span<const byte> v;
        if (auto e = consumeBytesSpan(b, v)) return e;
        while (!v.empty()) {
            T x{};
            if (auto e = consumeScalar<E>(v, x)) return e;
            out = append(std::move(out), x);
        }
        return nullptr;
    }
    T x{};
    if (auto e = consumeScalar<E>(b, x)) return e;
    out = append(std::move(out), x);
    return nullptr;
}

// A field the message doesn't know, or of a wire type it doesn't expect:
// kept, tag and value, in unknown.
inline error consumeUnknown(std::span<const byte> field, Number num, Type typ, int tagLen, std::span<const byte>& b, slice<byte>& unknown) {
    int m = pw::ConsumeFieldValue(num, typ, b);
    if (m < 0) return parseError(m);
    unknown = appendSpan(std::move(unknown), field.first(static_cast<std::size_t>(tagLen + m)));
    b = b.subspan(static_cast<std::size_t>(m));
    return nullptr;
}

inline std::span<const byte> spanOf(const slice<byte>& s) { return std::span<const byte>(s.data(), s.size()); }

}  // namespace gopp::protoimpl
