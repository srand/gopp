// Tests of net/smtp, after Go 1.27.3's net/smtp/smtp_test.go: TestAuth's
// PLAIN and CRAM-MD5 cases (with Go's CRAM-MD5 vector), TestAuthPlain,
// TestBasic's conversation (EHLO's extensions, 8BITMIME, dot-stuffing),
// the fallback to HELO, TestSendMail, TestAuthFailed and TestTLSClient.
// Instead of Go's recorded conversations, most tests talk to a small SMTP
// server in the test, on a loopback listener: plain, with STARTTLS, with
// implicit TLS, with AUTH PLAIN accepted or refused and with a refused
// recipient. Left out: TestHello's table of every command before Hello,
// TestSendMailWithAuth's server without AUTH, and Go's examples.
#include "net/http/testcert.hpp"

#include <gopp/bufio.hpp>
#include <gopp/bytes.hpp>
#include <gopp/chan.hpp>
#include <gopp/crypto/tls.hpp>
#include <gopp/crypto/x509.hpp>
#include <gopp/errors.hpp>
#include <gopp/encoding/base64.hpp>
#include <gopp/io.hpp>
#include <gopp/net.hpp>
#include <gopp/net/smtp.hpp>
#include <gopp/net/textproto.hpp>
#include <gopp/os.hpp>
#include <gopp/runtime.hpp>
#include <gopp/strings.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

using namespace gopp;

namespace {

struct authTest {
    ptr<smtp::Auth> auth;
    std::vector<std::string> challenges;
    std::string name;
    std::vector<std::string> responses;
};

TEST(GoSmtp, Auth) {
    std::vector<authTest> tests = {
        {smtp::PlainAuth("", "user", "pass", "testserver"), {}, "PLAIN", {std::string("\0user\0pass", 10)}},
        {smtp::PlainAuth("foo", "bar", "baz", "testserver"), {}, "PLAIN", {std::string("foo\0bar\0baz", 11)}},
        {smtp::CRAMMD5Auth("user", "pass"),
         {"<123456.1322876914@testserver>"},
         "CRAM-MD5",
         {"", "user 287eb355114cf5c471c26a875f1ca4ae"}},
    };
    for (size_t i = 0; i < tests.size(); i++) {
        auto& tt = tests[i];
        auto [name, resp, err] = tt.auth->Start(smtp::ServerInfo{"testserver", true, {}});
        EXPECT_EQ(name, tt.name) << i;
        EXPECT_EQ(std::string(asStringView(resp)), tt.responses[0]) << i;
        EXPECT_FALSE(err) << i << ": " << err;
        for (size_t j = 0; j < tt.challenges.size(); j++) {
            auto [r, nerr] = tt.auth->Next(as_bytes(tt.challenges[j]), true);
            EXPECT_FALSE(nerr) << i << "." << j << ": " << nerr;
            EXPECT_EQ(std::string(asStringView(r)), tt.responses[j + 1]) << i << "." << j;
        }
    }
}

TEST(GoSmtp, AuthPlain) {
    struct {
        smtp::ServerInfo server;
        std::string err;
    } tests[] = {
        {{"servername", true, {"PLAIN"}}, ""},
        // OK to use PlainAuth on localhost without TLS.
        {{"localhost", false, {"PLAIN"}}, ""},
        // NOT OK on non-localhost, even if server says PLAIN is OK.
        // (We don't know that the server is the real server.)
        {{"servername", false, {"PLAIN"}}, "unencrypted connection"},
        {{"servername", false, {"CRAM-MD5"}}, "unencrypted connection"},
    };
    for (auto& tt : tests) {
        auto host = tt.server.Name;
        auto auth = smtp::PlainAuth("foo", "bar", "baz", host);
        auto [name, resp, err] = auth->Start(tt.server);
        EXPECT_EQ(err ? std::string(err.Error().view()) : std::string(), tt.err) << host.view();
    }
    // A host other than the server's name.
    auto auth = smtp::PlainAuth("foo", "bar", "baz", "other");
    auto [name, resp, err] = auth->Start(smtp::ServerInfo{"servername", true, {}});
    ASSERT_TRUE(err);
    EXPECT_EQ(err.Error(), "wrong host name");
}

// A net::Conn that reads the server's lines from a string and records what
// the client writes, as Go's faker.
struct faker final : net::Conn {
    explicit faker(std::string server) : r(strings::NewReader(string(server))) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return r->Read(p); }
    std::pair<isize, error> Write(std::span<const byte> p) override {
        written.append(reinterpret_cast<const char*>(p.data()), p.size());
        return {isize(p.size()), nullptr};
    }
    error Close() override { return nullptr; }
    ptr<net::Addr> LocalAddr() const override { return nullptr; }
    ptr<net::Addr> RemoteAddr() const override { return nullptr; }
    error SetDeadline(time::Time) override { return nullptr; }
    error SetReadDeadline(time::Time) override { return nullptr; }
    error SetWriteDeadline(time::Time) override { return nullptr; }
    ptr<io::Reader> r;
    std::string written;
};

std::string crlf(std::string_view s) {
    std::string r;
    for (char c : s) {
        if (c == '\n') r += '\r';
        r += c;
    }
    return r;
}

TEST(GoSmtp, Basic) {
    auto fake = make_ptr<faker>(crlf(
        "220 hello world\n"
        "250-mx.google.com at your service\n"
        "250-SIZE 35651584\n"
        "250-AUTH LOGIN PLAIN\n"
        "250 8BITMIME\n"
        "252 Send some mail, I'll try my best\n"
        "250 Sender OK\n"
        "250 Receiver OK\n"
        "354 Go ahead\n"
        "250 Data OK\n"
        "221 OK\n"));
    auto [c, err] = smtp::NewClient(fake, "fake.host");
    ASSERT_FALSE(err) << err;

    auto [ok, size] = c->Extension("size");
    EXPECT_TRUE(ok);
    EXPECT_EQ(size, "35651584");
    std::tie(ok, std::ignore) = c->Extension("STARTTLS");
    EXPECT_FALSE(ok);

    // 252 isn't 250: VRFY couldn't verify the address.
    EXPECT_TRUE(c->Verify("user1@gmail.com"));
    EXPECT_TRUE(c->Mail("user@gmail.com>\r\nDATA\r\nInjected message body\r\n.\r\nQUIT\r\n"));
    EXPECT_FALSE(c->Mail("user@gmail.com"));
    EXPECT_FALSE(c->Rcpt("golang-nuts@googlegroups.com"));
    auto [w, derr] = c->Data();
    ASSERT_FALSE(derr) << derr;
    std::string msg =
        "From: user@gmail.com\n"
        "To: golang-nuts@googlegroups.com\n"
        "Subject: Hooray for Go\n"
        "\n"
        "Line 1\n"
        ".Leading dot line .\n"
        "Goodbye.";
    auto [n, werr] = w->Write(as_bytes(msg));
    EXPECT_FALSE(werr);
    EXPECT_FALSE(w->Close());
    EXPECT_FALSE(c->Quit());

    EXPECT_EQ(fake->written, crlf("EHLO localhost\n"
                                  "VRFY user1@gmail.com\n"
                                  "MAIL FROM:<user@gmail.com> BODY=8BITMIME\n"
                                  "RCPT TO:<golang-nuts@googlegroups.com>\n"
                                  "DATA\n"
                                  "From: user@gmail.com\n"
                                  "To: golang-nuts@googlegroups.com\n"
                                  "Subject: Hooray for Go\n"
                                  "\n"
                                  "Line 1\n"
                                  "..Leading dot line .\n"
                                  "Goodbye.\n"
                                  ".\n"
                                  "QUIT\n"));
}

TEST(GoSmtp, HelloFallsBackToHelo) {
    auto fake = make_ptr<faker>(crlf("220 hello\n"
                                     "502 EH?\n"
                                     "250 hi\n"
                                     "250 Sender OK\n"));
    auto [c, err] = smtp::NewClient(fake, "fake.host");
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(c->Hello("customhost"));
    EXPECT_TRUE(c->Hello("again"));  // after other methods
    auto [ok, param] = c->Extension("8BITMIME");
    EXPECT_FALSE(ok);
    EXPECT_FALSE(c->Mail("a@b"));
    EXPECT_EQ(fake->written, crlf("EHLO customhost\nHELO customhost\nMAIL FROM:<a@b>\n"));
}

TEST(GoSmtp, NewClientBadGreeting) {
    auto fake = make_ptr<faker>(crlf("554 go away\n"));
    auto [c, err] = smtp::NewClient(fake, "fake.host");
    EXPECT_FALSE(c);
    ASSERT_TRUE(err);
    auto* te = errors::As<textproto::Error>(err);
    ASSERT_TRUE(te);
    EXPECT_EQ(te->Code, 554);
}

// A net::Conn as an io::ReadWriteCloser, for the server's textproto::Conn.
struct rwc final : io::ReadWriteCloser {
    explicit rwc(ptr<net::Conn> c) : c_(std::move(c)) {}
    std::pair<isize, error> Read(std::span<byte> p) override { return c_->Read(p); }
    std::pair<isize, error> Write(std::span<const byte> p) override { return c_->Write(p); }
    error Close() override { return c_->Close(); }
    ptr<net::Conn> c_;
};

tls::Config serverTLS() {
    auto [cert, err] = tls::X509KeyPair(testcert::localhostCert, testcert::localhostKey);
    EXPECT_FALSE(err) << err;
    tls::Config cfg;
    cfg.Certificates = {cert};
    return cfg;
}

tls::Config clientTLS(std::string_view serverName) {
    tls::Config cfg;
    cfg.RootCAs = x509::NewCertPool();
    EXPECT_TRUE(cfg.RootCAs->AppendCertsFromPEM(testcert::localhostCert));
    cfg.ServerName = string(serverName);
    return cfg;
}

// What the test server saw.
struct session {
    std::vector<std::string> commands;
    std::string data;
    std::string authUser, authPass;
    bool tls = false;
};

// A small SMTP server for one connection: it offers STARTTLS with
// startTLS, accepts AUTH PLAIN with the password "secret", refuses the
// recipients in refuse, and sends the session on done when the client
// quits or goes away.
struct testServer {
    bool startTLS = false;
    bool implicitTLS = false;
    std::vector<std::string> refuse;
    chan<session> done = make_chan<session>(1);
    ptr<net::Listener> ln;
    string addr;

    void start() {
        auto [l, err] = net::Listen("tcp", "127.0.0.1:0");
        ASSERT_FALSE(err) << err;
        ln = l;
        addr = ln->Addr()->String();
        go([this, l = ln] {
            auto [c, err] = l->Accept();
            if (err) return;
            done.send(serve(c));
        });
    }

    session serve(ptr<net::Conn> c) {
        session s;
        if (implicitTLS) {
            c = tls::Server(c, serverTLS());
            s.tls = true;
        }
        auto text = textproto::NewConn(make_ptr<rwc>(c));
        text->PrintfLine("220 test ESMTP");
        for (;;) {
            auto [line, err] = text->ReadLine();
            if (err) break;
            std::string l(line.view());
            s.commands.push_back(l);
            std::string verb = l.substr(0, l.find(' '));
            if (verb == "EHLO") {
                text->PrintfLine("250-test greets you");
                if (startTLS && !s.tls) text->PrintfLine("250-STARTTLS");
                text->PrintfLine("250-AUTH PLAIN");
                text->PrintfLine("250 8BITMIME");
            } else if (verb == "STARTTLS") {
                text->PrintfLine("220 go ahead");
                c = tls::Server(c, serverTLS());
                text = textproto::NewConn(make_ptr<rwc>(c));
                s.tls = true;
            } else if (verb == "AUTH") {
                auto [b, derr] = base64::StdEncoding.DecodeString(l.substr(11));
                auto parts = std::string(asStringView(b));
                auto p1 = parts.find('\0'), p2 = parts.find('\0', p1 + 1);
                s.authUser = parts.substr(p1 + 1, p2 - p1 - 1);
                s.authPass = parts.substr(p2 + 1);
                if (s.authPass == "secret") {
                    text->PrintfLine("235 2.7.0 Authentication successful");
                } else {
                    text->PrintfLine("535 5.7.8 Authentication credentials invalid");
                }
            } else if (verb == "*") {
                text->PrintfLine("501 aborted");
            } else if (verb == "MAIL") {
                text->PrintfLine("250 OK");
            } else if (verb == "RCPT") {
                bool refused = false;
                for (auto& r : refuse) refused |= l == "RCPT TO:<" + r + ">";
                if (refused) {
                    text->PrintfLine("550 5.1.1 no such user");
                } else {
                    text->PrintfLine("250 OK");
                }
            } else if (verb == "DATA") {
                text->PrintfLine("354 go ahead");
                auto [b, rerr] = text->ReadDotBytes();
                s.data = std::string(asStringView(b));
                text->PrintfLine("250 OK queued");
            } else if (verb == "QUIT") {
                text->PrintfLine("221 bye");
                break;
            } else {
                text->PrintfLine("502 unrecognized");
            }
        }
        c->Close();
        return s;
    }
};

TEST(GoSmtp, SendMail) {
    testServer srv;
    srv.start();
    auto err = smtp::SendMail(srv.addr.view(), nullptr, "test@example.com", {"other@example.com"},
                              as_bytes(std::string_view("Subject: hi\r\n\r\nHello\r\n.dot\r\n")));
    EXPECT_FALSE(err) << err;
    auto s = srv.done.recv();
    ASSERT_GE(s.commands.size(), 5u);
    EXPECT_EQ(s.commands[0], "EHLO localhost");
    EXPECT_EQ(s.commands[1], "MAIL FROM:<test@example.com> BODY=8BITMIME");
    EXPECT_EQ(s.commands[2], "RCPT TO:<other@example.com>");
    EXPECT_EQ(s.data, "Subject: hi\n\nHello\n.dot\n");
    EXPECT_FALSE(s.tls);
    srv.ln->Close();
}

TEST(GoSmtp, SendMailRejectsInjection) {
    auto err = smtp::SendMail("127.0.0.1:1", nullptr, "test@example.com>\n\rDATA\r\nInjected message body\r\n.\r\nQUIT\r\n",
                              {"other@example.com"}, as_bytes(std::string_view("Subject: test\n\nhowdy!")));
    ASSERT_TRUE(err);
    EXPECT_EQ(err.Error(), "smtp: A line must not contain CR or LF");
}

TEST(GoSmtp, StartTLSAndAuth) {
    testServer srv;
    srv.startTLS = true;
    srv.start();
    auto [conn, derr] = net::Dial("tcp", srv.addr.view());
    ASSERT_FALSE(derr) << derr;
    auto [c, err] = smtp::NewClient(conn, "example.com");
    ASSERT_FALSE(err) << err;
    auto [ok, param] = c->Extension("STARTTLS");
    EXPECT_TRUE(ok);
    // PLAIN refuses the connection before STARTTLS.
    auto plain = smtp::PlainAuth("", "ci", "secret", "example.com");
    {
        auto [name, resp, serr] = plain->Start(smtp::ServerInfo{"example.com", false, {"PLAIN"}});
        EXPECT_TRUE(serr);
    }
    ASSERT_FALSE(c->StartTLS(clientTLS("example.com")));
    auto [state, isTLS] = c->TLSConnectionState();
    EXPECT_TRUE(isTLS);
    EXPECT_TRUE(state.HandshakeComplete);
    std::tie(ok, param) = c->Extension("STARTTLS");
    EXPECT_FALSE(ok);  // the EHLO after STARTTLS doesn't offer it again
    EXPECT_FALSE(c->Auth(plain));
    EXPECT_FALSE(c->Mail("ci@example.com"));
    EXPECT_FALSE(c->Rcpt("team@example.com"));
    auto [w, werr] = c->Data();
    ASSERT_FALSE(werr) << werr;
    w->Write(as_bytes(std::string_view("Subject: tls\r\n\r\nover TLS\r\n")));
    EXPECT_FALSE(w->Close());
    EXPECT_FALSE(c->Quit());
    auto s = srv.done.recv();
    EXPECT_TRUE(s.tls);
    EXPECT_EQ(s.authUser, "ci");
    EXPECT_EQ(s.authPass, "secret");
    EXPECT_EQ(s.data, "Subject: tls\n\nover TLS\n");
    srv.ln->Close();
}

TEST(GoSmtp, StartTLSUntrustedCertificate) {
    testServer srv;
    srv.startTLS = true;
    srv.start();
    auto [c, err] = smtp::Dial(srv.addr.view());
    ASSERT_FALSE(err) << err;
    tls::Config cfg;
    cfg.RootCAs = x509::NewCertPool();  // trusts nothing
    cfg.ServerName = "example.com";
    EXPECT_TRUE(c->StartTLS(cfg));
    c->Close();
    srv.done.recv();
    srv.ln->Close();
}

TEST(GoSmtp, ImplicitTLS) {
    testServer srv;
    srv.implicitTLS = true;
    srv.start();
    auto [conn, derr] = tls::Dial("tcp", srv.addr.view(), clientTLS("example.com"));
    ASSERT_FALSE(derr) << derr;
    auto [c, err] = smtp::NewClient(conn, "example.com");
    ASSERT_FALSE(err) << err;
    auto [state, isTLS] = c->TLSConnectionState();
    EXPECT_TRUE(isTLS);
    EXPECT_FALSE(c->Auth(smtp::PlainAuth("", "ci", "secret", "example.com")));
    EXPECT_FALSE(c->Quit());
    auto s = srv.done.recv();
    EXPECT_TRUE(s.tls);
    EXPECT_EQ(s.authUser, "ci");
    srv.ln->Close();
}

TEST(GoSmtp, AuthFailed) {
    testServer srv;
    srv.implicitTLS = true;
    srv.start();
    auto [conn, derr] = tls::Dial("tcp", srv.addr.view(), clientTLS("example.com"));
    ASSERT_FALSE(derr) << derr;
    auto [c, err] = smtp::NewClient(conn, "example.com");
    ASSERT_FALSE(err) << err;
    auto aerr = c->Auth(smtp::PlainAuth("", "ci", "wrong", "example.com"));
    ASSERT_TRUE(aerr);
    auto* te = errors::As<textproto::Error>(aerr);
    ASSERT_TRUE(te);
    EXPECT_EQ(te->Code, 535);
    EXPECT_TRUE(strings::Contains(aerr.Error().view(), "Authentication credentials invalid")) << aerr;
    auto s = srv.done.recv();
    ASSERT_GE(s.commands.size(), 2u);
    // The failed AUTH is aborted with "*", then the client quits.
    EXPECT_EQ(s.commands[s.commands.size() - 2], "*");
    EXPECT_EQ(s.commands.back(), "QUIT");
    srv.ln->Close();
}

TEST(GoSmtp, RefusedRecipient) {
    testServer srv;
    srv.refuse = {"nobody@example.com"};
    srv.start();
    auto [c, err] = smtp::Dial(srv.addr.view());
    ASSERT_FALSE(err) << err;
    EXPECT_FALSE(c->Mail("ci@example.com"));
    auto rerr = c->Rcpt("nobody@example.com");
    ASSERT_TRUE(rerr);
    auto* te = errors::As<textproto::Error>(rerr);
    ASSERT_TRUE(te);
    EXPECT_EQ(te->Code, 550);
    // The other recipient still gets the message.
    EXPECT_FALSE(c->Rcpt("team@example.com"));
    auto [w, werr] = c->Data();
    ASSERT_FALSE(werr) << werr;
    w->Write(as_bytes(std::string_view("Subject: x\r\n\r\nbody\r\n")));
    EXPECT_FALSE(w->Close());
    EXPECT_FALSE(c->Quit());
    auto s = srv.done.recv();
    EXPECT_EQ(s.data, "Subject: x\n\nbody\n");
    srv.ln->Close();
}

TEST(GoSmtp, Deadline) {
    // A server that accepts and never greets: the connection's deadline
    // ends the wait for the greeting.
    auto [ln, err] = net::Listen("tcp", "127.0.0.1:0");
    ASSERT_FALSE(err) << err;
    auto held = make_chan<ptr<net::Conn>>(1);
    go([ln, held] {
        auto [c, aerr] = ln->Accept();
        if (!aerr) held.send(c);
    });
    auto [conn, derr] = net::Dial("tcp", ln->Addr()->String().view());
    ASSERT_FALSE(derr) << derr;
    conn->SetDeadline(time::Now().Add(100 * time::Millisecond));
    auto [c, cerr] = smtp::NewClient(conn, "127.0.0.1");
    EXPECT_FALSE(c);
    ASSERT_TRUE(cerr);
    EXPECT_TRUE(errors::Is(cerr, os::ErrDeadlineExceeded)) << cerr;
    held.recv()->Close();
    ln->Close();
}

}  // namespace
