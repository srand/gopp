// Internal to go++'s crypto/x509: what its files share.
#pragma once

#include <gopp/crypto/ecdsa.hpp>
#include <gopp/crypto/ed25519.hpp>
#include <gopp/crypto/elliptic.hpp>
#include <gopp/crypto/rsa.hpp>
#include <gopp/crypto/x509.hpp>

#include "crypto/x509/cryptobyte.hpp"

#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gopp::x509 {

// The OIDs of x509.go.
extern const asn1::ObjectIdentifier oidSignatureMD5WithRSA, oidSignatureSHA1WithRSA, oidSignatureSHA256WithRSA,
    oidSignatureSHA384WithRSA, oidSignatureSHA512WithRSA, oidSignatureRSAPSS, oidSignatureDSAWithSHA1,
    oidSignatureDSAWithSHA256, oidSignatureECDSAWithSHA1, oidSignatureECDSAWithSHA256, oidSignatureECDSAWithSHA384,
    oidSignatureECDSAWithSHA512, oidSignatureEd25519, oidSHA256, oidSHA384, oidSHA512, oidMGF1,
    oidISOSignatureSHA1WithRSA;
extern const asn1::ObjectIdentifier oidPublicKeyRSA, oidPublicKeyDSA, oidPublicKeyECDSA, oidPublicKeyX25519,
    oidPublicKeyEd25519, oidPublicKeyMLDSA44, oidPublicKeyMLDSA65, oidPublicKeyMLDSA87;
extern const asn1::ObjectIdentifier oidNamedCurveP224, oidNamedCurveP256, oidNamedCurveP384, oidNamedCurveP521;
extern const asn1::ObjectIdentifier oidExtensionSubjectKeyId, oidExtensionKeyUsage, oidExtensionExtendedKeyUsage,
    oidExtensionAuthorityKeyId, oidExtensionBasicConstraints, oidExtensionSubjectAltName,
    oidExtensionCertificatePolicies, oidExtensionNameConstraints, oidExtensionCRLDistributionPoints,
    oidExtensionAuthorityInfoAccess;
extern const asn1::ObjectIdentifier oidAuthorityInfoAccessOcsp, oidAuthorityInfoAccessIssuers;

// An AlgorithmIdentifier: its OID, and its parameters as a whole element
// (empty if absent).
struct algorithmIdentifier {
    asn1::ObjectIdentifier Algorithm;
    std::span<const byte> Parameters;
};

// The DER of NULL.
inline constexpr byte nullBytes[] = {0x05, 0x00};

std::pair<algorithmIdentifier, error> parseAI(cryptobyte::String der);
SignatureAlgorithm getSignatureAlgorithmFromAI(const algorithmIdentifier& ai);
PublicKeyAlgorithm getPublicKeyAlgorithmFromOID(const asn1::ObjectIdentifier& oid);
ptr<elliptic::Curve> namedCurveFromOID(const asn1::ObjectIdentifier& oid);
std::pair<asn1::ObjectIdentifier, bool> oidFromNamedCurve(const ptr<elliptic::Curve>& curve);

// The hash of a signature algorithm (0 for none), whether it is RSA-PSS,
// and its public key algorithm.
crypto::Hash hashFunc(SignatureAlgorithm algo);
bool isRSAPSS(SignatureAlgorithm algo);

// The public key of a SubjectPublicKeyInfo's algorithm and key bits.
std::pair<ptr<crypto::PublicKey>, error> parsePublicKey(const algorithmIdentifier& ai, std::span<const byte> data);
// The key bits of pub and its AlgorithmIdentifier, as DER.
std::tuple<slice<byte>, slice<byte>, error> marshalPublicKey(const crypto::PublicKey& pub);

// checkSignature: whether signature is a valid signature of signed by
// publicKey with algo.
error checkSignature(SignatureAlgorithm algo, std::span<const byte> signed_, std::span<const byte> signature,
                     const crypto::PublicKey* publicKey, bool allowSHA1);

// The uncompressed point of an ecdsa public key, and an ecdsa public key
// from one (checked to be on the curve).
std::pair<slice<byte>, error> ecPublicKeyBytes(const ecdsa::PublicKey& pub);
std::pair<ptr<ecdsa::PublicKey>, error> ecPublicKeyFromBytes(const ptr<elliptic::Curve>& curve,
                                                             std::span<const byte> data);
// ecdsa.ParseRawPrivateKey: the key of a fixed-size scalar, its public key
// computed.
std::pair<ptr<ecdsa::PrivateKey>, error> ecPrivateKeyFromBytes(const ptr<elliptic::Curve>& curve,
                                                               std::span<const byte> data);

// A copy of b as a slice.
inline slice<byte> bytesOf(std::span<const byte> b) { return slice<byte>::of(b); }
inline string stringOf(std::span<const byte> b) { return string(asStringView(b)); }

// isIA5String: nil if s is ASCII.
error isIA5String(std::string_view s);
// domainNameValid of parser.go.
bool domainNameValid(std::string_view s, bool constraint);

// Whether host is a valid host name pattern (a SAN) or input (to match).
bool validHostnamePattern(std::string_view host);
bool validHostnameInput(std::string_view host);

// The pkix.Name of an RDNSequence's DER, and the DER of a Name.
std::pair<pkix::RDNSequence, error> parseName(cryptobyte::String raw);
slice<byte> marshalName(const pkix::Name& name);

// checkChainConstraints: the name constraints of the CAs of chain, checked
// by OpenSSL on the certificates below them.
error checkChainConstraints(const std::vector<ptr<Certificate>>& chain);

// The system roots, loaded once; nil and the error if they can't be.
std::pair<ptr<CertPool>, error> systemRootsPool();
// Loads the roots of the system (root_unix.cpp, root_windows.cpp).
std::pair<ptr<CertPool>, error> loadSystemRoots();
// Go's loadOnDiskRoots: the roots of SSL_CERT_FILE (else the first of
// certFiles found) and SSL_CERT_DIR (else certDirectories).
std::pair<ptr<CertPool>, error> loadOnDiskRoots(std::span<const std::string_view> certFiles,
                                                std::span<const std::string_view> certDirectories);

// The SHA-224 of b as a string, a CertPool's key.
string sum224(std::span<const byte> b);

}  // namespace gopp::x509
