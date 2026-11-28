// x/protobuf's protowire, after google.golang.org/protobuf/encoding/protowire
// (v1.36.12): the protobuf wire format, without a schema. The Append
// functions append to a slice and return it, as Go's do; the Consume
// functions return the value and the bytes consumed, or a negative number
// that ParseError turns into an error.
//
//     b = protowire::AppendTag(b, 1, protowire::BytesType);
//     b = protowire::AppendString(b, "hello");
//     auto [num, typ, n] = protowire::ConsumeTag(b);
//
// Differences from Go: Consume functions take a std::span; ConsumeBytes
// returns a span into its argument, as Go's returns a subslice.
#pragma once

#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>

#include <cstdint>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>

namespace gopp::protowire {

// protowire.Number: a field number.
using Number = int32;

inline constexpr Number MinValidNumber = 1;
inline constexpr Number FirstReservedNumber = 19000;
inline constexpr Number LastReservedNumber = 19999;
inline constexpr Number MaxValidNumber = (1 << 29) - 1;
inline constexpr int DefaultRecursionLimit = 10000;

inline bool IsValid(Number n) { return MinValidNumber <= n && n <= MaxValidNumber; }

// protowire.Type: a wire type.
enum class Type : int8 {
    VarintType = 0,
    Fixed32Type = 5,
    Fixed64Type = 1,
    BytesType = 2,
    StartGroupType = 3,
    EndGroupType = 4,
};
inline constexpr Type VarintType = Type::VarintType;
inline constexpr Type Fixed32Type = Type::Fixed32Type;
inline constexpr Type Fixed64Type = Type::Fixed64Type;
inline constexpr Type BytesType = Type::BytesType;
inline constexpr Type StartGroupType = Type::StartGroupType;
inline constexpr Type EndGroupType = Type::EndGroupType;

// protowire.ParseError: the error of a negative result of a Consume
// function; nil for a non-negative one.
error ParseError(int n);

// protowire.ConsumeField: a whole field, tag and value.
std::tuple<Number, Type, int> ConsumeField(std::span<const byte> b);
// protowire.ConsumeFieldValue: a field's value, after its tag.
int ConsumeFieldValue(Number num, Type typ, std::span<const byte> b);

uint64 EncodeTag(Number num, Type typ);
std::pair<Number, Type> DecodeTag(uint64 x);
slice<byte> AppendTag(slice<byte> b, Number num, Type typ);
std::tuple<Number, Type, int> ConsumeTag(std::span<const byte> b);
int SizeTag(Number num);

slice<byte> AppendVarint(slice<byte> b, uint64 v);
std::pair<uint64, int> ConsumeVarint(std::span<const byte> b);
int SizeVarint(uint64 v);

slice<byte> AppendFixed32(slice<byte> b, uint32 v);
std::pair<uint32, int> ConsumeFixed32(std::span<const byte> b);
inline int SizeFixed32() { return 4; }

slice<byte> AppendFixed64(slice<byte> b, uint64 v);
std::pair<uint64, int> ConsumeFixed64(std::span<const byte> b);
inline int SizeFixed64() { return 8; }

slice<byte> AppendBytes(slice<byte> b, std::span<const byte> v);
std::pair<std::span<const byte>, int> ConsumeBytes(std::span<const byte> b);
int SizeBytes(int n);

slice<byte> AppendString(slice<byte> b, std::string_view v);
std::pair<string, int> ConsumeString(std::span<const byte> b);

// protowire.AppendGroup: v, a group's fields, and its end tag.
slice<byte> AppendGroup(slice<byte> b, Number num, std::span<const byte> v);
std::pair<std::span<const byte>, int> ConsumeGroup(Number num, std::span<const byte> b);
int SizeGroup(Number num, int n);

inline int64 DecodeZigZag(uint64 x) { return static_cast<int64>(x >> 1) ^ (static_cast<int64>(x << 63) >> 63); }
inline uint64 EncodeZigZag(int64 x) { return (static_cast<uint64>(x) << 1) ^ static_cast<uint64>(x >> 63); }
inline bool DecodeBool(uint64 x) { return x != 0; }
inline uint64 EncodeBool(bool x) { return x ? 1 : 0; }

}  // namespace gopp::protowire
