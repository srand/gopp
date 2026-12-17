// The crypto/x509/pkix package, the part that crypto/x509 needs: distinguished
// names and extensions, ported from Go 1.27.3.
//
//     pkix::Name n;
//     n.CommonName = "Jolt CA";
//     n.Organization = {"Jolt"};
//     fmt::Println("{}", n.String());   // "CN=Jolt CA,O=Jolt"
//
// go++ has no encoding/asn1: asn1::ObjectIdentifier is defined here, as the
// type of attribute and extension identifiers. An attribute's value is a
// string (Go's is any): the strings of a parsed name, and the strings of
// ExtraNames. Left out of Go's: AlgorithmIdentifier,
// AttributeTypeAndValueSET, CertificateList, TBSCertificateList and
// RevokedCertificate, which go with the CRLs and CSRs that go++'s
// crypto/x509 doesn't have.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>

#include <initializer_list>
#include <vector>
#endif

namespace gopp::asn1 {

// asn1.ObjectIdentifier: the components of an OID, such as {2, 5, 4, 3}.
struct ObjectIdentifier : std::vector<int> {
    using std::vector<int>::vector;

    // oi.Equal(other)
    bool Equal(const ObjectIdentifier& other) const { return *this == other; }
    // oi.String(): "2.5.4.3".
    string String() const;
};

}  // namespace gopp::asn1

namespace gopp::pkix {

// pkix.AttributeTypeAndValue. Value is the value of a string attribute (Go's
// is any). For an attribute of another ASN.1 type in a parsed name, Value
// is empty and RawValue (go++'s) holds its DER, which String writes as
// "#<hex>", as Go does.
struct AttributeTypeAndValue {
    asn1::ObjectIdentifier Type;
    string Value;
    slice<byte> RawValue{};
};

// pkix.RelativeDistinguishedNameSET
using RelativeDistinguishedNameSET = std::vector<AttributeTypeAndValue>;

// pkix.RDNSequence
struct RDNSequence : std::vector<RelativeDistinguishedNameSET> {
    using std::vector<RelativeDistinguishedNameSET>::vector;

    // r.String(): the RFC 2253 form, the last RDN first: "CN=x,O=y".
    string String() const;
};

// pkix.Extension: an X.509 extension.
struct Extension {
    asn1::ObjectIdentifier Id;
    bool Critical = false;
    slice<byte> Value;
};

// pkix.Name: an X.509 distinguished name. Names holds all the attributes of
// a parsed name; ExtraNames are added, raw, to a name that is marshaled.
// Unlike Go, an empty ExtraNames is treated as nil.
struct Name {
    std::vector<string> Country, Organization, OrganizationalUnit;
    std::vector<string> Locality, Province;
    std::vector<string> StreetAddress, PostalCode;
    string SerialNumber, CommonName;

    std::vector<AttributeTypeAndValue> Names;
    std::vector<AttributeTypeAndValue> ExtraNames;

    // n.FillFromRDNSequence(rdns)
    void FillFromRDNSequence(const RDNSequence& rdns);
    // n.ToRDNSequence()
    RDNSequence ToRDNSequence() const;
    // n.String(): the RFC 2253 form of the name.
    string String() const;
};

}  // namespace gopp::pkix
