// golang.org/x/net/http/httpproxy, ported from x/net v0.60.0's
// http/httpproxy/proxy.go.
#include <gopp/net.hpp>
#include <gopp/net/http/httpproxy.hpp>
#include <gopp/net/netip.hpp>
#include <gopp/os.hpp>
#include <gopp/strings.hpp>

#include "internal.hpp"

#include <memory>
#include <vector>

namespace gopp::httpproxy {

namespace {

// Go's matcher and its kinds (allMatch, cidrMatch, ipMatch, domainMatch).
struct matcher {
    enum kind { all, cidr, ip, domain } k;
    ptr<net::IPNet> network{};  // cidr
    net::IP addr{};             // ip
    string host{};              // domain: with a leading '.'
    string port{};              // ip, domain: "" for any
    bool matchHost = false;   // domain: also the host itself

    bool match(std::string_view h, std::string_view p, const net::IP& reqIP) const {
        switch (k) {
        case all: return true;
        case cidr: return network->Contains(reqIP);
        case ip: return addr.Equal(reqIP) && (port.empty() || port == p);
        case domain:
            if (!reqIP.empty()) return false;
            if (h.ends_with(host.view()) || (matchHost && h == host.view().substr(1))) return port.empty() || port == p;
            return false;
        }
        return false;
    }
};

// Go's config: the parsed Config.
struct config {
    Config cfg;
    std::optional<url::URL> httpsProxy;
    std::optional<url::URL> httpProxy;
    std::vector<matcher> ipMatchers;
    std::vector<matcher> domainMatchers;

    void init();
    bool useProxy(std::string_view addr) const;
    std::pair<std::optional<url::URL>, error> proxyForURL(const url::URL& reqURL) const;
};

string getEnvAny(std::string_view a, std::string_view b) {
    if (string v = os::Getenv(a); !v.empty()) return v;
    return os::Getenv(b);
}

std::pair<std::optional<url::URL>, error> parseProxy(std::string_view proxy) {
    if (proxy.empty()) return {std::nullopt, nullptr};
    auto [u, err] = url::Parse(proxy);
    if (err || u.Scheme.empty() || u.Host.empty()) {
        // A bogus proxy: try it with "http://" in front, and complain about
        // the original if that doesn't parse either.
        if (auto [u2, err2] = url::Parse("http://" + string(proxy)); !err2) return {u2, nullptr};
    }
    if (err) return {std::nullopt, errors::New("invalid proxy address " + strconv::Quote(proxy) + ": " + err.Error())};
    return {u, nullptr};
}

// Go's canonicalAddr: the URL's host with a port, always.
string canonicalAddr(const url::URL& u) {
    string port = u.Port();
    if (port.empty()) {
        if (u.Scheme == "http") port = string::fromStatic("80");
        else if (u.Scheme == "https") port = string::fromStatic("443");
        else if (u.Scheme == "socks5") port = string::fromStatic("1080");
    }
    return net::JoinHostPort(u.Hostname(), port);
}

void config::init() {
    if (auto [p, err] = parseProxy(cfg.HTTPProxy); !err) httpProxy = p;
    if (auto [p, err] = parseProxy(cfg.HTTPSProxy); !err) httpsProxy = p;

    for (string entry : strings::Split(cfg.NoProxy, ",")) {
        string p = strings::ToLower(strings::TrimSpace(entry));
        if (p.empty()) continue;
        if (p == "*") {
            ipMatchers = {matcher{.k = matcher::all}};
            domainMatchers = {matcher{.k = matcher::all}};
            return;
        }
        // IPv4/CIDR, IPv6/CIDR
        if (auto [_, pnet, err] = net::ParseCIDR(p); !err) {
            ipMatchers.push_back(matcher{.k = matcher::cidr, .network = pnet});
            continue;
        }
        // IPv4:port, [IPv6]:port
        string phost, pport;
        if (auto [h, port, err] = net::SplitHostPort(p); !err) {
            if (h.empty()) continue;  // no host part: malformed
            phost = h;
            pport = port;
            if (phost.starts_with("[") && phost.ends_with("]")) phost = phost.slice(1, phost.size() - 1);
        } else {
            phost = p;
        }
        // IPv4, IPv6
        if (net::IP pip = net::ParseIP(phost); !pip.empty()) {
            ipMatchers.push_back(matcher{.k = matcher::ip, .addr = pip, .port = pport});
            continue;
        }
        if (phost.empty()) continue;
        // domain.com or domain.com:80 (foo.com matches bar.foo.com);
        // .domain.com or .domain.com:port; *.domain.com or *.domain.com:port
        if (phost.starts_with("*.")) phost = phost.slice(1);
        bool matchHost = false;
        if (phost[0] != '.') {
            matchHost = true;
            phost = "." + phost;
        }
        domainMatchers.push_back(matcher{.k = matcher::domain, .host = phost, .port = pport, .matchHost = matchHost});
    }
}

// Go's useProxy: whether NO_PROXY lets requests to addr (host:port) go
// through the proxy.
bool config::useProxy(std::string_view addr) const {
    if (addr.empty()) return true;
    auto [host, port, err] = net::SplitHostPort(addr);
    if (err) return false;
    if (host == "localhost") return false;
    net::IP ip;
    if (auto [nip, perr] = netip::ParseAddr(host); !perr) {
        ip = net::IP(nip.AsSlice());
        if (ip.IsLoopback()) return false;
    }
    string h = strings::ToLower(strings::TrimSpace(host));
    if (!ip.empty()) {
        for (auto& m : ipMatchers) {
            if (m.match(h, port, ip)) return false;
        }
    }
    for (auto& m : domainMatchers) {
        if (m.match(h, port, ip)) return false;
    }
    return true;
}

std::pair<std::optional<url::URL>, error> config::proxyForURL(const url::URL& reqURL) const {
    const std::optional<url::URL>* proxy = nullptr;
    if (reqURL.Scheme == "https") {
        proxy = &httpsProxy;
    } else if (reqURL.Scheme == "http") {
        proxy = &httpProxy;
        if (*proxy && cfg.CGI) {
            return {std::nullopt,
                    errors::New("refusing to use HTTP_PROXY value in CGI environment; see golang.org/s/cgihttpproxy")};
        }
    }
    if (!proxy || !*proxy) return {std::nullopt, nullptr};
    if (!useProxy(canonicalAddr(reqURL))) return {std::nullopt, nullptr};
    return {**proxy, nullptr};
}

}  // namespace

std::function<std::pair<std::optional<url::URL>, error>(const url::URL&)> Config::ProxyFunc() const {
    auto c = std::make_shared<config>();
    c->cfg = *this;
    c->init();
    return [c](const url::URL& u) { return c->proxyForURL(u); };
}

namespace internal {

bool useProxy(const Config& cfg, std::string_view addr) {
    config c;
    c.cfg = cfg;
    c.init();
    return c.useProxy(addr);
}

}  // namespace internal

Config FromEnvironment() {
    return Config{
        .HTTPProxy = getEnvAny("http_proxy", "HTTP_PROXY"),
        .HTTPSProxy = getEnvAny("https_proxy", "HTTPS_PROXY"),
        .NoProxy = getEnvAny("no_proxy", "NO_PROXY"),
        .CGI = !os::Getenv("REQUEST_METHOD").empty(),
    };
}

}  // namespace gopp::httpproxy
