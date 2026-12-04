// After google.golang.org/protobuf/encoding/protowire/wire.go (v1.36.12).
#include <gopp/protowire.hpp>

#include <gopp/io.hpp>

#include <bit>
#include <climits>

namespace gopp::protowire {

namespace {

enum : int {
    errCodeTruncated = -1,
    errCodeFieldNumber = -2,
    errCodeOverflow = -3,
    errCodeReserved = -4,
    errCodeEndGroup = -5,
    errCodeRecursionDepth = -6,
};

const error errFieldNumber = errors::detail::forever(errors::New("invalid field number"));
const error errOverflow = errors::detail::forever(errors::New("variable length integer overflow"));
const error errReserved = errors::detail::forever(errors::New("cannot parse reserved wire type"));
const error errEndGroup = errors::detail::forever(errors::New("mismatching end group marker"));
const error errParse = errors::detail::forever(errors::New("parse error"));

int consumeFieldValueD(Number num, Type typ, std::span<const byte> b, int depth) {
    switch (typ) {
    case VarintType: return ConsumeVarint(b).second;
    case Fixed32Type: return ConsumeFixed32(b).second;
    case Fixed64Type: return ConsumeFixed64(b).second;
    case BytesType: return ConsumeBytes(b).second;
    case StartGroupType: {
        if (depth < 0) return errCodeRecursionDepth;
        std::size_t n0 = b.size();
        for (;;) {
            auto [num2, typ2, n] = ConsumeTag(b);
            if (n < 0) return n;
            b = b.subspan(static_cast<std::size_t>(n));
            if (typ2 == EndGroupType) {
                if (num != num2) return errCodeEndGroup;
                return static_cast<int>(n0 - b.size());
            }
            n = consumeFieldValueD(num2, typ2, b, depth - 1);
            if (n < 0) return n;
            b = b.subspan(static_cast<std::size_t>(n));
        }
    }
    case EndGroupType: return errCodeEndGroup;
    default: return errCodeReserved;
    }
}

}  // namespace

error ParseError(int n) {
    if (n >= 0) return nullptr;
    switch (n) {
    case errCodeTruncated: return io::ErrUnexpectedEOF;
    case errCodeFieldNumber: return errFieldNumber;
    case errCodeOverflow: return errOverflow;
    case errCodeReserved: return errReserved;
    case errCodeEndGroup: return errEndGroup;
    default: return errParse;
    }
}

std::tuple<Number, Type, int> ConsumeField(std::span<const byte> b) {
    auto [num, typ, n] = ConsumeTag(b);
    if (n < 0) return {0, Type{0}, n};
    int m = ConsumeFieldValue(num, typ, b.subspan(static_cast<std::size_t>(n)));
    if (m < 0) return {0, Type{0}, m};
    return {num, typ, n + m};
}

int ConsumeFieldValue(Number num, Type typ, std::span<const byte> b) { return consumeFieldValueD(num, typ, b, DefaultRecursionLimit); }

uint64 EncodeTag(Number num, Type typ) { return static_cast<uint64>(num) << 3 | static_cast<uint64>(static_cast<int8>(typ) & 7); }

std::pair<Number, Type> DecodeTag(uint64 x) {
    if (x >> 3 > static_cast<uint64>(INT32_MAX)) return {-1, Type{0}};
    return {static_cast<Number>(x >> 3), static_cast<Type>(x & 7)};
}

slice<byte> AppendTag(slice<byte> b, Number num, Type typ) { return AppendVarint(std::move(b), EncodeTag(num, typ)); }

std::tuple<Number, Type, int> ConsumeTag(std::span<const byte> b) {
    auto [v, n] = ConsumeVarint(b);
    if (n < 0) return {0, Type{0}, n};
    auto [num, typ] = DecodeTag(v);
    if (num < MinValidNumber) return {0, Type{0}, errCodeFieldNumber};
    return {num, typ, n};
}

int SizeTag(Number num) { return SizeVarint(EncodeTag(num, Type{0})); }

slice<byte> AppendVarint(slice<byte> b, uint64 v) {
    while (v >= 0x80) {
        b = append(std::move(b), static_cast<byte>((v & 0x7f) | 0x80));
        v >>= 7;
    }
    return append(std::move(b), static_cast<byte>(v));
}

std::pair<uint64, int> ConsumeVarint(std::span<const byte> b) {
    uint64 v = 0;
    for (std::size_t i = 0; i < 10; ++i) {
        if (i >= b.size()) return {0, errCodeTruncated};
        uint64 y = b[i];
        if (i == 9) {
            // The tenth byte holds the last bit of 64.
            if (y >= 2) return {0, errCodeOverflow};
            return {v | y << 63, 10};
        }
        v |= (y & 0x7f) << (7 * i);
        if (y < 0x80) return {v, static_cast<int>(i + 1)};
    }
    return {0, errCodeOverflow};
}

int SizeVarint(uint64 v) {
    v |= 1;
    uint32 log2value = static_cast<uint32>(std::countl_zero(v)) ^ 63;
    return static_cast<int>((log2value * 9 + (64 + 9)) / 64);
}

slice<byte> AppendFixed32(slice<byte> b, uint32 v) {
    for (int k = 0; k < 4; ++k) b = append(std::move(b), static_cast<byte>(v >> (8 * k)));
    return b;
}

std::pair<uint32, int> ConsumeFixed32(std::span<const byte> b) {
    if (b.size() < 4) return {0, errCodeTruncated};
    uint32 v = static_cast<uint32>(b[0]) | static_cast<uint32>(b[1]) << 8 | static_cast<uint32>(b[2]) << 16 | static_cast<uint32>(b[3]) << 24;
    return {v, 4};
}

slice<byte> AppendFixed64(slice<byte> b, uint64 v) {
    for (int k = 0; k < 8; ++k) b = append(std::move(b), static_cast<byte>(v >> (8 * k)));
    return b;
}

std::pair<uint64, int> ConsumeFixed64(std::span<const byte> b) {
    if (b.size() < 8) return {0, errCodeTruncated};
    uint64 v = 0;
    for (int k = 7; k >= 0; --k) v = v << 8 | b[static_cast<std::size_t>(k)];
    return {v, 8};
}

slice<byte> AppendBytes(slice<byte> b, std::span<const byte> v) {
    b = AppendVarint(std::move(b), v.size());
    return appendSpan(std::move(b), v);
}

std::pair<std::span<const byte>, int> ConsumeBytes(std::span<const byte> b) {
    auto [m, n] = ConsumeVarint(b);
    if (n < 0) return {{}, n};
    if (m > b.size() - static_cast<std::size_t>(n)) return {{}, errCodeTruncated};
    return {b.subspan(static_cast<std::size_t>(n), static_cast<std::size_t>(m)), n + static_cast<int>(m)};
}

int SizeBytes(int n) { return SizeVarint(static_cast<uint64>(n)) + n; }

slice<byte> AppendString(slice<byte> b, std::string_view v) {
    return AppendBytes(std::move(b), std::span<const byte>(reinterpret_cast<const byte*>(v.data()), v.size()));
}

std::pair<string, int> ConsumeString(std::span<const byte> b) {
    auto [bb, n] = ConsumeBytes(b);
    return {string(std::string_view(reinterpret_cast<const char*>(bb.data()), bb.size())), n};
}

slice<byte> AppendGroup(slice<byte> b, Number num, std::span<const byte> v) {
    b = appendSpan(std::move(b), v);
    return AppendVarint(std::move(b), EncodeTag(num, EndGroupType));
}

std::pair<std::span<const byte>, int> ConsumeGroup(Number num, std::span<const byte> b) {
    int n = ConsumeFieldValue(num, StartGroupType, b);
    if (n < 0) return {{}, n};
    b = b.first(static_cast<std::size_t>(n));
    // Trim the end tag: its varint's last byte, then its continuation bytes.
    while (!b.empty() && (b.back() & 0x7f) == 0) b = b.first(b.size() - 1);
    b = b.first(b.size() - static_cast<std::size_t>(SizeTag(num)));
    return {b, n};
}

int SizeGroup(Number num, int n) { return n + SizeTag(num); }

}  // namespace gopp::protowire
