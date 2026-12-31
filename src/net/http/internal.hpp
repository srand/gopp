// Internals shared by the net/http sources.
#pragma once

#include <gopp/bufio.hpp>
#include <gopp/net/http.hpp>
#include <gopp/sync.hpp>
#include <mutex>

#include <string_view>

namespace gopp::http::internal {

// RFC 7230 token characters.
bool isTokenChar(unsigned char c) noexcept;
bool validHeaderFieldName(std::string_view s) noexcept;
bool validHeaderFieldValue(std::string_view s) noexcept;
bool validMethod(std::string_view m) noexcept;
// Whether the comma-separated header value v contains token (ignoring case).
bool hasToken(std::string_view v, std::string_view token) noexcept;

// A request-reading failure that the server answers with a status.
struct statusError : errorInterface {
    int code;
    string text;
    statusError(int c, string t) : code(c), text(std::move(t)) {}
    string Error() const override { return text; }
};

extern const gopp::error errHeaderTooLarge;

// Reads a first line and header fields up to the empty line.
gopp::error readHeaderBlock(const ptr<bufio::Reader>& br, int64 maxHeaderBytes, string& firstLine, Header& header);
bool parseHttpVersion(std::string_view v, int& major, int& minor);

// Reads a request from br. Its body reads from br too.
std::pair<ptr<Request>, gopp::error> readRequest(const ptr<bufio::Reader>& br, int64 maxHeaderBytes);

// Logs msg with a timestamp to stderr, like Go's log package.
void logf(std::string_view msg);

// scanETag (fs.cpp): the syntactically valid ETag at the start of s and
// the text after it, or "", "".
std::pair<std::string_view, std::string_view> scanEtag(std::string_view s);

// Path cleaning, after path.Clean, keeping a trailing slash.
string cleanPath(const string& p);

// Appends an RFC 1123 date for now, cached per second.
void appendDate(std::string& out);

// Implemented by ResponseWriters that close the connection after the
// response when a MaxBytesReader hits its limit (Go's requestTooLarger).
struct requestTooLarger {
    virtual void requestTooLarge() = 0;

protected:
    ~requestTooLarger() = default;
};

// What ResponseController asks of the servers' ResponseWriters, beyond
// Flusher and Hijacker (Go checks for these methods by name).
struct responseControl {
    // Flusher::Flush, and the error of writing (Go's FlushError).
    virtual gopp::error flushError() = 0;
    virtual gopp::error setReadDeadline(time::Time t) = 0;
    virtual gopp::error setWriteDeadline(time::Time t) = 0;
    virtual gopp::error enableFullDuplex() = 0;

protected:
    ~responseControl() = default;
};

// Something whose writing half can be shut down (Go checks for a
// CloseWrite method), such as the body of a 101 response.
struct closeWriter {
    virtual gopp::error CloseWrite() = 0;

protected:
    ~closeWriter() = default;
};

// Shuts down the writing half of c: a TCP or Unix connection, or a
// closeWriter; ErrNotSupported for others.
gopp::error closeWrite(object& c);

// The request body as the server provides it.
class bodyReader final : public io::ReadCloser {
public:
    // src reads the body's bytes (limited or dechunked).
    bodyReader(ptr<io::Reader> src, bool limited) : src_(std::move(src)), limited_(limited) {}

    std::pair<isize, gopp::error> Read(std::span<byte> p) override;
    // Discards up to max unread bytes so that the connection can be reused.
    gopp::error Close() override;

    bool sawEof() const noexcept { return sawEof_; }
    bool closed() const noexcept { return closed_; }
    // Bytes left for a Content-Length body; -1 if unknown (chunked).
    int64 unreadSize() const noexcept;
    bool closeFailed() const noexcept { return closeFailed_; }
    // Called once when a read reaches the end (Go's registerOnHitEOF).
    void setOnEOF(std::function<void()> fn) { onEOF_ = std::move(fn); }

private:
    std::function<void()> onEOF_;
    ptr<io::Reader> src_;
    bool limited_;
    bool sawEof_ = false;
    bool closed_ = false;
    bool closeFailed_ = false;
};

// Reads the chunked transfer encoding (after net/http/internal/chunked.Go),
// and the trailer after it into trailer, if not nil (Go's body.readTrailer).
class chunkedReader final : public io::Reader {
public:
    explicit chunkedReader(ptr<bufio::Reader> r, ptr<detail::trailerSink> trailer = nullptr)
        : r_(std::move(r)), trailer_(std::move(trailer)) {}
    std::pair<isize, gopp::error> Read(std::span<byte> p) override;

private:
    gopp::error beginChunk();
    gopp::error readTrailer();
    ptr<bufio::Reader> r_;
    ptr<detail::trailerSink> trailer_;
    uint64 n_ = 0;          // bytes left in the current chunk
    bool checkEnd_ = false;  // expect CRLF after the chunk data
    bool done_ = false;
    gopp::error err_;
};

// Go's fixTrailer: for a chunked message, checks the keys a "Trailer"
// header announces and removes it; an error for a key that can't be a
// trailer (Transfer-Encoding, Trailer, Content-Length).
gopp::error fixTrailer(Header& header, bool chunked);

// The keys of the trailers that h declares ("Trailer" values, canonical),
// without those that can't be trailers.
std::vector<string> declaredTrailers(const Header& h);

// httpguts.ValidTrailerHeader: whether the canonical key may be a
// trailer (not Content-Length, Host, Authorization and the like).
bool validTrailerHeader(std::string_view key) noexcept;

// An empty body (http.NoBody).
ptr<io::ReadCloser> noBody();

// ---------------------------------------------------------------------------
// HTTP/2 (http2_server.cpp, http2_transport.cpp)

// Whether HTTP/2 is offered with ALPN and accepted with prior knowledge.
inline constexpr bool http2Enabled = true;
// Whether the client offers h2 with ALPN.
inline constexpr bool http2ClientEnabled = true;

// The client connection preface.
inline constexpr std::string_view http2Preface = "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n";

struct serverOptions {
    time::Duration ReadTimeout{};
    time::Duration WriteTimeout{};
    time::Duration IdleTimeout{};
    int64 MaxHeaderBytes = 0;
    bool DisableKeepAlives = false;
    bool DisableClientPriority = false;
    std::shared_ptr<detail::serverState> state;
    // Reports whether the connection has open streams, for shutdown().
    std::function<void(bool active)> setActive;
    // Registers a function that starts a graceful shutdown (GOAWAY) when
    // the server shuts down; nullptr unregisters it.
    std::function<void(std::function<void()>)> onShutdown;
};

// An HTTP/2 client connection (http2_transport.cpp): multiplexes the
// requests of a Transport to one host.
struct http2ClientConn : object {
    // Whether a new request can start a stream now.
    virtual bool canTakeNewRequest() = 0;
    // Sends req and waits for the response header. ctx (may be nil) cancels
    // the request. An error that is errHttp2ConnUnusable (errors::Is)
    // means the request wasn't processed and may be retried elsewhere.
    virtual std::pair<ptr<Response>, gopp::error> roundTrip(Request& req, const ptr<context::Context>& ctx) = 0;
    // Whether the connection is gone for good.
    virtual bool closed() = 0;
    // Closes the connection if it has no streams; returns whether it did.
    virtual bool closeIfIdle() = 0;
    virtual void close() = 0;
};

struct http2ClientOptions {
    time::Duration responseHeaderTimeout{};
};

extern const gopp::error errHttp2ConnUnusable;

// Starts HTTP/2 on c (after ALPN h2, or h2c with prior knowledge): writes
// the preface and SETTINGS and starts the read loop.
ptr<http2ClientConn> newHttp2ClientConn(ptr<net::Conn> c, std::optional<tls::ConnectionState> tlsState,
                                             const http2ClientOptions& opts);

// Serves HTTP/2 on c, whose reads go through br.
void serveHttp2(const ptr<net::Conn>& c, const ptr<bufio::Reader>& br, const ptr<Handler>& handler,
                 const serverOptions& opts, std::optional<tls::ConnectionState> tlsState);

// Go's canonicalAddr: the URL's host with its port, or the scheme's
// (http 80, https 443, socks5 1080).
string canonicalAddr(const url::URL& u);

// Go's connectMethod (client.cpp): how a Transport reaches a request's
// target, directly or through a proxy; its key() names the pool of
// connections that can carry the request.
struct connectMethod {
    std::optional<url::URL> proxyURL{};  // none for no proxy
    string targetScheme{};             // "http" or "https"
    // host:port of the target; not part of the key for http requests
    // through an http or https proxy, whose connections carry any host's.
    string targetAddr{};
    bool onlyH1 = false;  // HTTP/2 disabled

    // Go's connectMethodKey.String(): "proxy|scheme[,h1]|addr".
    string key() const;
    // The Proxy-Authorization header for the proxy URL's user info; "" if
    // none.
    string proxyAuth() const;
    // The scheme and host:port of the first hop: the proxy, or the target.
    string scheme() const;
    string addr() const;
    // The host name the target's certificate must match.
    string tlsHost() const;
};

// Go's resetProxyConfig (ResetCachedEnvironment in its tests): makes
// ProxyFromEnvironment read the environment again.
void resetProxyConfig();

}  // namespace gopp::http::internal

namespace gopp::httpproxy {
struct Config;
namespace internal {
// Go's export_test.go ExportUseProxy: whether cfg proxies requests to
// addr (host:port), as its NoProxy has it.
bool useProxy(const Config& cfg, std::string_view addr);
}  // namespace internal
}  // namespace gopp::httpproxy

namespace gopp::http::detail {

// Where the trailers read after a body go: the Trailer of a Request or
// Response, which detaches it when it's destroyed, so that a body that
// outlives its message doesn't use it. (A body holding its message would
// make a cycle.) The lock is for a message destroyed while another fiber
// reads or writes its body.
struct trailerSink final : object {
    explicit trailerSink(Header* d) noexcept : dst_(d) {}

    template <typename M>
    static ptr<trailerSink> of(M& m) {
        if (!m.trailerSink_) m.trailerSink_ = make_ptr<trailerSink>(&m.Trailer);
        return static_pointer_cast<trailerSink>(m.trailerSink_);
    }
    template <typename M>
    static void detach(M& m) noexcept {
        if (!m.trailerSink_) return;
        auto* s = static_cast<trailerSink*>(m.trailerSink_.get());
        std::lock_guard l(s->mu_);
        s->dst_ = nullptr;
    }

    // The message's trailers as they are now; none once it's gone.
    Header get() {
        std::lock_guard l(mu_);
        return dst_ ? *dst_ : Header();
    }

    // Go's mergeSetHeader: each key of t replaces the key's values.
    void set(const Header& t) {
        std::lock_guard l(mu_);
        if (!dst_) return;
        for (auto& e : t) dst_->Del(e.key);
        for (auto& e : t) dst_->AddCanonical(e.key, e.value);
    }

private:
    sync::Mutex mu_;
    Header* dst_;
};

}  // namespace gopp::http::detail
