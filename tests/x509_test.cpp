// End-to-end tests of crypto/x509 with crypto/tls: a CA and a server
// certificate made with CreateCertificate, written as PEM (the key as
// PKCS#8), served with tls::X509KeyPair, and checked by clients that trust
// the CA through RootCAs or pin it by the SHA-256 of its DER with
// VerifyPeerCertificate and Certificate::Verify.
#include <gopp/bytes.hpp>
#include <gopp/crypto/ecdsa.hpp>
#include <gopp/crypto/elliptic.hpp>
#include <gopp/crypto/rand.hpp>
#include <gopp/crypto/sha256.hpp>
#include <gopp/crypto/tls.hpp>
#include <gopp/crypto/x509.hpp>
#include <gopp/encoding/pem.hpp>
#include <gopp/io.hpp>
#include <gopp/net.hpp>
#include <gopp/runtime.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <algorithm>

using namespace gopp;

namespace {

struct ca {
    ptr<x509::Certificate> cert;
    ptr<ecdsa::PrivateKey> key;
    string certPEM;
};

string toPEM(std::string_view type, std::span<const byte> der) {
    pem::Block b;
    b.Type = string(type);
    b.Bytes = slice<byte>::of(der);
    return string(asStringView(pem::EncodeToMemory(b)));
}

big::Int randomSerial() {
    byte b[16];
    rand::Read(b);
    big::Int n;
    n.SetBytes(b);
    return n;
}

ca makeCA(std::string_view cn) {
    auto [key, err] = ecdsa::GenerateKey(elliptic::P256(), &rand::Reader);
    EXPECT_FALSE(err) << err;
    x509::Certificate tmpl;
    tmpl.SerialNumber = randomSerial();
    tmpl.Subject.CommonName = string(cn);
    tmpl.NotBefore = time::Now().Add(-time::Hour);
    tmpl.NotAfter = time::Now().AddDate(10, 0, 0);
    tmpl.IsCA = true;
    tmpl.BasicConstraintsValid = true;
    tmpl.KeyUsage = x509::KeyUsageCertSign | x509::KeyUsageCRLSign;
    auto [der, cerr] = x509::CreateCertificate(&rand::Reader, tmpl, tmpl, key->PublicKey, *key);
    EXPECT_FALSE(cerr) << cerr;
    auto [cert, perr] = x509::ParseCertificate(der);
    EXPECT_FALSE(perr) << perr;
    return {cert, key, toPEM("CERTIFICATE", der)};
}

// A server certificate for 127.0.0.1 and node.example, signed by c, as
// tls::X509KeyPair takes it: the chain leaf+CA and the PKCS#8 key.
std::pair<string, string> makeServer(const ca& c) {
    auto [key, err] = ecdsa::GenerateKey(elliptic::P256(), &rand::Reader);
    EXPECT_FALSE(err) << err;
    x509::Certificate tmpl;
    tmpl.SerialNumber = randomSerial();
    tmpl.Subject.CommonName = "node";
    tmpl.NotBefore = time::Now().Add(-time::Hour);
    tmpl.NotAfter = time::Now().AddDate(1, 0, 0);
    tmpl.KeyUsage = x509::KeyUsageDigitalSignature;
    tmpl.ExtKeyUsage = {x509::ExtKeyUsageServerAuth};
    tmpl.IPAddresses = {net::ParseIP("127.0.0.1")};
    tmpl.DNSNames = {"node.example"};
    auto [der, cerr] = x509::CreateCertificate(&rand::Reader, tmpl, *c.cert, key->PublicKey, *c.key);
    EXPECT_FALSE(cerr) << cerr;
    auto [pkcs8, merr] = x509::MarshalPKCS8PrivateKey(*key);
    EXPECT_FALSE(merr) << merr;
    std::string chain(toPEM("CERTIFICATE", der).view());
    chain += c.certPEM.view();
    return {string(chain), toPEM("PRIVATE KEY", pkcs8)};
}

// A TLS echo server for the chain and key; returns its port.
string serve(const string& chain, const string& key, ptr<net::Listener>& out) {
    auto [cert, err] = tls::X509KeyPair(chain, key);
    EXPECT_FALSE(err) << err;
    tls::Config cfg;
    cfg.Certificates = {cert};
    auto [ln, lerr] = tls::Listen("tcp", "127.0.0.1:0", cfg);
    EXPECT_FALSE(lerr) << lerr;
    out = ln;
    go([ln] {
        for (;;) {
            auto [c, aerr] = ln->Accept();
            if (aerr) return;
            go([c] {
                io::Copy(*c, *c);
                c->Close();
            });
        }
    });
    auto [host, port, serr] = net::SplitHostPort(ln->Addr()->String());
    EXPECT_FALSE(serr) << serr;
    return port;
}

// The pinning client's check, as Jolt's cluster join does it: find the
// certificate whose SHA-256 is pin among those the server sent, require it
// to be a CA, and verify the leaf for host with it as the only root.
tls::Config pinningConfig(std::array<byte, 32> pin, std::string host) {
    tls::Config cfg;
    cfg.InsecureSkipVerify = true;
    cfg.VerifyPeerCertificate = [pin, host](const std::vector<slice<byte>>& rawCerts,
                                            const std::vector<std::vector<slice<byte>>>&) -> error {
        std::vector<ptr<x509::Certificate>> certs;
        for (const auto& raw : rawCerts) {
            auto [c, err] = x509::ParseCertificate(raw);
            if (err) return err;
            certs.push_back(c);
        }
        if (certs.empty()) return errors::New("no certificates");
        ptr<x509::Certificate> pinned;
        for (const auto& c : certs)
            if (sha256::Sum256(c->Raw) == pin) pinned = c;
        if (!pinned) return errors::New("the server's chain doesn't hold the pinned CA");
        if (!pinned->IsCA) return errors::New("the pinned certificate is not a CA");
        x509::VerifyOptions opts;
        opts.DNSName = string(host);
        opts.Roots = x509::NewCertPool();
        opts.Roots->AddCert(pinned);
        opts.Intermediates = x509::NewCertPool();
        for (size_t i = 1; i < certs.size(); i++)
            if (certs[i] != pinned) opts.Intermediates->AddCert(certs[i]);
        auto [chains, err] = certs[0]->Verify(opts);
        return err;
    };
    return cfg;
}

error echo(std::string_view addr, const tls::Config& cfg) {
    auto [c, err] = tls::Dial("tcp", addr, cfg);
    if (err) return err;
    io::WriteString(*c, "ping");
    byte buf[4];
    auto [n, rerr] = io::ReadFull(*c, buf);
    c->Close();
    if (rerr) return rerr;
    if (asStringView(std::span<const byte>(buf, 4)) != "ping") return errors::New("bad echo");
    return nullptr;
}

}  // namespace

TEST(X509, CertificatesRoundTrip) {
    auto c = makeCA("Jolt cluster CA");
    auto [chain, key] = makeServer(c);
    EXPECT_TRUE(c.cert->IsCA);
    EXPECT_EQ(c.cert->Subject.CommonName, "Jolt cluster CA");
    EXPECT_FALSE(c.cert->CheckSignatureFrom(*c.cert));
    EXPECT_GT(c.cert->NotAfter.Sub(time::Now()), time::Hour * (9 * 365 * 24));

    auto [block, rest] = pem::Decode(chain);
    ASSERT_TRUE(block);
    auto [leaf, err] = x509::ParseCertificate(block->Bytes);
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(leaf->CheckSignatureFrom(*c.cert));
    EXPECT_FALSE(leaf->VerifyHostname("127.0.0.1"));
    EXPECT_FALSE(leaf->VerifyHostname("node.example"));
    EXPECT_TRUE(leaf->VerifyHostname("other.example"));
    EXPECT_LT(leaf->NotAfter.Sub(time::Now()), time::Hour * (366 * 24));

    auto [kblock, krest] = pem::Decode(key);
    ASSERT_TRUE(kblock);
    EXPECT_EQ(kblock->Type, "PRIVATE KEY");
    auto [priv, kerr] = x509::ParsePKCS8PrivateKey(kblock->Bytes);
    ASSERT_FALSE(kerr) << kerr;
    auto ec = dynamic_cast<ecdsa::PrivateKey*>(priv.get());
    ASSERT_TRUE(ec);
    auto [sec1, serr] = x509::MarshalECPrivateKey(*ec);
    ASSERT_FALSE(serr) << serr;
    auto [back, berr] = x509::ParseECPrivateKey(sec1);
    ASSERT_FALSE(berr) << berr;
    EXPECT_TRUE(back->PublicKey.Equal(ec->PublicKey) && back->D.Cmp(ec->D) == 0);

    auto pool = x509::NewCertPool();
    ASSERT_TRUE(pool->AppendCertsFromPEM(c.certPEM));
    x509::VerifyOptions opts;
    opts.DNSName = "node.example";
    opts.Roots = pool;
    auto [chains, verr] = leaf->Verify(opts);
    ASSERT_FALSE(verr) << verr;
    ASSERT_EQ(chains.size(), 1u);
    EXPECT_EQ(chains[0].size(), 2u);
}

TEST(X509, TLSWithRootCAs) {
    auto c = makeCA("Jolt cluster CA");
    auto [chain, key] = makeServer(c);
    ptr<net::Listener> ln;
    auto port = serve(chain, key, ln);

    tls::Config cfg;
    cfg.RootCAs = x509::NewCertPool();
    cfg.RootCAs->AddCert(c.cert);
    EXPECT_FALSE(echo("127.0.0.1:" + std::string(port.view()), cfg));
    tls::Config named = cfg;
    named.ServerName = "node.example";
    named.ctx_ = nullptr;
    EXPECT_FALSE(echo("127.0.0.1:" + std::string(port.view()), named));
    tls::Config wrongName = cfg;
    wrongName.ServerName = "other.example";
    wrongName.ctx_ = nullptr;
    EXPECT_TRUE(echo("127.0.0.1:" + std::string(port.view()), wrongName));

    // A client that trusts another CA fails.
    auto other = makeCA("Another CA");
    tls::Config otherCfg;
    otherCfg.RootCAs = x509::NewCertPool();
    otherCfg.RootCAs->AddCert(other.cert);
    EXPECT_TRUE(echo("127.0.0.1:" + std::string(port.view()), otherCfg));
    ln->Close();
}

TEST(X509, TLSWithPinnedCA) {
    auto c = makeCA("Jolt cluster CA");
    auto [chain, key] = makeServer(c);
    ptr<net::Listener> ln;
    auto port = serve(chain, key, ln);
    std::string addr = "127.0.0.1:" + std::string(port.view());

    auto pin = sha256::Sum256(c.cert->Raw);
    EXPECT_FALSE(echo(addr, pinningConfig(pin, "127.0.0.1")));

    // A pin of another CA fails.
    auto other = makeCA("Jolt cluster CA");
    auto err = echo(addr, pinningConfig(sha256::Sum256(other.cert->Raw), "127.0.0.1"));
    EXPECT_TRUE(err);

    // The pinned CA, but a name the certificate doesn't have, fails.
    EXPECT_TRUE(echo(addr, pinningConfig(pin, "other.example")));

    // A server whose leaf another CA signed, sending the pinned CA along,
    // fails: the leaf doesn't verify with the pinned CA as root.
    auto [otherChain, otherKey] = makeServer(other);
    auto [b, rest] = pem::Decode(otherChain);
    ASSERT_TRUE(b);
    std::string forgedChain(toPEM("CERTIFICATE", b->Bytes).view());
    forgedChain += c.certPEM.view();
    string forged(forgedChain);
    ptr<net::Listener> ln2;
    auto port2 = serve(forged, otherKey, ln2);
    EXPECT_TRUE(echo("127.0.0.1:" + std::string(port2.view()), pinningConfig(pin, "127.0.0.1")));
    ln->Close();
    ln2->Close();
}
