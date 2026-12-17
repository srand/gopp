// Internal to go++'s crypto/x509 and crypto/x509/pkix: reading and writing
// DER, after golang.org/x/crypto/cryptobyte, which Go's crypto/x509 parses
// and builds certificates with.
//
//     cryptobyte::String in(der);
//     cryptobyte::String tbs;
//     if (!in.ReadASN1(tbs, cryptobyte::SEQUENCE)) return errors::New("malformed");
//
//     cryptobyte::Builder b;
//     b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) { b.AddASN1Int64(1); });
//     slice<byte> der = b.Bytes();
//
// As cryptobyte's, the reads accept DER only: the shortest length forms,
// low tag numbers, minimal INTEGERs. A read that fails leaves the String
// as it was.
#pragma once

#include <gopp/base.hpp>
#include <gopp/crypto/x509/pkix.hpp>
#include <gopp/math/big.hpp>
#include <gopp/slice.hpp>
#include <gopp/time.hpp>

#include <cstdint>
#include <span>
#include <vector>

namespace gopp::cryptobyte {

// cryptobyte/asn1.Tag: the identifier octet of an element.
using Tag = uint8;

inline constexpr Tag classConstructed = 0x20;
inline constexpr Tag classContextSpecific = 0x80;

inline constexpr Tag BOOLEAN = 1;
inline constexpr Tag INTEGER = 2;
inline constexpr Tag BIT_STRING = 3;
inline constexpr Tag OCTET_STRING = 4;
inline constexpr Tag NULL_ = 5;
inline constexpr Tag OBJECT_IDENTIFIER = 6;
inline constexpr Tag ENUM = 10;
inline constexpr Tag UTF8String = 12;
inline constexpr Tag SEQUENCE = 16 | classConstructed;
inline constexpr Tag SET = 17 | classConstructed;
inline constexpr Tag NumericString = 18;
inline constexpr Tag PrintableString = 19;
inline constexpr Tag T61String = 20;
inline constexpr Tag IA5String = 22;
inline constexpr Tag UTCTime = 23;
inline constexpr Tag GeneralizedTime = 24;
inline constexpr Tag GeneralString = 27;
inline constexpr Tag BMPString = 30;

// Tag(n).ContextSpecific() and its Constructed() form.
constexpr Tag ContextSpecific(int n) { return static_cast<Tag>(n) | classContextSpecific; }
constexpr Tag ContextSpecificConstructed(int n) {
    return static_cast<Tag>(n) | classContextSpecific | classConstructed;
}

// cryptobyte.String: a cursor over DER bytes.
class String {
public:
    String() = default;
    String(std::span<const byte> s) : s_(s) {}

    bool Empty() const { return s_.empty(); }
    std::span<const byte> bytes() const { return s_; }
    size_t size() const { return s_.size(); }

    // The element of tag at the front, its contents in out.
    bool ReadASN1(String& out, Tag tag);
    // The element of tag at the front, header included, in out.
    bool ReadASN1Element(String& out, Tag tag);
    // Any element at the front, its contents in out and its tag in tag.
    bool ReadAnyASN1(String& out, Tag& tag);
    // Any element at the front, header included.
    bool ReadAnyASN1Element(String& out, Tag& tag);
    // Whether the next element has tag.
    bool PeekASN1Tag(Tag tag) const;
    // Skips the next element, which must have tag.
    bool SkipASN1(Tag tag);
    // Skips the next element if it has tag.
    bool SkipOptionalASN1(Tag tag);
    // The element of tag if it is next; present says whether it was.
    bool ReadOptionalASN1(String& out, bool& present, Tag tag);

    // An INTEGER (minimal two's complement).
    bool ReadASN1Integer(big::Int& out);
    bool ReadASN1Integer(int64& out);
    // A non-negative INTEGER that fits out.
    bool ReadASN1Integer(uint64& out);
    // An INTEGER with tag tag instead of INTEGER.
    bool ReadASN1Int64WithTag(int64& out, Tag tag);
    // [tag] EXPLICIT INTEGER OPTIONAL, defaultValue if absent.
    bool ReadOptionalASN1Integer(int64& out, Tag tag, int64 defaultValue);
    bool ReadASN1Boolean(bool& out);
    bool ReadASN1ObjectIdentifier(asn1::ObjectIdentifier& out);
    // A BIT STRING: its bytes, and its length in bits.
    bool ReadASN1BitString(std::span<const byte>& bytes, size_t& bitLength);
    bool ReadASN1UTCTime(time::Time& out);
    bool ReadASN1GeneralizedTime(time::Time& out);

private:
    bool read(String* out, Tag* outTag, bool skipHeader);
    std::span<const byte> s_;
};

// cryptobyte.Builder: appends DER.
class Builder {
public:
    // The bytes built so far.
    slice<byte> Bytes() const { return slice<byte>::of(std::span<const byte>(buf_.data(), buf_.size())); }
    std::span<const byte> span() const { return {buf_.data(), buf_.size()}; }

    void AddBytes(std::span<const byte> b) { buf_.insert(buf_.end(), b.begin(), b.end()); }
    void AddUint8(uint8 b) { buf_.push_back(b); }
    // An element of tag whose contents f adds.
    template <typename F>
    void AddASN1(Tag tag, F&& f) {
        Builder child;
        f(child);
        addElement(tag, child.span());
    }
    // An element of tag with contents.
    void AddASN1Bytes(Tag tag, std::span<const byte> contents) { addElement(tag, contents); }
    void AddASN1OctetString(std::span<const byte> b) { addElement(OCTET_STRING, b); }
    void AddASN1Int64(int64 v) { AddASN1Int64WithTag(v, INTEGER); }
    void AddASN1Int64WithTag(int64 v, Tag tag);
    void AddASN1BigInt(const big::Int& v);
    void AddASN1Boolean(bool v);
    void AddASN1NULL() { addElement(NULL_, {}); }
    void AddASN1ObjectIdentifier(const asn1::ObjectIdentifier& oid);
    // A BIT STRING of whole bytes.
    void AddASN1BitString(std::span<const byte> b);
    // UTCTime for the years 1950 to 2049, GeneralizedTime otherwise, as
    // encoding/asn1 marshals a time.Time.
    void AddASN1Time(const time::Time& t);

private:
    void addElement(Tag tag, std::span<const byte> contents);
    std::vector<byte> buf_;
};

// Whether b is in encoding/asn1's PrintableString set (no '*' or '&').
bool isPrintableForMarshal(byte b);
// A string as encoding/asn1 marshals one without a string type: a
// PrintableString if it can be one, otherwise a UTF8String.
void addASN1String(Builder& b, std::string_view s);

}  // namespace gopp::cryptobyte
