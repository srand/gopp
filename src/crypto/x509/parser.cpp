// crypto/x509: parsing certificates, after Go 1.27.3's parser.go.
#include <gopp/strings.hpp>

#include "crypto/x509/internal.hpp"

#include <format>
#include <set>
#include <string>

namespace gopp::x509 {

namespace {

bool isPrintable(byte b) {
    return ('a' <= b && b <= 'z') || ('A' <= b && b <= 'Z') || ('0' <= b && b <= '9') || ('\'' <= b && b <= ')') ||
           ('+' <= b && b <= '/') || b == ' ' || b == ':' || b == '=' || b == '?' ||
           // Not allowed in a PrintableString, but seen in certificates.
           b == '*' || b == '&';
}

void appendRune(std::string& s, uint32 r) {
    if (r < 0x80) {
        s += char(r);
    } else if (r < 0x800) {
        s += char(0xc0 | (r >> 6));
        s += char(0x80 | (r & 0x3f));
    } else if (r < 0x10000) {
        s += char(0xe0 | (r >> 12));
        s += char(0x80 | ((r >> 6) & 0x3f));
        s += char(0x80 | (r & 0x3f));
    } else {
        s += char(0xf0 | (r >> 18));
        s += char(0x80 | ((r >> 12) & 0x3f));
        s += char(0x80 | ((r >> 6) & 0x3f));
        s += char(0x80 | (r & 0x3f));
    }
}

bool validUTF8(std::span<const byte> s) {
    for (size_t i = 0; i < s.size();) {
        byte c = s[i];
        size_t n;
        uint32 r;
        if (c < 0x80) {
            i++;
            continue;
        } else if ((c >> 5) == 6) {
            n = 2;
            r = c & 0x1f;
        } else if ((c >> 4) == 14) {
            n = 3;
            r = c & 0x0f;
        } else if ((c >> 3) == 30) {
            n = 4;
            r = c & 0x07;
        } else {
            return false;
        }
        if (i + n > s.size()) return false;
        for (size_t k = 1; k < n; k++) {
            if ((s[i + k] & 0xc0) != 0x80) return false;
            r = r << 6 | (s[i + k] & 0x3f);
        }
        // Overlong forms, surrogates and values past U+10FFFF.
        if ((n == 2 && r < 0x80) || (n == 3 && r < 0x800) || (n == 4 && r < 0x10000) || r > 0x10ffff ||
            (r >= 0xd800 && r <= 0xdfff))
            return false;
        i += n;
    }
    return true;
}

std::pair<string, error> parseASN1String(cryptobyte::Tag tag, std::span<const byte> value) {
    switch (tag) {
        case cryptobyte::T61String: {
            std::string buf;
            for (byte v : value) appendRune(buf, v);
            return {string(buf), nullptr};
        }
        case cryptobyte::PrintableString:
            for (byte b : value)
                if (!isPrintable(b)) return {string(), errors::New("invalid PrintableString")};
            return {stringOf(value), nullptr};
        case cryptobyte::UTF8String:
            if (!validUTF8(value)) return {string(), errors::New("invalid UTF-8 string")};
            return {stringOf(value), nullptr};
        case cryptobyte::BMPString: {
            // UCS-2 (UTF-16 without surrogates), with an optional NUL at
            // the end.
            if (value.size() % 2 != 0) return {string(), errors::New("invalid BMPString")};
            if (size_t l = value.size(); l >= 2 && value[l - 1] == 0 && value[l - 2] == 0)
                value = value.subspan(0, l - 2);
            std::string s;
            for (size_t i = 0; i < value.size(); i += 2) {
                uint32 point = uint32(value[i]) << 8 | value[i + 1];
                if (point == 0xfffe || point == 0xffff || (point >= 0xfdd0 && point <= 0xfdef) ||
                    (point >= 0xd800 && point <= 0xdfff))
                    return {string(), errors::New("invalid BMPString")};
                appendRune(s, point);
            }
            return {string(s), nullptr};
        }
        case cryptobyte::IA5String:
            if (isIA5String(asStringView(value))) return {string(), errors::New("invalid IA5String")};
            return {stringOf(value), nullptr};
        case cryptobyte::NumericString:
            for (byte b : value)
                if (!(('0' <= b && b <= '9') || b == ' ')) return {string(), errors::New("invalid NumericString")};
            return {stringOf(value), nullptr};
    }
    return {string(), errors::New(string(std::format("unsupported string type: {}", int(tag))))};
}

// readASN1Any: the value of an attribute, a string, or for other types its
// DER in RawValue.
error readASN1Any(cryptobyte::String& der, pkix::AttributeTypeAndValue& attr) {
    cryptobyte::String fullValue;
    cryptobyte::Tag valueTag;
    if (!der.ReadAnyASN1Element(fullValue, valueTag)) return errors::New("invalid ASN.1 element");
    switch (valueTag) {
        case cryptobyte::T61String:
        case cryptobyte::PrintableString:
        case cryptobyte::UTF8String:
        case cryptobyte::BMPString:
        case cryptobyte::IA5String:
        case cryptobyte::NumericString: {
            cryptobyte::String raw;
            if (!fullValue.ReadASN1(raw, valueTag)) return errors::New("invalid ASN.1 element");
            auto [s, err] = parseASN1String(valueTag, raw.bytes());
            if (err) return err;
            attr.Value = s;
            return nullptr;
        }
        case cryptobyte::INTEGER: {
            int64 i;
            if (!fullValue.ReadASN1Integer(i)) return errors::New("invalid ASN.1 integer");
            break;
        }
        case cryptobyte::BOOLEAN: {
            bool b;
            if (!fullValue.ReadASN1Boolean(b)) return errors::New("invalid ASN.1 BOOLEAN");
            break;
        }
        case cryptobyte::OBJECT_IDENTIFIER: {
            asn1::ObjectIdentifier oid;
            if (!fullValue.ReadASN1ObjectIdentifier(oid)) return errors::New("invalid ASN.1 OBJECT IDENTIFIER");
            break;
        }
        default: break;
    }
    attr.RawValue = bytesOf(fullValue.bytes());
    return nullptr;
}

std::pair<time::Time, error> readASN1Time(cryptobyte::String& der) {
    time::Time t;
    if (der.PeekASN1Tag(cryptobyte::UTCTime)) {
        if (!der.ReadASN1UTCTime(t)) return {t, errors::New("x509: malformed UTCTime")};
    } else if (der.PeekASN1Tag(cryptobyte::GeneralizedTime)) {
        if (!der.ReadASN1GeneralizedTime(t)) return {t, errors::New("x509: malformed GeneralizedTime")};
    } else {
        return {t, errors::New("x509: unsupported time format")};
    }
    return {t, nullptr};
}

std::pair<pkix::Extension, error> parseExtension(cryptobyte::String der) {
    pkix::Extension ext;
    if (!der.ReadASN1ObjectIdentifier(ext.Id)) return {ext, errors::New("x509: malformed extension OID field")};
    if (der.PeekASN1Tag(cryptobyte::BOOLEAN)) {
        if (!der.ReadASN1Boolean(ext.Critical))
            return {ext, errors::New("x509: malformed extension critical field")};
    }
    cryptobyte::String val;
    if (!der.ReadASN1(val, cryptobyte::OCTET_STRING)) return {ext, errors::New("x509: malformed extension value field")};
    ext.Value = bytesOf(val.bytes());
    return {ext, nullptr};
}

std::pair<KeyUsage, error> parseKeyUsageExtension(cryptobyte::String der) {
    std::span<const byte> bits;
    size_t bitLength;
    if (!der.ReadASN1BitString(bits, bitLength)) return {KeyUsage{}, errors::New("x509: invalid key usage")};
    int usage = 0;
    for (size_t i = 0; i < 9; i++) {
        // BitString.At: 0 past the end.
        if (i < bitLength && (bits[i / 8] >> (7 - i % 8)) & 1) usage |= 1 << i;
    }
    return {KeyUsage(usage), nullptr};
}

std::tuple<bool, int, error> parseBasicConstraintsExtension(cryptobyte::String der) {
    bool isCA = false;
    cryptobyte::String seq;
    if (!der.ReadASN1(seq, cryptobyte::SEQUENCE)) return {false, 0, errors::New("x509: invalid basic constraints")};
    if (seq.PeekASN1Tag(cryptobyte::BOOLEAN)) {
        if (!seq.ReadASN1Boolean(isCA)) return {false, 0, errors::New("x509: invalid basic constraints")};
    }
    int maxPathLen = -1;
    if (seq.PeekASN1Tag(cryptobyte::INTEGER)) {
        uint64 mpl;
        if (!seq.ReadASN1Integer(mpl) || mpl > uint64(INT32_MAX))
            return {false, 0, errors::New("x509: invalid basic constraints")};
        maxPathLen = int(mpl);
    }
    return {isCA, maxPathLen, nullptr};
}

template <typename F>
error forEachSAN(cryptobyte::String der, F callback) {
    cryptobyte::String seq;
    if (!der.ReadASN1(seq, cryptobyte::SEQUENCE)) return errors::New("x509: invalid subject alternative names");
    while (!seq.Empty()) {
        cryptobyte::String san;
        cryptobyte::Tag tag;
        if (!seq.ReadAnyASN1(san, tag)) return errors::New("x509: invalid subject alternative name");
        if (error err = callback(int(tag ^ 0x80), san.bytes())) return err;
    }
    return nullptr;
}

error parseSANExtension(cryptobyte::String der, Certificate& out) {
    return forEachSAN(der, [&](int tag, std::span<const byte> data) -> error {
        switch (tag) {
            case 1: {  // rfc822Name
                string email = stringOf(data);
                if (isIA5String(email)) return errors::New("x509: SAN rfc822Name is malformed");
                out.EmailAddresses.push_back(email);
                break;
            }
            case 2: {  // dNSName
                string name = stringOf(data);
                if (isIA5String(name)) return errors::New("x509: SAN dNSName is malformed");
                out.DNSNames.push_back(name);
                break;
            }
            case 6: {  // uniformResourceIdentifier
                string uriStr = stringOf(data);
                if (isIA5String(uriStr)) return errors::New("x509: SAN uniformResourceIdentifier is malformed");
                auto [uri, err] = url::Parse(uriStr.view());
                if (err)
                    return errors::New(string(std::format("x509: cannot parse URI \"{}\": {}", uriStr.view(),
                                                          err.Error().view())));
                if (!uri.Host.empty() && !domainNameValid(uri.Host.view(), false))
                    return errors::New(string(std::format("x509: cannot parse URI \"{}\": invalid domain", uriStr.view())));
                out.URIs.push_back(uri);
                break;
            }
            case 7: {  // iPAddress
                if (data.size() == size_t(net::IPv6len)) {
                    if (!net::IP(bytesOf(data)).To4().empty())
                        return errors::New("x509: SAN iPAddress contains IPv4-mapped IPv6 address");
                    out.IPAddresses.push_back(net::IP(bytesOf(data)));
                } else if (data.size() == size_t(net::IPv4len)) {
                    out.IPAddresses.push_back(net::IP(bytesOf(data)));
                } else {
                    return errors::New(string("x509: cannot parse IP address of length " + std::to_string(data.size())));
                }
                break;
            }
        }
        return nullptr;
    });
}

std::pair<slice<byte>, error> parseAuthorityKeyIdentifier(const pkix::Extension& e) {
    // RFC 5280, Section 4.2.1.1
    if (e.Critical) return {slice<byte>(), errors::New("x509: authority key identifier incorrectly marked critical")};
    cryptobyte::String val(e.Value), akid;
    if (!val.ReadASN1(akid, cryptobyte::SEQUENCE)) return {slice<byte>(), errors::New("x509: invalid authority key identifier")};
    if (akid.PeekASN1Tag(cryptobyte::ContextSpecific(0))) {
        cryptobyte::String id;
        if (!akid.ReadASN1(id, cryptobyte::ContextSpecific(0)))
            return {slice<byte>(), errors::New("x509: invalid authority key identifier")};
        return {bytesOf(id.bytes()), nullptr};
    }
    return {slice<byte>(), nullptr};
}

error parseExtKeyUsageExtension(cryptobyte::String der, Certificate& out) {
    cryptobyte::String seq;
    if (!der.ReadASN1(seq, cryptobyte::SEQUENCE)) return errors::New("x509: invalid extended key usages");
    std::vector<ExtKeyUsage> extKeyUsages;
    std::vector<asn1::ObjectIdentifier> unknownUsages;
    while (!seq.Empty()) {
        asn1::ObjectIdentifier eku;
        if (!seq.ReadASN1ObjectIdentifier(eku)) return errors::New("x509: invalid extended key usages");
        bool known = false;
        for (int u = ExtKeyUsageAny; u <= ExtKeyUsageMicrosoftKernelCodeSigning; u++) {
            if (OID(ExtKeyUsage(u)).Equal(eku)) {
                extKeyUsages.push_back(ExtKeyUsage(u));
                known = true;
                break;
            }
        }
        if (!known) unknownUsages.push_back(std::move(eku));
    }
    out.ExtKeyUsage = std::move(extKeyUsages);
    out.UnknownExtKeyUsage = std::move(unknownUsages);
    return nullptr;
}

bool isValidIPMask(std::span<const byte> mask) {
    bool seenZero = false;
    for (byte b : mask) {
        if (seenZero) {
            if (b != 0) return false;
            continue;
        }
        switch (b) {
            case 0x00: case 0x80: case 0xc0: case 0xe0: case 0xf0: case 0xf8: case 0xfc: case 0xfe:
                seenZero = true;
                break;
            case 0xff: break;
            default: return false;
        }
    }
    return true;
}

std::string quoteGo(std::string_view v) {
    std::string q = "\"";
    for (char c : v) {
        if (c == '"' || c == '\\') q += '\\';
        q += c;
    }
    return q + "\"";
}

// The name constraints are checked by OpenSSL in Verify; parsing checks
// them as Go's does, without keeping them, and tells whether a name type
// go++ (and Go) doesn't handle is constrained.
std::pair<bool, error> parseNameConstraintsExtension(const pkix::Extension& e) {
    cryptobyte::String outer(e.Value), toplevel, permitted, excluded;
    bool havePermitted, haveExcluded;
    if (!outer.ReadASN1(toplevel, cryptobyte::SEQUENCE) || !outer.Empty() ||
        !toplevel.ReadOptionalASN1(permitted, havePermitted, cryptobyte::ContextSpecificConstructed(0)) ||
        !toplevel.ReadOptionalASN1(excluded, haveExcluded, cryptobyte::ContextSpecificConstructed(1)) ||
        !toplevel.Empty())
        return {false, errors::New("x509: invalid NameConstraints extension")};
    if ((!havePermitted && !haveExcluded) || (permitted.Empty() && excluded.Empty()))
        return {false, errors::New("x509: empty name constraints extension")};
    bool unhandled = false;
    for (cryptobyte::String* subtrees : {&permitted, &excluded}) {
        while (!subtrees->Empty()) {
            cryptobyte::String seq, value;
            cryptobyte::Tag tag;
            if (!subtrees->ReadASN1(seq, cryptobyte::SEQUENCE) || !seq.ReadAnyASN1(value, tag))
                return {false, errors::New("x509: invalid NameConstraints extension")};
            std::string_view v = asStringView(value.bytes());
            if (tag == cryptobyte::ContextSpecific(2)) {  // dNSName
                if (error err = isIA5String(v)) return {false, errors::New("x509: invalid constraint value: " + err.Error())};
                if (!domainNameValid(v, true))
                    return {false, errors::New(string("x509: failed to parse dnsName constraint " + quoteGo(v)))};
            } else if (tag == cryptobyte::ContextSpecific(7)) {  // iPAddress
                size_t l = value.size();
                if (l != 8 && l != 32)
                    return {false, errors::New(string(std::format("x509: IP constraint contained value of length {}", l)))};
                auto ip = value.bytes().subspan(0, l / 2);
                auto mask = value.bytes().subspan(l / 2);
                if (!isValidIPMask(mask)) {
                    std::string hx;
                    for (byte b : mask) hx += std::format("{:02x}", b);
                    return {false, errors::New(string("x509: IP constraint contained invalid mask " + hx))};
                }
                if (ip.size() == size_t(net::IPv6len) && !net::IP(bytesOf(ip)).To4().empty())
                    return {false, errors::New("x509: IP constraint contained IPv4-mapped IPv6 address")};
            } else if (tag == cryptobyte::ContextSpecific(1)) {  // rfc822Name
                if (error err = isIA5String(v)) return {false, errors::New("x509: invalid constraint value: " + err.Error())};
                // A mailbox if it has an @ (go++ checks only that its domain
                // part is a domain), else a domain.
                std::string_view domain = v;
                if (auto at = v.rfind('@'); at != std::string_view::npos) domain = v.substr(at + 1);
                if (!domainNameValid(domain, true))
                    return {false, errors::New(string("x509: failed to parse rfc822Name constraint " + quoteGo(v)))};
            } else if (tag == cryptobyte::ContextSpecific(6)) {  // uniformResourceIdentifier
                if (error err = isIA5String(v)) return {false, errors::New("x509: invalid constraint value: " + err.Error())};
                if (!net::ParseIP(v).empty())
                    return {false, errors::New(string("x509: failed to parse URI constraint " + quoteGo(v) +
                                                      ": cannot be IP address"))};
                if (!domainNameValid(v, true))
                    return {false, errors::New(string("x509: failed to parse URI constraint " + quoteGo(v)))};
            } else {
                unhandled = true;
            }
        }
    }
    return {unhandled, nullptr};
}

error processExtensions(Certificate& out) {
    for (const auto& e : out.Extensions) {
        bool unhandled = false;
        if (e.Id.size() == 4 && e.Id[0] == 2 && e.Id[1] == 5 && e.Id[2] == 29) {
            cryptobyte::String val(e.Value);
            switch (e.Id[3]) {
                case 15: {
                    auto [ku, err] = parseKeyUsageExtension(val);
                    if (err) return err;
                    out.KeyUsage = ku;
                    break;
                }
                case 19: {
                    auto [isCA, maxPathLen, err] = parseBasicConstraintsExtension(val);
                    if (err) return err;
                    out.IsCA = isCA;
                    out.MaxPathLen = maxPathLen;
                    out.BasicConstraintsValid = true;
                    out.MaxPathLenZero = out.MaxPathLen == 0;
                    break;
                }
                case 17:
                    if (error err = parseSANExtension(val, out)) return err;
                    if (out.DNSNames.empty() && out.EmailAddresses.empty() && out.IPAddresses.empty() &&
                        out.URIs.empty()) {
                        // Only types this package doesn't handle.
                        unhandled = true;
                    }
                    break;
                case 30: {
                    auto [u, err] = parseNameConstraintsExtension(e);
                    if (err) return err;
                    unhandled = u;
                    break;
                }
                case 31: {
                    // RFC 5280, 4.2.1.13: the URIs of fullName.
                    cryptobyte::String seq;
                    if (!val.ReadASN1(seq, cryptobyte::SEQUENCE)) return errors::New("x509: invalid CRL distribution points");
                    while (!seq.Empty()) {
                        cryptobyte::String dpDER, dpNameDER;
                        bool dpNamePresent;
                        if (!seq.ReadASN1(dpDER, cryptobyte::SEQUENCE)) return errors::New("x509: invalid CRL distribution point");
                        if (!dpDER.ReadOptionalASN1(dpNameDER, dpNamePresent, cryptobyte::ContextSpecificConstructed(0)))
                            return errors::New("x509: invalid CRL distribution point");
                        if (!dpNamePresent) continue;
                        cryptobyte::String full;
                        if (!dpNameDER.ReadASN1(full, cryptobyte::ContextSpecificConstructed(0)))
                            return errors::New("x509: invalid CRL distribution point");
                        while (!full.Empty()) {
                            if (!full.PeekASN1Tag(cryptobyte::ContextSpecific(6))) break;
                            cryptobyte::String uri;
                            if (!full.ReadASN1(uri, cryptobyte::ContextSpecific(6)))
                                return errors::New("x509: invalid CRL distribution point");
                            out.CRLDistributionPoints.push_back(stringOf(uri.bytes()));
                        }
                    }
                    break;
                }
                case 35: {
                    auto [akid, err] = parseAuthorityKeyIdentifier(e);
                    if (err) return err;
                    out.AuthorityKeyId = akid;
                    break;
                }
                case 36: {
                    // Policy constraints: checked for structure; go++ has
                    // no policy validation.
                    cryptobyte::String seq;
                    if (!val.ReadASN1(seq, cryptobyte::SEQUENCE))
                        return errors::New("x509: invalid policy constraints extension");
                    for (int tag = 0; tag <= 1; tag++) {
                        if (seq.PeekASN1Tag(cryptobyte::ContextSpecific(tag))) {
                            int64 v;
                            if (!seq.ReadASN1Int64WithTag(v, cryptobyte::ContextSpecific(tag)))
                                return errors::New("x509: invalid policy constraints extension");
                        }
                    }
                    break;
                }
                case 37:
                    if (error err = parseExtKeyUsageExtension(val, out)) return err;
                    break;
                case 14: {  // RFC 5280, 4.2.1.2
                    if (e.Critical) return errors::New("x509: subject key identifier incorrectly marked critical");
                    cryptobyte::String skid;
                    if (!val.ReadASN1(skid, cryptobyte::OCTET_STRING)) return errors::New("x509: invalid subject key identifier");
                    out.SubjectKeyId = bytesOf(skid.bytes());
                    break;
                }
                case 32: {
                    // Certificate policies: their OIDs, which go++ doesn't
                    // keep, checked for structure and duplicates.
                    cryptobyte::String seq;
                    if (!val.ReadASN1(seq, cryptobyte::SEQUENCE)) return errors::New("x509: invalid certificate policies");
                    std::set<std::string> seen;
                    while (!seq.Empty()) {
                        cryptobyte::String cp, policyID;
                        if (!seq.ReadASN1(cp, cryptobyte::SEQUENCE) ||
                            !cp.ReadASN1(policyID, cryptobyte::OBJECT_IDENTIFIER))
                            return errors::New("x509: invalid certificate policies");
                        std::string key(asStringView(policyID.bytes()));
                        if (!seen.insert(key).second) return errors::New("x509: invalid certificate policies");
                    }
                    break;
                }
                case 33: {
                    cryptobyte::String seq;
                    if (!val.ReadASN1(seq, cryptobyte::SEQUENCE)) return errors::New("x509: invalid policy mappings extension");
                    while (!seq.Empty()) {
                        cryptobyte::String s, issuer, subject;
                        if (!seq.ReadASN1(s, cryptobyte::SEQUENCE) ||
                            !s.ReadASN1(issuer, cryptobyte::OBJECT_IDENTIFIER) ||
                            !s.ReadASN1(subject, cryptobyte::OBJECT_IDENTIFIER))
                            return errors::New("x509: invalid policy mappings extension");
                    }
                    break;
                }
                case 54: {
                    int64 v;
                    if (!val.ReadASN1Integer(v)) return errors::New("x509: invalid inhibit any policy extension");
                    break;
                }
                default: unhandled = true;
            }
        } else if (e.Id.Equal(oidExtensionAuthorityInfoAccess)) {
            // RFC 5280 4.2.2.1: Authority Information Access
            if (e.Critical) return errors::New("x509: authority info access incorrectly marked critical");
            cryptobyte::String val(e.Value), seq;
            if (!val.ReadASN1(seq, cryptobyte::SEQUENCE)) return errors::New("x509: invalid authority info access");
            while (!seq.Empty()) {
                cryptobyte::String aiaDER;
                if (!seq.ReadASN1(aiaDER, cryptobyte::SEQUENCE)) return errors::New("x509: invalid authority info access");
                asn1::ObjectIdentifier method;
                if (!aiaDER.ReadASN1ObjectIdentifier(method)) return errors::New("x509: invalid authority info access");
                if (!aiaDER.PeekASN1Tag(cryptobyte::ContextSpecific(6))) continue;
                cryptobyte::String loc;
                if (!aiaDER.ReadASN1(loc, cryptobyte::ContextSpecific(6)))
                    return errors::New("x509: invalid authority info access");
                if (method.Equal(oidAuthorityInfoAccessOcsp)) out.OCSPServer.push_back(stringOf(loc.bytes()));
                else if (method.Equal(oidAuthorityInfoAccessIssuers))
                    out.IssuingCertificateURL.push_back(stringOf(loc.bytes()));
            }
        } else {
            // Unknown extensions are recorded if critical.
            unhandled = true;
        }
        if (e.Critical && unhandled) out.UnhandledCriticalExtensions.push_back(e.Id);
    }
    return nullptr;
}

std::pair<ptr<Certificate>, error> parseCertificate(std::span<const byte> der) {
    auto cert = make_ptr<Certificate>();
    cryptobyte::String input(der);
    cryptobyte::String certElem;
    // To be able to see where the certificate ends, Raw is read first.
    if (!input.ReadASN1Element(certElem, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed certificate")};
    // The certificate's own copy of its DER, which the Raw fields share.
    slice<byte> owned = bytesOf(certElem.bytes());
    auto sub = [&](cryptobyte::String s) {
        size_t off = size_t(s.bytes().data() - owned.data());
        return owned.Sub(off, off + s.size());
    };
    certElem = cryptobyte::String(owned);
    cert->Raw = owned;
    cryptobyte::String body;
    if (!certElem.ReadASN1(body, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed certificate")};

    cryptobyte::String tbs;
    if (!body.ReadASN1Element(tbs, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed tbs certificate")};
    cert->RawTBSCertificate = sub(tbs);
    cryptobyte::String tbsBody;
    if (!tbs.ReadASN1(tbsBody, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed tbs certificate")};
    tbs = tbsBody;

    int64 version;
    if (!tbs.ReadOptionalASN1Integer(version, cryptobyte::ContextSpecificConstructed(0), 0))
        return {nullptr, errors::New("x509: malformed version")};
    if (version < 0) return {nullptr, errors::New("x509: malformed version")};
    version++;
    if (version > 3) return {nullptr, errors::New("x509: invalid version")};
    cert->Version = int(version);

    if (!tbs.ReadASN1Integer(cert->SerialNumber)) return {nullptr, errors::New("x509: malformed serial number")};
    if (cert->SerialNumber.Sign() == -1) return {nullptr, errors::New("x509: negative serial number")};

    cryptobyte::String sigAISeq;
    if (!tbs.ReadASN1Element(sigAISeq, cryptobyte::SEQUENCE))
        return {nullptr, errors::New("x509: malformed signature algorithm identifier")};
    cert->RawSignatureAlgorithm = sub(sigAISeq);
    cryptobyte::String sigAI;
    if (!sigAISeq.ReadASN1(sigAI, cryptobyte::SEQUENCE))
        return {nullptr, errors::New("x509: malformed signature algorithm identifier")};
    // Before parsing the inner algorithm identifier, the outer one must
    // be the same.
    cryptobyte::String outerSigAISeq;
    if (!body.ReadASN1(outerSigAISeq, cryptobyte::SEQUENCE))
        return {nullptr, errors::New("x509: malformed algorithm identifier")};
    if (!std::ranges::equal(outerSigAISeq.bytes(), sigAI.bytes()))
        return {nullptr, errors::New("x509: inner and outer signature algorithm identifiers don't match")};
    auto [ai, aerr] = parseAI(sigAI);
    if (aerr) return {nullptr, aerr};
    cert->SignatureAlgorithm = getSignatureAlgorithmFromAI(ai);

    cryptobyte::String issuerSeq;
    if (!tbs.ReadASN1Element(issuerSeq, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed issuer")};
    cert->RawIssuer = sub(issuerSeq);
    auto [issuerRDNs, ierr] = parseName(issuerSeq);
    if (ierr) return {nullptr, ierr};
    cert->Issuer.FillFromRDNSequence(issuerRDNs);

    cryptobyte::String validity;
    if (!tbs.ReadASN1(validity, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed validity")};
    {
        auto [nb, err] = readASN1Time(validity);
        if (err) return {nullptr, err};
        auto [na, err2] = readASN1Time(validity);
        if (err2) return {nullptr, err2};
        cert->NotBefore = nb;
        cert->NotAfter = na;
    }

    cryptobyte::String subjectSeq;
    if (!tbs.ReadASN1Element(subjectSeq, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed issuer")};
    cert->RawSubject = sub(subjectSeq);
    auto [subjectRDNs, serr] = parseName(subjectSeq);
    if (serr) return {nullptr, serr};
    cert->Subject.FillFromRDNSequence(subjectRDNs);

    cryptobyte::String spki;
    if (!tbs.ReadASN1Element(spki, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed spki")};
    cert->RawSubjectPublicKeyInfo = sub(spki);
    cryptobyte::String spkiBody;
    if (!spki.ReadASN1(spkiBody, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed spki")};
    cryptobyte::String pkAISeq;
    if (!spkiBody.ReadASN1(pkAISeq, cryptobyte::SEQUENCE))
        return {nullptr, errors::New("x509: malformed public key algorithm identifier")};
    auto [pkAI, pkerr] = parseAI(pkAISeq);
    if (pkerr) return {nullptr, pkerr};
    cert->PublicKeyAlgorithm = getPublicKeyAlgorithmFromOID(pkAI.Algorithm);
    std::span<const byte> spk;
    size_t spkBits;
    if (!spkiBody.ReadASN1BitString(spk, spkBits)) return {nullptr, errors::New("x509: malformed subjectPublicKey")};
    if (cert->PublicKeyAlgorithm == RSA || cert->PublicKeyAlgorithm == ECDSA || cert->PublicKeyAlgorithm == Ed25519) {
        // RightAlign: the bits as whole bytes, which they are for these.
        auto [pub, err] = parsePublicKey(pkAI, spk);
        if (err) return {nullptr, err};
        cert->PublicKey = pub;
    }

    if (cert->Version > 1) {
        if (!tbs.SkipOptionalASN1(cryptobyte::ContextSpecific(1))) return {nullptr, errors::New("x509: malformed issuerUniqueID")};
        if (!tbs.SkipOptionalASN1(cryptobyte::ContextSpecific(2))) return {nullptr, errors::New("x509: malformed subjectUniqueID")};
        if (cert->Version == 3) {
            cryptobyte::String extensions;
            bool present;
            if (!tbs.ReadOptionalASN1(extensions, present, cryptobyte::ContextSpecificConstructed(3)))
                return {nullptr, errors::New("x509: malformed extensions")};
            if (present) {
                std::set<std::string> seenExts;
                cryptobyte::String exts;
                if (!extensions.ReadASN1(exts, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed extensions")};
                while (!exts.Empty()) {
                    cryptobyte::String extension;
                    if (!exts.ReadASN1(extension, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: malformed extension")};
                    auto [ext, err] = parseExtension(extension);
                    if (err) return {nullptr, err};
                    std::string oidStr(ext.Id.String().view());
                    if (!seenExts.insert(oidStr).second)
                        return {nullptr, errors::New(string(std::format(
                                             "x509: certificate contains duplicate extension with OID \"{}\"", oidStr)))};
                    cert->Extensions.push_back(std::move(ext));
                }
                if (error err = processExtensions(*cert)) return {nullptr, err};
            }
        }
    }

    std::span<const byte> signature;
    size_t sigBits;
    if (!body.ReadASN1BitString(signature, sigBits)) return {nullptr, errors::New("x509: malformed signature")};
    // RightAlign: shift a signature that isn't whole bytes.
    if (sigBits % 8 == 0) {
        cert->Signature = bytesOf(signature);
    } else {
        size_t shift = 8 - sigBits % 8;
        auto a = slice<byte>::make(signature.size());
        a[0] = byte(signature[0] >> shift);
        for (size_t i = 1; i < signature.size(); i++) {
            a[i] = byte(signature[i - 1] << (8 - shift));
            a[i] |= byte(signature[i] >> shift);
        }
        cert->Signature = a;
    }
    return {cert, nullptr};
}

}  // namespace

std::pair<pkix::RDNSequence, error> parseName(cryptobyte::String raw) {
    cryptobyte::String seq;
    if (!raw.ReadASN1(seq, cryptobyte::SEQUENCE)) return {{}, errors::New("x509: invalid RDNSequence")};
    pkix::RDNSequence rdnSeq;
    while (!seq.Empty()) {
        pkix::RelativeDistinguishedNameSET rdnSet;
        cryptobyte::String set;
        if (!seq.ReadASN1(set, cryptobyte::SET)) return {{}, errors::New("x509: invalid RDNSequence")};
        while (!set.Empty()) {
            cryptobyte::String atav;
            if (!set.ReadASN1(atav, cryptobyte::SEQUENCE))
                return {{}, errors::New("x509: invalid RDNSequence: invalid attribute")};
            pkix::AttributeTypeAndValue attr;
            if (!atav.ReadASN1ObjectIdentifier(attr.Type))
                return {{}, errors::New("x509: invalid RDNSequence: invalid attribute type")};
            if (error err = readASN1Any(atav, attr))
                return {{}, errors::New("x509: invalid RDNSequence: invalid attribute value: " + err.Error())};
            rdnSet.push_back(std::move(attr));
        }
        rdnSeq.push_back(std::move(rdnSet));
    }
    return {rdnSeq, nullptr};
}

bool domainNameValid(std::string_view s, bool constraint) {
    if (s.empty()) return true;
    // No trailing period: FQDNs aren't allowed in SANs or constraints.
    if (s.back() == '.') return false;
    long lastDot = -1;
    if (constraint && s[0] == '.') s = s.substr(1);
    for (size_t i = 0; i <= s.size(); i++) {
        if (i < s.size() && (static_cast<unsigned char>(s[i]) < 33 || static_cast<unsigned char>(s[i]) > 126)) return false;
        if (i == s.size() || s[i] == '.') {
            long labelLen = long(i);
            if (lastDot >= 0) labelLen -= lastDot + 1;
            if (labelLen == 0) return false;
            lastDot = long(i);
        }
    }
    return true;
}

std::pair<ptr<Certificate>, error> ParseCertificate(std::span<const byte> der) {
    auto [cert, err] = parseCertificate(der);
    if (err) return {nullptr, err};
    if (der.size() != cert->Raw.len()) return {nullptr, errors::New("x509: trailing data")};
    return {cert, nullptr};
}

std::pair<std::vector<ptr<Certificate>>, error> ParseCertificates(std::span<const byte> der) {
    std::vector<ptr<Certificate>> certs;
    while (!der.empty()) {
        auto [cert, err] = parseCertificate(der);
        if (err) return {{}, err};
        der = der.subspan(cert->Raw.len());
        certs.push_back(cert);
    }
    return {certs, nullptr};
}

}  // namespace gopp::x509
