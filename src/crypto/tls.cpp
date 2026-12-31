// crypto/tls on OpenSSL with memory BIOs.
//
// The SSL object never touches the socket: TLS records produced by OpenSSL
// are taken from the write BIO and written to the net::Conn, and records
// read from the net::Conn are put into the read BIO. OpenSSL calls don't
// block, so the fiber parks only in the net::Conn's reads and writes.
//
// Locks: sslMu guards the SSL object and is held only around OpenSSL
// calls. readMu and writeMu serialize readers and writers, which may run
// concurrently, as Go allows. Output is taken from the write BIO only while
// holding writeMu, so that records go out in order.
#include <gopp/crypto/tls.hpp>
#include <gopp/strings.hpp>
#include <gopp/sync.hpp>

#if defined(_WIN32)
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#endif
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <mutex>
#include <sstream>

namespace gopp {

namespace tls {

namespace {

// The last OpenSSL error as text, and the error queue cleared.
std::string opensslError() {
    unsigned long code = ERR_get_error();
    ERR_clear_error();
    if (code == 0) return "unknown error";
    char buf[256];
    ERR_error_string_n(code, buf, sizeof(buf));
    // "error:0A000086:SSL routines::certificate verify failed" -> the reason.
    std::string s(buf);
    auto pos = s.rfind(':');
    return pos == std::string::npos ? s : s.substr(pos + 1);
}

gopp::error tlsError(std::string_view msg) { return errors::New("tls: " + string(msg)); }

std::pair<std::string, gopp::error> readFile(std::string_view path) {
    std::ifstream f{std::string(path), std::ios::binary};
    if (!f) return {{}, errors::New("open " + string(path) + ": no such file or directory")};
    std::stringstream ss;
    ss << f.rdbuf();
    return {ss.str(), nullptr};
}

int tlsVersion(uint16 v) {
    switch (v) {
    case VersionTLS12: return TLS1_2_VERSION;
    case VersionTLS13: return TLS1_3_VERSION;
    default: return 0;
    }
}

bool loadPemChain(SSL_CTX* ctx, std::string_view certPem, std::string_view keyPem, std::string& err) {
    BIO* bio = BIO_new_mem_buf(certPem.data(), static_cast<int>(certPem.size()));
    X509* leaf = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    if (!leaf) {
        BIO_free(bio);
        err = "failed to find any PEM data in certificate input";
        return false;
    }
    bool ok = SSL_CTX_use_certificate(ctx, leaf) == 1;
    X509_free(leaf);
    while (ok) {
        X509* extra = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
        if (!extra) break;
        ok = SSL_CTX_add0_chain_cert(ctx, extra) == 1;
    }
    BIO_free(bio);
    ERR_clear_error();  // the end of the PEM data
    if (!ok) {
        err = opensslError();
        return false;
    }
    BIO* kbio = BIO_new_mem_buf(keyPem.data(), static_cast<int>(keyPem.size()));
    EVP_PKEY* key = PEM_read_bio_PrivateKey(kbio, nullptr, nullptr, nullptr);
    BIO_free(kbio);
    if (!key) {
        err = "failed to find any PEM data in key input";
        ERR_clear_error();
        return false;
    }
    ok = SSL_CTX_use_PrivateKey(ctx, key) == 1 && SSL_CTX_check_private_key(ctx) == 1;
    EVP_PKEY_free(key);
    if (!ok) err = "private key does not match public key";
    ERR_clear_error();
    return ok;
}

// ALPN: the first of the server's protocols that the client offers, as Go
// chooses.
int alpnSelect(SSL*, const unsigned char** out, unsigned char* outlen, const unsigned char* in, unsigned int inlen,
                void* arg) {
    auto* protos = static_cast<std::vector<string>*>(arg);
    for (const string& p : *protos) {
        for (unsigned int i = 0; i < inlen;) {
            unsigned int n = in[i];
            if (i + 1 + n > inlen) break;
            if (n == p.size() && std::memcmp(in + i + 1, p.data(), n) == 0) {
                *out = in + i + 1;
                *outlen = static_cast<unsigned char>(n);
                return SSL_TLSEXT_ERR_OK;
            }
            i += 1 + n;
        }
    }
    return SSL_TLSEXT_ERR_NOACK;  // no overlap: continue without ALPN
}

// What a connection's handshake callbacks need: OpenSSL hands them the SSL
// object, whose app data points here.
struct handshakeHooks {
    std::function<std::pair<std::optional<Certificate>, gopp::error>(const ClientHelloInfo&)> getCertificate;
    bool hasCertificates = false;
    std::function<gopp::error(const std::vector<slice<byte>>&, const std::vector<std::vector<slice<byte>>>&)> verifyPeerCertificate;
    bool insecureSkipVerify = false;
    ptr<net::Conn> conn;
    bool helloSeen = false;  // OpenSSL calls back again for a ClientHello after a HelloRetryRequest
    gopp::error err;         // the error a callback failed the handshake with
};

handshakeHooks* hooksOf(SSL* ssl) { return static_cast<handshakeHooks*>(SSL_get_app_data(ssl)); }

uint16 be16(const unsigned char* p) { return static_cast<uint16>((p[0] << 8) | p[1]); }

// The ClientHello as Go's ClientHelloInfo describes it.
ClientHelloInfo clientHelloInfo(SSL* ssl, const handshakeHooks& h) {
    ClientHelloInfo info;
    info.Conn = h.conn;
    const unsigned char* p = nullptr;
    std::size_t n = SSL_client_hello_get0_ciphers(ssl, &p);
    for (std::size_t i = 0; i + 1 < n; i += 2) info.CipherSuites.push_back(be16(p + i));
    // server_name: a list of (type, name); type 0 is host_name.
    if (SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_server_name, &p, &n) == 1 && n >= 2) {
        std::size_t end = std::min<std::size_t>(n, 2 + be16(p));
        for (std::size_t i = 2; i + 3 <= end;) {
            std::size_t len = be16(p + i + 1);
            if (i + 3 + len > end) break;
            if (p[i] == TLSEXT_NAMETYPE_host_name) {
                info.ServerName = string(reinterpret_cast<const char*>(p + i + 3), len);
                break;
            }
            i += 3 + len;
        }
    }
    // ALPN: a list of length-prefixed protocol names.
    if (SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_application_layer_protocol_negotiation, &p, &n) == 1 && n >= 2) {
        std::size_t end = std::min<std::size_t>(n, 2 + be16(p));
        for (std::size_t i = 2; i < end;) {
            std::size_t len = p[i];
            if (i + 1 + len > end) break;
            info.SupportedProtos.push_back(string(reinterpret_cast<const char*>(p + i + 1), len));
            i += 1 + len;
        }
    }
    // supported_versions, or, as Go does without it, the versions up to the
    // legacy version.
    if (SSL_client_hello_get0_ext(ssl, TLSEXT_TYPE_supported_versions, &p, &n) == 1 && n >= 1) {
        std::size_t end = std::min<std::size_t>(n, 1 + std::size_t(p[0]));
        for (std::size_t i = 1; i + 1 < end; i += 2) info.SupportedVersions.push_back(be16(p + i));
    } else {
        unsigned legacy = SSL_client_hello_get0_legacy_version(ssl);
        for (uint16 v : {VersionTLS13, VersionTLS12, uint16(0x0302), uint16(0x0301)}) {
            if (v <= legacy) info.SupportedVersions.push_back(v);
        }
    }
    return info;
}

// Makes cert the certificate the connection presents.
bool useCertificate(SSL* ssl, const Certificate& cert, std::string& err) {
    BIO* bio = BIO_new_mem_buf(cert.CertPEM.data(), static_cast<int>(cert.CertPEM.size()));
    X509* leaf = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
    STACK_OF(X509)* chain = sk_X509_new_null();
    while (leaf) {
        X509* extra = PEM_read_bio_X509(bio, nullptr, nullptr, nullptr);
        if (!extra) break;
        sk_X509_push(chain, extra);
    }
    BIO_free(bio);
    BIO* kbio = BIO_new_mem_buf(cert.KeyPEM.data(), static_cast<int>(cert.KeyPEM.size()));
    EVP_PKEY* key = PEM_read_bio_PrivateKey(kbio, nullptr, nullptr, nullptr);
    BIO_free(kbio);
    ERR_clear_error();
    bool ok = false;
    if (!leaf) {
        err = "failed to find any PEM data in certificate input";
    } else if (!key) {
        err = "failed to find any PEM data in key input";
    } else if (SSL_use_cert_and_key(ssl, leaf, key, chain, 1) != 1) {
        err = opensslError();
    } else {
        ok = true;
    }
    if (leaf) X509_free(leaf);
    if (key) EVP_PKEY_free(key);
    sk_X509_pop_free(chain, X509_free);
    return ok;
}

// tls.Config.getCertificate, on the ClientHello: GetCertificate if the
// client sent SNI or there are no Certificates, and otherwise, or if it
// returns no certificate, Certificates, which the SSL object has from its
// context.
int clientHelloCallback(SSL* ssl, int* alert, void*) {
    handshakeHooks* h = hooksOf(ssl);
    if (!h || h->helloSeen) return SSL_CLIENT_HELLO_SUCCESS;
    h->helloSeen = true;
    if (h->getCertificate) {
        ClientHelloInfo info = clientHelloInfo(ssl, *h);
        if (!h->hasCertificates || !info.ServerName.empty()) {
            auto [cert, err] = h->getCertificate(info);
            if (err) {
                h->err = err;
                *alert = SSL_AD_INTERNAL_ERROR;
                return SSL_CLIENT_HELLO_ERROR;
            }
            if (cert) {
                std::string msg;
                if (!useCertificate(ssl, *cert, msg)) {
                    h->err = tlsError(msg);
                    *alert = SSL_AD_INTERNAL_ERROR;
                    return SSL_CLIENT_HELLO_ERROR;
                }
                return SSL_CLIENT_HELLO_SUCCESS;
            }
        }
    }
    if (!h->hasCertificates) {
        h->err = tlsError("no certificates configured");
        *alert = SSL_AD_UNRECOGNIZED_NAME;
        return SSL_CLIENT_HELLO_ERROR;
    }
    return SSL_CLIENT_HELLO_SUCCESS;
}

// The DER of each certificate of a chain.
std::vector<slice<byte>> derOf(STACK_OF(X509) * chain) {
    std::vector<slice<byte>> out;
    for (int i = 0; chain && i < sk_X509_num(chain); i++) {
        X509* x = sk_X509_value(chain, i);
        int n = i2d_X509(x, nullptr);
        if (n <= 0) continue;
        auto der = slice<byte>::make(static_cast<std::size_t>(n));
        unsigned char* p = reinterpret_cast<unsigned char*>(der.data());
        i2d_X509(x, &p);
        out.push_back(std::move(der));
    }
    return out;
}

// A client's verification of the server's certificates: OpenSSL's, unless
// InsecureSkipVerify, then VerifyPeerCertificate, as Go's
// verifyServerCertificate does.
int certVerifyCallback(X509_STORE_CTX* store, void*) {
    SSL* ssl = static_cast<SSL*>(X509_STORE_CTX_get_ex_data(store, SSL_get_ex_data_X509_STORE_CTX_idx()));
    handshakeHooks* h = ssl ? hooksOf(ssl) : nullptr;
    if (!h) return X509_verify_cert(store) == 1 ? 1 : 0;
    if (!h->insecureSkipVerify && X509_verify_cert(store) != 1) return 0;
    if (!h->verifyPeerCertificate) return 1;
    std::vector<std::vector<slice<byte>>> verified;
    if (!h->insecureSkipVerify) verified.push_back(derOf(X509_STORE_CTX_get0_chain(store)));
    if (gopp::error err = h->verifyPeerCertificate(derOf(X509_STORE_CTX_get0_untrusted(store)), verified)) {
        h->err = err;
        X509_STORE_CTX_set_error(store, X509_V_ERR_APPLICATION_VERIFICATION);
        return 0;
    }
    return 1;
}

}  // namespace

namespace detail {

// The OpenSSL contexts compiled from a Config, one per role.
struct context {
    std::mutex mu;
    SSL_CTX* server = nullptr;
    SSL_CTX* client = nullptr;
    std::vector<string> NextProtos;
    std::string error;

    ~context() {
        if (server) SSL_CTX_free(server);
        if (client) SSL_CTX_free(client);
    }

    SSL_CTX* get(const Config& cfg, bool isClient, std::string& err) {
        std::lock_guard l(mu);
        SSL_CTX*& ctx = isClient ? client : server;
        if (ctx) return ctx;
        NextProtos = cfg.NextProtos;
        SSL_CTX* c = SSL_CTX_new(isClient ? TLS_client_method() : TLS_server_method());
        if (!c) {
            err = opensslError();
            return nullptr;
        }
        SSL_CTX_set_min_proto_version(c, tlsVersion(cfg.MinVersion));
        SSL_CTX_set_max_proto_version(c, tlsVersion(cfg.MaxVersion));
        SSL_CTX_set_mode(c, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
        SSL_CTX_set_options(c, SSL_OP_NO_RENEGOTIATION);
        for (const Certificate& cert : cfg.Certificates) {
            if (!loadPemChain(c, cert.CertPEM, cert.KeyPEM, err)) {
                SSL_CTX_free(c);
                return nullptr;
            }
        }
        if (isClient) {
            if (!cfg.InsecureSkipVerify || cfg.VerifyPeerCertificate) {
                SSL_CTX_set_verify(c, SSL_VERIFY_PEER, nullptr);
                SSL_CTX_set_cert_verify_callback(c, certVerifyCallback, nullptr);
            }
            if (!cfg.InsecureSkipVerify) {
                if (cfg.RootCAs) {
                    X509_STORE* store = SSL_CTX_get_cert_store(c);
                    for (const auto& cert : cfg.RootCAs->certs()) {
                        const unsigned char* p = cert->Raw.data();
                        if (X509* x = d2i_X509(nullptr, &p, static_cast<long>(cert->Raw.len()))) {
                            X509_STORE_add_cert(store, x);
                            X509_free(x);
                        }
                    }
                    ERR_clear_error();
                } else {
#if defined(_WIN32)
                    // Windows' roots, as Go's verifies against the
                    // system's store: OpenSSL's Windows store (3.2+).
                    SSL_CTX_load_verify_store(c, "org.openssl.winstore:");
                    ERR_clear_error();
#elif defined(__APPLE__)
                    // The bundle x509::SystemCertPool reads: OpenSSL's
                    // default is a directory of the machine it was built
                    // on (Homebrew's).
                    if (std::getenv("SSL_CERT_FILE") || std::getenv("SSL_CERT_DIR")) {
                        SSL_CTX_set_default_verify_paths(c);
                    } else {
                        SSL_CTX_load_verify_file(c, "/etc/ssl/cert.pem");
                        ERR_clear_error();
                    }
#else
                    SSL_CTX_set_default_verify_paths(c);
#endif
                }
            }
            if (!NextProtos.empty()) {
                std::string wire;
                for (const string& p : NextProtos) {
                    wire.push_back(static_cast<char>(p.size()));
                    wire.append(p.view());
                }
                SSL_CTX_set_alpn_protos(c, reinterpret_cast<const unsigned char*>(wire.data()),
                                        static_cast<unsigned int>(wire.size()));
            }
        } else {
            // The certificate is chosen on the ClientHello (GetCertificate).
            SSL_CTX_set_client_hello_cb(c, clientHelloCallback, nullptr);
            if (!NextProtos.empty()) SSL_CTX_set_alpn_select_cb(c, alpnSelect, &NextProtos);
        }
        ctx = c;
        return ctx;
    }
};

}  // namespace detail

// ---------------------------------------------------------------------------
// Certificates

std::pair<Certificate, gopp::error> X509KeyPair(std::string_view certPem, std::string_view keyPem) {
    // Check the pair by loading it.
    SSL_CTX* ctx = SSL_CTX_new(TLS_server_method());
    std::string err;
    bool ok = loadPemChain(ctx, certPem, keyPem, err);
    SSL_CTX_free(ctx);
    if (!ok) return {{}, tlsError(err)};
    return {Certificate{string(certPem), string(keyPem)}, nullptr};
}

std::pair<Certificate, gopp::error> LoadX509KeyPair(std::string_view certFile, std::string_view keyFile) {
    auto [cert, cerr] = readFile(certFile);
    if (cerr) return {{}, cerr};
    auto [key, kerr] = readFile(keyFile);
    if (kerr) return {{}, kerr};
    return X509KeyPair(cert, key);
}

// ---------------------------------------------------------------------------
// Conn

struct Conn::impl {
    // The contexts of the connection's Config, which the SSL_CTX's callbacks
    // use (alpnSelect, its NextProtos): the connection keeps them, as the
    // SSL keeps the SSL_CTX, so that a Config freed before the handshake,
    // with the server that accepted the connection, doesn't free them.
    std::shared_ptr<detail::context> ctx;
    handshakeHooks hooks;
    SSL* ssl = nullptr;
    BIO* rbio = nullptr;  // network -> OpenSSL
    BIO* wbio = nullptr;  // OpenSSL -> network
    bool isClient;
    std::string setupError;

    sync::Mutex sslMu;
    sync::Mutex readMu;
    sync::Mutex writeMu;
    sync::Mutex hsMu;
    std::atomic<bool> handshakeDone = false;  // set with hsMu, read without (Close)
    gopp::error handshakeErr;
    gopp::error readErr;
    gopp::error writeErr;
    std::atomic<bool> closed = false;  // Close may be called by several fibers at once
    byte inbuf[16 * 1024 + 512];

    ~impl() {
        if (ssl) SSL_free(ssl);  // frees the BIOs, before ctx
    }

    // Writes the pending output of the write BIO to the connection.
    // writeMu must be held.
    gopp::error flush(net::Conn& conn) {
        std::string out;
        {
            std::lock_guard l(sslMu);
            char buf[16 * 1024];
            for (;;) {
                int n = BIO_read(wbio, buf, sizeof(buf));
                if (n <= 0) break;
                out.append(buf, static_cast<std::size_t>(n));
            }
        }
        if (out.empty()) return nullptr;
        if (writeErr) return writeErr;
        auto [n, err] = io::WriteString(conn, out);
        if (err) writeErr = err;
        return err;
    }

    bool hasOutput() {
        std::lock_guard l(sslMu);
        return BIO_ctrl_pending(wbio) > 0;
    }

    // Reads from the connection into the read BIO. readMu must be held.
    gopp::error fill(net::Conn& conn) {
        auto [n, err] = conn.Read(inbuf);
        if (n > 0) {
            std::lock_guard l(sslMu);
            BIO_write(rbio, inbuf, static_cast<int>(n));
        }
        if (n == 0 && err) return err;
        return nullptr;
    }
};

Conn::Conn(ptr<net::Conn> conn, const Config& config, bool isClient) : conn_(std::move(conn)), impl_(std::make_unique<impl>()) {
    impl_->isClient = isClient;
    if (!config.ctx_) config.ctx_ = std::make_shared<detail::context>();
    impl_->ctx = config.ctx_;
    std::string err;
    SSL_CTX* ctx = config.ctx_->get(config, isClient, err);
    if (!ctx) {
        impl_->setupError = err;
        return;
    }
    impl_->ssl = SSL_new(ctx);
    impl_->hooks.getCertificate = config.GetCertificate;
    impl_->hooks.hasCertificates = !config.Certificates.empty();
    impl_->hooks.verifyPeerCertificate = config.VerifyPeerCertificate;
    impl_->hooks.insecureSkipVerify = config.InsecureSkipVerify;
    impl_->hooks.conn = conn_;
    SSL_set_app_data(impl_->ssl, &impl_->hooks);
    impl_->rbio = BIO_new(BIO_s_mem());
    impl_->wbio = BIO_new(BIO_s_mem());
    BIO_set_mem_eof_return(impl_->rbio, -1);  // empty means "want read", not EOF
    SSL_set_bio(impl_->ssl, impl_->rbio, impl_->wbio);
    if (isClient) {
        SSL_set_connect_state(impl_->ssl);
        // The name to verify: from the config, or the host of the address.
        std::string name(config.ServerName.view());
        if (name.empty()) {
            if (auto ra = conn_->RemoteAddr()) {
                auto [host, port, herr] = net::SplitHostPort(ra->String().view());
                if (!herr) name = std::string(host.view());
            }
        }
        in6_addr a6;
        in_addr a4;
        bool isIp = inet_pton(AF_INET, name.c_str(), &a4) == 1 || inet_pton(AF_INET6, name.c_str(), &a6) == 1;
        if (!name.empty() && !isIp) SSL_set_tlsext_host_name(impl_->ssl, name.c_str());
        if (!config.InsecureSkipVerify && !name.empty()) {
            X509_VERIFY_PARAM* param = SSL_get0_param(impl_->ssl);
            if (isIp) X509_VERIFY_PARAM_set1_ip_asc(param, name.c_str());
            else X509_VERIFY_PARAM_set1_host(param, name.c_str(), 0);
        }
    } else {
        SSL_set_accept_state(impl_->ssl);
    }
}

Conn::~Conn() = default;

gopp::error Conn::Handshake() {
    std::lock_guard hl(impl_->hsMu);
    if (impl_->handshakeDone || impl_->handshakeErr) return impl_->handshakeErr;
    if (!impl_->ssl) {
        impl_->handshakeErr = tlsError(impl_->setupError);
        return impl_->handshakeErr;
    }
    for (;;) {
        int r, e;
        long verify = X509_V_OK;
        {
            std::lock_guard l(impl_->sslMu);
            r = SSL_do_handshake(impl_->ssl);
            e = SSL_get_error(impl_->ssl, r);
            if (r != 1) verify = SSL_get_verify_result(impl_->ssl);
        }
        {
            std::lock_guard wl(impl_->writeMu);
            if (gopp::error err = impl_->flush(*conn_); err && r == 1) {
                impl_->handshakeErr = err;
                return err;
            }
        }
        if (r == 1) {
            impl_->handshakeDone = true;
            return nullptr;
        }
        if (e == SSL_ERROR_WANT_READ) {
            std::lock_guard rl(impl_->readMu);
            if (gopp::error err = impl_->fill(*conn_)) {
                impl_->handshakeErr = err;
                return err;
            }
            continue;
        }
        if (impl_->hooks.err) {
            // A callback's error, as it returned it.
            ERR_clear_error();
            impl_->handshakeErr = impl_->hooks.err;
            return impl_->handshakeErr;
        }
        std::string msg = opensslError();
        if (verify != X509_V_OK) {
            msg = std::string("failed to verify certificate: x509: ") + X509_verify_cert_error_string(verify);
        }
        impl_->handshakeErr = tlsError(msg);
        return impl_->handshakeErr;
    }
}

std::pair<isize, gopp::error> Conn::Read(std::span<byte> p) {
    if (gopp::error err = Handshake()) return {0, err};
    std::lock_guard rl(impl_->readMu);
    if (impl_->readErr) return {0, impl_->readErr};
    if (p.empty()) return {0, nullptr};
    for (;;) {
        std::size_t got = 0;
        int r, e;
        {
            std::lock_guard l(impl_->sslMu);
            r = SSL_read_ex(impl_->ssl, p.data(), p.size(), &got);
            e = r == 1 ? SSL_ERROR_NONE : SSL_get_error(impl_->ssl, r);
        }
        // Reading may produce output, such as a key update.
        if (impl_->hasOutput()) {
            std::lock_guard wl(impl_->writeMu);
            impl_->flush(*conn_);
        }
        if (r == 1) return {static_cast<isize>(got), nullptr};
        if (e == SSL_ERROR_WANT_READ) {
            if (gopp::error err = impl_->fill(*conn_)) {
                // EOF without close_notify is an unexpected EOF in Go, but
                // many servers do it; report EOF like Go's io.ReadAll sees.
                impl_->readErr = err;
                return {0, err};
            }
            continue;
        }
        if (e == SSL_ERROR_ZERO_RETURN) {
            impl_->readErr = io::EOF_;  // close_notify
            return {0, io::EOF_};
        }
        impl_->readErr = tlsError(opensslError());
        return {0, impl_->readErr};
    }
}

std::pair<isize, gopp::error> Conn::Write(std::span<const byte> p) {
    if (gopp::error err = Handshake()) return {0, err};
    std::lock_guard wl(impl_->writeMu);
    if (impl_->writeErr) return {0, impl_->writeErr};
    isize total = 0;
    while (!p.empty()) {
        std::size_t done = 0;
        int r;
        {
            std::lock_guard l(impl_->sslMu);
            r = SSL_write_ex(impl_->ssl, p.data(), p.size(), &done);
        }
        if (r != 1) {
            impl_->writeErr = tlsError(opensslError());
            return {total, impl_->writeErr};
        }
        if (gopp::error err = impl_->flush(*conn_)) return {total, err};
        total += static_cast<isize>(done);
        p = p.subspan(done);
    }
    return {total, nullptr};
}

gopp::error Conn::Close() {
    if (impl_->ssl && impl_->handshakeDone && !impl_->closed) {
        std::lock_guard wl(impl_->writeMu);
        {
            std::lock_guard l(impl_->sslMu);
            SSL_shutdown(impl_->ssl);
            ERR_clear_error();
        }
        // Don't wait for a slow peer when closing.
        conn_->SetWriteDeadline(time::Now().Add(5 * time::Second));
        impl_->flush(*conn_);
    }
    impl_->closed = true;
    return conn_->Close();
}

tls::ConnectionState Conn::ConnectionState() const {
    tls::ConnectionState st;
    if (!impl_->ssl) return st;
    std::lock_guard l(impl_->sslMu);
    st.HandshakeComplete = impl_->handshakeDone;
    if (!st.HandshakeComplete) return st;
    int v = SSL_version(impl_->ssl);
    st.Version = v == TLS1_3_VERSION ? VersionTLS13 : v == TLS1_2_VERSION ? VersionTLS12 : static_cast<uint16>(v);
    const unsigned char* proto = nullptr;
    unsigned int len = 0;
    SSL_get0_alpn_selected(impl_->ssl, &proto, &len);
    if (proto) st.NegotiatedProtocol = string(reinterpret_cast<const char*>(proto), len);
    if (const char* sni = SSL_get_servername(impl_->ssl, TLSEXT_NAMETYPE_host_name)) st.ServerName = string(sni);
    if (const SSL_CIPHER* c = SSL_get_current_cipher(impl_->ssl)) st.CipherSuite = string(SSL_CIPHER_get_name(c));
    return st;
}

ptr<Conn> Server(ptr<net::Conn> conn, const Config& config) { return make_ptr<Conn>(std::move(conn), config, false); }
ptr<Conn> Client(ptr<net::Conn> conn, const Config& config) { return make_ptr<Conn>(std::move(conn), config, true); }

// ---------------------------------------------------------------------------
// Listener and Dial

namespace {

class listener final : public net::Listener {
public:
    listener(ptr<net::Listener> inner, Config config) : inner_(std::move(inner)), config_(std::move(config)) {}
    std::pair<ptr<net::Conn>, gopp::error> Accept() override {
        auto [c, err] = inner_->Accept();
        if (err) return {nullptr, err};
        return {Server(c, config_), nullptr};
    }
    gopp::error Close() override { return inner_->Close(); }
    ptr<net::Addr> Addr() const override { return inner_->Addr(); }

private:
    ptr<net::Listener> inner_;
    Config config_;
};

}  // namespace

ptr<net::Listener> NewListener(ptr<net::Listener> inner, const Config& config) {
    return make_ptr<listener>(std::move(inner), config);
}

std::pair<ptr<net::Listener>, gopp::error> Listen(std::string_view network, std::string_view address, const Config& config) {
    if (config.Certificates.empty() && !config.GetCertificate) {
        return {nullptr, tlsError("neither Certificates, GetCertificate, nor GetConfigForClient set in Config")};
    }
    auto [ln, err] = net::Listen(network, address);
    if (err) return {nullptr, err};
    return {NewListener(ln, config), nullptr};
}

std::pair<ptr<Conn>, gopp::error> Dial(std::string_view network, std::string_view address, const Config& config) {
    auto [raw, err] = net::Dial(network, address);
    if (err) return {nullptr, err};
    Config cfg = config;
    if (cfg.ServerName.empty()) {
        auto [host, port, herr] = net::SplitHostPort(address);
        if (!herr) cfg.ServerName = host;
        cfg.ctx_ = config.ctx_;
    }
    auto c = Client(raw, cfg);
    if (gopp::error herr = c->Handshake()) {
        raw->Close();
        return {nullptr, herr};
    }
    return {c, nullptr};
}

}  // namespace tls

}  // namespace gopp
