#include "net/http/testcert.hpp"

#include <gopp/chan.hpp>
#include <gopp/crypto/tls.hpp>
#include <gopp/io.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>
#include <gopp/sync.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <memory>

using namespace gopp;

namespace {

tls::Config serverConfig(std::vector<string> protos = {}) {
    auto [cert, err] = tls::X509KeyPair(testcert::localhostCert, testcert::localhostKey);
    EXPECT_FALSE(err) << err;
    tls::Config cfg;
    cfg.Certificates = {cert};
    cfg.NextProtos = std::move(protos);
    return cfg;
}

tls::Config clientConfig(std::vector<string> protos = {}) {
    tls::Config cfg;
    cfg.RootCAs = x509::NewCertPool();
    EXPECT_TRUE(cfg.RootCAs->AppendCertsFromPEM(testcert::localhostCert));
    cfg.NextProtos = std::move(protos);
    return cfg;
}

// A TLS echo server; returns its address.
string echoServer(const tls::Config& cfg, ptr<net::Listener>& out) {
    auto [ln, err] = tls::Listen("tcp", "127.0.0.1:0", cfg);
    EXPECT_FALSE(err) << err;
    out = ln;
    go([ln] {
        for (;;) {
            auto [c, err] = ln->Accept();
            if (err) return;
            go([c] {
                io::Copy(*c, *c);
                c->Close();
            });
        }
    });
    return ln->Addr()->String();
}

}  // namespace

TEST(Tls, KeyPair) {
    auto [cert, err] = tls::X509KeyPair(testcert::localhostCert, testcert::localhostKey);
    EXPECT_FALSE(err) << err;
    auto [bad, berr] = tls::X509KeyPair("not pem", testcert::localhostKey);
    EXPECT_TRUE(berr);
    auto [nf, nerr] = tls::LoadX509KeyPair("/nonexistent/cert.pem", "/nonexistent/key.pem");
    EXPECT_TRUE(nerr);
}

TEST(Tls, HandshakeAndEcho) {
    ptr<net::Listener> ln;
    string addr = echoServer(serverConfig(), ln);
    auto [c, err] = tls::Dial("tcp", addr, clientConfig());
    ASSERT_FALSE(err) << err;
    auto st = c->ConnectionState();
    EXPECT_TRUE(st.HandshakeComplete);
    EXPECT_EQ(st.Version, tls::VersionTLS13);
    EXPECT_FALSE(st.CipherSuite.empty());

    io::WriteString(*c, "hello tls");
    byte buf[64];
    auto [n, rerr] = io::ReadFull(*c, std::span<byte>(buf, 9));
    ASSERT_FALSE(rerr) << rerr;
    EXPECT_EQ(asStringView(std::span<const byte>(buf, 9)), "hello tls");
    c->Close();
    ln->Close();
}

TEST(Tls, LargeTransferAndConcurrentReadWrite) {
    // One fiber writes 1 MiB while another reads the echo of it.
    ptr<net::Listener> ln;
    string addr = echoServer(serverConfig(), ln);
    auto [c, err] = tls::Dial("tcp", addr, clientConfig());
    ASSERT_FALSE(err) << err;
    std::string data(1 << 20, '\0');
    for (std::size_t i = 0; i < data.size(); i++) data[i] = static_cast<char>(i * 7);
    auto written = make_chan<error>(1);
    go([c, &data, written] { written.send(io::WriteString(*c, data).second); });
    std::string got(data.size(), '\0');
    auto [n, rerr] = io::ReadFull(*c, std::span<byte>(reinterpret_cast<byte*>(got.data()), got.size()));
    EXPECT_FALSE(rerr) << rerr;
    EXPECT_FALSE(written.recv());
    EXPECT_TRUE(got == data);
    c->Close();
    ln->Close();
}

TEST(Tls, ALPN) {
    ptr<net::Listener> ln;
    string addr = echoServer(serverConfig({"h2", "http/1.1"}), ln);
    {
        auto [c, err] = tls::Dial("tcp", addr, clientConfig({"http/1.1", "h2"}));
        ASSERT_FALSE(err) << err;
        EXPECT_EQ(c->ConnectionState().NegotiatedProtocol, "h2");  // the server's preference
        c->Close();
    }
    {
        auto [c, err] = tls::Dial("tcp", addr, clientConfig({"http/1.1"}));
        ASSERT_FALSE(err) << err;
        EXPECT_EQ(c->ConnectionState().NegotiatedProtocol, "http/1.1");
        c->Close();
    }
    {
        auto [c, err] = tls::Dial("tcp", addr, clientConfig({"spdy/3"}));
        ASSERT_FALSE(err) << err;  // no overlap: no protocol
        EXPECT_EQ(c->ConnectionState().NegotiatedProtocol, "");
        c->Close();
    }
    ln->Close();
}

// A connection keeps what its Config compiled: the Config may be gone, with
// the server that accepted the connection, before the handshake, which
// still chooses the protocol from its NextProtos (a use after free in
// alpnSelect while Jolt's tests stopped their servers). Other configs made
// after it take the memory it had, with protocols of their own.
TEST(Tls, ConnOutlivesItsConfig) {
    auto [ln, lerr] = net::Listen("tcp", "127.0.0.1:0");
    ASSERT_FALSE(lerr) << lerr;
    auto served = make_chan<error>(1);
    go([ln, served] {
        auto [raw, aerr] = ln->Accept();
        if (aerr) {
            served.send(aerr);
            return;
        }
        ptr<tls::Conn> server;
        {
            tls::Config cfg = serverConfig({"h2"});
            server = tls::Server(raw, cfg);
        }
        std::vector<ptr<tls::Conn>> others;
        for (int i = 0; i < 64; i++) {
            auto [x, y] = net::Pipe();
            others.push_back(tls::Server(x, serverConfig({"zz"})));
        }
        error herr = server->Handshake();
        if (!herr) io::Copy(*server, *server);
        server->Close();
        served.send(herr);
    });
    auto [c, err] = tls::Dial("tcp", ln->Addr()->String().view(), clientConfig({"h2"}));
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(c->ConnectionState().NegotiatedProtocol, "h2");
    c->Close();
    EXPECT_FALSE(served.recv());
    ln->Close();
}

TEST(Tls, Verification) {
    ptr<net::Listener> ln;
    string addr = echoServer(serverConfig(), ln);

    // The system roots don't trust Go's test certificate.
    auto [c1, e1] = tls::Dial("tcp", addr, tls::Config{});
    ASSERT_TRUE(e1);
    EXPECT_TRUE(strings::Contains(e1.Error(), "failed to verify certificate")) << e1;

    tls::Config skip;
    skip.InsecureSkipVerify = true;
    auto [c2, e2] = tls::Dial("tcp", addr, skip);
    EXPECT_FALSE(e2) << e2;
    if (c2) c2->Close();

    // The certificate is for example.com and *.example.com, not other names.
    tls::Config ok = clientConfig();
    ok.ServerName = "www.example.com";
    auto [c3, e3] = tls::Dial("tcp", addr, ok);
    EXPECT_FALSE(e3) << e3;
    if (c3) c3->Close();

    tls::Config wrong = clientConfig();
    wrong.ServerName = "example.org";
    auto [c4, e4] = tls::Dial("tcp", addr, wrong);
    ASSERT_TRUE(e4);
    EXPECT_TRUE(strings::Contains(e4.Error(), "failed to verify certificate")) << e4;
    ln->Close();
}

TEST(Tls, CloseNotifyGivesEOF) {
    auto [ln, err] = tls::Listen("tcp", "127.0.0.1:0", serverConfig());
    ASSERT_FALSE(err);
    go([ln] {
        auto [c, err] = ln->Accept();
        if (err) return;
        io::WriteString(*c, "bye");
        c->Close();
    });
    auto [c, derr] = tls::Dial("tcp", ln->Addr()->String(), clientConfig());
    ASSERT_FALSE(derr) << derr;
    auto [data, rerr] = io::ReadAll(*c);
    EXPECT_FALSE(rerr) << rerr;
    EXPECT_EQ(asStringView(data), "bye");
    ln->Close();
}

TEST(Tls, ServerWithoutCertificate) {
    auto [ln, err] = tls::Listen("tcp", "127.0.0.1:0", tls::Config{});
    EXPECT_FALSE(ln);
    ASSERT_TRUE(err);
}

TEST(Tls, GetCertificateSeesTheClientHello) {
    auto [cert, cerr] = tls::X509KeyPair(testcert::localhostCert, testcert::localhostKey);
    ASSERT_FALSE(cerr) << cerr;
    auto seen = std::make_shared<tls::ClientHelloInfo>();
    tls::Config cfg;
    cfg.NextProtos = {"h2"};
    cfg.GetCertificate = [cert, seen](const tls::ClientHelloInfo& hello) -> std::pair<std::optional<tls::Certificate>, error> {
        *seen = hello;
        return {cert, nullptr};
    };
    // Only GetCertificate: Listen accepts it, as Go's does.
    ptr<net::Listener> ln;
    string addr = echoServer(cfg, ln);
    tls::Config client = clientConfig({"h2", "http/1.1"});
    client.ServerName = "www.example.com";
    auto [c, err] = tls::Dial("tcp", addr, client);
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(c->ConnectionState().NegotiatedProtocol, "h2");
    c->Close();
    ln->Close();
    EXPECT_EQ(seen->ServerName, "www.example.com");
    ASSERT_EQ(seen->SupportedProtos.size(), 2u);
    EXPECT_EQ(seen->SupportedProtos[0], "h2");
    EXPECT_EQ(seen->SupportedProtos[1], "http/1.1");
    EXPECT_FALSE(seen->CipherSuites.empty());
    EXPECT_NE(std::find(seen->SupportedVersions.begin(), seen->SupportedVersions.end(), tls::VersionTLS13), seen->SupportedVersions.end());
    ASSERT_TRUE(seen->Conn);
    EXPECT_EQ(seen->Conn->LocalAddr()->String(), addr);
}

TEST(Tls, GetCertificateIsCalledOnEachHandshake) {
    // A server that changes its certificate between connections, as one
    // that reloads its certificate files does.
    auto [cert, cerr] = tls::X509KeyPair(testcert::localhostCert, testcert::localhostKey);
    ASSERT_FALSE(cerr) << cerr;
    auto calls = std::make_shared<std::atomic<int>>(0);
    tls::Config cfg;
    cfg.GetCertificate = [cert, calls](const tls::ClientHelloInfo&) -> std::pair<std::optional<tls::Certificate>, error> {
        if (++*calls == 2) return {std::nullopt, errors::New("no certificate now")};
        return {cert, nullptr};
    };
    ptr<net::Listener> ln;
    string addr = echoServer(cfg, ln);
    auto [c1, e1] = tls::Dial("tcp", addr, clientConfig());
    EXPECT_FALSE(e1) << e1;
    if (c1) c1->Close();
    auto [c2, e2] = tls::Dial("tcp", addr, clientConfig());
    EXPECT_TRUE(e2);
    auto [c3, e3] = tls::Dial("tcp", addr, clientConfig());
    EXPECT_FALSE(e3) << e3;
    if (c3) c3->Close();
    ln->Close();
    EXPECT_EQ(calls->load(), 3);
}
