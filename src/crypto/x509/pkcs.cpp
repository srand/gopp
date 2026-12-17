// crypto/x509: private and public key encodings, after Go 1.27.3's
// pkcs1.go, pkcs8.go and sec1.go.
#include "crypto/pkey.hpp"
#include "crypto/x509/internal.hpp"

#include <openssl/bn.h>

#include <format>
#include <typeinfo>

namespace gopp::x509 {

namespace {

const error errTrailingData = errors::detail::forever(errors::New("asn1: syntax error: trailing data"));

struct pkcs1PrivateKey {
    int64 Version = 0;
    big::Int N;
    int64 E = 0;
    big::Int D, P, Q;
    bool haveCRT[3] = {false, false, false};
    big::Int Dp, Dq, Qinv;
    std::vector<big::Int> AdditionalPrimes;
};

// The pkcs1PrivateKey of der's first element; false if it isn't one. As
// encoding/asn1 does, elements past the fields are allowed.
bool readPKCS1PrivateKey(cryptobyte::String& der, pkcs1PrivateKey& k) {
    cryptobyte::String seq;
    if (!der.ReadASN1(seq, cryptobyte::SEQUENCE)) return false;
    if (!seq.ReadASN1Integer(k.Version) || !seq.ReadASN1Integer(k.N) || !seq.ReadASN1Integer(k.E) ||
        !seq.ReadASN1Integer(k.D) || !seq.ReadASN1Integer(k.P) || !seq.ReadASN1Integer(k.Q))
        return false;
    big::Int* crt[3] = {&k.Dp, &k.Dq, &k.Qinv};
    for (int i = 0; i < 3; i++) {
        if (!seq.PeekASN1Tag(cryptobyte::INTEGER)) break;
        if (!seq.ReadASN1Integer(*crt[i])) return false;
        k.haveCRT[i] = true;
    }
    if (seq.PeekASN1Tag(cryptobyte::SEQUENCE)) {
        cryptobyte::String primes;
        if (!seq.ReadASN1(primes, cryptobyte::SEQUENCE)) return false;
        while (!primes.Empty()) {
            cryptobyte::String p;
            big::Int prime, exp, coeff;
            if (!primes.ReadASN1(p, cryptobyte::SEQUENCE) || !p.ReadASN1Integer(prime) || !p.ReadASN1Integer(exp) ||
                !p.ReadASN1Integer(coeff))
                return false;
            k.AdditionalPrimes.push_back(std::move(prime));
        }
    }
    return true;
}

// ecPrivateKey's structure: Version, PrivateKey, and optional [0] OID and
// [1] BIT STRING.
struct ecPrivateKey {
    int64 Version = 0;
    std::span<const byte> PrivateKey;
    asn1::ObjectIdentifier NamedCurveOID;
};

bool readECPrivateKey(cryptobyte::String der, ecPrivateKey& k) {
    cryptobyte::String seq, priv;
    if (!der.ReadASN1(seq, cryptobyte::SEQUENCE) || !seq.ReadASN1Integer(k.Version) ||
        !seq.ReadASN1(priv, cryptobyte::OCTET_STRING))
        return false;
    k.PrivateKey = priv.bytes();
    if (seq.PeekASN1Tag(cryptobyte::ContextSpecificConstructed(0))) {
        cryptobyte::String e;
        if (!seq.ReadASN1(e, cryptobyte::ContextSpecificConstructed(0)) || !e.ReadASN1ObjectIdentifier(k.NamedCurveOID))
            return false;
    }
    if (seq.PeekASN1Tag(cryptobyte::ContextSpecificConstructed(1))) {
        cryptobyte::String e;
        std::span<const byte> bits;
        size_t n;
        if (!seq.ReadASN1(e, cryptobyte::ContextSpecificConstructed(1)) || !e.ReadASN1BitString(bits, n)) return false;
    }
    return true;
}

// pkcs8's structure: Version, an AlgorithmIdentifier and an OCTET STRING.
struct pkcs8 {
    int64 Version = 0;
    algorithmIdentifier Algo;
    std::span<const byte> PrivateKey;
};

bool readPKCS8(cryptobyte::String der, pkcs8& k) {
    cryptobyte::String seq, ai, priv;
    if (!der.ReadASN1(seq, cryptobyte::SEQUENCE) || !seq.ReadASN1Integer(k.Version) ||
        !seq.ReadASN1(ai, cryptobyte::SEQUENCE))
        return false;
    auto [a, err] = parseAI(ai);
    if (err) return false;
    k.Algo = a;
    if (!seq.ReadASN1(priv, cryptobyte::OCTET_STRING)) return false;
    k.PrivateKey = priv.bytes();
    return true;
}

bool isPKCS1PrivateKey(std::span<const byte> der) {
    cryptobyte::String s(der);
    pkcs1PrivateKey k;
    return readPKCS1PrivateKey(s, k);
}
bool isECPrivateKey(std::span<const byte> der) {
    ecPrivateKey k;
    return readECPrivateKey(cryptobyte::String(der), k);
}
bool isPKCS8(std::span<const byte> der) {
    pkcs8 k;
    return readPKCS8(cryptobyte::String(der), k);
}

struct bnDeleter {
    void operator()(BIGNUM* b) const { BN_clear_free(b); }
};
struct ctxDeleter {
    void operator()(BN_CTX* c) const { BN_CTX_free(c); }
};
using BNPtr = std::unique_ptr<BIGNUM, bnDeleter>;

// d mod (p-1), and the inverse of q mod p.
big::Int crtExp(const big::Int& d, const big::Int& p) {
    std::unique_ptr<BN_CTX, ctxDeleter> ctx(BN_CTX_new());
    BNPtr pm1(BN_dup(pkey::bn(p))), r(BN_new());
    BN_sub_word(pm1.get(), 1);
    BN_mod(r.get(), pkey::bn(d), pm1.get(), ctx.get());
    return pkey::toInt(r.get());
}

big::Int modInverse(const big::Int& a, const big::Int& m) {
    std::unique_ptr<BN_CTX, ctxDeleter> ctx(BN_CTX_new());
    BNPtr r(BN_new());
    if (!BN_mod_inverse(r.get(), pkey::bn(a), pkey::bn(m), ctx.get())) {
        ERR_clear_error();
        return big::Int();
    }
    return pkey::toInt(r.get());
}

big::Int mul(const big::Int& a, const big::Int& b) {
    std::unique_ptr<BN_CTX, ctxDeleter> ctx(BN_CTX_new());
    BNPtr r(BN_new());
    BN_mul(r.get(), pkey::bn(a), pkey::bn(b), ctx.get());
    return pkey::toInt(r.get());
}

std::pair<ptr<ecdsa::PrivateKey>, error> parseECPrivateKey(const asn1::ObjectIdentifier* namedCurveOID,
                                                           std::span<const byte> der) {
    ecPrivateKey privKey;
    if (!readECPrivateKey(cryptobyte::String(der), privKey)) {
        if (isPKCS8(der))
            return {nullptr, errors::New("x509: failed to parse private key (use ParsePKCS8PrivateKey instead for this key format)")};
        if (isPKCS1PrivateKey(der))
            return {nullptr, errors::New("x509: failed to parse private key (use ParsePKCS1PrivateKey instead for this key format)")};
        return {nullptr, errors::New("x509: failed to parse EC private key: asn1: structure error")};
    }
    if (privKey.Version != 1)
        return {nullptr, errors::New(string(std::format("x509: unknown EC private key version {}", privKey.Version)))};
    auto curve = namedCurveFromOID(namedCurveOID ? *namedCurveOID : privKey.NamedCurveOID);
    if (!curve) return {nullptr, errors::New("x509: unknown elliptic curve")};
    size_t size = size_t((curve->Params().N.BitLen() + 7) / 8);
    auto pk = privKey.PrivateKey;
    while (pk.size() > size) {
        if (pk[0] != 0) return {nullptr, errors::New("x509: invalid private key length")};
        pk = pk.subspan(1);
    }
    std::vector<byte> privateKey(size);
    std::ranges::copy(pk, privateKey.begin() + long(size - pk.size()));
    return ecPrivateKeyFromBytes(curve, privateKey);
}

std::pair<slice<byte>, error> marshalECPrivateKeyWithOID(const ecdsa::PrivateKey& key,
                                                         const asn1::ObjectIdentifier* oid) {
    int nBits = key.PublicKey.Curve ? key.PublicKey.Curve->Params().N.BitLen() : 0;
    size_t size = size_t((nBits + 7) / 8);
    if (!key.PublicKey.Curve || key.D.Sign() <= 0 || key.D.BitLen() > nBits)
        return {slice<byte>(), errors::New("ecdsa: invalid private key")};
    auto privateKey = slice<byte>::make(size);
    key.D.FillBytes(privateKey);
    auto [publicKey, err] = ecPublicKeyBytes(key.PublicKey);
    if (err) return {slice<byte>(), err};
    cryptobyte::Builder b;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        b.AddASN1Int64(1);
        b.AddASN1OctetString(privateKey);
        if (oid && !oid->empty())
            b.AddASN1(cryptobyte::ContextSpecificConstructed(0),
                      [&](cryptobyte::Builder& b) { b.AddASN1ObjectIdentifier(*oid); });
        b.AddASN1(cryptobyte::ContextSpecificConstructed(1),
                  [&](cryptobyte::Builder& b) { b.AddASN1BitString(publicKey); });
    });
    return {b.Bytes(), nullptr};
}

}  // namespace

std::pair<ptr<rsa::PrivateKey>, error> ParsePKCS1PrivateKey(std::span<const byte> der) {
    cryptobyte::String in(der);
    pkcs1PrivateKey priv;
    if (!readPKCS1PrivateKey(in, priv)) {
        if (isECPrivateKey(der))
            return {nullptr, errors::New("x509: failed to parse private key (use ParseECPrivateKey instead for this key format)")};
        if (isPKCS8(der))
            return {nullptr, errors::New("x509: failed to parse private key (use ParsePKCS8PrivateKey instead for this key format)")};
        return {nullptr, errors::New("asn1: structure error: invalid PKCS #1 private key")};
    }
    if (!in.Empty()) return {nullptr, errTrailingData};
    if (priv.Version > 1) return {nullptr, errors::New("x509: unsupported private key version")};
    if (priv.N.Sign() <= 0 || priv.D.Sign() <= 0 || priv.P.Sign() <= 0 || priv.Q.Sign() <= 0 ||
        (priv.haveCRT[0] && priv.Dp.Sign() <= 0) || (priv.haveCRT[1] && priv.Dq.Sign() <= 0) ||
        (priv.haveCRT[2] && priv.Qinv.Sign() <= 0))
        return {nullptr, errors::New("x509: private key contains zero or negative value")};
    if (priv.E <= 0 || priv.E > INT32_MAX) return {nullptr, errors::New("crypto/rsa: invalid public exponent")};

    auto key = make_ptr<rsa::PrivateKey>();
    key->PublicKey.N = priv.N;
    key->PublicKey.E = int(priv.E);
    key->D = priv.D;
    key->Primes.push_back(priv.P);
    key->Primes.push_back(priv.Q);
    for (auto& a : priv.AdditionalPrimes) {
        if (a.Sign() <= 0) return {nullptr, errors::New("x509: private key contains zero or negative prime")};
        key->Primes.push_back(a);
    }
    if (error err = key->Validate()) return {nullptr, err};
    // go++'s rsa::PrivateKey has no Precomputed values: the CRT values of
    // der are checked against the key's, as Go's Validate checks them.
    if ((priv.haveCRT[0] && priv.Dp.Cmp(crtExp(priv.D, priv.P)) != 0) ||
        (priv.haveCRT[1] && priv.Dq.Cmp(crtExp(priv.D, priv.Q)) != 0))
        return {nullptr, errors::New("crypto/rsa: invalid CRT exponent")};
    if (priv.haveCRT[2] && priv.Qinv.Cmp(modInverse(priv.Q, priv.P)) != 0)
        return {nullptr, errors::New("crypto/rsa: invalid CRT coefficient")};
    return {key, nullptr};
}

slice<byte> MarshalPKCS1PrivateKey(const rsa::PrivateKey& key) {
    int version = key.Primes.size() > 2 ? 1 : 0;
    cryptobyte::Builder b;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        b.AddASN1Int64(version);
        b.AddASN1BigInt(key.PublicKey.N);
        b.AddASN1Int64(key.PublicKey.E);
        b.AddASN1BigInt(key.D);
        b.AddASN1BigInt(key.Primes[0]);
        b.AddASN1BigInt(key.Primes[1]);
        b.AddASN1BigInt(crtExp(key.D, key.Primes[0]));
        b.AddASN1BigInt(crtExp(key.D, key.Primes[1]));
        b.AddASN1BigInt(modInverse(key.Primes[1], key.Primes[0]));
        if (key.Primes.size() > 2) {
            b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                big::Int r = mul(key.Primes[0], key.Primes[1]);
                for (size_t i = 2; i < key.Primes.size(); i++) {
                    const auto& prime = key.Primes[i];
                    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
                        b.AddASN1BigInt(prime);
                        b.AddASN1BigInt(crtExp(key.D, prime));
                        b.AddASN1BigInt(modInverse(r, prime));
                    });
                    r = mul(r, prime);
                }
            });
        }
    });
    return b.Bytes();
}

std::pair<ptr<rsa::PublicKey>, error> ParsePKCS1PublicKey(std::span<const byte> der) {
    cryptobyte::String in(der), seq;
    big::Int n;
    int64 e;
    if (!in.ReadASN1(seq, cryptobyte::SEQUENCE) || !seq.ReadASN1Integer(n) || !seq.ReadASN1Integer(e)) {
        algorithmIdentifier ai;
        cryptobyte::String probe(der), spki, aiSeq;
        std::span<const byte> bits;
        size_t nbits;
        if (probe.ReadASN1(spki, cryptobyte::SEQUENCE) && spki.ReadASN1(aiSeq, cryptobyte::SEQUENCE) &&
            spki.ReadASN1BitString(bits, nbits))
            return {nullptr, errors::New("x509: failed to parse public key (use ParsePKIXPublicKey instead for this key format)")};
        return {nullptr, errors::New("asn1: structure error: invalid PKCS #1 public key")};
    }
    if (!in.Empty()) return {nullptr, errTrailingData};
    if (n.Sign() <= 0 || e <= 0) return {nullptr, errors::New("x509: public key contains zero or negative value")};
    if (e > INT32_MAX) return {nullptr, errors::New("x509: public key contains large public exponent")};
    auto pub = make_ptr<rsa::PublicKey>();
    pub->N = std::move(n);
    pub->E = int(e);
    return {pub, nullptr};
}

slice<byte> MarshalPKCS1PublicKey(const rsa::PublicKey& key) {
    cryptobyte::Builder b;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        b.AddASN1BigInt(key.N);
        b.AddASN1Int64(key.E);
    });
    return b.Bytes();
}

std::pair<ptr<ecdsa::PrivateKey>, error> ParseECPrivateKey(std::span<const byte> der) {
    return parseECPrivateKey(nullptr, der);
}

std::pair<slice<byte>, error> MarshalECPrivateKey(const ecdsa::PrivateKey& key) {
    auto [oid, ok] = oidFromNamedCurve(key.PublicKey.Curve);
    if (!ok) return {slice<byte>(), errors::New("x509: unknown elliptic curve")};
    return marshalECPrivateKeyWithOID(key, &oid);
}

std::pair<ptr<crypto::PrivateKey>, error> ParsePKCS8PrivateKey(std::span<const byte> der) {
    pkcs8 privKey;
    if (!readPKCS8(cryptobyte::String(der), privKey)) {
        if (isECPrivateKey(der))
            return {nullptr, errors::New("x509: failed to parse private key (use ParseECPrivateKey instead for this key format)")};
        if (isPKCS1PrivateKey(der))
            return {nullptr, errors::New("x509: failed to parse private key (use ParsePKCS1PrivateKey instead for this key format)")};
        return {nullptr, errors::New("asn1: structure error: invalid PKCS #8 private key")};
    }
    const auto& algo = privKey.Algo.Algorithm;
    if (algo.Equal(oidPublicKeyRSA)) {
        auto [key, err] = ParsePKCS1PrivateKey(privKey.PrivateKey);
        if (err) return {nullptr, errors::New("x509: failed to parse RSA private key embedded in PKCS#8: " + err.Error())};
        return {key, nullptr};
    }
    if (algo.Equal(oidPublicKeyECDSA)) {
        asn1::ObjectIdentifier namedCurveOID;
        cryptobyte::String params(privKey.Algo.Parameters);
        bool haveOID = params.ReadASN1ObjectIdentifier(namedCurveOID);
        auto [key, err] = parseECPrivateKey(haveOID ? &namedCurveOID : nullptr, privKey.PrivateKey);
        if (err) return {nullptr, errors::New("x509: failed to parse EC private key embedded in PKCS#8: " + err.Error())};
        return {key, nullptr};
    }
    if (algo.Equal(oidPublicKeyEd25519)) {
        if (!privKey.Algo.Parameters.empty()) return {nullptr, errors::New("x509: invalid Ed25519 private key parameters")};
        cryptobyte::String s(privKey.PrivateKey), seed;
        if (!s.ReadASN1(seed, cryptobyte::OCTET_STRING))
            return {nullptr, errors::New("x509: invalid Ed25519 private key: asn1: structure error")};
        if (seed.size() != size_t(ed25519::SeedSize))
            return {nullptr, errors::New(string(std::format("x509: invalid Ed25519 private key length: {}", seed.size())))};
        return {ed25519::NewKeyFromSeed(seed.bytes()), nullptr};
    }
    if (algo.Equal(oidPublicKeyMLDSA44) || algo.Equal(oidPublicKeyMLDSA65) || algo.Equal(oidPublicKeyMLDSA87))
        return {nullptr, errors::New("x509: ML-DSA private keys are not supported")};
    if (algo.Equal(oidPublicKeyX25519)) return {nullptr, errors::New("x509: X25519 private keys are not supported")};
    return {nullptr, errors::New("x509: PKCS#8 wrapping contained private key with unknown algorithm: " + algo.String())};
}

std::pair<slice<byte>, error> MarshalPKCS8PrivateKey(const crypto::PrivateKey& key) {
    cryptobyte::Builder ai;
    slice<byte> privateKey;
    if (auto k = dynamic_cast<const rsa::PrivateKey*>(&key)) {
        if (error err = k->Validate()) return {slice<byte>(), err};
        ai.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1ObjectIdentifier(oidPublicKeyRSA);
            b.AddASN1NULL();
        });
        privateKey = MarshalPKCS1PrivateKey(*k);
    } else if (auto k = dynamic_cast<const ecdsa::PrivateKey*>(&key)) {
        auto [oid, ok] = oidFromNamedCurve(k->PublicKey.Curve);
        if (!ok) return {slice<byte>(), errors::New("x509: unknown curve while marshaling to PKCS#8")};
        ai.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
            b.AddASN1ObjectIdentifier(oidPublicKeyECDSA);
            b.AddASN1ObjectIdentifier(oid);
        });
        auto [pk, err] = marshalECPrivateKeyWithOID(*k, nullptr);
        if (err)
            return {slice<byte>(),
                    errors::New("x509: failed to marshal EC private key while building PKCS#8: " + err.Error())};
        privateKey = pk;
    } else if (auto k = dynamic_cast<const ed25519::PrivateKey*>(&key)) {
        ai.AddASN1(cryptobyte::SEQUENCE,
                   [&](cryptobyte::Builder& b) { b.AddASN1ObjectIdentifier(oidPublicKeyEd25519); });
        cryptobyte::Builder s;
        s.AddASN1OctetString(k->Seed());
        privateKey = s.Bytes();
    } else {
        return {slice<byte>(), errors::New(string(std::format("x509: unknown key type while marshaling PKCS#8: {}",
                                                              typeid(key).name())))};
    }
    cryptobyte::Builder b;
    b.AddASN1(cryptobyte::SEQUENCE, [&](cryptobyte::Builder& b) {
        b.AddASN1Int64(0);
        b.AddBytes(ai.Bytes());
        b.AddASN1OctetString(privateKey);
    });
    return {b.Bytes(), nullptr};
}

}  // namespace gopp::x509
