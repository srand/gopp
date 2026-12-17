// The DER reader and builder of crypto/x509, after
// golang.org/x/crypto/cryptobyte.
#include "crypto/x509/cryptobyte.hpp"

#include "crypto/pkey.hpp"

#include <openssl/bn.h>
#include <openssl/crypto.h>

#include <string>

namespace gopp::cryptobyte {

bool String::read(String* out, Tag* outTag, bool skipHeader) {
    if (s_.size() < 2) return false;
    byte tag = s_[0], lenByte = s_[1];
    // High-tag-number form isn't supported.
    if ((tag & 0x1f) == 0x1f) return false;
    uint64 length, headerLen;
    if ((lenByte & 0x80) == 0) {
        length = uint64(lenByte) + 2;
        headerLen = 2;
    } else {
        size_t lenLen = lenByte & 0x7f;
        if (lenLen == 0 || lenLen > 4 || s_.size() < 2 + lenLen) return false;
        uint64 len32 = 0;
        for (size_t i = 0; i < lenLen; i++) len32 = len32 << 8 | s_[2 + i];
        // The shortest form: short form below 128, no leading zero octet.
        if (len32 < 128) return false;
        if ((len32 >> ((lenLen - 1) * 8)) == 0) return false;
        headerLen = 2 + lenLen;
        length = headerLen + len32;
    }
    if (length > s_.size()) return false;
    if (outTag) *outTag = tag;
    if (out) *out = String(s_.subspan(skipHeader ? headerLen : 0, skipHeader ? length - headerLen : length));
    s_ = s_.subspan(length);
    return true;
}

bool String::ReadASN1(String& out, Tag tag) {
    String saved = *this;
    Tag t;
    String o;
    if (!read(&o, &t, true)) return false;
    if (t != tag) {
        *this = saved;
        return false;
    }
    out = o;
    return true;
}

bool String::ReadASN1Element(String& out, Tag tag) {
    String saved = *this;
    Tag t;
    String o;
    if (!read(&o, &t, false)) return false;
    if (t != tag) {
        *this = saved;
        return false;
    }
    out = o;
    return true;
}

bool String::ReadAnyASN1(String& out, Tag& tag) { return read(&out, &tag, true); }
bool String::ReadAnyASN1Element(String& out, Tag& tag) { return read(&out, &tag, false); }

bool String::PeekASN1Tag(Tag tag) const { return !s_.empty() && s_[0] == tag; }

bool String::SkipASN1(Tag tag) {
    String unused;
    return ReadASN1(unused, tag);
}

bool String::SkipOptionalASN1(Tag tag) {
    if (!PeekASN1Tag(tag)) return true;
    return SkipASN1(tag);
}

bool String::ReadOptionalASN1(String& out, bool& present, Tag tag) {
    present = PeekASN1Tag(tag);
    if (present && !ReadASN1(out, tag)) return false;
    return true;
}

namespace {

bool checkASN1Integer(std::span<const byte> b) {
    if (b.empty()) return false;
    if (b.size() == 1) return true;
    if ((b[0] == 0 && (b[1] & 0x80) == 0) || (b[0] == 0xff && (b[1] & 0x80) == 0x80)) return false;
    return true;
}

}  // namespace

bool String::ReadASN1Integer(big::Int& out) {
    String bytes;
    if (!ReadASN1(bytes, INTEGER) || !checkASN1Integer(bytes.s_)) return false;
    auto b = bytes.s_;
    if (b[0] & 0x80) {
        // Negative: the magnitude is the two's complement.
        std::vector<byte> neg(b.begin(), b.end());
        for (auto& x : neg) x = static_cast<byte>(~x);
        big::Int m;
        m.SetBytes(neg);
        pkey::BN bn(BN_dup(pkey::bn(m)));
        BN_add_word(bn.get(), 1);
        char* hex = BN_bn2hex(bn.get());
        out.SetString(std::string("-") + hex, 16);
        OPENSSL_free(hex);
    } else {
        out.SetBytes(b);
    }
    return true;
}

bool String::ReadASN1Integer(int64& out) {
    String bytes;
    if (!ReadASN1(bytes, INTEGER) || !checkASN1Integer(bytes.s_) || bytes.s_.size() > 8) return false;
    uint64 v = (bytes.s_[0] & 0x80) ? ~uint64(0) : 0;
    for (byte x : bytes.s_) v = v << 8 | x;
    out = static_cast<int64>(v);
    return true;
}

bool String::ReadASN1Integer(uint64& out) {
    String bytes;
    if (!ReadASN1(bytes, INTEGER) || !checkASN1Integer(bytes.s_) || (bytes.s_[0] & 0x80)) return false;
    auto b = bytes.s_;
    if (b[0] == 0) b = b.subspan(1);
    if (b.size() > 8) return false;
    uint64 v = 0;
    for (byte x : b) v = v << 8 | x;
    out = v;
    return true;
}

bool String::ReadASN1Int64WithTag(int64& out, Tag tag) {
    String bytes;
    if (!ReadASN1(bytes, tag) || !checkASN1Integer(bytes.s_) || bytes.s_.size() > 8) return false;
    uint64 v = (bytes.s_[0] & 0x80) ? ~uint64(0) : 0;
    for (byte x : bytes.s_) v = v << 8 | x;
    out = static_cast<int64>(v);
    return true;
}

bool String::ReadOptionalASN1Integer(int64& out, Tag tag, int64 defaultValue) {
    bool present;
    String i;
    if (!ReadOptionalASN1(i, present, tag)) return false;
    if (!present) {
        out = defaultValue;
        return true;
    }
    return i.ReadASN1Integer(out) && i.Empty();
}

bool String::ReadASN1Boolean(bool& out) {
    String bytes;
    if (!ReadASN1(bytes, BOOLEAN) || bytes.s_.size() != 1) return false;
    if (bytes.s_[0] == 0) out = false;
    else if (bytes.s_[0] == 0xff) out = true;
    else return false;
    return true;
}

namespace {

bool readBase128Int(std::span<const byte>& s, int& out) {
    int ret = 0;
    for (int i = 0; !s.empty(); i++) {
        if (i == 5) return false;
        if (ret >= 1 << (31 - 7)) return false;
        ret <<= 7;
        byte b = s[0];
        s = s.subspan(1);
        if (i == 0 && b == 0x80) return false;
        ret |= b & 0x7f;
        if ((b & 0x80) == 0) {
            out = ret;
            return true;
        }
    }
    return false;
}

}  // namespace

bool String::ReadASN1ObjectIdentifier(asn1::ObjectIdentifier& out) {
    String bytes;
    if (!ReadASN1(bytes, OBJECT_IDENTIFIER) || bytes.Empty()) return false;
    auto s = bytes.s_;
    asn1::ObjectIdentifier oid;
    int v;
    if (!readBase128Int(s, v)) return false;
    if (v < 80) {
        oid.push_back(v / 40);
        oid.push_back(v % 40);
    } else {
        oid.push_back(2);
        oid.push_back(v - 80);
    }
    while (!s.empty()) {
        if (!readBase128Int(s, v)) return false;
        oid.push_back(v);
    }
    out = std::move(oid);
    return true;
}

bool String::ReadASN1BitString(std::span<const byte>& out, size_t& bitLength) {
    String bytes;
    if (!ReadASN1(bytes, BIT_STRING) || bytes.Empty()) return false;
    byte paddingBits = bytes.s_[0];
    auto b = bytes.s_.subspan(1);
    if (paddingBits > 7 || (b.empty() && paddingBits != 0) ||
        (!b.empty() && (b[b.size() - 1] & ((1 << paddingBits) - 1)) != 0))
        return false;
    bitLength = b.size() * 8 - paddingBits;
    out = b;
    return true;
}

namespace {

constexpr std::string_view utcTimeFormat = "060102150405Z0700";
constexpr std::string_view utcTimeFormatMinutes = "0601021504Z0700";
constexpr std::string_view generalizedTimeFormat = "20060102150405Z0700";

}  // namespace

bool String::ReadASN1UTCTime(time::Time& out) {
    String bytes;
    if (!ReadASN1(bytes, UTCTime)) return false;
    std::string_view t = asStringView(bytes.s_);
    std::string_view format = utcTimeFormat;
    auto [res, err] = time::Parse(format, t);
    if (err) {
        // Minute precision, which X.509 doesn't allow, but cryptobyte does.
        format = utcTimeFormatMinutes;
        std::tie(res, err) = time::Parse(format, t);
    }
    if (err) return false;
    if (res.Format(format) != t) return false;
    if (res.Year() >= 2050) res = res.AddDate(-100, 0, 0);
    out = res;
    return true;
}

bool String::ReadASN1GeneralizedTime(time::Time& out) {
    String bytes;
    if (!ReadASN1(bytes, GeneralizedTime)) return false;
    std::string_view t = asStringView(bytes.s_);
    auto [res, err] = time::Parse(generalizedTimeFormat, t);
    if (err) return false;
    if (res.Format(generalizedTimeFormat) != t) return false;
    out = res;
    return true;
}

void Builder::addElement(Tag tag, std::span<const byte> contents) {
    buf_.push_back(tag);
    size_t n = contents.size();
    if (n < 128) {
        buf_.push_back(static_cast<byte>(n));
    } else {
        int lenLen = 0;
        for (size_t x = n; x; x >>= 8) lenLen++;
        buf_.push_back(static_cast<byte>(0x80 | lenLen));
        for (int i = lenLen - 1; i >= 0; i--) buf_.push_back(static_cast<byte>(n >> (8 * i)));
    }
    buf_.insert(buf_.end(), contents.begin(), contents.end());
}

void Builder::AddASN1Int64WithTag(int64 v, Tag tag) {
    // The shortest two's complement.
    int n = 1;
    for (int64 i = v; i > 127 || i < -128; i >>= 8) n++;
    std::vector<byte> c;
    for (int i = n - 1; i >= 0; i--) c.push_back(static_cast<byte>(static_cast<uint64>(v) >> (8 * i)));
    addElement(tag, c);
}

void Builder::AddASN1BigInt(const big::Int& v) {
    if (v.Sign() < 0) {
        // The two's complement of the magnitude minus one, inverted.
        pkey::BN m(BN_dup(pkey::bn(v)));
        BN_set_negative(m.get(), 0);
        BN_sub_word(m.get(), 1);
        std::vector<byte> b(static_cast<size_t>(BN_num_bytes(m.get())));
        if (!b.empty()) BN_bn2bin(m.get(), b.data());
        for (auto& x : b) x = static_cast<byte>(~x);
        if (b.empty() || (b[0] & 0x80) == 0) b.insert(b.begin(), 0xff);
        addElement(INTEGER, b);
        return;
    }
    auto bytes = v.Bytes();
    std::vector<byte> b(bytes.begin(), bytes.end());
    if (b.empty() || (b[0] & 0x80)) b.insert(b.begin(), 0);
    addElement(INTEGER, b);
}

void Builder::AddASN1Boolean(bool v) {
    byte b = v ? 0xff : 0;
    addElement(BOOLEAN, std::span<const byte>(&b, 1));
}

void Builder::AddASN1ObjectIdentifier(const asn1::ObjectIdentifier& oid) {
    std::vector<byte> c;
    auto base128 = [&](uint64 v) {
        int n = 1;
        for (uint64 i = v >> 7; i; i >>= 7) n++;
        for (int i = n - 1; i >= 0; i--) {
            byte o = static_cast<byte>((v >> (7 * i)) & 0x7f);
            if (i) o |= 0x80;
            c.push_back(o);
        }
    };
    if (oid.size() >= 2) {
        base128(uint64(oid[0]) * 40 + uint64(oid[1]));
        for (size_t i = 2; i < oid.size(); i++) base128(uint64(oid[i]));
    }
    addElement(OBJECT_IDENTIFIER, c);
}

void Builder::AddASN1BitString(std::span<const byte> b) {
    std::vector<byte> c;
    c.reserve(b.size() + 1);
    c.push_back(0);
    c.insert(c.end(), b.begin(), b.end());
    addElement(BIT_STRING, c);
}

void Builder::AddASN1Time(const time::Time& t) {
    time::Time u = t.UTC();
    int year = u.Year();
    if (year < 1950 || year >= 2050) {
        string s = u.Format(generalizedTimeFormat);
        addElement(GeneralizedTime, as_bytes(s.view()));
    } else {
        string s = u.Format(utcTimeFormat);
        addElement(UTCTime, as_bytes(s.view()));
    }
}

bool isPrintableForMarshal(byte b) {
    return ('a' <= b && b <= 'z') || ('A' <= b && b <= 'Z') || ('0' <= b && b <= '9') || ('\'' <= b && b <= ')') ||
           ('+' <= b && b <= '/') || b == ' ' || b == ':' || b == '=' || b == '?';
}

void addASN1String(Builder& b, std::string_view s) {
    Tag tag = PrintableString;
    for (char c : s) {
        if (static_cast<unsigned char>(c) >= 0x80 || !isPrintableForMarshal(static_cast<byte>(c))) {
            tag = UTF8String;
            break;
        }
    }
    b.AddASN1Bytes(tag, as_bytes(s));
}

}  // namespace gopp::cryptobyte
