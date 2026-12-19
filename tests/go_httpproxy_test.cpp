// Ported from golang.org/x/net v0.60.0's http/httpproxy/proxy_test.go,
// with Go's test names and tables. Left out: the IDNA cases of
// proxyForURLTests (go++ has no IDNA: non-ASCII hosts are compared as they
// are) and BenchmarkProxyForURL.
#include "net/http/internal.hpp"

#include <gopp/net/http/httpproxy.hpp>
#include <gopp/net/url.hpp>
#include <gopp/os.hpp>

#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

using namespace gopp;

namespace {

struct proxyForURLTest {
    httpproxy::Config cfg{};
    std::string req{};  // URL to fetch; blank means "http://example.com"
    std::string want{};
    std::string wanterr{};  // "" for nil
};

std::string str(const std::optional<url::URL>& u) { return u ? std::string(u->String().view()) : "<nil>"; }
std::string str(const error& e) { return e ? std::string(e.Error().view()) : ""; }

const std::vector<proxyForURLTest> proxyForURLTests = {
    {.cfg = {.HTTPProxy = "127.0.0.1:8080"}, .want = "http://127.0.0.1:8080"},
    {.cfg = {.HTTPProxy = "cache.corp.example.com:1234"}, .want = "http://cache.corp.example.com:1234"},
    {.cfg = {.HTTPProxy = "cache.corp.example.com"}, .want = "http://cache.corp.example.com"},
    // single label domain is recognized as scheme by url.Parse
    {.cfg = {.HTTPProxy = "localhost"}, .want = "http://localhost"},
    {.cfg = {.HTTPProxy = "https://cache.corp.example.com"}, .want = "https://cache.corp.example.com"},
    {.cfg = {.HTTPProxy = "http://127.0.0.1:8080"}, .want = "http://127.0.0.1:8080"},
    {.cfg = {.HTTPProxy = "https://127.0.0.1:8080"}, .want = "https://127.0.0.1:8080"},
    {.cfg = {.HTTPProxy = "socks5://127.0.0.1"}, .want = "socks5://127.0.0.1"},
    // Preserve unknown schemes.
    {.cfg = {.HTTPProxy = "foo://host"}, .want = "foo://host"},
    // Don't use secure for http
    {.cfg = {.HTTPProxy = "http.proxy.tld", .HTTPSProxy = "secure.proxy.tld"},
     .req = "http://insecure.tld/",
     .want = "http://http.proxy.tld"},
    // Use secure for https.
    {.cfg = {.HTTPProxy = "http.proxy.tld", .HTTPSProxy = "secure.proxy.tld"},
     .req = "https://secure.tld/",
     .want = "http://secure.proxy.tld"},
    {.cfg = {.HTTPProxy = "http.proxy.tld", .HTTPSProxy = "https://secure.proxy.tld"},
     .req = "https://secure.tld/",
     .want = "https://secure.proxy.tld"},
    {.cfg = {.HTTPProxy = "http.proxy.tld"}, .req = "https://secure.tld/", .want = "<nil>"},
    {.cfg = {.HTTPProxy = "http.proxy.tld"}, .req = "ftp://insecure.tld/", .want = "<nil>"},
    // Issue 16405: don't use HTTP_PROXY in a CGI environment,
    // where HTTP_PROXY can be attacker-controlled.
    {.cfg = {.HTTPProxy = "http://10.1.2.3:8080", .CGI = true},
     .want = "<nil>",
     .wanterr = "refusing to use HTTP_PROXY value in CGI environment; see golang.org/s/cgihttpproxy"},
    // HTTPS proxy is still used even in CGI environment.
    // (perhaps dubious but it's the historical behaviour).
    {.cfg = {.HTTPSProxy = "https://secure.proxy.tld", .CGI = true},
     .req = "https://secure.tld/",
     .want = "https://secure.proxy.tld"},
    {.want = "<nil>"},
    {.cfg = {.HTTPProxy = "proxy", .NoProxy = "example.com"}, .req = "http://example.com/", .want = "<nil>"},
    {.cfg = {.HTTPProxy = "proxy", .NoProxy = ".example.com"}, .req = "http://example.com/", .want = "http://proxy"},
    {.cfg = {.HTTPProxy = "proxy", .NoProxy = "ample.com"}, .req = "http://example.com/", .want = "http://proxy"},
    {.cfg = {.HTTPProxy = "proxy", .NoProxy = "example.com"}, .req = "http://foo.example.com/", .want = "<nil>"},
    {.cfg = {.HTTPProxy = "proxy", .NoProxy = ".foo.com"}, .req = "http://example.com/", .want = "http://proxy"},
    {.cfg = {.HTTPProxy = "proxy", .NoProxy = "example.com"},
     .req = "http://[1000::%25.example.com]:123",
     .want = "http://proxy"},
};

void testProxyForURL(const proxyForURLTest& tt) {
    std::string reqURLStr = tt.req.empty() ? "http://example.com" : tt.req;
    auto [reqURL, perr] = url::Parse(reqURLStr);
    ASSERT_FALSE(perr) << "invalid URL " << reqURLStr;
    httpproxy::Config cfg = tt.cfg;
    auto proxyForURL = cfg.ProxyFunc();
    auto [u, err] = proxyForURL(reqURL);
    EXPECT_EQ(str(err), tt.wanterr) << "req=" << reqURLStr;
    EXPECT_EQ(str(u), tt.want) << "req=" << reqURLStr << " http_proxy=" << tt.cfg.HTTPProxy
                               << " https_proxy=" << tt.cfg.HTTPSProxy << " no_proxy=" << tt.cfg.NoProxy;

    // Check that changing the Config doesn't change the results of the
    // function.
    cfg = httpproxy::Config{};
    auto [u2, err2] = proxyForURL(reqURL);
    EXPECT_EQ(str(err2), tt.wanterr) << "(after mutating config) req=" << reqURLStr;
    EXPECT_EQ(str(u2), tt.want) << "(after mutating config) req=" << reqURLStr;
}

// t.Setenv: sets the variables, and restores them at the end.
class envGuard {
public:
    envGuard() {
        for (const char* k : {"HTTP_PROXY", "HTTPS_PROXY", "NO_PROXY", "http_proxy", "https_proxy", "no_proxy",
                              "REQUEST_METHOD"}) {
            saved_.push_back({k, os::LookupEnv(k)});
            os::Unsetenv(k);
        }
    }
    ~envGuard() {
        for (auto& [k, v] : saved_) {
            if (v.second) os::Setenv(k, v.first);
            else os::Unsetenv(k);
        }
    }
    void Setenv(std::string_view k, std::string_view v) { os::Setenv(k, v); }

private:
    std::vector<std::pair<std::string, std::pair<string, bool>>> saved_;
};

bool equal(const httpproxy::Config& a, const httpproxy::Config& b) {
    return a.HTTPProxy == b.HTTPProxy && a.HTTPSProxy == b.HTTPSProxy && a.NoProxy == b.NoProxy && a.CGI == b.CGI;
}

struct useProxyTest {
    std::string host;
    bool match;
};

const std::vector<useProxyTest> UseProxyTests = {
    // Never proxy localhost:
    {"localhost", false},
    {"127.0.0.1", false},
    {"127.0.0.2", false},
    {"[::1]", false},
    {"[::2]", true},  // not a loopback address

    {"192.168.1.1", false},                // matches exact IPv4
    {"192.168.1.2", true},                 // ports do not match
    {"192.168.1.3", false},                // matches exact IPv4:port
    {"192.168.1.4", true},                 // no match
    {"10.0.0.2", false},                   // matches IPv4/CIDR
    {"[2001:db8::52:0:1]", false},         // matches exact IPv6
    {"[2001:db8::52:0:2]", true},          // no match
    {"[2001:db8::52:0:3]", false},         // matches exact [IPv6]:port
    {"[2002:db8:a::123]", false},          // matches IPv6/CIDR
    {"[fe80::424b:c8be:1643:a1b6]", true},  // no match

    {"barbaz.net", true},           // does not match as .barbaz.net
    {"www.barbaz.net", false},      // does match as .barbaz.net
    {"foobar.com", false},          // does match as foobar.com
    {"www.foobar.com", false},      // match because NO_PROXY includes "foobar.com"
    {"foofoobar.com", true},        // not match as a part of foobar.com
    {"baz.com", true},              // not match as a part of barbaz.com
    {"localhost.net", true},        // not match as suffix of address
    {"local.localhost", true},      // not match as prefix as address
    {"barbarbaz.net", true},        // not match, wrong domain
    {"wildcard.io", true},          // does not match as *.wildcard.io
    {"nested.wildcard.io", false},  // match as *.wildcard.io
    {"awildcard.io", true},         // not a match because of '*'
};

const char* noProxy =
    "foobar.com, .barbaz.net, *.wildcard.io, 192.168.1.1, 192.168.1.2:81, 192.168.1.3:80, 10.0.0.0/30, "
    "2001:db8::52:0:1, [2001:db8::52:0:2]:443, [2001:db8::52:0:3]:80, 2002:db8:a::45/64";

}  // namespace

TEST(GoHttpproxy, ProxyForURL) {
    for (auto& tt : proxyForURLTests) testProxyForURL(tt);
}

TEST(GoHttpproxy, FromEnvironment) {
    envGuard t;
    t.Setenv("HTTP_PROXY", "httpproxy");
    t.Setenv("HTTPS_PROXY", "httpsproxy");
    t.Setenv("NO_PROXY", "noproxy");
    t.Setenv("REQUEST_METHOD", "");
    EXPECT_TRUE(equal(httpproxy::FromEnvironment(),
                      {.HTTPProxy = "httpproxy", .HTTPSProxy = "httpsproxy", .NoProxy = "noproxy"}));
}

TEST(GoHttpproxy, FromEnvironmentWithRequestMethod) {
    envGuard t;
    t.Setenv("HTTP_PROXY", "httpproxy");
    t.Setenv("HTTPS_PROXY", "httpsproxy");
    t.Setenv("NO_PROXY", "noproxy");
    t.Setenv("REQUEST_METHOD", "PUT");
    EXPECT_TRUE(equal(httpproxy::FromEnvironment(),
                      {.HTTPProxy = "httpproxy", .HTTPSProxy = "httpsproxy", .NoProxy = "noproxy", .CGI = true}));
}

TEST(GoHttpproxy, FromEnvironmentLowerCase) {
    envGuard t;
    t.Setenv("http_proxy", "httpproxy");
    t.Setenv("https_proxy", "httpsproxy");
    t.Setenv("no_proxy", "noproxy");
    t.Setenv("REQUEST_METHOD", "");
    EXPECT_TRUE(equal(httpproxy::FromEnvironment(),
                      {.HTTPProxy = "httpproxy", .HTTPSProxy = "httpsproxy", .NoProxy = "noproxy"}));
}

TEST(GoHttpproxy, FromEnvironmentUpperAndLowerCase) {
    envGuard t;
    t.Setenv("HTTP_PROXY", "httpproxyupper");
    t.Setenv("HTTPS_PROXY", "httpsproxyupper");
    t.Setenv("NO_PROXY", "noproxyupper");
    t.Setenv("http_proxy", "httpproxylower");
    t.Setenv("https_proxy", "httpsproxylower");
    t.Setenv("no_proxy", "noproxylower");
    t.Setenv("REQUEST_METHOD", "");
    EXPECT_TRUE(equal(httpproxy::FromEnvironment(),
                      {.HTTPProxy = "httpproxylower", .HTTPSProxy = "httpsproxylower", .NoProxy = "noproxylower"}));
}

TEST(GoHttpproxy, UseProxy) {
    httpproxy::Config cfg{.NoProxy = noProxy};
    for (auto& test : UseProxyTests) {
        EXPECT_EQ(httpproxy::internal::useProxy(cfg, test.host + ":80"), test.match) << "useProxy(" << test.host << ")";
    }
}

TEST(GoHttpproxy, InvalidNoProxy) {
    httpproxy::Config cfg{.NoProxy = ":1"};
    EXPECT_TRUE(httpproxy::internal::useProxy(cfg, "example.com:80"));  // should not panic
}

TEST(GoHttpproxy, AllNoProxy) {
    httpproxy::Config cfg{.NoProxy = "*"};
    for (auto& test : UseProxyTests) {
        EXPECT_FALSE(httpproxy::internal::useProxy(cfg, test.host + ":80")) << "useProxy(" << test.host << ")";
    }
}
