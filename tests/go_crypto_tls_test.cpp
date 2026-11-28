// Ported from Go 1.27.3's crypto/tls/handshake_server_test.go (the tests
// of Config.GetCertificate) and handshake_client_test.go
// (TestVerifyPeerCertificate), with Go's test names.
//
// Adapted: Go's tests replay recorded handshakes with openssl s_client, or
// write a hand-made clientHelloMsg; these handshake with go++'s client
// instead, which sends SNI when given a ServerName. Which certificate the
// server presented is checked by trusting only that certificate. Go's
// snitest.com certificate is replaced by one made for these tests. Left
// out: TestHandshakeServerGetCertificateExtensions, which checks the raw
// extension list go++'s ClientHelloInfo doesn't have, and the cases of
// TestVerifyPeerCertificate for a server verifying client certificates and
// for VerifyConnection, which go++ doesn't have; it runs once, not for
// each TLS version.
#include "net/http/testcert.hpp"

#include <gopp/chan.hpp>
#include <gopp/crypto/tls.hpp>
#include <gopp/errors.hpp>
#include <gopp/net.hpp>
#include <gopp/strings.hpp>

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <string>

using namespace gopp;

namespace {

// A self-signed certificate for snitest.com, expiring in 2086, standing in
// for Go's testSNICertificate.
constexpr const char* sniCert = R"(-----BEGIN CERTIFICATE-----
MIIBmzCCAUGgAwIBAgIUQa0Xsx7KU7hDnh1xEqKnKnPC7UcwCgYIKoZIzj0EAwIw
FjEUMBIGA1UEAwwLc25pdGVzdC5jb20wIBcNMjYxMTI4MjMwMDQ2WhgPMjA4NjEx
MTMyMzAwNDZaMBYxFDASBgNVBAMMC3NuaXRlc3QuY29tMFkwEwYHKoZIzj0CAQYI
KoZIzj0DAQcDQgAEJzt/v2TPVPxZ1UgxXeZ2m4192k9qNIk6mzHFgB6ZpdSfhAG1
OSSQFVNlAj5kxFsAJecxpjDMwmoSINKeWa/nTaNrMGkwHQYDVR0OBBYEFGo71RG7
VXODjeUt7p7osSxSFKPcMB8GA1UdIwQYMBaAFGo71RG7VXODjeUt7p7osSxSFKPc
MBYGA1UdEQQPMA2CC3NuaXRlc3QuY29tMA8GA1UdEwEB/wQFMAMBAf8wCgYIKoZI
zj0EAwIDSAAwRQIhAOQ79tezqerUPIs6b0lFFKN0WvNZnNYfNX1tpSNm1dYEAiBC
2aTvLAIbxmTAvEFynbgg0ecCWm47H3YBbOIm7+E6Qg==
-----END CERTIFICATE-----
)";
constexpr const char* sniKey = R"(-----BEGIN PRIVATE KEY-----
MIGHAgEAMBMGByqGSM49AgEGCCqGSM49AwEHBG0wawIBAQQg2itb4c8eD2v7rTX6
TcobwqMPgd3YbLb5ghz72ObI7ZehRANCAAQnO3+/ZM9U/FnVSDFd5nabjX3aT2o0
iTqbMcWAHpml1J+EAbU5JJAVU2UCPmTEWwAl5zGmMMzCahIg0p5Zr+dN
-----END PRIVATE KEY-----
)";

// Go's testConfig, as far as a server needs it: the localhost certificate.
tls::Config testConfig() {
    auto [cert, err] = tls::X509KeyPair(testcert::localhostCert, testcert::localhostKey);
    EXPECT_FALSE(err) << err;
    tls::Config cfg;
    cfg.Certificates = {cert};
    return cfg;
}

// A client that trusts only pem and verifies serverName, which it sends as
// SNI.
tls::Config trusting(const char* pem, std::string_view serverName) {
    tls::Config cfg;
    cfg.RootCAs = x509::NewCertPool();
    EXPECT_TRUE(cfg.RootCAs->AppendCertsFromPEM(pem));
    cfg.ServerName = string(serverName);
    return cfg;
}

struct handshakeResult {
    error client;
    error server;
};

// One handshake between a server with serverConfig and a client with
// clientConfig, over loopback TCP.
handshakeResult handshake(const tls::Config& serverConfig, const tls::Config& clientConfig) {
    auto [ln, err] = net::Listen("tcp", "127.0.0.1:0");
    EXPECT_FALSE(err) << err;
    auto serverErr = make_chan<error>(1);
    go([ln, serverConfig, serverErr] {
        auto [c, err] = ln->Accept();
        if (err) {
            serverErr.send(err);
            return;
        }
        auto s = tls::Server(c, serverConfig);
        serverErr.send(s->Handshake());
        s->Close();
    });
    auto [raw, derr] = net::Dial("tcp", ln->Addr()->String());
    EXPECT_FALSE(derr) << derr;
    auto c = tls::Client(raw, clientConfig);
    handshakeResult r;
    r.client = c->Handshake();
    r.server = serverErr.recv();
    c->Close();
    ln->Close();
    return r;
}

// testClientHelloFailure: the server's handshake fails with an error that
// contains expectedSubStr.
void testClientHelloFailure(const tls::Config& serverConfig, std::string_view serverName, std::string_view expectedSubStr) {
    tls::Config client;
    client.InsecureSkipVerify = true;
    client.ServerName = string(serverName);
    auto r = handshake(serverConfig, client);
    ASSERT_TRUE(r.server) << "server handshake succeeded";
    EXPECT_TRUE(strings::Contains(r.server.Error(), expectedSubStr))
        << "Got error: " << r.server << "; expected to match substring '" << expectedSubStr << "'";
    EXPECT_TRUE(r.client) << "client handshake succeeded";
}

}  // namespace

// TestHandshakeServerSNIGetCertificate tests the dynamic GetCertificate
// method.
TEST(GoTls, HandshakeServerSNIGetCertificate) {
    auto config = testConfig();
    auto [sni, err] = tls::X509KeyPair(sniCert, sniKey);
    ASSERT_FALSE(err) << err;
    std::map<std::string, tls::Certificate> nameToCert{{"snitest.com", sni}};
    config.GetCertificate = [nameToCert](const tls::ClientHelloInfo& clientHello) -> std::pair<std::optional<tls::Certificate>, error> {
        auto it = nameToCert.find(clientHello.ServerName.str());
        if (it == nameToCert.end()) return {std::nullopt, nullptr};
        return {it->second, nullptr};
    };
    auto r = handshake(config, trusting(sniCert, "snitest.com"));
    EXPECT_FALSE(r.client) << r.client;
    EXPECT_FALSE(r.server) << r.server;
}

// TestHandshakeServerSNIGetCertificateNotFound tests that when the
// GetCertificate method doesn't return a cert, the server falls back to
// Certificates.
TEST(GoTls, HandshakeServerSNIGetCertificateNotFound) {
    auto config = testConfig();
    int calls = 0;
    config.GetCertificate = [&calls](const tls::ClientHelloInfo&) -> std::pair<std::optional<tls::Certificate>, error> {
        calls++;
        return {std::nullopt, nullptr};
    };
    auto r = handshake(config, trusting(testcert::localhostCert, "example.com"));
    EXPECT_FALSE(r.client) << r.client;
    EXPECT_FALSE(r.server) << r.server;
    EXPECT_EQ(calls, 1);
}

// TestHandshakeServerSNIGetCertificateError tests that errors in
// GetCertificate result in a tls alert.
TEST(GoTls, HandshakeServerSNIGetCertificateError) {
    const std::string_view errMsg = "TestHandshakeServerSNIGetCertificateError error";
    auto serverConfig = testConfig();
    serverConfig.GetCertificate = [errMsg](const tls::ClientHelloInfo&) -> std::pair<std::optional<tls::Certificate>, error> {
        return {std::nullopt, errors::New(string(errMsg))};
    };
    testClientHelloFailure(serverConfig, "test", errMsg);
}

// TestHandshakeServerEmptyCertificates tests that GetCertificates is called
// in the case that Certificates is empty, even without SNI.
TEST(GoTls, HandshakeServerEmptyCertificates) {
    const std::string_view errMsg = "TestHandshakeServerEmptyCertificates error";
    auto serverConfig = testConfig();
    serverConfig.GetCertificate = [errMsg](const tls::ClientHelloInfo&) -> std::pair<std::optional<tls::Certificate>, error> {
        return {std::nullopt, errors::New(string(errMsg))};
    };
    serverConfig.Certificates.clear();
    // No ServerName: the client sends no SNI to 127.0.0.1.
    testClientHelloFailure(serverConfig, "", errMsg);

    // With an empty Certificates and a nil GetCertificate, the server should
    // always return a “no certificates” error.
    serverConfig.GetCertificate = nullptr;
    testClientHelloFailure(serverConfig, "", "no certificates");
}

// TestVerifyPeerCertificate, the cases of a client verifying the server.
TEST(GoTls, VerifyPeerCertificate) {
    error sentinelErr = errors::New("TestVerifyPeerCertificate");
    auto verifyPeerCertificateCallback = [](bool* called, const std::vector<slice<byte>>& rawCerts,
                                            const std::vector<std::vector<slice<byte>>>& validatedChains) -> error {
        if (auto l = rawCerts.size(); l != 1) return errors::New(string("got len(rawCerts) = " + std::to_string(l) + ", wanted 1"));
        if (validatedChains.empty()) return errors::New("got len(validatedChains) = 0, wanted non-zero");
        *called = true;
        return nullptr;
    };

    struct test {
        std::function<void(tls::Config&, bool*)> configureClient;
        std::function<void(error clientErr, bool clientCalled)> validate;
    };
    std::vector<test> tests = {
        {
            [&](tls::Config& config, bool* called) {
                config.InsecureSkipVerify = false;
                config.VerifyPeerCertificate = [=](const auto& rawCerts, const auto& validatedChains) {
                    return verifyPeerCertificateCallback(called, rawCerts, validatedChains);
                };
            },
            [](error clientErr, bool clientCalled) {
                EXPECT_FALSE(clientErr) << "client handshake failed: " << clientErr;
                EXPECT_TRUE(clientCalled) << "client did not call callback";
            },
        },
        {
            [&](tls::Config& config, bool*) {
                config.VerifyPeerCertificate = [=](const auto&, const auto&) { return sentinelErr; };
            },
            [&](error clientErr, bool) {
                EXPECT_TRUE(errors::Is(clientErr, sentinelErr)) << "#1: got client error " << clientErr << ", wanted " << sentinelErr;
            },
        },
        {
            [&](tls::Config& config, bool* called) {
                config.InsecureSkipVerify = true;
                config.VerifyPeerCertificate = [=](const std::vector<slice<byte>>& rawCerts,
                                                   const std::vector<std::vector<slice<byte>>>& validatedChains) -> error {
                    if (auto l = rawCerts.size(); l != 1) return errors::New(string("got len(rawCerts) = " + std::to_string(l) + ", wanted 1"));
                    // With InsecureSkipVerify set, this callback should still
                    // be called but validatedChains must be empty.
                    if (auto l = validatedChains.size(); l != 0) {
                        return errors::New(string("got len(validatedChains) = " + std::to_string(l) + ", wanted zero"));
                    }
                    *called = true;
                    return nullptr;
                };
            },
            [](error clientErr, bool clientCalled) {
                EXPECT_FALSE(clientErr) << "client handshake failed: " << clientErr;
                EXPECT_TRUE(clientCalled) << "client did not call callback";
            },
        },
    };

    for (std::size_t i = 0; i < tests.size(); i++) {
        SCOPED_TRACE("test #" + std::to_string(i));
        bool clientCalled = false;
        tls::Config config = trusting(testcert::localhostCert, "example.com");
        tests[i].configureClient(config, &clientCalled);
        auto r = handshake(testConfig(), config);
        tests[i].validate(r.client, clientCalled);
    }
}
