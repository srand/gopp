// crypto/x509: algorithms, keys, signatures and CreateCertificate, after Go
// 1.27.3's x509.go.
#include <gopp/crypto/rand.hpp>
#include <gopp/crypto/sha1.hpp>
#include <gopp/crypto/sha256.hpp>

#include "crypto/pkey.hpp"
#include "crypto/x509/internal.hpp"

#include <openssl/ec.h>
#include <openssl/obj_mac.h>

#include <format>
#include <typeinfo>
#include <string>
#include <vector>

namespace gopp::x509 {

const error ErrUnsupportedAlgorithm =
    errors::detail::forever(errors::New("x509: cannot verify signature: algorithm unimplemented"));

const asn1::ObjectIdentifier oidSignatureMD5WithRSA{1, 2, 840, 113549, 1, 1, 4};
const asn1::ObjectIdentifier oidSignatureSHA1WithRSA{1, 2, 840, 113549, 1, 1, 5};
const asn1::ObjectIdentifier oidSignatureSHA256WithRSA{1, 2, 840, 113549, 1, 1, 11};
const asn1::ObjectIdentifier oidSignatureSHA384WithRSA{1, 2, 840, 113549, 1, 1, 12};
const asn1::ObjectIdentifier oidSignatureSHA512WithRSA{1, 2, 840, 113549, 1, 1, 13};
const asn1::ObjectIdentifier oidSignatureRSAPSS{1, 2, 840, 113549, 1, 1, 10};
const asn1::ObjectIdentifier oidSignatureDSAWithSHA1{1, 2, 840, 10040, 4, 3};
const asn1::ObjectIdentifier oidSignatureDSAWithSHA256{2, 16, 840, 1, 101, 3, 4, 3, 2};
const asn1::ObjectIdentifier oidSignatureECDSAWithSHA1{1, 2, 840, 10045, 4, 1};
const asn1::ObjectIdentifier oidSignatureECDSAWithSHA256{1, 2, 840, 10045, 4, 3, 2};
const asn1::ObjectIdentifier oidSignatureECDSAWithSHA384{1, 2, 840, 10045, 4, 3, 3};
const asn1::ObjectIdentifier oidSignatureECDSAWithSHA512{1, 2, 840, 10045, 4, 3, 4};
const asn1::ObjectIdentifier oidSignatureEd25519{1, 3, 101, 112};
const asn1::ObjectIdentifier oidSHA256{2, 16, 840, 1, 101, 3, 4, 2, 1};
const asn1::ObjectIdentifier oidSHA384{2, 16, 840, 1, 101, 3, 4, 2, 2};
const asn1::ObjectIdentifier oidSHA512{2, 16, 840, 1, 101, 3, 4, 2, 3};
const asn1::ObjectIdentifier oidMGF1{1, 2, 840, 113549, 1, 1, 8};
const asn1::ObjectIdentifier oidISOSignatureSHA1WithRSA{1, 3, 14, 3, 2, 29};

const asn1::ObjectIdentifier oidPublicKeyRSA{1, 2, 840, 113549, 1, 1, 1};
const asn1::ObjectIdentifier oidPublicKeyDSA{1, 2, 840, 10040, 4, 1};
const asn1::ObjectIdentifier oidPublicKeyECDSA{1, 2, 840, 10045, 2, 1};
const asn1::ObjectIdentifier oidPublicKeyX25519{1, 3, 101, 110};
const asn1::ObjectIdentifier oidPublicKeyEd25519{1, 3, 101, 112};
const asn1::ObjectIdentifier oidPublicKeyMLDSA44{2, 16, 840, 1, 101, 3, 4, 3, 17};
const asn1::ObjectIdentifier oidPublicKeyMLDSA65{2, 16, 840, 1, 101, 3, 4, 3, 18};
const asn1::ObjectIdentifier oidPublicKeyMLDSA87{2, 16, 840, 1, 101, 3, 4, 3, 19};

const asn1::ObjectIdentifier oidNamedCurveP224{1, 3, 132, 0, 33};
const asn1::ObjectIdentifier oidNamedCurveP256{1, 2, 840, 10045, 3, 1, 7};
const asn1::ObjectIdentifier oidNamedCurveP384{1, 3, 132, 0, 34};
const asn1::ObjectIdentifier oidNamedCurveP521{1, 3, 132, 0, 35};

const asn1::ObjectIdentifier oidExtensionSubjectKeyId{2, 5, 29, 14};
const asn1::ObjectIdentifier oidExtensionKeyUsage{2, 5, 29, 15};
const asn1::ObjectIdentifier oidExtensionExtendedKeyUsage{2, 5, 29, 37};
const asn1::ObjectIdentifier oidExtensionAuthorityKeyId{2, 5, 29, 35};
const asn1::ObjectIdentifier oidExtensionBasicConstraints{2, 5, 29, 19};
const asn1::ObjectIdentifier oidExtensionSubjectAltName{2, 5, 29, 17};
const asn1::ObjectIdentifier oidExtensionCertificatePolicies{2, 5, 29, 32};
const asn1::ObjectIdentifier oidExtensionNameConstraints{2, 5, 29, 30};
const asn1::ObjectIdentifier oidExtensionCRLDistributionPoints{2, 5, 29, 31};
const asn1::ObjectIdentifier oidExtensionAuthorityInfoAccess{1, 3, 6, 1, 5, 5, 7, 1, 1};

const asn1::ObjectIdentifier oidAuthorityInfoAccessOcsp{1, 3, 6, 1, 5, 5, 7, 48, 1};
const asn1::ObjectIdentifier oidAuthorityInfoAccessIssuers{1, 3, 6, 1, 5, 5, 7, 48, 2};

namespace {

// The DER RSA-PSS parameters for SHA-256, SHA-384 and SHA-512 (RFC 3447,
// Appendix A.2.3), as Go writes them.
constexpr byte pssParametersSHA256[] = {48, 52, 160, 15, 48, 13, 6, 9, 96, 134, 72, 1, 101, 3, 4, 2, 1, 5, 0,
                                        161, 28, 48, 26, 6, 9, 42, 134, 72, 134, 247, 13, 1, 1, 8, 48, 13, 6, 9,
                                        96, 134, 72, 1, 101, 3, 4, 2, 1, 5, 0, 162, 3, 2, 1, 32};
constexpr byte pssParametersSHA384[] = {48, 52, 160, 15, 48, 13, 6, 9, 96, 134, 72, 1, 101, 3, 4, 2, 2, 5, 0,
                                        161, 28, 48, 26, 6, 9, 42, 134, 72, 134, 247, 13, 1, 1, 8, 48, 13, 6, 9,
                                        96, 134, 72, 1, 101, 3, 4, 2, 2, 5, 0, 162, 3, 2, 1, 48};
constexpr byte pssParametersSHA512[] = {48, 52, 160, 15, 48, 13, 6, 9, 96, 134, 72, 1, 101, 3, 4, 2, 3, 5, 0,
                                        161, 28, 48, 26, 6, 9, 42, 134, 72, 134, 247, 13, 1, 1, 8, 48, 13, 6, 9,
                                        96, 134, 72, 1, 101, 3, 4, 2, 3, 5, 0, 162, 3, 2, 1, 64};

enum class paramsKind { null, empty, pss256, pss384, pss512 };

struct signatureAlgorithmDetail {
    SignatureAlgorithm algo;
    const char* name;
    const asn1::ObjectIdentifier* oid;
    paramsKind params;
    PublicKeyAlgorithm pubKeyAlgo;
    crypto::Hash hash;  // 0 for no pre-hashing
    bool isRSAPSS;
};

constexpr crypto::Hash noHash{};

const signatureAlgorithmDetail signatureAlgorithmDetails[] = {
    {MD5WithRSA, "MD5-RSA", &oidSignatureMD5WithRSA, paramsKind::null, RSA, crypto::Hash::MD5, false},
    {SHA1WithRSA, "SHA1-RSA", &oidSignatureSHA1WithRSA, paramsKind::null, RSA, crypto::Hash::SHA1, false},
    {SHA1WithRSA, "SHA1-RSA", &oidISOSignatureSHA1WithRSA, paramsKind::null, RSA, crypto::Hash::SHA1, false},
    {SHA256WithRSA, "SHA256-RSA", &oidSignatureSHA256WithRSA, paramsKind::null, RSA, crypto::Hash::SHA256, false},
    {SHA384WithRSA, "SHA384-RSA", &oidSignatureSHA384WithRSA, paramsKind::null, RSA, crypto::Hash::SHA384, false},
    {SHA512WithRSA, "SHA512-RSA", &oidSignatureSHA512WithRSA, paramsKind::null, RSA, crypto::Hash::SHA512, false},
    {SHA256WithRSAPSS, "SHA256-RSAPSS", &oidSignatureRSAPSS, paramsKind::pss256, RSA, crypto::Hash::SHA256, true},
    {SHA384WithRSAPSS, "SHA384-RSAPSS", &oidSignatureRSAPSS, paramsKind::pss384, RSA, crypto::Hash::SHA384, true},
    {SHA512WithRSAPSS, "SHA512-RSAPSS", &oidSignatureRSAPSS, paramsKind::pss512, RSA, crypto::Hash::SHA512, true},
    {DSAWithSHA1, "DSA-SHA1", &oidSignatureDSAWithSHA1, paramsKind::empty, DSA, crypto::Hash::SHA1, false},
    {DSAWithSHA256, "DSA-SHA256", &oidSignatureDSAWithSHA256, paramsKind::empty, DSA, crypto::Hash::SHA256, false},
    {ECDSAWithSHA1, "ECDSA-SHA1", &oidSignatureECDSAWithSHA1, paramsKind::empty, ECDSA, crypto::Hash::SHA1, false},
    {ECDSAWithSHA256, "ECDSA-SHA256", &oidSignatureECDSAWithSHA256, paramsKind::empty, ECDSA, crypto::Hash::SHA256,
     false},
    {ECDSAWithSHA384, "ECDSA-SHA384", &oidSignatureECDSAWithSHA384, paramsKind::empty, ECDSA, crypto::Hash::SHA384,
     false},
    {ECDSAWithSHA512, "ECDSA-SHA512", &oidSignatureECDSAWithSHA512, paramsKind::empty, ECDSA, crypto::Hash::SHA512,
     false},
    {PureEd25519, "Ed25519", &oidSignatureEd25519, paramsKind::empty, Ed25519, noHash, false},
    {MLDSA44, "ML-DSA-44", &oidPublicKeyMLDSA44, paramsKind::empty, MLDSA, noHash, false},
    {MLDSA65, "ML-DSA-65", &oidPublicKeyMLDSA65, paramsKind::empty, MLDSA, noHash, false},
    {MLDSA87, "ML-DSA-87", &oidPublicKeyMLDSA87, paramsKind::empty, MLDSA, noHash, false},
};

const signatureAlgorithmDetail* detailsOf(SignatureAlgorithm algo) {
    for (const auto& d : signatureAlgorithmDetails)
        if (d.algo == algo) return &d;
    return nullptr;
}

struct extKeyUsageOID {
    ExtKeyUsage extKeyUsage;
    asn1::ObjectIdentifier oid;
};

const extKeyUsageOID extKeyUsageOIDs[] = {
    {ExtKeyUsageAny, {2, 5, 29, 37, 0}},
    {ExtKeyUsageServerAuth, {1, 3, 6, 1, 5, 5, 7, 3, 1}},
    {ExtKeyUsageClientAuth, {1, 3, 6, 1, 5, 5, 7, 3, 2}},
    {ExtKeyUsageCodeSigning, {1, 3, 6, 1, 5, 5, 7, 3, 3}},
    {ExtKeyUsageEmailProtection, {1, 3, 6, 1, 5, 5, 7, 3, 4}},
    {ExtKeyUsageIPSECEndSystem, {1, 3, 6, 1, 5, 5, 7, 3, 5}},
    {ExtKeyUsageIPSECTunnel, {1, 3, 6, 1, 5, 5, 7, 3, 6}},
    {ExtKeyUsageIPSECUser, {1, 3, 6, 1, 5, 5, 7, 3, 7}},
    {ExtKeyUsageTimeStamping, {1, 3, 6, 1, 5, 5, 7, 3, 8}},
    {ExtKeyUsageOCSPSigning, {1, 3, 6, 1, 5, 5, 7, 3, 9}},
    {ExtKeyUsageMicrosoftServerGatedCrypto, {1, 3, 6, 1, 4, 1, 311, 10, 3, 3}},
    {ExtKeyUsageNetscapeServerGatedCrypto, {2, 16, 840, 1, 113730, 4, 1}},
    {ExtKeyUsageMicrosoftCommercialCodeSigning, {1, 3, 6, 1, 4, 1, 311, 2, 1, 22}},
    {ExtKeyUsageMicrosoftKernelCodeSigning, {1, 3, 6, 1, 4, 1, 311, 61, 1, 1}},
};

int nidOf(const ptr<elliptic::Curve>& c) {
    if (!c) return 0;
    if (c.get() == elliptic::P224().get()) return NID_secp224r1;
    if (c.get() == elliptic::P256().get()) return NID_X9_62_prime256v1;
    if (c.get() == elliptic::P384().get()) return NID_secp384r1;
    if (c.get() == elliptic::P521().get()) return NID_secp521r1;
    return 0;
}

struct groupDeleter {
    void operator()(EC_GROUP* g) const { EC_GROUP_free(g); }
};
struct pointDeleter {
    void operator()(EC_POINT* p) const { EC_POINT_free(p); }
};
using Group = std::unique_ptr<EC_GROUP, groupDeleter>;
using Point = std::unique_ptr<EC_POINT, pointDeleter>;

}  // namespace

std::pair<asn1::ObjectIdentifier, bool> extKeyUsageOID_(ExtKeyUsage eku);

string String(SignatureAlgorithm algo) {
    if (auto d = detailsOf(algo)) return string(d->name);
    return string(std::to_string(int(algo)));
}

string String(PublicKeyAlgorithm algo) {
    switch (algo) {
        case RSA: return "RSA";
        case DSA: return "DSA";
        case ECDSA: return "ECDSA";
        case Ed25519: return "Ed25519";
        case MLDSA: return "ML-DSA";
        default: return string(std::to_string(int(algo)));
    }
}

string String(KeyUsage ku) {
    switch (int(ku)) {
        case 1: return "digitalSignature";
        case 2: return "contentCommitment";
        case 4: return "keyEncipherment";
        case 8: return "dataEncipherment";
        case 16: return "keyAgreement";
        case 32: return "keyCertSign";
        case 64: return "cRLSign";
        case 128: return "encipherOnly";
        case 256: return "decipherOnly";
    }
    return string("KeyUsage(" + std::to_string(int(ku)) + ")");
}

string String(ExtKeyUsage eku) {
    static constexpr const char* names[] = {
        "anyExtendedKeyUsage", "serverAuth",  "clientAuth", "codeSigning",  "emailProtection",
        "ipsecEndSystem",      "ipsecTunnel", "ipsecUser",  "timeStamping", "OCSPSigning",
        "msSGC",               "nsSGC",       "msCodeCom",  "msKernelCode",
    };
    if (int(eku) < 0 || int(eku) >= int(std::size(names)))
        return string("ExtKeyUsage(" + std::to_string(int(eku)) + ")");
    return names[int(eku)];
}

asn1::ObjectIdentifier OID(ExtKeyUsage eku) {
    for (const auto& p : extKeyUsageOIDs)
        if (p.extKeyUsage == eku) return p.oid;
    panic("x509: internal error: known ExtKeyUsage has no OID");
}

std::pair<ExtKeyUsage, bool> extKeyUsageFromOID(const asn1::ObjectIdentifier& oid) {
    for (const auto& p : extKeyUsageOIDs)
        if (oid.Equal(p.oid)) return {p.extKeyUsage, true};
    return {ExtKeyUsageAny, false};
}

std::pair<asn1::ObjectIdentifier, bool> extKeyUsageOID_(ExtKeyUsage eku) {
    for (const auto& p : extKeyUsageOIDs)
        if (p.extKeyUsage == eku) return {p.oid, true};
    return {{}, false};
}

crypto::Hash hashFunc(SignatureAlgorithm algo) {
    auto d = detailsOf(algo);
    return d ? d->hash : noHash;
}

bool isRSAPSS(SignatureAlgorithm algo) {
    auto d = detailsOf(algo);
    return d && d->isRSAPSS;
}

std::pair<algorithmIdentifier, error> parseAI(cryptobyte::String der) {
    algorithmIdentifier ai;
    if (!der.ReadASN1ObjectIdentifier(ai.Algorithm)) return {ai, errors::New("x509: malformed OID")};
    if (der.Empty()) return {ai, nullptr};
    cryptobyte::String params;
    cryptobyte::Tag tag;
    if (!der.ReadAnyASN1Element(params, tag)) return {ai, errors::New("x509: malformed parameters")};
    ai.Parameters = params.bytes();
    return {ai, nullptr};
}

namespace {

bool isNullOrEmpty(std::span<const byte> p) {
    return p.empty() || (p.size() == 2 && p[0] == nullBytes[0] && p[1] == nullBytes[1]);
}

// An AlgorithmIdentifier SEQUENCE inside [n] EXPLICIT.
bool readExplicitAI(cryptobyte::String& seq, int n, algorithmIdentifier& out) {
    cryptobyte::String e, ai;
    if (!seq.ReadASN1(e, cryptobyte::ContextSpecificConstructed(n)) || !e.ReadASN1(ai, cryptobyte::SEQUENCE))
        return false;
    auto [a, err] = parseAI(ai);
    if (err) return false;
    out = a;
    return true;
}

}  // namespace

SignatureAlgorithm getSignatureAlgorithmFromAI(const algorithmIdentifier& ai) {
    if (ai.Algorithm.Equal(oidSignatureEd25519) || ai.Algorithm.Equal(oidPublicKeyMLDSA44) ||
        ai.Algorithm.Equal(oidPublicKeyMLDSA65) || ai.Algorithm.Equal(oidPublicKeyMLDSA87)) {
        // RFC 8410, Section 3, and RFC 9881, Section 2: no parameters.
        if (!ai.Parameters.empty()) return UnknownSignatureAlgorithm;
    }
    if (!ai.Algorithm.Equal(oidSignatureRSAPSS)) {
        for (const auto& d : signatureAlgorithmDetails)
            if (ai.Algorithm.Equal(*d.oid)) return d.algo;
        return UnknownSignatureAlgorithm;
    }
    // RSA-PSS carries its parameters: the hash, MGF1 with the same hash,
    // the salt length of the hash, and the default trailer.
    cryptobyte::String p(ai.Parameters), seq;
    if (!p.ReadASN1(seq, cryptobyte::SEQUENCE)) return UnknownSignatureAlgorithm;
    algorithmIdentifier hash, mgf;
    if (!readExplicitAI(seq, 0, hash) || !readExplicitAI(seq, 1, mgf)) return UnknownSignatureAlgorithm;
    cryptobyte::String saltE;
    int64 saltLength = 0, trailerField = 1;
    if (!seq.ReadASN1(saltE, cryptobyte::ContextSpecificConstructed(2)) || !saltE.ReadASN1Integer(saltLength))
        return UnknownSignatureAlgorithm;
    if (seq.PeekASN1Tag(cryptobyte::ContextSpecificConstructed(3))) {
        cryptobyte::String t;
        if (!seq.ReadASN1(t, cryptobyte::ContextSpecificConstructed(3)) || !t.ReadASN1Integer(trailerField))
            return UnknownSignatureAlgorithm;
    }
    cryptobyte::String mgfParams(mgf.Parameters), mgfAI;
    if (!mgfParams.ReadASN1(mgfAI, cryptobyte::SEQUENCE)) return UnknownSignatureAlgorithm;
    auto [mgf1HashFunc, err] = parseAI(mgfAI);
    if (err) return UnknownSignatureAlgorithm;
    if (!isNullOrEmpty(hash.Parameters) || !mgf.Algorithm.Equal(oidMGF1) ||
        !mgf1HashFunc.Algorithm.Equal(hash.Algorithm) || !isNullOrEmpty(mgf1HashFunc.Parameters) || trailerField != 1)
        return UnknownSignatureAlgorithm;
    if (hash.Algorithm.Equal(oidSHA256) && saltLength == 32) return SHA256WithRSAPSS;
    if (hash.Algorithm.Equal(oidSHA384) && saltLength == 48) return SHA384WithRSAPSS;
    if (hash.Algorithm.Equal(oidSHA512) && saltLength == 64) return SHA512WithRSAPSS;
    return UnknownSignatureAlgorithm;
}

PublicKeyAlgorithm getPublicKeyAlgorithmFromOID(const asn1::ObjectIdentifier& oid) {
    if (oid.Equal(oidPublicKeyRSA)) return RSA;
    if (oid.Equal(oidPublicKeyDSA)) return DSA;
    if (oid.Equal(oidPublicKeyECDSA)) return ECDSA;
    if (oid.Equal(oidPublicKeyEd25519)) return Ed25519;
    if (oid.Equal(oidPublicKeyMLDSA44) || oid.Equal(oidPublicKeyMLDSA65) || oid.Equal(oidPublicKeyMLDSA87))
        return MLDSA;
    return UnknownPublicKeyAlgorithm;
}

ptr<elliptic::Curve> namedCurveFromOID(const asn1::ObjectIdentifier& oid) {
    if (oid.Equal(oidNamedCurveP224)) return elliptic::P224();
    if (oid.Equal(oidNamedCurveP256)) return elliptic::P256();
    if (oid.Equal(oidNamedCurveP384)) return elliptic::P384();
    if (oid.Equal(oidNamedCurveP521)) return elliptic::P521();
    return nullptr;
}

std::pair<asn1::ObjectIdentifier, bool> oidFromNamedCurve(const ptr<elliptic::Curve>& curve) {
    switch (nidOf(curve)) {
        case NID_secp224r1: return {oidNamedCurveP224, true};
        case NID_X9_62_prime256v1: return {oidNamedCurveP256, true};
        case NID_secp384r1: return {oidNamedCurveP384, true};
        case NID_secp521r1: return {oidNamedCurveP521, true};
    }
    return {{}, false};
}

std::pair<slice<byte>, error> ecPublicKeyBytes(const ecdsa::PublicKey& pub) {
    int nid = nidOf(pub.Curve);
    if (!nid) return {slice<byte>(), errors::New("ecdsa: unsupported curve")};
    int bitSize = pub.Curve->Params().BitSize;
    if (pub.X.Sign() < 0 || pub.Y.Sign() < 0 || pub.X.BitLen() > bitSize || pub.Y.BitLen() > bitSize)
        return {slice<byte>(), errors::New("ecdsa: invalid public key")};
    size_t byteLen = size_t((bitSize + 7) / 8);
    auto buf = slice<byte>::make(1 + 2 * byteLen);
    buf[0] = 4;
    pub.X.FillBytes(std::span<byte>(buf.data() + 1, byteLen));
    pub.Y.FillBytes(std::span<byte>(buf.data() + 1 + byteLen, byteLen));
    // On the curve, and not at infinity.
    Group g(EC_GROUP_new_by_curve_name(nid));
    Point p(g ? EC_POINT_new(g.get()) : nullptr);
    bool ok = p && EC_POINT_oct2point(g.get(), p.get(), buf.data(), buf.len(), nullptr) == 1;
    ERR_clear_error();
    if (!ok) return {slice<byte>(), errors::New("ecdsa: invalid public key")};
    return {buf, nullptr};
}

std::pair<ptr<ecdsa::PublicKey>, error> ecPublicKeyFromBytes(const ptr<elliptic::Curve>& curve,
                                                             std::span<const byte> data) {
    if (data.empty() || data[0] != 4) return {nullptr, errors::New("ecdsa: invalid uncompressed public key")};
    int nid = nidOf(curve);
    if (!nid) return {nullptr, errors::New("ecdsa: curve not supported by ParseUncompressedPublicKey")};
    size_t byteLen = size_t((curve->Params().BitSize + 7) / 8);
    Group g(EC_GROUP_new_by_curve_name(nid));
    Point p(g ? EC_POINT_new(g.get()) : nullptr);
    bool ok = data.size() == 1 + 2 * byteLen && p &&
              EC_POINT_oct2point(g.get(), p.get(), data.data(), data.size(), nullptr) == 1;
    ERR_clear_error();
    if (!ok) return {nullptr, errors::New("crypto/ecdsa: invalid public key")};
    auto pub = make_ptr<ecdsa::PublicKey>();
    pub->Curve = curve;
    pub->X.SetBytes(data.subspan(1, byteLen));
    pub->Y.SetBytes(data.subspan(1 + byteLen, byteLen));
    return {pub, nullptr};
}

std::pair<ptr<ecdsa::PrivateKey>, error> ecPrivateKeyFromBytes(const ptr<elliptic::Curve>& curve,
                                                               std::span<const byte> data) {
    int nid = nidOf(curve);
    if (!nid) return {nullptr, errors::New("ecdsa: curve not supported by ParseRawPrivateKey")};
    const auto& params = curve->Params();
    size_t byteLen = size_t((params.N.BitLen() + 7) / 8);
    big::Int d;
    d.SetBytes(data);
    if (data.size() != byteLen || d.Sign() <= 0 || d.Cmp(params.N) >= 0)
        return {nullptr, errors::New("crypto/ecdsa: invalid private key")};
    Group g(EC_GROUP_new_by_curve_name(nid));
    Point q(g ? EC_POINT_new(g.get()) : nullptr);
    size_t pointLen = 1 + 2 * size_t((params.BitSize + 7) / 8);
    std::vector<unsigned char> point(pointLen);
    bool ok = q && EC_POINT_mul(g.get(), q.get(), pkey::bn(d), nullptr, nullptr, nullptr) == 1 &&
              EC_POINT_point2oct(g.get(), q.get(), POINT_CONVERSION_UNCOMPRESSED, point.data(), point.size(),
                                 nullptr) == pointLen;
    ERR_clear_error();
    if (!ok) return {nullptr, errors::New("crypto/ecdsa: invalid private key")};
    size_t coord = (pointLen - 1) / 2;
    auto priv = make_ptr<ecdsa::PrivateKey>();
    priv->PublicKey.Curve = curve;
    priv->PublicKey.X.SetBytes(std::span<const byte>(point.data() + 1, coord));
    priv->PublicKey.Y.SetBytes(std::span<const byte>(point.data() + 1 + coord, coord));
    priv->D = std::move(d);
    return {priv, nullptr};
}

std::pair<ptr<crypto::PublicKey>, error> parsePublicKey(const algorithmIdentifier& ai, std::span<const byte> data) {
    const auto& oid = ai.Algorithm;
    auto params = ai.Parameters;
    if (oid.Equal(oidPublicKeyRSA)) {
        // RFC 3279, Section 2.3.1: NULL parameters.
        if (params.size() != 2 || params[0] != nullBytes[0] || params[1] != nullBytes[1])
            return {nullptr, errors::New("x509: RSA key missing NULL parameters")};
        cryptobyte::String der(data), seq;
        if (!der.ReadASN1(seq, cryptobyte::SEQUENCE)) return {nullptr, errors::New("x509: invalid RSA public key")};
        big::Int n;
        int64 e;
        if (!seq.ReadASN1Integer(n)) return {nullptr, errors::New("x509: invalid RSA modulus")};
        if (!seq.ReadASN1Integer(e) || e != int64(int(e)))
            return {nullptr, errors::New("x509: invalid RSA public exponent")};
        if (n.Sign() <= 0) return {nullptr, errors::New("x509: RSA modulus is not a positive number")};
        if (e <= 0) return {nullptr, errors::New("x509: RSA public exponent is not a positive number")};
        auto pub = make_ptr<rsa::PublicKey>();
        pub->N = std::move(n);
        pub->E = int(e);
        return {pub, nullptr};
    }
    if (oid.Equal(oidPublicKeyECDSA)) {
        cryptobyte::String paramsDer(params);
        asn1::ObjectIdentifier namedCurveOID;
        if (!paramsDer.ReadASN1ObjectIdentifier(namedCurveOID))
            return {nullptr, errors::New("x509: invalid ECDSA parameters")};
        auto namedCurve = namedCurveFromOID(namedCurveOID);
        if (!namedCurve) return {nullptr, errors::New("x509: unsupported elliptic curve")};
        auto [pub, err] = ecPublicKeyFromBytes(namedCurve, data);
        if (err) return {nullptr, err};
        return {pub, nullptr};
    }
    if (oid.Equal(oidPublicKeyEd25519)) {
        if (!params.empty()) return {nullptr, errors::New("x509: Ed25519 key encoded with illegal parameters")};
        if (data.size() != size_t(ed25519::PublicKeySize))
            return {nullptr, errors::New("x509: wrong Ed25519 public key size")};
        auto pub = make_ptr<ed25519::PublicKey>();
        pub->key = bytesOf(data);
        return {pub, nullptr};
    }
    if (oid.Equal(oidPublicKeyMLDSA44) || oid.Equal(oidPublicKeyMLDSA65) || oid.Equal(oidPublicKeyMLDSA87))
        return {nullptr, errors::New("x509: ML-DSA public keys are not supported")};
    if (oid.Equal(oidPublicKeyX25519)) return {nullptr, errors::New("x509: X25519 public keys are not supported")};
    if (oid.Equal(oidPublicKeyDSA)) return {nullptr, errors::New("x509: DSA public keys are not supported")};
    return {nullptr, errors::New("x509: unknown public key algorithm")};
}

std::tuple<slice<byte>, slice<byte>, error> marshalPublicKey(const crypto::PublicKey& pub) {
    cryptobyte::Builder ai;
    slice<byte> publicKeyBytes;
    if (auto k = dynamic_cast<const rsa::PublicKey*>(&pub)) {
        cryptobyte::Builder b;
        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1BigInt(k->N);
            b.AddASN1Int64(k->E);
        });
        publicKeyBytes = b.Bytes();
        ai.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1ObjectIdentifier(oidPublicKeyRSA);
            // NULL parameters, as RFC 3279, Section 2.3.1 requires.
            b.AddASN1NULL();
        });
    } else if (auto k = dynamic_cast<const ecdsa::PublicKey*>(&pub)) {
        auto [oid, ok] = oidFromNamedCurve(k->Curve);
        if (!ok) return {slice<byte>(), slice<byte>(), errors::New("x509: unsupported elliptic curve")};
        auto [bytes, err] = ecPublicKeyBytes(*k);
        if (err) return {slice<byte>(), slice<byte>(), err};
        publicKeyBytes = bytes;
        ai.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1ObjectIdentifier(oidPublicKeyECDSA);
            b.AddASN1ObjectIdentifier(oid);
        });
    } else if (auto k = dynamic_cast<const ed25519::PublicKey*>(&pub)) {
        publicKeyBytes = k->key;
        ai.AddASN1(cryptobyte::SEQUENCE,
                   [&](cryptobyte::Builder& b) { b.AddASN1ObjectIdentifier(oidPublicKeyEd25519); });
    } else {
        return {slice<byte>(), slice<byte>(),
                errors::New(string(std::format("x509: unsupported public key type: {}", typeid(pub).name())))};
    }
    return {publicKeyBytes, ai.Bytes(), nullptr};
}

std::pair<slice<byte>, error> MarshalPKIXPublicKey(const crypto::PublicKey& pub) {
    auto [publicKeyBytes, ai, err] = marshalPublicKey(pub);
    if (err) return {slice<byte>(), err};
    cryptobyte::Builder b;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        b.AddBytes(ai);
        b.AddASN1BitString(publicKeyBytes);
    });
    return {b.Bytes(), nullptr};
}

namespace {

// A SubjectPublicKeyInfo: its algorithm and key bits.
bool readSPKI(cryptobyte::String spki, algorithmIdentifier& ai, std::span<const byte>& key, error& err) {
    cryptobyte::String seq, aiSeq;
    if (!spki.ReadASN1(seq, cryptobyte::SEQUENCE) || !seq.ReadASN1(aiSeq, cryptobyte::SEQUENCE)) return false;
    auto [a, aerr] = parseAI(aiSeq);
    if (aerr) {
        err = aerr;
        return true;
    }
    ai = a;
    size_t bits;
    if (!seq.ReadASN1BitString(key, bits) || bits % 8 != 0) return false;
    return seq.Empty();
}

}  // namespace

std::pair<ptr<crypto::PublicKey>, error> ParsePKIXPublicKey(std::span<const byte> derBytes) {
    cryptobyte::String in(derBytes), elem;
    if (!in.ReadASN1Element(elem, cryptobyte::SEQUENCE)) {
        return {nullptr, errors::New("asn1: structure error: tags don't match")};
    }
    algorithmIdentifier ai;
    std::span<const byte> key;
    error err;
    if (!readSPKI(elem, ai, key, err)) {
        // A PKCS #1 key: SEQUENCE { INTEGER, INTEGER }.
        cryptobyte::String p(elem), s;
        big::Int n, e;
        if (p.ReadASN1(s, cryptobyte::SEQUENCE) && s.ReadASN1Integer(n) && s.ReadASN1Integer(e))
            return {nullptr,
                    errors::New("x509: failed to parse public key (use ParsePKCS1PublicKey instead for this key format)")};
        return {nullptr, errors::New("asn1: structure error: invalid SubjectPublicKeyInfo")};
    }
    if (err) return {nullptr, err};
    if (!in.Empty()) return {nullptr, errors::New("x509: trailing data after ASN.1 of public-key")};
    return parsePublicKey(ai, key);
}

error checkSignature(SignatureAlgorithm algo, std::span<const byte> signed_, std::span<const byte> signature,
                     const crypto::PublicKey* publicKey, bool allowSHA1) {
    crypto::Hash hashType{};
    PublicKeyAlgorithm pubKeyAlgo = UnknownPublicKeyAlgorithm;
    if (auto d = detailsOf(algo)) {
        hashType = d->hash;
        pubKeyAlgo = d->pubKeyAlgo;
    }
    slice<byte> digest;
    std::span<const byte> msg = signed_;
    if (hashType == noHash) {
        if (pubKeyAlgo != Ed25519 && pubKeyAlgo != MLDSA) return ErrUnsupportedAlgorithm;
    } else if (hashType == crypto::Hash::MD5) {
        return make_ptr<InsecureAlgorithmError>(algo);
    } else {
        // SHA-1 signatures are only allowed for CRLs and CSRs.
        if (hashType == crypto::Hash::SHA1 && !allowSHA1) return make_ptr<InsecureAlgorithmError>(algo);
        if (!crypto::Available(hashType)) return ErrUnsupportedAlgorithm;
        auto h = crypto::New(hashType);
        h->Write(signed_);
        digest = h->Sum(slice<byte>());
        msg = digest;
    }
    auto mismatch = [&](const char* type) {
        return errors::New(string(std::format(
            "x509: signature algorithm specifies an {} public key, but have public key of type {}",
            String(pubKeyAlgo).view(), type)));
    };
    if (auto pub = dynamic_cast<const rsa::PublicKey*>(publicKey)) {
        if (pubKeyAlgo != RSA) return mismatch("*rsa.PublicKey");
        if (isRSAPSS(algo)) {
            rsa::PSSOptions opts;
            opts.SaltLength = rsa::PSSSaltLengthEqualsHash;
            return rsa::VerifyPSS(*pub, hashType, msg, signature, &opts);
        }
        return rsa::VerifyPKCS1v15(*pub, hashType, msg, signature);
    }
    if (auto pub = dynamic_cast<const ecdsa::PublicKey*>(publicKey)) {
        if (pubKeyAlgo != ECDSA) return mismatch("*ecdsa.PublicKey");
        if (!ecdsa::VerifyASN1(*pub, msg, signature)) return errors::New("x509: ECDSA verification failure");
        return nullptr;
    }
    if (auto pub = dynamic_cast<const ed25519::PublicKey*>(publicKey)) {
        if (pubKeyAlgo != Ed25519) return mismatch("ed25519.PublicKey");
        if (!ed25519::Verify(*pub, msg, signature)) return errors::New("x509: Ed25519 verification failure");
        return nullptr;
    }
    return ErrUnsupportedAlgorithm;
}

bool Certificate::Equal(const ptr<Certificate>& other) const {
    if (!other) return false;
    return std::ranges::equal(Raw, other->Raw);
}

namespace {

bool oidInExtensions(const asn1::ObjectIdentifier& oid, const std::vector<pkix::Extension>& extensions) {
    for (const auto& e : extensions)
        if (e.Id.Equal(oid)) return true;
    return false;
}

}  // namespace

bool Certificate::hasSANExtension() const { return oidInExtensions(oidExtensionSubjectAltName, Extensions); }
bool Certificate::hasNameConstraints() const { return oidInExtensions(oidExtensionNameConstraints, Extensions); }

error Certificate::CheckSignatureFrom(const Certificate& parent) const {
    // RFC 5280, 4.2.1.9: a version 3 certificate without basic constraints,
    // or not a CA, can't verify certificate signatures.
    if ((parent.Version == 3 && !parent.BasicConstraintsValid) || (parent.BasicConstraintsValid && !parent.IsCA))
        return make_ptr<ConstraintViolationError>();
    if (parent.KeyUsage != 0 && (parent.KeyUsage & KeyUsageCertSign) == 0) return make_ptr<ConstraintViolationError>();
    if (parent.PublicKeyAlgorithm == UnknownPublicKeyAlgorithm) return ErrUnsupportedAlgorithm;
    return checkSignature(SignatureAlgorithm, RawTBSCertificate, Signature, parent.PublicKey.get(), false);
}

error Certificate::CheckSignature(x509::SignatureAlgorithm algo, std::span<const byte> signed_,
                                  std::span<const byte> signature) const {
    return checkSignature(algo, signed_, signature, PublicKey.get(), true);
}

string InsecureAlgorithmError::Error() const {
    return "x509: cannot verify signature: insecure algorithm " + String(Algorithm);
}

string ConstraintViolationError::Error() const {
    return "x509: invalid signature: parent certificate cannot sign this kind of certificate";
}

string UnhandledCriticalExtension::Error() const { return "x509: unhandled critical extension"; }

error isIA5String(std::string_view s) {
    for (char c : s) {
        // RFC 5280: IA5String is limited to ASCII.
        if (static_cast<unsigned char>(c) >= 0x80) {
            std::string q = "\"";
            for (char x : s) {
                if (x == '"' || x == '\\') q += '\\';
                q += x;
            }
            q += '"';
            return errors::New(string(std::format("x509: {} cannot be encoded as an IA5String", q)));
        }
    }
    return nullptr;
}

slice<byte> marshalName(const pkix::Name& name) {
    auto rdns = name.ToRDNSequence();
    cryptobyte::Builder b;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        for (const auto& rdn : rdns) {
            // A SET OF in DER is sorted by encoding, which encoding/asn1
            // doesn't do; nor does go++, to write what Go writes.
            b.AddASN1(cryptobyte::SET, [&](cryptobyte::Builder& b) {
                for (const auto& atv : rdn) {
                    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                        b.AddASN1ObjectIdentifier(atv.Type);
                        if (!atv.RawValue.empty()) b.AddBytes(atv.RawValue);
                        else cryptobyte::addASN1String(b, atv.Value.view());
                    });
                }
            });
        }
    });
    return b.Bytes();
}

namespace {

// asn1BitLength: the length of a bit string whose last set bit ends it.
int asn1BitLength(std::span<const byte> bitString) {
    int bitLen = int(bitString.size()) * 8;
    for (size_t i = 0; i < bitString.size(); i++) {
        byte b = bitString[bitString.size() - i - 1];
        for (int bit = 0; bit < 8; bit++) {
            if ((b >> bit) & 1) return bitLen;
            bitLen--;
        }
    }
    return 0;
}

byte reverseBitsInAByte(byte in) {
    byte b1 = byte(in >> 4 | in << 4);
    byte b2 = byte((b1 >> 2 & 0x33) | (b1 << 2 & 0xcc));
    return byte((b2 >> 1 & 0x55) | (b2 << 1 & 0xaa));
}

pkix::Extension marshalKeyUsage(KeyUsage ku) {
    pkix::Extension ext{oidExtensionKeyUsage, true, {}};
    byte a[2] = {reverseBitsInAByte(byte(int(ku))), reverseBitsInAByte(byte(int(ku) >> 8))};
    size_t l = a[1] != 0 ? 2 : 1;
    std::span<const byte> bits(a, l);
    int bitLength = asn1BitLength(bits);
    // A BIT STRING of bitLength bits.
    std::vector<byte> c;
    c.push_back(byte((8 - bitLength % 8) % 8));
    c.insert(c.end(), bits.begin(), bits.end());
    cryptobyte::Builder b;
    b.AddASN1Bytes(cryptobyte::BIT_STRING, c);
    ext.Value = b.Bytes();
    return ext;
}

std::pair<pkix::Extension, error> marshalExtKeyUsage(const std::vector<ExtKeyUsage>& extUsages,
                                                     const std::vector<asn1::ObjectIdentifier>& unknownUsages) {
    pkix::Extension ext{oidExtensionExtendedKeyUsage, false, {}};
    cryptobyte::Builder b;
    error err;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        for (auto u : extUsages) {
            auto [oid, ok] = extKeyUsageOID_(u);
            if (!ok) {
                err = errors::New("x509: unknown extended key usage");
                return;
            }
            b.AddASN1ObjectIdentifier(oid);
        }
        for (const auto& oid : unknownUsages) b.AddASN1ObjectIdentifier(oid);
    });
    if (err) return {ext, err};
    ext.Value = b.Bytes();
    return {ext, nullptr};
}

pkix::Extension marshalBasicConstraints(bool isCA, int maxPathLen, bool maxPathLenZero) {
    pkix::Extension ext{oidExtensionBasicConstraints, true, {}};
    // Leave out MaxPathLen when it's 0 and not explicitly zero.
    if (maxPathLen == 0 && !maxPathLenZero) maxPathLen = -1;
    cryptobyte::Builder b;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        // encoding/asn1 leaves out a false optional bool and the default -1.
        if (isCA) b.AddASN1Boolean(true);
        if (maxPathLen != -1) b.AddASN1Int64(maxPathLen);
    });
    ext.Value = b.Bytes();
    return ext;
}

constexpr int nameTypeEmail = 1;
constexpr int nameTypeDNS = 2;
constexpr int nameTypeURI = 6;
constexpr int nameTypeIP = 7;

std::pair<slice<byte>, error> marshalSANs(const std::vector<string>& dnsNames, const std::vector<string>& emailAddresses,
                                          const std::vector<net::IP>& ipAddresses, const std::vector<url::URL>& uris) {
    cryptobyte::Builder b;
    error err;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        for (const auto& name : dnsNames) {
            if ((err = isIA5String(name))) return;
            b.AddASN1Bytes(cryptobyte::ContextSpecific(nameTypeDNS), as_bytes(name.view()));
        }
        for (const auto& email : emailAddresses) {
            if ((err = isIA5String(email))) return;
            b.AddASN1Bytes(cryptobyte::ContextSpecific(nameTypeEmail), as_bytes(email.view()));
        }
        for (const auto& rawIP : ipAddresses) {
            // IPv4 addresses in 4 bytes when possible.
            net::IP ip = rawIP.To4();
            if (ip.empty()) ip = rawIP;
            b.AddASN1Bytes(cryptobyte::ContextSpecific(nameTypeIP), ip);
        }
        for (const auto& uri : uris) {
            string uriStr = uri.String();
            if ((err = isIA5String(uriStr))) return;
            b.AddASN1Bytes(cryptobyte::ContextSpecific(nameTypeURI), as_bytes(uriStr.view()));
        }
    });
    if (err) return {slice<byte>(), err};
    return {b.Bytes(), nullptr};
}

// An AccessDescription or DistributionPoint URI: [6] IMPLICIT IA5String.
void addURI(cryptobyte::Builder& b, const string& name) {
    b.AddASN1Bytes(cryptobyte::ContextSpecific(6), as_bytes(name.view()));
}

std::pair<std::vector<pkix::Extension>, error> buildCertExtensions(const Certificate& tmpl, bool subjectIsEmpty,
                                                                   std::span<const byte> authorityKeyId,
                                                                   std::span<const byte> subjectKeyId) {
    std::vector<pkix::Extension> ret;
    const auto& extra = tmpl.ExtraExtensions;

    if (tmpl.KeyUsage != 0 && !oidInExtensions(oidExtensionKeyUsage, extra)) ret.push_back(marshalKeyUsage(tmpl.KeyUsage));

    if ((!tmpl.ExtKeyUsage.empty() || !tmpl.UnknownExtKeyUsage.empty()) &&
        !oidInExtensions(oidExtensionExtendedKeyUsage, extra)) {
        auto [ext, err] = marshalExtKeyUsage(tmpl.ExtKeyUsage, tmpl.UnknownExtKeyUsage);
        if (err) return {{}, err};
        ret.push_back(std::move(ext));
    }

    if (tmpl.BasicConstraintsValid && !oidInExtensions(oidExtensionBasicConstraints, extra))
        ret.push_back(marshalBasicConstraints(tmpl.IsCA, tmpl.MaxPathLen, tmpl.MaxPathLenZero));

    if (!subjectKeyId.empty() && !oidInExtensions(oidExtensionSubjectKeyId, extra)) {
        cryptobyte::Builder b;
        b.AddASN1OctetString(subjectKeyId);
        ret.push_back({oidExtensionSubjectKeyId, false, b.Bytes()});
    }

    if (!authorityKeyId.empty() && !oidInExtensions(oidExtensionAuthorityKeyId, extra)) {
        cryptobyte::Builder b;
        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1Bytes(cryptobyte::ContextSpecific(0), authorityKeyId);
        });
        ret.push_back({oidExtensionAuthorityKeyId, false, b.Bytes()});
    }

    if ((!tmpl.OCSPServer.empty() || !tmpl.IssuingCertificateURL.empty()) &&
        !oidInExtensions(oidExtensionAuthorityInfoAccess, extra)) {
        cryptobyte::Builder b;
        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            for (const auto& name : tmpl.OCSPServer) {
                b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                    b.AddASN1ObjectIdentifier(oidAuthorityInfoAccessOcsp);
                    addURI(b, name);
                });
            }
            for (const auto& name : tmpl.IssuingCertificateURL) {
                b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                    b.AddASN1ObjectIdentifier(oidAuthorityInfoAccessIssuers);
                    addURI(b, name);
                });
            }
        });
        ret.push_back({oidExtensionAuthorityInfoAccess, false, b.Bytes()});
    }

    if ((!tmpl.DNSNames.empty() || !tmpl.EmailAddresses.empty() || !tmpl.IPAddresses.empty() || !tmpl.URIs.empty()) &&
        !oidInExtensions(oidExtensionSubjectAltName, extra)) {
        auto [value, err] = marshalSANs(tmpl.DNSNames, tmpl.EmailAddresses, tmpl.IPAddresses, tmpl.URIs);
        if (err) return {{}, err};
        ret.push_back({oidExtensionSubjectAltName, subjectIsEmpty, value});
    }

    if (!tmpl.CRLDistributionPoints.empty() && !oidInExtensions(oidExtensionCRLDistributionPoints, extra)) {
        cryptobyte::Builder b;
        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            for (const auto& name : tmpl.CRLDistributionPoints) {
                // DistributionPoint { distributionPoint [0] { fullName [0] { uri } } }
                b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                    b.AddASN1(cryptobyte::ContextSpecificConstructed(0), [&](cryptobyte::Builder& b) {
                        b.AddASN1(cryptobyte::ContextSpecificConstructed(0),
                                  [&](cryptobyte::Builder& b) { addURI(b, name); });
                    });
                });
            }
        });
        ret.push_back({oidExtensionCRLDistributionPoints, false, b.Bytes()});
    }

    for (const auto& e : extra) ret.push_back(e);
    return {ret, nullptr};
}

slice<byte> subjectBytes(const Certificate& cert) {
    if (!cert.RawSubject.empty()) return cert.RawSubject;
    return marshalName(cert.Subject);
}

// signingParamsForKey: the signature algorithm for key, sigAlgo if not
// zero, and its AlgorithmIdentifier as DER.
std::tuple<SignatureAlgorithm, slice<byte>, error> signingParamsForKey(const crypto::PublicKey& pub,
                                                                      SignatureAlgorithm sigAlgo) {
    PublicKeyAlgorithm pubType;
    SignatureAlgorithm defaultAlgo;
    if (dynamic_cast<const rsa::PublicKey*>(&pub)) {
        pubType = RSA;
        defaultAlgo = SHA256WithRSA;
    } else if (auto k = dynamic_cast<const ecdsa::PublicKey*>(&pub)) {
        pubType = ECDSA;
        switch (nidOf(k->Curve)) {
            case NID_secp224r1:
            case NID_X9_62_prime256v1: defaultAlgo = ECDSAWithSHA256; break;
            case NID_secp384r1: defaultAlgo = ECDSAWithSHA384; break;
            case NID_secp521r1: defaultAlgo = ECDSAWithSHA512; break;
            default: return {UnknownSignatureAlgorithm, slice<byte>(), errors::New("x509: unsupported elliptic curve")};
        }
    } else if (dynamic_cast<const ed25519::PublicKey*>(&pub)) {
        pubType = Ed25519;
        defaultAlgo = PureEd25519;
    } else {
        return {UnknownSignatureAlgorithm, slice<byte>(),
                errors::New("x509: only RSA, ECDSA, ML-DSA and Ed25519 keys supported")};
    }
    if (sigAlgo == 0) sigAlgo = defaultAlgo;
    for (const auto& d : signatureAlgorithmDetails) {
        if (d.algo != sigAlgo) continue;
        if (d.pubKeyAlgo != pubType)
            return {UnknownSignatureAlgorithm, slice<byte>(),
                    errors::New("x509: requested SignatureAlgorithm does not match private key type")};
        if (d.hash == crypto::Hash::MD5)
            return {UnknownSignatureAlgorithm, slice<byte>(), errors::New("x509: signing with MD5 is not supported")};
        cryptobyte::Builder b;
        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1ObjectIdentifier(*d.oid);
            switch (d.params) {
                case paramsKind::null: b.AddASN1NULL(); break;
                case paramsKind::empty: break;
                case paramsKind::pss256: b.AddBytes(pssParametersSHA256); break;
                case paramsKind::pss384: b.AddBytes(pssParametersSHA384); break;
                case paramsKind::pss512: b.AddBytes(pssParametersSHA512); break;
            }
        });
        return {sigAlgo, b.Bytes(), nullptr};
    }
    return {UnknownSignatureAlgorithm, slice<byte>(), errors::New("x509: unknown SignatureAlgorithm")};
}

// signTBS: the signature of tbs by key, checked.
std::pair<slice<byte>, error> signTBS(std::span<const byte> tbs, crypto::Signer& key, SignatureAlgorithm sigAlg,
                                      io::Reader* rand) {
    crypto::Hash h = hashFunc(sigAlg);
    std::pair<slice<byte>, error> res;
    if (h == noHash) {
        // crypto.SignMessage of a key that signs messages: Ed25519.
        res = key.Sign(rand, tbs, crypto::HashOpts());
    } else {
        auto hh = crypto::New(h);
        hh->Write(tbs);
        auto digest = hh->Sum(slice<byte>());
        if (isRSAPSS(sigAlg)) {
            rsa::PSSOptions opts;
            opts.SaltLength = rsa::PSSSaltLengthEqualsHash;
            opts.Hash = h;
            res = key.Sign(rand, digest, opts);
        } else {
            res = key.Sign(rand, digest, crypto::HashOpts(h));
        }
    }
    auto [signature, err] = res;
    if (err) return {slice<byte>(), err};
    // Check the signature, in case the Signer misbehaved.
    auto pub = key.Public();
    if (error cerr = checkSignature(sigAlg, tbs, signature, pub.get(), true))
        return {slice<byte>(), errors::New("x509: signature returned by signer is invalid: " + cerr.Error())};
    return {signature, nullptr};
}

constexpr byte emptyASN1Subject[] = {0x30, 0};

}  // namespace

std::pair<slice<byte>, error> CreateCertificate(io::Reader* rand, const Certificate& tmpl, const Certificate& parent,
                                                const crypto::PublicKey& pub, crypto::Signer& priv) {
    if (!rand) rand = &gopp::rand::Reader;
    big::Int serialNumber = tmpl.SerialNumber;
    if (serialNumber.Sign() == 0) {
        // A serial of RFC 5280, Section 4.1.2.2: positive, and at most 20
        // octets encoded, so the top bit is cleared.
        byte serialBytes[20];
        if (auto [n, err] = io::ReadFull(*rand, std::span<byte>(serialBytes)); err) return {slice<byte>(), err};
        serialBytes[0] &= 0x7f;
        serialNumber.SetBytes(serialBytes);
    }
    if (serialNumber.Sign() == -1) return {slice<byte>(), errors::New("x509: serial number must be positive")};

    if (tmpl.BasicConstraintsValid && tmpl.MaxPathLen < -1)
        return {slice<byte>(), errors::New("x509: invalid MaxPathLen, must be greater or equal to -1")};
    if (tmpl.BasicConstraintsValid && !tmpl.IsCA && tmpl.MaxPathLen != -1 &&
        (tmpl.MaxPathLen != 0 || tmpl.MaxPathLenZero))
        return {slice<byte>(), errors::New("x509: only CAs are allowed to specify MaxPathLen")};

    auto signerPub = priv.Public();
    if (!signerPub) return {slice<byte>(), errors::New("x509: certificate private key does not implement crypto.Signer")};
    auto [signatureAlgorithm, algorithmIdentifier, serr] = signingParamsForKey(*signerPub, tmpl.SignatureAlgorithm);
    if (serr) return {slice<byte>(), serr};

    auto [publicKeyBytes, publicKeyAlgorithm, perr] = marshalPublicKey(pub);
    if (perr) return {slice<byte>(), perr};

    slice<byte> asn1Issuer = subjectBytes(parent);
    slice<byte> asn1Subject = subjectBytes(tmpl);

    slice<byte> authorityKeyId = tmpl.AuthorityKeyId;
    if (!std::ranges::equal(asn1Issuer, asn1Subject) && !parent.SubjectKeyId.empty())
        authorityKeyId = parent.SubjectKeyId;

    slice<byte> subjectKeyId = tmpl.SubjectKeyId;
    if (subjectKeyId.empty() && tmpl.IsCA) {
        // RFC 7093, Section 2, method 1: the leftmost 160 bits of the
        // SHA-256 of the subjectPublicKey bits.
        auto h = sha256::Sum256(publicKeyBytes);
        subjectKeyId = bytesOf(std::span<const byte>(h.data(), 20));
    }

    // The signer's key must be the parent's, if the parent has one.
    if (parent.PublicKey && !signerPub->Equal(*parent.PublicKey))
        return {slice<byte>(), errors::New("x509: provided PrivateKey doesn't match parent's PublicKey")};

    auto [extensions, eerr] = buildCertExtensions(tmpl, std::ranges::equal(asn1Subject, emptyASN1Subject),
                                                  authorityKeyId, subjectKeyId);
    if (eerr) return {slice<byte>(), eerr};

    cryptobyte::Builder tb;
    tb.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        b.AddASN1(cryptobyte::ContextSpecificConstructed(0), [&](cryptobyte::Builder& b) { b.AddASN1Int64(2); });
        b.AddASN1BigInt(serialNumber);
        b.AddBytes(algorithmIdentifier);
        b.AddBytes(asn1Issuer);
        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1Time(tmpl.NotBefore.UTC());
            b.AddASN1Time(tmpl.NotAfter.UTC());
        });
        b.AddBytes(asn1Subject);
        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddBytes(publicKeyAlgorithm);
            b.AddASN1BitString(publicKeyBytes);
        });
        if (!extensions.empty()) {
            b.AddASN1(cryptobyte::ContextSpecificConstructed(3), [&](cryptobyte::Builder& b) {
                b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                    for (const auto& e : extensions) {
                        b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                            b.AddASN1ObjectIdentifier(e.Id);
                            if (e.Critical) b.AddASN1Boolean(true);
                            b.AddASN1OctetString(e.Value);
                        });
                    }
                });
            });
        }
    });
    slice<byte> tbsCertContents = tb.Bytes();

    auto [signature, sigErr] = signTBS(tbsCertContents, priv, signatureAlgorithm, rand);
    if (sigErr) return {slice<byte>(), sigErr};

    cryptobyte::Builder cb;
    cb.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        b.AddBytes(tbsCertContents);
        b.AddBytes(algorithmIdentifier);
        b.AddASN1BitString(signature);
    });
    return {cb.Bytes(), nullptr};
}

}  // namespace gopp::x509
