// crypto/x509/pkix: distinguished names, after Go 1.27.3's pkix.go.
#include <gopp/crypto/x509/pkix.hpp>
#include <gopp/encoding/hex.hpp>

#include <string>

namespace gopp {

string asn1::ObjectIdentifier::String() const {
    std::string s;
    for (size_t i = 0; i < size(); i++) {
        if (i > 0) s += '.';
        s += std::to_string((*this)[i]);
    }
    return string(s);
}

namespace pkix {

namespace {

// The short names of attribute types, by OID.
const char* attributeTypeName(const asn1::ObjectIdentifier& t) {
    if (t.size() != 4 || t[0] != 2 || t[1] != 5 || t[2] != 4) return nullptr;
    switch (t[3]) {
        case 6: return "C";
        case 10: return "O";
        case 11: return "OU";
        case 3: return "CN";
        case 5: return "SERIALNUMBER";
        case 7: return "L";
        case 8: return "ST";
        case 9: return "STREET";
        case 17: return "POSTALCODE";
    }
    return nullptr;
}

const asn1::ObjectIdentifier oidCountry{2, 5, 4, 6};
const asn1::ObjectIdentifier oidOrganization{2, 5, 4, 10};
const asn1::ObjectIdentifier oidOrganizationalUnit{2, 5, 4, 11};
const asn1::ObjectIdentifier oidCommonName{2, 5, 4, 3};
const asn1::ObjectIdentifier oidSerialNumber{2, 5, 4, 5};
const asn1::ObjectIdentifier oidLocality{2, 5, 4, 7};
const asn1::ObjectIdentifier oidProvince{2, 5, 4, 8};
const asn1::ObjectIdentifier oidStreetAddress{2, 5, 4, 9};
const asn1::ObjectIdentifier oidPostalCode{2, 5, 4, 17};

bool oidInAttributeTypeAndValue(const asn1::ObjectIdentifier& oid, const std::vector<AttributeTypeAndValue>& atv) {
    for (const auto& a : atv)
        if (a.Type.Equal(oid)) return true;
    return false;
}

// Appends one RDN of the values, unless ExtraNames has the type.
void appendRDNs(const Name& n, RDNSequence& in, const std::vector<string>& values, const asn1::ObjectIdentifier& oid) {
    if (values.empty() || oidInAttributeTypeAndValue(oid, n.ExtraNames)) return;
    RelativeDistinguishedNameSET s;
    for (const string& v : values) s.push_back(AttributeTypeAndValue{oid, v});
    in.push_back(std::move(s));
}

// Decodes UTF-8 into code points, as Go's range over a string does: an
// invalid byte is U+FFFD and advances by one.
std::vector<std::pair<size_t, std::string_view>> runes(std::string_view s) {
    std::vector<std::pair<size_t, std::string_view>> out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 1;
        if (i + n > s.size()) n = 1;
        out.emplace_back(i, s.substr(i, n));
        i += n;
    }
    return out;
}

}  // namespace

string RDNSequence::String() const {
    std::string buf;
    for (size_t i = 0; i < size(); i++) {
        const auto& rdn = (*this)[size() - 1 - i];
        if (i > 0) buf += ',';
        for (size_t j = 0; j < rdn.size(); j++) {
            const auto& tv = rdn[j];
            if (j > 0) buf += '+';
            string oidString = tv.Type.String();
            const char* typeName = attributeTypeName(tv.Type);
            if (!typeName) {
                if (!tv.RawValue.empty()) {
                    buf += oidString.view();
                    buf += "=#";
                    buf += hex::EncodeToString(tv.RawValue).view();
                    continue;  // no value escaping necessary
                }
            }
            std::string_view valueString = tv.Value.view();
            std::string escaped;
            auto rs = runes(valueString);
            for (size_t k = 0; k < rs.size(); k++) {
                auto [pos, r] = rs[k];
                bool escape = false;
                if (r.size() == 1) {
                    switch (r[0]) {
                        case ',':
                        case '+':
                        case '"':
                        case '\\':
                        case '<':
                        case '>':
                        case ';': escape = true; break;
                        // Go compares the byte index of the rune with the
                        // last byte index of the string.
                        case ' ': escape = pos == 0 || pos == valueString.size() - 1; break;
                        case '#': escape = pos == 0; break;
                    }
                }
                if (escape) escaped += '\\';
                escaped += r;
            }
            buf += typeName ? std::string_view(typeName) : oidString.view();
            buf += '=';
            buf += escaped;
        }
    }
    return string(buf);
}

void Name::FillFromRDNSequence(const RDNSequence& rdns) {
    for (const auto& rdn : rdns) {
        for (const auto& atv : rdn) {
            Names.push_back(atv);
            if (!atv.RawValue.empty()) continue;  // not a string
            const auto& t = atv.Type;
            if (t.size() == 4 && t[0] == 2 && t[1] == 5 && t[2] == 4) {
                switch (t[3]) {
                    case 3: CommonName = atv.Value; break;
                    case 5: SerialNumber = atv.Value; break;
                    case 6: Country.push_back(atv.Value); break;
                    case 7: Locality.push_back(atv.Value); break;
                    case 8: Province.push_back(atv.Value); break;
                    case 9: StreetAddress.push_back(atv.Value); break;
                    case 10: Organization.push_back(atv.Value); break;
                    case 11: OrganizationalUnit.push_back(atv.Value); break;
                    case 17: PostalCode.push_back(atv.Value); break;
                }
            }
        }
    }
}

RDNSequence Name::ToRDNSequence() const {
    RDNSequence ret;
    appendRDNs(*this, ret, Country, oidCountry);
    appendRDNs(*this, ret, Province, oidProvince);
    appendRDNs(*this, ret, Locality, oidLocality);
    appendRDNs(*this, ret, StreetAddress, oidStreetAddress);
    appendRDNs(*this, ret, PostalCode, oidPostalCode);
    appendRDNs(*this, ret, Organization, oidOrganization);
    appendRDNs(*this, ret, OrganizationalUnit, oidOrganizationalUnit);
    if (!CommonName.empty()) appendRDNs(*this, ret, {CommonName}, oidCommonName);
    if (!SerialNumber.empty()) appendRDNs(*this, ret, {SerialNumber}, oidSerialNumber);
    for (const auto& atv : ExtraNames) ret.push_back({atv});
    return ret;
}

string Name::String() const {
    RDNSequence rdns;
    // With no ExtraNames, the parsed attributes that aren't fields come
    // first, so that they are at the end of the string.
    if (ExtraNames.empty()) {
        for (const auto& atv : Names) {
            const auto& t = atv.Type;
            if (t.size() == 4 && t[0] == 2 && t[1] == 5 && t[2] == 4) {
                switch (t[3]) {
                    case 3:
                    case 5:
                    case 6:
                    case 7:
                    case 8:
                    case 9:
                    case 10:
                    case 11:
                    case 17: continue;
                }
            }
            rdns.push_back({atv});
        }
    }
    for (auto& r : ToRDNSequence()) rdns.push_back(std::move(r));
    return rdns.String();
}

}  // namespace pkix

}  // namespace gopp
