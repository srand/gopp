// The net/smtp package: the Simple Mail Transfer Protocol of RFC 5321, a
// client, ported from Go 1.27.3. Its extensions STARTTLS (RFC 3207),
// AUTH (RFC 2554) with PLAIN and CRAM-MD5, and 8BITMIME and SMTPUTF8 as
// MAIL FROM parameters when the server offers them.
//
//     auto [c, err] = smtp::Dial("mail.example.com:587");
//     c->StartTLS(tls::Config{.ServerName = "mail.example.com"});
//     c->Auth(smtp::PlainAuth("", "user", password, "mail.example.com"));
//     c->Mail("sender@example.org");
//     c->Rcpt("recipient@example.net");
//     auto [w, werr] = c->Data();
//     w->Write(as_bytes("Subject: hi\r\n\r\nHello\r\n"));
//     w->Close();
//     c->Quit();
//
// For implicit TLS (smtps, port 465), dial with tls::Dial and pass the
// connection to NewClient. Timeouts are the connection's deadlines: set
// them with SetDeadline on the net::Conn before NewClient; a STARTTLS
// connection keeps them, as its tls::Conn's are the underlying one's.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/crypto/tls.hpp>
#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/net.hpp>
#include <gopp/net/textproto.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>

#include <map>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#endif

namespace gopp::smtp {

// smtp.ServerInfo: what an Auth learns of the server.
struct ServerInfo {
    string Name;                // the server's name
    bool TLS = false;           // whether the connection uses TLS
    std::vector<string> Auth;   // the advertised authentication mechanisms
};

// smtp.Auth: an SMTP authentication mechanism.
struct Auth : public virtual object {
    // Begins authentication with server: the mechanism's name and the data
    // of the initial response, if any (nil for none). An error aborts the
    // authentication and closes the connection.
    virtual std::tuple<string, slice<byte>, error> Start(const ServerInfo& server) = 0;
    // Continues authentication: fromServer is the server's challenge, and
    // more whether the server expects a response. With more, a response
    // (non-nil) is sent; an error aborts the authentication.
    virtual std::pair<slice<byte>, error> Next(std::span<const byte> fromServer, bool more) = 0;
};

// smtp.PlainAuth: the PLAIN mechanism of RFC 4616, with identity (usually
// "", to act as username), username and password. It authenticates only
// if the connection uses TLS or is to localhost (the name "localhost",
// 127.0.0.1 or ::1), and only to host, which must be the server's name
// (the one of Dial or NewClient): the credentials go in the clear.
ptr<Auth> PlainAuth(string identity, string username, string password, string host);

// smtp.CRAMMD5Auth: the CRAM-MD5 mechanism of RFC 2195, which answers the
// server's challenge with an HMAC-MD5 of it keyed by secret.
ptr<Auth> CRAMMD5Auth(string username, string secret);

// smtp.Client: a client connection to an SMTP server.
class Client final : public object {
public:
    Client(ptr<textproto::Conn> text, ptr<net::Conn> conn, string host);
    ~Client() override;

    // The textproto::Conn the Client uses, for adding extensions.
    ptr<textproto::Conn> Text;

    // Closes the connection.
    error Close();
    // Sends HELO or EHLO to the server as localName. Call it only to send a
    // name other than "localhost", and before any other method.
    error Hello(std::string_view localName);
    // Sends STARTTLS and continues over TLS with config. Only servers that
    // advertise the STARTTLS extension support it.
    error StartTLS(const tls::Config& config);
    // The TLS state of the connection, and whether it uses TLS.
    std::pair<tls::ConnectionState, bool> TLSConnectionState() const;
    // Checks that addr is a valid address on the server (VRFY). A nil
    // error doesn't mean it is: many servers don't say.
    error Verify(std::string_view addr);
    // Authenticates with a: only servers that advertise the AUTH extension
    // support it. A failure closes the connection.
    error Auth(const ptr<smtp::Auth>& a);
    // MAIL FROM:<from>, with BODY=8BITMIME and SMTPUTF8 if the server
    // supports them; then Rcpt for each recipient.
    error Mail(std::string_view from);
    // RCPT TO:<to>. A refused recipient is a *textproto::Error.
    error Rcpt(std::string_view to);
    // DATA: a writer of the message, its headers and body, which dot-encodes
    // it. Close it before calling any other method.
    std::pair<ptr<io::WriteCloser>, error> Data();
    // Whether the server supports the extension ext (case-insensitive), and
    // its parameter.
    std::pair<bool, string> Extension(std::string_view ext);
    // RSET: aborts the current mail transaction.
    error Reset();
    // NOOP: checks that the connection is alive.
    error Noop();
    // QUIT, and closes the connection.
    error Quit();

private:
    friend error SendMail(std::string_view, const ptr<smtp::Auth>&, std::string_view, const std::vector<string>&,
                          std::span<const byte>);
    error hello();
    error ehlo();
    error helo();
    std::tuple<int, string, error> cmd(int expectCode, std::string_view line);

    ptr<net::Conn> conn_;
    bool tls_ = false;
    string serverName_;
    // The extensions the server supports, from EHLO; empty after HELO.
    std::map<string, string, std::less<>> ext_;
    bool hasExt_ = false;
    std::vector<string> auth_;
    string localName_ = "localhost";
    bool didHello_ = false;
    error helloError_;
};

// smtp.Dial: connects to the server at addr ("host:port").
std::pair<ptr<Client>, error> Dial(std::string_view addr);

// smtp.NewClient: a Client over conn, an established connection to the
// server host (the name PlainAuth checks). It reads the server's greeting.
// A *tls::Conn is a TLS connection (implicit TLS).
std::pair<ptr<Client>, error> NewClient(ptr<net::Conn> conn, string host);

// smtp.SendMail: connects to the server at addr, switches to TLS if it
// supports STARTTLS, authenticates with a unless it is nil, and sends msg
// from from to each address of to. msg is an RFC 822 message, headers,
// a blank line and the body, with CRLF line ends. Bcc recipients are in
// to, not in msg's headers.
error SendMail(std::string_view addr, const ptr<smtp::Auth>& a, std::string_view from, const std::vector<string>& to,
               std::span<const byte> msg);

}  // namespace gopp::smtp
