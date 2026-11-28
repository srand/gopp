// The crypto/tls package, shaped like Go's, on OpenSSL.
//
// TLS runs over any net::Conn: OpenSSL works on memory buffers and go++
// does the network I/O, so handshakes, reads and writes park the fiber like
// any other network operation. As with Go's tls.Conn, one fiber may read
// while another writes.
//
//     tls::Config cfg;
//     auto [cert, err] = tls::LoadX509KeyPair("cert.pem", "key.pem");
//     cfg.Certificates = {cert};
//     auto [ln, lerr] = tls::Listen("tcp", ":8443", cfg);
//
//     auto [conn, derr] = tls::Dial("tcp", "example.com:443", tls::Config{});
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/net.hpp>
#include <gopp/ptr.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>
#endif

namespace gopp::x509 {

// x509.CertPool: trusted root certificates, as PEM.
class CertPool final : public object {
public:
    // Adds the certificates in pem; false if it holds none.
    bool AppendCertsFromPEM(std::string_view pem);
    const std::vector<string>& Pems() const noexcept { return pems_; }

private:
    std::vector<string> pems_;
};

// x509.NewCertPool
inline ptr<CertPool> NewCertPool() { return make_ptr<CertPool>(); }

}  // namespace gopp::x509

namespace gopp::tls {

inline constexpr uint16 VersionTLS12 = 0x0303;
inline constexpr uint16 VersionTLS13 = 0x0304;

// tls.Certificate: a certificate chain and its private key, as PEM.
struct Certificate {
    string CertPEM;  // the leaf first, then intermediates
    string KeyPEM;
};

// tls.LoadX509KeyPair: reads and checks a PEM certificate and key.
std::pair<Certificate, error> LoadX509KeyPair(std::string_view certFile, std::string_view keyFile);
// tls.X509KeyPair
std::pair<Certificate, error> X509KeyPair(std::string_view certPem, std::string_view keyPem);

namespace detail {
struct context;  // compiled OpenSSL contexts of a Config
}

// tls.ClientHelloInfo: what a client's ClientHello offers, as
// Config::GetCertificate sees it. go++ leaves out SupportedCurves,
// SupportedPoints, SignatureSchemes, Extensions and the methods.
struct ClientHelloInfo {
    std::vector<uint16> CipherSuites{};
    // The host name the client asked for with SNI, or empty.
    string ServerName{};
    // The ALPN protocols the client offers.
    std::vector<string> SupportedProtos{};
    std::vector<uint16> SupportedVersions{};
    // The underlying connection.
    ptr<net::Conn> Conn{};
};

// tls.Config. Don't modify a Config once it is in use.
struct Config {
    // Certificates to present: the server's, or a client certificate.
    std::vector<Certificate> Certificates{};
    // GetCertificate returns the certificate for a client's ClientHello. A
    // server calls it during each handshake if the client sent SNI or if
    // Certificates is empty. If it returns no certificate and no error,
    // Certificates is used; if it returns an error, the handshake fails
    // with it. It may park the fiber, for example to read files.
    std::function<std::pair<std::optional<Certificate>, error>(const ClientHelloInfo&)> GetCertificate{};
    // ALPN protocols, in order of preference ("h2", "http/1.1").
    std::vector<string> NextProtos{};
    // The host name to verify and send as SNI; from the address if empty.
    string ServerName{};
    // Skip verifying the server's certificate chain and host name.
    bool InsecureSkipVerify = false;
    // VerifyPeerCertificate, if set, is called by a client after the normal
    // verification of the server's certificates, with the certificates the
    // server sent (DER, the leaf first) and the verified chains. With
    // InsecureSkipVerify, it is called without verification and with no
    // verified chains. An error fails the handshake with it. go++ gives the
    // verified chains as DER too, since it has no x509.Certificate.
    std::function<error(const std::vector<slice<byte>>& rawCerts, const std::vector<std::vector<slice<byte>>>& verifiedChains)>
        VerifyPeerCertificate{};
    // Trusted roots; the system's if nil.
    ptr<x509::CertPool> RootCAs{};
    uint16 MinVersion = VersionTLS12;
    uint16 MaxVersion = 0;  // the highest supported if 0

    // Compiled on first use and shared by copies.
    mutable std::shared_ptr<detail::context> ctx_{};
};

// tls.ConnectionState
struct ConnectionState {
    uint16 Version = 0;
    bool HandshakeComplete = false;
    string NegotiatedProtocol;  // from ALPN, or empty
    string ServerName;          // SNI: sent by the client, received by the server
    string CipherSuite;
};

// tls.Conn
class Conn final : public net::Conn {
public:
    Conn(ptr<net::Conn> conn, const Config& config, bool isClient);
    ~Conn() override;

    // Runs the handshake if it hasn't run; read and write run it too.
    error Handshake();

    std::pair<isize, error> Read(std::span<byte> p) override;
    std::pair<isize, error> Write(std::span<const byte> p) override;
    // Sends close_notify and closes the connection.
    error Close() override;
    ptr<net::Addr> LocalAddr() const override { return conn_->LocalAddr(); }
    ptr<net::Addr> RemoteAddr() const override { return conn_->RemoteAddr(); }
    error SetDeadline(time::Time t) override { return conn_->SetDeadline(t); }
    error SetReadDeadline(time::Time t) override { return conn_->SetReadDeadline(t); }
    error SetWriteDeadline(time::Time t) override { return conn_->SetWriteDeadline(t); }

    tls::ConnectionState ConnectionState() const;
    // The underlying connection.
    const ptr<net::Conn>& NetConn() const noexcept { return conn_; }

private:
    struct impl;
    ptr<net::Conn> conn_;
    std::unique_ptr<impl> impl_;
};

// tls.Server and tls.Client: TLS over an established connection. The
// handshake runs on the first read or write, or with handshake().
ptr<Conn> Server(ptr<net::Conn> conn, const Config& config);
ptr<Conn> Client(ptr<net::Conn> conn, const Config& config);

// tls.NewListener: accepts TLS server connections from inner.
ptr<net::Listener> NewListener(ptr<net::Listener> inner, const Config& config);
// tls.Listen
std::pair<ptr<net::Listener>, error> Listen(std::string_view network, std::string_view address, const Config& config);
// tls.Dial: connects and completes the handshake.
std::pair<ptr<Conn>, error> Dial(std::string_view network, std::string_view address, const Config& config);

}  // namespace gopp::tls
