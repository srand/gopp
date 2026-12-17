// The resolver's configuration on Windows, after Go 1.27.3's
// net/dnsconfig_windows.go (the adapters' DNS servers), hook_windows.go
// (the hosts file) and conf.go (GODEBUG=netdns), and the system's
// resolver of lookup_windows.go (lookupIP through GetAddrInfoW).
#if defined(_WIN32)

#include "dnsclient.hpp"
#include "fd.hpp"
#include "interface.hpp"

#include <gopp/os.hpp>
#include <gopp/runtime.hpp>

#include <string>
#include <vector>

namespace gopp::net {

std::shared_ptr<dnsConfig> dnsReadAdaptersConfig() {
    auto conf = std::make_shared<dnsConfig>();
    conf->ndots = 1;
    conf->timeout = 5 * time::Second;
    conf->attempts = 2;
    std::vector<byte> buf;
    auto [aas, err] = adapterAddresses(buf);
    if (!err) {
        for (auto* aa : aas) {
            // Only interfaces that are up and have a gateway.
            if (aa->OperStatus != IfOperStatusUp || !aa->FirstGatewayAddress) continue;
            for (auto* dns = aa->FirstDnsServerAddress; dns; dns = dns->Next) {
                const sockaddr* sa = dns->Address.lpSockaddr;
                if (!sa) continue;
                IP ip;
                if (sa->sa_family == AF_INET) {
                    const auto* b = reinterpret_cast<const byte*>(&reinterpret_cast<const sockaddr_in*>(sa)->sin_addr);
                    ip = IPv4(b[0], b[1], b[2], b[3]);
                } else if (sa->sa_family == AF_INET6) {
                    const auto* b = reinterpret_cast<const byte*>(&reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr);
                    // fec0::/10 are the deprecated site-local anycast
                    // addresses Windows sets when no IPv6 DNS server is.
                    if (b[0] == 0xfe && b[1] == 0xc0) continue;
                    ip = IP(slice<byte>::of(std::span(b, IPv6len)));
                } else {
                    continue;
                }
                conf->servers.push_back(std::string(JoinHostPort(ip.String().view(), "53").view()));
            }
        }
    }
    if (conf->servers.empty()) conf->servers = defaultNS;
    return conf;
}

std::string windowsHostsFilePath() {
    // GetSystemDirectory + "/Drivers/etc/hosts", as Go. Neither blocks.
    wchar_t dir[MAX_PATH + 1];
    UINT n = ::GetSystemDirectoryW(dir, MAX_PATH);
    if (n == 0 || n > MAX_PATH) return "C:\\Windows\\System32/Drivers/etc/hosts";
    string d = syscall::UTF16ToString(std::span(reinterpret_cast<const uint16*>(dir), n));
    return std::string(d.view()) + "/Drivers/etc/hosts";
}

bool netdnsGo() {
    // GODEBUG=netdns=go, or go+N / N+go (conf.go's goDebugNetDNS).
    auto [v, ok] = syscall::Getenv("GODEBUG");
    if (!ok) return false;
    std::string_view s = v.view();
    while (!s.empty()) {
        std::size_t comma = s.find(',');
        std::string_view kv = s.substr(0, comma);
        s = comma == s.npos ? std::string_view() : s.substr(comma + 1);
        if (!kv.starts_with("netdns=")) continue;
        std::string_view mode = kv.substr(7);
        std::size_t plus = mode.find('+');
        if (plus != mode.npos) {
            std::string_view a = mode.substr(0, plus), b = mode.substr(plus + 1);
            mode = a == "go" || b == "go" ? "go" : a;
        }
        return mode == "go";
    }
    return false;
}

namespace {

// lookup_windows.go's error codes.
constexpr int dnsErrorRcodeNameError = 9003;
constexpr int dnsInfoNoRecords = 9501;
constexpr int wsahostNotFound = 11001;
constexpr int wsatryAgain = 11002;

// Go's winError: the errors that mean the name doesn't exist are
// errNoSuchHost.
error winError(std::string_view call, int e) {
    if (e == wsahostNotFound || e == dnsErrorRcodeNameError || e == dnsInfoNoRecords) return errNoSuchHost;
    return os::NewSyscallError(string(call), errnoError(e));
}

}  // namespace

std::pair<std::vector<IPAddr>, error> windowsLookupIP(const ptr<context::Context>& ctx, std::string_view network,
                                                     std::string_view name) {
    int family = AF_UNSPEC;
    if (!network.empty() && network.back() == '4') family = AF_INET;
    else if (!network.empty() && network.back() == '6') family = AF_INET6;
    if (ctx->Err()) return {{}, newDNSError(mapErr(ctx->Err()), name, "")};
    auto [name16, uerr] = syscall::UTF16FromString(name);
    if (uerr) return {{}, newDNSError(uerr, name, "")};
    if (error err = poll::InitWSA()) return {{}, newDNSError(os::NewSyscallError("wsastartup", err), name, "")};
    ADDRINFOW hints{};
    hints.ai_family = family;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_IP;
    auto dnsConf = dnsReadAdaptersConfig();
    time::Time start = time::Now();
    ADDRINFOW* result = nullptr;
    int e = 0;
    for (int i = 0; i < dnsConf->attempts; i++) {
        {
            // GetAddrInfoW blocks its thread, which hands its processor
            // to another meanwhile.
            runtime::blockingCall b;
            e = ::GetAddrInfoW(reinterpret_cast<const wchar_t*>(name16.data()), nullptr, &hints, &result);
        }
        if (e == 0 || e != wsatryAgain || time::Since(start) > dnsConf->timeout) break;
    }
    if (e != 0) return {{}, newDNSError(winError("getaddrinfow", e), name, "")};
    std::vector<IPAddr> addrs;
    error err;
    for (ADDRINFOW* r = result; r; r = r->ai_next) {
        if (r->ai_family == AF_INET) {
            const auto* b = reinterpret_cast<const byte*>(&reinterpret_cast<const sockaddr_in*>(r->ai_addr)->sin_addr);
            addrs.push_back(IPAddr(IP(slice<byte>::of(std::span(b, IPv4len)))));
        } else if (r->ai_family == AF_INET6) {
            const auto* in6 = reinterpret_cast<const sockaddr_in6*>(r->ai_addr);
            const auto* b = reinterpret_cast<const byte*>(&in6->sin6_addr);
            addrs.push_back(IPAddr(IP(slice<byte>::of(std::span(b, IPv6len))), zoneName(in6->sin6_scope_id)));
        } else {
            err = newDNSError(syscall::EWINDOWS_, name, "");
            break;
        }
    }
    ::FreeAddrInfoW(result);
    if (err) return {{}, err};
    return {addrs, nullptr};
}

}  // namespace gopp::net

#endif  // _WIN32
