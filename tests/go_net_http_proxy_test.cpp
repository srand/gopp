// Ported from Go 1.27.3's net/http: proxy_test.go (TestCacheKeys,
// TestProxyAuthKeys) and the proxy tests of transport_test.go, with Go's
// test names and tables; and the userinfo cases of net/url's url_test.go.
//
// Adapted: TestTransportProxyHTTPSConnectLeak cancels the CONNECT with the
// request's deadline (go++ has no testHookProxyConnectTimeout);
// TestTransportDialPreservesNetOpProxyError dials a closed port (go++'s
// Transport has no Dial hook), so the wrapped error is the dial's own;
// TestProxyWithInfiniteHeader runs into the 10 MiB header limit (go++ has
// no MaxResponseHeaderBytes). Left out: TestSOCKS5Proxy (go++ has no
// SOCKS5), TestOnProxyConnectResponse and TestTransportProxyGetConnectHeader
// (no OnProxyConnectResponse or GetProxyConnectHeader).
#include "net/http/internal.hpp"

#include <gopp/bufio.hpp>
#include <gopp/chan.hpp>
#include <gopp/context.hpp>
#include <gopp/encoding/base64.hpp>
#include <gopp/io.hpp>
#include <gopp/net.hpp>
#include <gopp/net/http.hpp>
#include <gopp/net/http/httptest.hpp>
#include <gopp/net/url.hpp>
#include <gopp/os.hpp>
#include <gopp/strings.hpp>
#include <gopp/time.hpp>

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

using namespace gopp;

namespace {

std::string str(const string& s) { return std::string(s.view()); }
std::string str(const std::optional<url::URL>& u) { return u ? str(u->String()) : "<nil>"; }
std::string str(const error& e) { return e ? str(e.Error()) : "<nil>"; }

url::URL mustParse(std::string_view s) {
    auto [u, err] = url::Parse(s);
    EXPECT_FALSE(err) << err;
    return u;
}

ptr<http::Transport> transportOf(http::Client& c) {
    auto t = dynamic_pointer_cast<http::Transport>(c.Transport);
    EXPECT_TRUE(t);
    return t;
}

// t.Setenv for the proxy variables: cleared now, restored at the end, and
// ProxyFromEnvironment's cache reset (Go's ResetProxyEnv).
class proxyEnv {
public:
    proxyEnv() {
        for (const char* k : {"HTTP_PROXY", "http_proxy", "HTTPS_PROXY", "https_proxy", "NO_PROXY", "no_proxy",
                              "REQUEST_METHOD"}) {
            saved_.push_back({k, os::LookupEnv(k)});
            os::Unsetenv(k);
        }
        http::internal::resetProxyConfig();
    }
    ~proxyEnv() {
        for (auto& [k, v] : saved_) {
            if (v.second) os::Setenv(k, v.first);
            else os::Unsetenv(k);
        }
        http::internal::resetProxyConfig();
    }

private:
    std::vector<std::pair<std::string, std::pair<string, bool>>> saved_;
};

}  // namespace

// ---------------------------------------------------------------------------
// net/url: userinfo (url_test.go)

TEST(GoNetUrl, ParseUserinfo) {
    struct test {
        std::string in;
        std::string user;
        std::optional<std::string> password;
        std::string host;
        std::string path;
        std::string out;  // String(); "" means in
    };
    const std::vector<test> tests = {
        {"http://user:password@google.com", "user", "password", "google.com", "", ""},
        {"http://j@ne:password@google.com", "j@ne", "password", "google.com", "", "http://j%40ne:password@google.com"},
        {"http://jane:p@ssword@google.com", "jane", "p@ssword", "google.com", "", "http://jane:p%40ssword@google.com"},
        {"http://j@ne:password@google.com/p@th?q=@go", "j@ne", "password", "google.com", "/p@th",
         "http://j%40ne:password@google.com/p@th?q=@go"},
        {"http://%3Fam:pa%3Fsword@google.com:80", "?am", "pa?sword", "google.com:80", "", ""},
        {"http://user@host/", "user", std::nullopt, "host", "/", ""},
        {"http://:@host/", "", "", "host", "/", ""},
    };
    for (auto& tt : tests) {
        auto [u, err] = url::Parse(tt.in);
        ASSERT_FALSE(err) << tt.in << ": " << err;
        ASSERT_TRUE(u.User) << tt.in;
        EXPECT_EQ(str(u.User->Username()), tt.user) << tt.in;
        auto [pw, set] = u.User->Password();
        EXPECT_EQ(set, tt.password.has_value()) << tt.in;
        if (tt.password) {
            EXPECT_EQ(str(pw), *tt.password) << tt.in;
        }
        EXPECT_EQ(str(u.Host), tt.host) << tt.in;
        EXPECT_EQ(str(u.Path), tt.path) << tt.in;
        EXPECT_EQ(str(u.String()), tt.out.empty() ? tt.in : tt.out) << tt.in;
    }
}

TEST(GoNetUrl, ParseInvalidUserinfo) {
    for (std::string_view in : {"mailto://{}@example.com", "http://us er@host/", "http://a\"b@host/"}) {
        auto [u, err] = url::Parse(in);
        ASSERT_TRUE(err) << in;
        EXPECT_NE(str(err).find("net/url: invalid userinfo"), std::string::npos) << err;
    }
}

TEST(GoNetUrl, UserinfoString) {
    url::URL u = mustParse("http://example.com/");
    u.User = url::UserPassword("u", "@/?!");
    EXPECT_EQ(str(u.String()), "http://u:%40%2F%3F%21@example.com/");
    auto [back, err] = url::Parse(u.String());
    ASSERT_FALSE(err) << err;
    EXPECT_EQ(str(back.User->Password().first), "@/?!");
    u.User = url::User("just");
    EXPECT_EQ(str(u.String()), "http://just@example.com/");
}

TEST(GoNetUrl, Redacted) {
    struct test {
        std::string in, want;
    };
    for (auto& tt : std::vector<test>{
             {"http://user:password@example.com", "http://user:xxxxx@example.com"},
             {"http://user@example.com", "http://user@example.com"},
             {"http://example.com", "http://example.com"},
         }) {
        EXPECT_EQ(str(mustParse(tt.in).Redacted()), tt.want);
    }
}

// ---------------------------------------------------------------------------
// proxy_test.go

TEST(GoNetHttpProxy, CacheKeys) {
    struct test {
        std::string proxy, scheme, addr, key;
    };
    const std::vector<test> cacheKeysTests = {
        {"", "http", "foo.com", "|http|foo.com"},
        {"", "https", "foo.com", "|https|foo.com"},
        {"http://foo.com", "http", "foo.com", "http://foo.com|http|"},
        {"http://foo.com", "https", "foo.com", "http://foo.com|https|foo.com"},
    };
    for (auto& tt : cacheKeysTests) {
        http::internal::connectMethod cm;
        cm.targetScheme = string(tt.scheme);
        cm.targetAddr = string(tt.addr);
        if (!tt.proxy.empty()) cm.proxyURL = mustParse(tt.proxy);
        EXPECT_EQ(str(cm.key()), tt.key) << tt.proxy << " " << tt.scheme << " " << tt.addr;
    }
}

TEST(GoNetHttpProxy, ProxyAuthKeys) {
    struct test {
        std::string proxy, key;
    };
    const std::vector<test> proxyAuthTests = {
        {"", ""},
        {"http://bar.com", ""},
        {"http://foo@bar.com", "Basic Zm9vOg=="},
        {"http://foo:bar@bar.com", "Basic Zm9vOmJhcg=="},
    };
    for (auto& tt : proxyAuthTests) {
        http::internal::connectMethod cm;
        if (!tt.proxy.empty()) cm.proxyURL = mustParse(tt.proxy);
        EXPECT_EQ(str(cm.proxyAuth()), tt.key) << tt.proxy;
    }
}

// ---------------------------------------------------------------------------
// transport_test.go: ProxyFromEnvironment

namespace {

struct proxyFromEnvTest {
    std::string req{};  // URL to fetch; blank means "http://example.com"
    std::string env{};       // HTTP_PROXY
    std::string httpsenv{};  // HTTPS_PROXY
    std::string noenv{};     // NO_PROXY
    std::string reqmeth{};   // REQUEST_METHOD
    std::string want{};
    std::string wanterr{};
};

const std::vector<proxyFromEnvTest> proxyFromEnvTests = {
    {.env = "127.0.0.1:8080", .want = "http://127.0.0.1:8080"},
    {.env = "cache.corp.example.com:1234", .want = "http://cache.corp.example.com:1234"},
    {.env = "cache.corp.example.com", .want = "http://cache.corp.example.com"},
    {.env = "https://cache.corp.example.com", .want = "https://cache.corp.example.com"},
    {.env = "http://127.0.0.1:8080", .want = "http://127.0.0.1:8080"},
    {.env = "https://127.0.0.1:8080", .want = "https://127.0.0.1:8080"},
    {.env = "socks5://127.0.0.1", .want = "socks5://127.0.0.1"},
    {.env = "socks5h://127.0.0.1", .want = "socks5h://127.0.0.1"},

    // Don't use secure for http
    {.req = "http://insecure.tld/", .env = "http.proxy.tld", .httpsenv = "secure.proxy.tld", .want = "http://http.proxy.tld"},
    // Use secure for https.
    {.req = "https://secure.tld/", .env = "http.proxy.tld", .httpsenv = "secure.proxy.tld", .want = "http://secure.proxy.tld"},
    {.req = "https://secure.tld/", .env = "http.proxy.tld", .httpsenv = "https://secure.proxy.tld", .want = "https://secure.proxy.tld"},

    // Issue 16405: don't use HTTP_PROXY in a CGI environment,
    // where HTTP_PROXY can be attacker-controlled.
    {.env = "http://10.1.2.3:8080",
     .reqmeth = "POST",
     .want = "<nil>",
     .wanterr = "refusing to use HTTP_PROXY value in CGI environment; see golang.org/s/cgihttpproxy"},

    {.want = "<nil>"},

    {.req = "http://example.com/", .env = "proxy", .noenv = "example.com", .want = "<nil>"},
    {.req = "http://example.com/", .env = "proxy", .noenv = ".example.com", .want = "http://proxy"},
    {.req = "http://example.com/", .env = "proxy", .noenv = "ample.com", .want = "http://proxy"},
    {.req = "http://foo.example.com/", .env = "proxy", .noenv = "example.com", .want = "<nil>"},
    {.req = "http://example.com/", .env = "proxy", .noenv = ".foo.com", .want = "http://proxy"},
};

void testProxyFromEnvironment(bool lower) {
    proxyEnv env;
    for (auto& tt : proxyFromEnvTests) {
        auto [req, rerr] = http::NewRequest("GET", tt.req.empty() ? "http://example.com" : tt.req);
        ASSERT_FALSE(rerr) << rerr;
        os::Setenv(lower ? "http_proxy" : "HTTP_PROXY", tt.env);
        os::Setenv(lower ? "https_proxy" : "HTTPS_PROXY", tt.httpsenv);
        os::Setenv(lower ? "no_proxy" : "NO_PROXY", tt.noenv);
        os::Setenv("REQUEST_METHOD", tt.reqmeth);
        http::internal::resetProxyConfig();
        auto [u, err] = http::ProxyFromEnvironment(*req);
        std::string what = "env=" + tt.env + " httpsenv=" + tt.httpsenv + " noenv=" + tt.noenv + " req=" + tt.req;
        EXPECT_EQ(str(err), tt.wanterr.empty() ? "<nil>" : tt.wanterr) << what;
        EXPECT_EQ(str(u), tt.want) << what;
    }
}

}  // namespace

TEST(GoNetHttpProxy, ProxyFromEnvironment) { testProxyFromEnvironment(false); }

TEST(GoNetHttpProxy, ProxyFromEnvironmentLowerCase) { testProxyFromEnvironment(true); }

// go++: DefaultTransport's Proxy is ProxyFromEnvironment, as in Go.
TEST(GoNetHttpProxy, DefaultTransportUsesProxyFromEnvironment) {
    proxyEnv env;
    ASSERT_TRUE(http::DefaultTransport()->Proxy);
    os::Setenv("HTTPS_PROXY", "http://proxy.example:3128");
    http::internal::resetProxyConfig();
    auto [req, _] = http::NewRequest("GET", "https://golang.example/");
    auto [u, err] = http::DefaultTransport()->Proxy(*req);
    EXPECT_FALSE(err) << err;
    EXPECT_EQ(str(u), "http://proxy.example:3128");
}

TEST(GoNetHttpProxy, RoundTripReturnsProxyError) {
    auto tr = make_ptr<http::Transport>();
    tr->Proxy = [](http::Request&) -> std::pair<std::optional<url::URL>, error> {
        return {std::nullopt, errors::New("errorMessage")};
    };
    auto [req, _] = http::NewRequest("GET", "http://example.com");
    auto [resp, err] = tr->RoundTrip(*req);
    EXPECT_TRUE(err) << "Expected proxy error to be returned by RoundTrip";
}

// ---------------------------------------------------------------------------
// transport_test.go: through a proxy

namespace {

enum class mode { http1, https1 };

ptr<httptest::Server> newServer(mode m, http::handlerFn f) {
    auto h = make_ptr<http::HandlerFunc>(std::move(f));
    if (m == mode::http1) return httptest::NewServer(std::move(h));
    http::Protocols p;
    p.SetHTTP1(true);
    return httptest::NewTLSServer(std::move(h), p);
}

// Go's CONNECT proxy of TestTransportProxy: hijacks the connection and
// copies both ways between it and the target.
void serveConnect(http::ResponseWriter& w, http::Request& r) {
    auto [clientConn, brw, err] = dynamic_cast<http::Hijacker&>(w).Hijack();
    if (err) {
        ADD_FAILURE() << "hijacking failed: " << err;
        return;
    }
    auto [targetConn, derr] = net::Dial("tcp", r.URL.Host);
    if (derr) {
        ADD_FAILURE() << "net.Dial(" << r.URL.Host << ") failed: " << derr;
        clientConn->Close();
        return;
    }
    if (auto [n, werr] = io::WriteString(*clientConn, "HTTP/1.1 200 OK\r\n\r\n"); werr) {
        ADD_FAILURE() << "Writing 200 OK failed: " << werr;
        return;
    }
    go([targetConn, clientConn] {
        io::Copy(*targetConn, *clientConn);
        targetConn->Close();
    });
    go([targetConn, clientConn] {
        io::Copy(*clientConn, *targetConn);
        targetConn->Close();
        clientConn->Close();
    });
}

}  // namespace

TEST(GoNetHttpProxy, TransportProxy) {
    struct testCase {
        mode siteMode, proxyMode;
    };
    for (auto [siteMode, proxyMode] : std::vector<testCase>{{mode::http1, mode::http1},
                                                           {mode::http1, mode::https1},
                                                           {mode::https1, mode::http1},
                                                           {mode::https1, mode::https1}}) {
        SCOPED_TRACE(std::string("site=") + (siteMode == mode::http1 ? "h1" : "https1") +
                     "/proxy=" + (proxyMode == mode::http1 ? "h1" : "https1"));
        auto siteCh = make_chan<ptr<http::Request>>(1);
        auto proxyCh = make_chan<ptr<http::Request>>(1);
        auto ts = newServer(siteMode, [siteCh](http::ResponseWriter&, http::Request& r) {
            auto c = make_ptr<http::Request>();
            c->Method = r.Method;
            c->URL = r.URL;
            siteCh.send(c);
        });
        auto proxy = newServer(proxyMode, [proxyCh](http::ResponseWriter& w, http::Request& r) {
            auto c = make_ptr<http::Request>();
            c->Method = r.Method;
            c->URL = r.URL;
            proxyCh.send(c);
            // Implement an entire CONNECT proxy
            if (r.Method == "CONNECT") serveConnect(w, r);
        });

        url::URL pu = mustParse(proxy->URL);
        // If only one server is HTTPS, the client must be that server's, to
        // trust its test certificate.
        http::Client& c = siteMode == mode::https1 ? ts->Client() : proxy->Client();
        transportOf(c)->Proxy = http::ProxyURL(pu);
        auto [res, err] = c.Head(ts->URL);
        EXPECT_FALSE(err) << err;
        if (res) res->Body->Close();
        auto [got, ok] = proxyCh.recv2();
        ASSERT_TRUE(ok);
        transportOf(c)->CloseIdleConnections();
        if (siteMode == mode::https1) {
            // First message should be a CONNECT, asking for a socket to the real server,
            EXPECT_EQ(str(got->Method), "CONNECT") << "Wrong method for secure proxying";
            EXPECT_EQ(str(got->URL.Host), str(mustParse(ts->URL).Host)) << "CONNECT host";
            // The next message on the channel should be from the site's server.
            auto [next, ok2] = siteCh.recv2();
            ASSERT_TRUE(ok2);
            EXPECT_EQ(str(next->Method), "HEAD") << "Wrong method at destination";
            EXPECT_EQ(str(next->URL.String()), "/") << "Wrong URL at destination";
        } else {
            EXPECT_EQ(str(got->Method), "HEAD") << "Wrong method for destination";
            EXPECT_EQ(str(got->URL.String()), str(ts->URL) + "/");
        }
        ts->Close();
        proxy->Close();
    }
}

// Issue 74633: a client doesn't read forever from a proxy that writes an
// endless header instead of its 200 OK.
TEST(GoNetHttpProxy, ProxyWithInfiniteHeader) {
    auto [ln, lerr] = net::Listen("tcp", "127.0.0.1:0");
    ASSERT_FALSE(lerr) << lerr;
    auto cancelc = make_chan<bool>();
    auto done = make_chan<bool>(1);
    // Simulate a malicious / misbehaving proxy that writes an unlimited
    // number of bytes rather than responding with 200 OK.
    go([ln, cancelc, done] {
        auto [c, err] = ln->Accept();
        if (err) {
            ADD_FAILURE() << "Accept: " << err;
            done.send(true);
            return;
        }
        auto br = make_ptr<bufio::Reader>(c);
        auto [cr, rerr] = http::internal::readRequest(br, 1 << 20);
        if (rerr || cr->Method != "CONNECT") {
            ADD_FAILURE() << "proxy server failed to read CONNECT request: " << rerr;
        } else {
            std::string chunk(4096, 'x');
            for (;;) {
                bool stop = false;
                select(recv(cancelc, [&](bool) { stop = true; }), defaultCase([] {}));
                if (stop) break;
                if (auto [n, werr] = io::WriteString(*c, chunk); werr) break;
            }
        }
        c->Close();
        done.send(true);
    });
    http::Client c;
    auto tr = make_ptr<http::Transport>();
    string proxyURL = "http://" + ln->Addr()->String();
    tr->Proxy = [proxyURL](http::Request&) -> std::pair<std::optional<url::URL>, error> {
        auto [u, err] = url::Parse(proxyURL);
        return {u, err};
    };
    c.Transport = tr;
    auto [req, _] = http::NewRequest("GET", "https://golang.fake.tld/");
    auto [res, err] = c.Do(req);
    EXPECT_TRUE(err) << "unexpected Get success";
    cancelc.close();
    done.recv();
    ln->Close();
}

// Issue 28012: a CONNECT that gets no answer is given up with the request,
// and its connection closed. (Go cancels it with testHookProxyConnectTimeout;
// here the request's deadline does.)
TEST(GoNetHttpProxy, TransportProxyHTTPSConnectLeak) {
    auto [ln, lerr] = net::Listen("tcp", "127.0.0.1:0");
    ASSERT_FALSE(lerr) << lerr;
    auto listenerDone = make_chan<bool>(1);
    go([ln, listenerDone] {
        auto [c, err] = ln->Accept();
        if (err) {
            ADD_FAILURE() << "Accept: " << err;
            listenerDone.send(true);
            return;
        }
        // Read the CONNECT request
        auto br = make_ptr<bufio::Reader>(c);
        auto [cr, rerr] = http::internal::readRequest(br, 1 << 20);
        if (rerr) {
            ADD_FAILURE() << "proxy server failed to read CONNECT request";
        } else if (cr->Method != "CONNECT") {
            ADD_FAILURE() << "unexpected method " << cr->Method;
        } else {
            // Now hang and never write a response; the client gives up and
            // closes the connection.
            byte buf[1];
            auto [n, err2] = br->Read(buf);
            EXPECT_EQ(err2, io::EOF_) << "proxy server Read err = " << err2 << "; want EOF";
        }
        c->Close();
        listenerDone.send(true);
    });

    http::Client c;
    auto tr = make_ptr<http::Transport>();
    string proxyURL = "http://" + ln->Addr()->String();
    tr->Proxy = [proxyURL](http::Request&) -> std::pair<std::optional<url::URL>, error> {
        auto [u, err] = url::Parse(proxyURL);
        return {u, err};
    };
    c.Transport = tr;
    auto [ctx, cancel] = context::WithTimeout(context::Background(), 300 * time::Millisecond);
    auto [req, _] = http::NewRequestWithContext(ctx, "GET", "https://golang.fake.tld/");
    auto [res, err] = c.Do(req);
    EXPECT_TRUE(err) << "unexpected Get success";
    cancel();
    listenerDone.recv();
    ln->Close();
}

// Issue 16997: test transport dial preserves typed errors
TEST(GoNetHttpProxy, TransportDialPreservesNetOpProxyError) {
    // A port nobody listens on.
    auto [ln, lerr] = net::Listen("tcp", "127.0.0.1:0");
    ASSERT_FALSE(lerr) << lerr;
    string addr = ln->Addr()->String();
    ln->Close();

    auto tr = make_ptr<http::Transport>();
    tr->Proxy = [addr](http::Request&) -> std::pair<std::optional<url::URL>, error> {
        auto [u, err] = url::Parse("http://" + addr + "/");
        return {u, err};
    };
    http::Client c;
    c.Transport = tr;
    auto [req, _] = http::NewRequest("GET", "http://fake.tld");
    auto [res, err] = c.Do(req);
    ASSERT_TRUE(err) << "wanted a non-nil error";
    auto* uerr = dynamic_cast<const url::Error*>(err.get());
    ASSERT_TRUE(uerr) << "got " << err << ", want *url.Error";
    auto* oe = dynamic_cast<const net::OpError*>(uerr->Err.get());
    ASSERT_TRUE(oe) << "url.Error.Err = " << uerr->Err << "; want *net.OpError";
    EXPECT_EQ(str(oe->Op), "proxyconnect");
    EXPECT_EQ(str(oe->Net), "tcp");
    // The original error, unwrapped: the dial's.
    auto* dialErr = dynamic_cast<const net::OpError*>(oe->Err.get());
    ASSERT_TRUE(dialErr) << oe->Err;
    EXPECT_EQ(str(dialErr->Op), "dial");
}

// Issue 36431: calls to RoundTrip should not mutate t.ProxyConnectHeader.
TEST(GoNetHttpProxy, TransportProxyDialDoesNotMutateProxyConnectHeader) {
    for (mode m : {mode::http1, mode::https1}) {
        auto proxy = newServer(m, [](http::ResponseWriter& w, http::Request&) { w.WriteHeader(404); });
        http::Client& c = proxy->Client();
        auto tr = transportOf(c);
        string proxyURL = proxy->URL;
        tr->Proxy = [proxyURL](http::Request&) -> std::pair<std::optional<url::URL>, error> {
            auto [u, _] = url::Parse(proxyURL);
            u.User = url::UserPassword("aladdin", "opensesame");
            return {u, nullptr};
        };
        http::Header h;
        h.Set("X-Keep", "1");
        tr->ProxyConnectHeader = h;

        auto [req, _] = http::NewRequest("GET", "https://golang.fake.tld/");
        auto [res, err] = c.Do(req);
        EXPECT_TRUE(err) << "unexpected Get success";
        EXPECT_FALSE(tr->ProxyConnectHeader.Has("Proxy-Authorization"));
        EXPECT_EQ(str(tr->ProxyConnectHeader.Get("X-Keep")), "1");
        proxy->Close();
    }
}

TEST(GoNetHttpProxy, TransportProxyConnectHeader) {
    auto reqc = make_chan<ptr<http::Request>>(1);
    auto ts = newServer(mode::http1, [reqc](http::ResponseWriter& w, http::Request& r) {
        EXPECT_EQ(str(r.Method), "CONNECT") << "method";
        auto cr = make_ptr<http::Request>();
        cr->Header = r.Header;
        reqc.send(cr);
        auto [c, _, err] = dynamic_cast<http::Hijacker&>(w).Hijack();
        if (err) {
            ADD_FAILURE() << "Hijack: " << err;
            return;
        }
        c->Close();
    });

    http::Client& c = ts->Client();
    string tsURL = ts->URL;
    transportOf(c)->Proxy = [tsURL](http::Request&) -> std::pair<std::optional<url::URL>, error> {
        auto [u, err] = url::Parse(tsURL);
        return {u, err};
    };
    http::Header h;
    h.Set("User-Agent", "foo");
    h.Set("Other", "bar");
    transportOf(c)->ProxyConnectHeader = h;

    auto [res, err] = c.Get("https://dummy.tld/");  // https to force a CONNECT
    EXPECT_TRUE(err) << "unexpected success";
    if (res) res->Body->Close();

    auto [r, ok] = reqc.recv2();
    ASSERT_TRUE(ok);
    EXPECT_EQ(str(r->Header.Get("User-Agent")), "foo") << "CONNECT request User-Agent";
    EXPECT_EQ(str(r->Header.Get("Other")), "bar") << "CONNECT request Other";
    ts->Close();
}

TEST(GoNetHttpProxy, ProxyAuthHeader) {
    const std::string username = "u";
    const std::string password = "@/?!";
    auto ts = newServer(mode::http1, [&](http::ResponseWriter&, http::Request& req) {
        // Request.BasicAuth, of the Proxy-Authorization header.
        std::string pa = str(req.Header.Get("Proxy-Authorization"));
        ASSERT_TRUE(pa.starts_with("Basic ")) << pa;
        auto [raw, derr] = base64::StdEncoding.DecodeString(pa.substr(6));
        ASSERT_FALSE(derr) << derr;
        std::string cs(reinterpret_cast<const char*>(raw.data()), raw.size());
        auto colon = cs.find(':');
        ASSERT_NE(colon, std::string::npos);
        EXPECT_EQ(cs.substr(0, colon), username);
        EXPECT_EQ(cs.substr(colon + 1), password);
    });
    url::URL u = mustParse(ts->URL);
    u.User = url::UserPassword(string(username), string(password));
    http::Client& c = ts->Client();
    transportOf(c)->Proxy = http::ProxyURL(u);
    auto [resp, err] = c.Get("http://_/");
    ASSERT_FALSE(err) << err;
    resp->Body->Close();
    ts->Close();
}

// go++: a SOCKS5 proxy is refused, as go++ doesn't speak SOCKS5.
TEST(GoNetHttpProxy, SOCKS5ProxyUnsupported) {
    auto tr = make_ptr<http::Transport>();
    tr->Proxy = http::ProxyURL(mustParse("socks5://127.0.0.1:1080"));
    auto [req, _] = http::NewRequest("GET", "http://example.com/");
    auto [resp, err] = tr->RoundTrip(*req);
    ASSERT_TRUE(err);
    EXPECT_EQ(str(err), "net/http: SOCKS5 proxies are not supported");
}
