// The golang.org/x/net/http/httpproxy package (which Go's standard library
// vendors for net/http's ProxyFromEnvironment), ported from x/net v0.60.0:
// the proxy for a URL from HTTP_PROXY, HTTPS_PROXY and NO_PROXY.
//
//     auto proxyFor = httpproxy::FromEnvironment().ProxyFunc();
//     auto [proxy, err] = proxyFor(req.URL);   // std::nullopt: no proxy
//
// Where go++ differs: a nil *url.URL is std::nullopt; host names that
// aren't ASCII are compared as they are (go++ has no IDNA).
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/errors.hpp>
#include <gopp/net/url.hpp>
#include <gopp/string.hpp>

#include <functional>
#include <optional>
#include <utility>
#endif

namespace gopp::httpproxy {

// httpproxy.Config
struct Config {
    // HTTP_PROXY or http_proxy: the proxy for http requests, unless NoProxy
    // excludes them.
    string HTTPProxy{};
    // HTTPS_PROXY or https_proxy: the proxy for https requests, unless
    // NoProxy excludes them.
    string HTTPSProxy{};
    // NO_PROXY or no_proxy: comma-separated hosts not to proxy. Each is an
    // IP address (1.2.3.4), a CIDR (1.2.3.4/8), a domain name or "*"; an
    // IP address or a domain may have a port (1.2.3.4:80). "foo.com"
    // matches foo.com and its subdomains, ".y.com" and "*.y.com" only the
    // subdomains, "*" everything. Malformed entries are ignored.
    string NoProxy{};
    // Whether the process is a CGI handler (REQUEST_METHOD is set): then
    // the proxy function fails when HTTPProxy applies, as a client may set
    // HTTP_PROXY maliciously (golang.org/s/cgihttpproxy).
    bool CGI = false;

    // Config.ProxyFunc: the proxy for a request URL, std::nullopt for none
    // (none set, NO_PROXY excludes it, or the host is "localhost" or a
    // loopback address). Changing the Config later doesn't affect it.
    std::function<std::pair<std::optional<url::URL>, error>(const url::URL&)> ProxyFunc() const;
};

// httpproxy.FromEnvironment: a Config from http_proxy, https_proxy and
// no_proxy, or their upper-case forms when those are empty or unset, and
// REQUEST_METHOD. A value may be a
// URL or "host[:port]", for which the scheme is http.
Config FromEnvironment();

}  // namespace gopp::httpproxy
