// The crypto/x509 package: X.509 certificates, keys in PKCS #1, PKCS #8,
// SEC 1 and PKIX form, and the verification of certificate chains, ported
// from Go 1.27.3.
//
//     auto [key, err] = ecdsa::GenerateKey(elliptic::P256(), nullptr);
//     x509::Certificate tmpl;
//     tmpl.SerialNumber.SetInt64(1);
//     tmpl.Subject.CommonName = "Jolt CA";
//     tmpl.NotBefore = time::Now();
//     tmpl.NotAfter = tmpl.NotBefore.AddDate(10, 0, 0);
//     tmpl.KeyUsage = x509::KeyUsageCertSign | x509::KeyUsageCRLSign;
//     tmpl.BasicConstraintsValid = true;
//     tmpl.IsCA = true;
//     auto [der, cerr] = x509::CreateCertificate(nullptr, tmpl, tmpl, key->PublicKey, *key);
//     auto [ca, perr] = x509::ParseCertificate(der);
//
//     auto roots = x509::NewCertPool();
//     roots->AddCert(ca);
//     auto [chains, verr] = leaf->Verify({.DNSName = "example.com", .Roots = roots});
//     if (auto e = errors::As<x509::HostnameError>(verr)) ...
//
// Certificates are DER-parsed and built as Go's are, and signatures are
// made and checked with go++'s crypto/rsa, crypto/ecdsa and crypto/ed25519
// (OpenSSL). Verify is Go's chain builder: all the chains from the leaf to
// a root, with Go's checks of validity periods, basic constraints, path
// lengths, extended key usages nested down the chain and host names, and
// Go's error types. Name constraints are checked by OpenSSL's
// NAME_CONSTRAINTS_check on each chain; go++ doesn't parse them into
// fields. With nil Roots, Verify uses SystemCertPool, on Windows and
// macOS too (Go uses the platform verifier there).
//
// Left out of Go's: CRLs (RevocationList, CreateRevocationList, ParseCRL,
// ...), certificate requests (CertificateRequest, CreateCertificateRequest,
// ...), encrypted PEM blocks (DecryptPEMBlock, EncryptPEMBlock), the OID
// type and certificate policies (Policies, PolicyIdentifiers, policy
// mappings and constraints, and their validation in Verify), the name
// constraint fields (PermittedDNSDomains, ExcludedIPRanges, ...),
// AddCertWithConstraint, SetFallbackRoots, DSA, X25519, ECDH and ML-DSA keys
// (their algorithms are recognized, their keys not), and the GODEBUG
// settings (Go's defaults apply: SHA-256 subject key ids, policies, no
// negative serials).
//
// Certificate methods that put the certificate in an error or a chain
// (Verify, VerifyHostname) take a reference to it: call them on a
// Certificate held by a ptr, as ParseCertificate returns, not on a copy on
// the stack.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/crypto.hpp>
#include <gopp/crypto/ecdsa.hpp>
#include <gopp/crypto/rsa.hpp>
#include <gopp/crypto/x509/pkix.hpp>
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/math/big.hpp>
#include <gopp/net.hpp>
#include <gopp/net/url.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>
#include <gopp/time.hpp>

#include <map>
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#endif

namespace gopp::x509 {

// x509.SignatureAlgorithm, with Go's values.
enum SignatureAlgorithm : int {
    UnknownSignatureAlgorithm = 0,
    MD2WithRSA,   // unsupported
    MD5WithRSA,   // only for signing, not verification
    SHA1WithRSA,  // only for signing, and CheckSignature
    SHA256WithRSA,
    SHA384WithRSA,
    SHA512WithRSA,
    DSAWithSHA1,    // unsupported
    DSAWithSHA256,  // unsupported
    ECDSAWithSHA1,  // only for signing, and CheckSignature
    ECDSAWithSHA256,
    ECDSAWithSHA384,
    ECDSAWithSHA512,
    SHA256WithRSAPSS,
    SHA384WithRSAPSS,
    SHA512WithRSAPSS,
    PureEd25519,
    MLDSA44,  // recognized, not supported
    MLDSA65,
    MLDSA87,
};
// algo.String(): "SHA256-RSA", "ECDSA-SHA256", "Ed25519", ...; the number
// for an unknown one.
string String(SignatureAlgorithm algo);

// x509.PublicKeyAlgorithm, with Go's values.
enum PublicKeyAlgorithm : int {
    UnknownPublicKeyAlgorithm = 0,
    RSA,
    DSA,  // recognized, not supported
    ECDSA,
    Ed25519,
    MLDSA,  // recognized, not supported
};
// algo.String(): "RSA", "ECDSA", ...; the number for an unknown one.
string String(PublicKeyAlgorithm algo);

// x509.KeyUsage: a bitmap of the KeyUsage* constants.
enum KeyUsage : int {
    KeyUsageDigitalSignature = 1 << 0,
    KeyUsageContentCommitment = 1 << 1,
    KeyUsageKeyEncipherment = 1 << 2,
    KeyUsageDataEncipherment = 1 << 3,
    KeyUsageKeyAgreement = 1 << 4,
    KeyUsageCertSign = 1 << 5,
    KeyUsageCRLSign = 1 << 6,
    KeyUsageEncipherOnly = 1 << 7,
    KeyUsageDecipherOnly = 1 << 8,
};
constexpr KeyUsage operator|(KeyUsage a, KeyUsage b) { return KeyUsage(int(a) | int(b)); }
constexpr KeyUsage operator&(KeyUsage a, KeyUsage b) { return KeyUsage(int(a) & int(b)); }
constexpr KeyUsage& operator|=(KeyUsage& a, KeyUsage b) { return a = a | b; }
// The stringer's String: "digitalSignature", ..., or "KeyUsage(n)" for
// anything but a single known bit.
string String(KeyUsage ku);

// x509.ExtKeyUsage, with Go's values.
enum ExtKeyUsage : int {
    ExtKeyUsageAny = 0,
    ExtKeyUsageServerAuth,
    ExtKeyUsageClientAuth,
    ExtKeyUsageCodeSigning,
    ExtKeyUsageEmailProtection,
    ExtKeyUsageIPSECEndSystem,
    ExtKeyUsageIPSECTunnel,
    ExtKeyUsageIPSECUser,
    ExtKeyUsageTimeStamping,
    ExtKeyUsageOCSPSigning,
    ExtKeyUsageMicrosoftServerGatedCrypto,
    ExtKeyUsageNetscapeServerGatedCrypto,
    ExtKeyUsageMicrosoftCommercialCodeSigning,
    ExtKeyUsageMicrosoftKernelCodeSigning,
};
// The stringer's String: "serverAuth", ..., or "ExtKeyUsage(n)".
string String(ExtKeyUsage eku);
// eku.OID(), as an asn1::ObjectIdentifier (go++ has no x509.OID). Panics for
// an unknown eku, as Go's does.
asn1::ObjectIdentifier OID(ExtKeyUsage eku);

class CertPool;

// x509.VerifyOptions.
struct VerifyOptions {
    // If set, checked against the leaf with VerifyHostname.
    string DNSName{};
    // Certificates that aren't trust anchors but can build a chain from the
    // leaf to a root.
    ptr<CertPool> Intermediates{};
    // The trusted roots; the system's (SystemCertPool) if nil.
    ptr<CertPool> Roots{};
    // The time the validity of the chain is checked at; now if zero.
    time::Time CurrentTime{};
    // The acceptable extended key usages: a chain is accepted if it allows
    // any. Empty means ExtKeyUsageServerAuth; ExtKeyUsageAny accepts any.
    std::vector<ExtKeyUsage> KeyUsages{};
    // Not used by go++, whose name constraints are OpenSSL's.
    int MaxConstraintComparisions = 0;
};

// x509.Certificate.
//
// SerialNumber is a value, not Go's *big.Int: CreateCertificate generates a
// serial for a template whose SerialNumber is zero, as Go's does for nil.
// URIs are url::URL values (Go's are pointers).
struct Certificate final : object {
    slice<byte> Raw;                      // the complete DER: TBS, signature algorithm and signature
    slice<byte> RawTBSCertificate;        // the certificate part of Raw
    slice<byte> RawSubjectPublicKeyInfo;  // the DER SubjectPublicKeyInfo
    slice<byte> RawSubject;               // the DER subject
    slice<byte> RawIssuer;                // the DER issuer
    slice<byte> RawSignatureAlgorithm;    // the DER AlgorithmIdentifier

    slice<byte> Signature;
    x509::SignatureAlgorithm SignatureAlgorithm = UnknownSignatureAlgorithm;

    x509::PublicKeyAlgorithm PublicKeyAlgorithm = UnknownPublicKeyAlgorithm;
    // An rsa::PublicKey, ecdsa::PublicKey or ed25519::PublicKey; nil for
    // an algorithm go++ doesn't support.
    ptr<crypto::PublicKey> PublicKey;

    int Version = 0;
    big::Int SerialNumber;
    pkix::Name Issuer;
    pkix::Name Subject;
    time::Time NotBefore, NotAfter;  // the validity bounds
    x509::KeyUsage KeyUsage{};

    // The raw extensions of a parsed certificate; ignored when marshaling.
    std::vector<pkix::Extension> Extensions;
    // Extensions to copy, raw, into a marshaled certificate, overriding
    // those the other fields would produce. Not filled when parsing.
    std::vector<pkix::Extension> ExtraExtensions;
    // The critical extensions that parsing didn't handle. Verify fails if
    // there are any.
    std::vector<asn1::ObjectIdentifier> UnhandledCriticalExtensions;

    std::vector<x509::ExtKeyUsage> ExtKeyUsage;          // the extended key usages
    std::vector<asn1::ObjectIdentifier> UnknownExtKeyUsage;  // those unknown to this package

    // Whether IsCA, MaxPathLen and MaxPathLenZero are valid.
    bool BasicConstraintsValid = false;
    bool IsCA = false;
    // The pathLenConstraint. Parsed: -1 if unset, and MaxPathLenZero true
    // if set to zero. To generate: -1, or 0 with MaxPathLenZero false, for
    // unset.
    int MaxPathLen = 0;
    bool MaxPathLenZero = false;

    slice<byte> SubjectKeyId;
    slice<byte> AuthorityKeyId;

    // Authority Information Access (RFC 5280, 4.2.2.1).
    std::vector<string> OCSPServer;
    std::vector<string> IssuingCertificateURL;

    // The Subject Alternative Names, which may not be valid names in a
    // parsed certificate.
    std::vector<string> DNSNames;
    std::vector<string> EmailAddresses;
    std::vector<net::IP> IPAddresses;
    std::vector<url::URL> URIs;

    // CRL distribution points.
    std::vector<string> CRLDistributionPoints;

    // c.Equal(other): whether both have the same Raw; true if both are nil.
    bool Equal(const ptr<Certificate>& other) const;
    // c.CheckSignatureFrom(parent): whether c's signature is a valid one
    // by parent, which must be allowed to sign certificates. Not a path
    // verification: see Verify.
    error CheckSignatureFrom(const Certificate& parent) const;
    // c.CheckSignature(algo, signed, signature): whether signature is a
    // valid signature of signed by c's key. MD5 is rejected; SHA-1 isn't.
    error CheckSignature(x509::SignatureAlgorithm algo, std::span<const byte> signed_,
                         std::span<const byte> signature) const;
    // c.VerifyHostname(h): nil if c is valid for h. IP addresses, which may
    // be in [ ], are checked against IPAddresses, other names case
    // insensitively against DNSNames, whose valid names may have a wildcard
    // as their whole first label. The Common Name is ignored.
    error VerifyHostname(std::string_view h) const;
    // c.Verify(opts): the chains from c to a root of opts.Roots, through
    // opts.Intermediates; each starts with c and ends with a root. No
    // revocation checking.
    std::pair<std::vector<std::vector<ptr<Certificate>>>, error> Verify(VerifyOptions opts) const;

    // Internal.
    bool hasSANExtension() const;
    bool hasNameConstraints() const;
};

// x509.CertPool: a set of certificates. Not safe for concurrent changes.
class CertPool final : public object {
public:
    // pool.AppendCertsFromPEM(pemCerts): adds the CERTIFICATE blocks of
    // pemCerts (others, and certificates that don't parse, are skipped);
    // whether any was added.
    bool AppendCertsFromPEM(std::span<const byte> pemCerts);
    bool AppendCertsFromPEM(std::string_view pemCerts) { return AppendCertsFromPEM(as_bytes(pemCerts)); }
    // pool.AddCert(cert). Panics if cert is nil.
    void AddCert(ptr<Certificate> cert);
    // pool.Subjects(): the DER subjects of the certificates.
    std::vector<slice<byte>> Subjects() const;
    // pool.Clone()
    ptr<CertPool> Clone() const;
    // pool.Equal(other): whether both hold the same certificates.
    bool Equal(const ptr<CertPool>& other) const;
    // The PEM of each certificate, for crypto/tls (go++'s).
    std::vector<string> Pems() const;

    // Internal: the certificates, and their candidates to have issued cert.
    const std::vector<ptr<Certificate>>& certs() const noexcept { return certs_; }
    std::vector<ptr<Certificate>> findPotentialParents(const Certificate& cert) const;
    bool contains(const Certificate& cert) const;

private:
    std::map<string, std::vector<size_t>, std::less<>> byName_;  // RawSubject => indexes into certs_
    std::vector<ptr<Certificate>> certs_;
    std::set<string, std::less<>> haveSum_;  // SHA-224 of Raw
    bool systemPool_ = false;
    friend std::pair<ptr<CertPool>, error> loadSystemRoots();
};

// x509.NewCertPool
ptr<CertPool> NewCertPool();
// x509.SystemCertPool: a copy of the system's roots, loaded once: on Linux
// from the files and directories Go reads (SSL_CERT_FILE and SSL_CERT_DIR
// override them), on Windows from the ROOT system store, on macOS
// from /etc/ssl/cert.pem (and not the keychain), or those variables'.
std::pair<ptr<CertPool>, error> SystemCertPool();

// x509.ParseCertificate: a certificate from DER.
std::pair<ptr<Certificate>, error> ParseCertificate(std::span<const byte> der);
// x509.ParseCertificates: certificates from concatenated DER.
std::pair<std::vector<ptr<Certificate>>, error> ParseCertificates(std::span<const byte> der);

// x509.CreateCertificate: a new X.509 v3 certificate, in DER, from template,
// signed by priv as parent (template itself for a self-signed one). pub is
// the key of the new certificate, an rsa::, ecdsa:: or ed25519::PublicKey;
// priv is any crypto::Signer whose Public() is one of those. As Go's:
// SerialNumber zero means a random serial; a CA gets a SubjectKeyId from
// the SHA-256 of its key if it has none; AuthorityKeyId is the parent's
// SubjectKeyId unless self-signed; the signature algorithm is the
// template's, or chosen from the key (SHA-256 for RSA, the curve's hash
// for ECDSA, Ed25519); the signature is checked before it is returned.
// rand is used for the serial number only (nullptr: OpenSSL's generator).
std::pair<slice<byte>, error> CreateCertificate(io::Reader* rand, const Certificate& tmpl, const Certificate& parent,
                                                const crypto::PublicKey& pub, crypto::Signer& priv);

// x509.ParsePKCS1PrivateKey: an RSA private key in PKCS #1 DER ("RSA
// PRIVATE KEY"). Only keys of two primes.
std::pair<ptr<rsa::PrivateKey>, error> ParsePKCS1PrivateKey(std::span<const byte> der);
// x509.MarshalPKCS1PrivateKey
slice<byte> MarshalPKCS1PrivateKey(const rsa::PrivateKey& key);
// x509.ParsePKCS1PublicKey: an RSA public key in PKCS #1 DER.
std::pair<ptr<rsa::PublicKey>, error> ParsePKCS1PublicKey(std::span<const byte> der);
// x509.MarshalPKCS1PublicKey
slice<byte> MarshalPKCS1PublicKey(const rsa::PublicKey& key);

// x509.ParsePKCS8PrivateKey: an unencrypted PKCS #8 private key ("PRIVATE
// KEY"): an rsa::, ecdsa:: or ed25519::PrivateKey.
std::pair<ptr<crypto::PrivateKey>, error> ParsePKCS8PrivateKey(std::span<const byte> der);
// x509.MarshalPKCS8PrivateKey: an rsa::, ecdsa:: or ed25519::PrivateKey.
std::pair<slice<byte>, error> MarshalPKCS8PrivateKey(const crypto::PrivateKey& key);

// x509.ParseECPrivateKey: an EC private key in SEC 1 DER ("EC PRIVATE KEY").
std::pair<ptr<ecdsa::PrivateKey>, error> ParseECPrivateKey(std::span<const byte> der);
// x509.MarshalECPrivateKey
std::pair<slice<byte>, error> MarshalECPrivateKey(const ecdsa::PrivateKey& key);

// x509.ParsePKIXPublicKey: a SubjectPublicKeyInfo ("PUBLIC KEY"): an rsa::,
// ecdsa:: or ed25519::PublicKey.
std::pair<ptr<crypto::PublicKey>, error> ParsePKIXPublicKey(std::span<const byte> der);
// x509.MarshalPKIXPublicKey
std::pair<slice<byte>, error> MarshalPKIXPublicKey(const crypto::PublicKey& pub);

// x509.ErrUnsupportedAlgorithm: "x509: cannot verify signature: algorithm
// unimplemented".
extern const error ErrUnsupportedAlgorithm;

// x509.InvalidReason, with Go's values.
enum InvalidReason : int {
    NotAuthorizedToSign = 0,
    Expired,
    CANotAuthorizedForThisName,
    TooManyIntermediates,
    IncompatibleUsage,
    NameMismatch,
    NameConstraintsWithoutSANs,  // legacy, not returned
    UnconstrainedName,
    TooManyConstraints,
    CANotAuthorizedForExtKeyUsage,
    NoValidChains,
};

// x509.CertificateInvalidError
struct CertificateInvalidError final : errorInterface {
    CertificateInvalidError(ptr<Certificate> cert, InvalidReason reason, string detail = {})
        : Cert(std::move(cert)), Reason(reason), Detail(std::move(detail)) {}
    string Error() const override;

    ptr<Certificate> Cert;
    InvalidReason Reason;
    string Detail;
};

// x509.HostnameError: the certificate isn't valid for Host.
struct HostnameError final : errorInterface {
    HostnameError(ptr<x509::Certificate> cert, string host) : Certificate(std::move(cert)), Host(std::move(host)) {}
    string Error() const override;

    ptr<x509::Certificate> Certificate;
    string Host;
};

// x509.UnknownAuthorityError: the issuer of Cert is unknown.
struct UnknownAuthorityError final : errorInterface {
    explicit UnknownAuthorityError(ptr<Certificate> cert, error hintErr = nullptr, ptr<Certificate> hintCert = nullptr)
        : Cert(std::move(cert)), hintErr_(std::move(hintErr)), hintCert_(std::move(hintCert)) {}
    string Error() const override;

    ptr<Certificate> Cert;

private:
    // Why a candidate authority was rejected, and that candidate.
    error hintErr_;
    ptr<Certificate> hintCert_;
};

// x509.SystemRootsError: the system roots couldn't be loaded.
struct SystemRootsError final : errorInterface {
    explicit SystemRootsError(error err = nullptr) : Err(std::move(err)) {}
    string Error() const override;
    const errorInterface* Unwrap() const noexcept override { return Err.get(); }

    error Err;
};

// x509.ConstraintViolationError: a requested usage isn't permitted by a
// certificate, such as checking a signature with a key that can't sign
// certificates.
struct ConstraintViolationError final : errorInterface {
    string Error() const override;
};

// x509.UnhandledCriticalExtension
struct UnhandledCriticalExtension final : errorInterface {
    string Error() const override;
};

// x509.InsecureAlgorithmError: the signature algorithm isn't secure (Go's
// is the SignatureAlgorithm itself).
struct InsecureAlgorithmError final : errorInterface {
    explicit InsecureAlgorithmError(x509::SignatureAlgorithm algo) : Algorithm(algo) {}
    string Error() const override;

    x509::SignatureAlgorithm Algorithm;
};

}  // namespace gopp::x509
