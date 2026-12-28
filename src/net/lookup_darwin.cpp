// The system's resolver on macOS: getaddrinfo(3), after Go 1.27.3's
// net/cgo_unix.go (cgoLookupHostIP) and cgo_unix_syscall.go. Go prefers it
// there to its own resolver, as /etc/resolv.conf doesn't have the resolvers
// of each domain that a VPN or mDNS adds.
#if defined(__APPLE__)

#include "dnsclient.hpp"
#include "fd.hpp"

#include <gopp/os.hpp>
#include <gopp/runtime.hpp>

#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include <cerrno>
#include <string>
#include <vector>

namespace gopp::net {

std::pair<std::vector<IPAddr>, error> systemLookupIP(const ptr<context::Context>& ctx, std::string_view network,
                                                    std::string_view name) {
    if (ctx->Err()) return {{}, newDNSError(mapErr(ctx->Err()), name, "")};
    if (name.find('\0') != name.npos) return {{}, newDNSError(syscall::EINVAL_, name, "")};
    addrinfo hints{};
    hints.ai_flags = (AI_CANONNAME | AI_V4MAPPED | AI_ALL) & AI_MASK;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = AF_UNSPEC;
    if (!network.empty() && network.back() == '4') hints.ai_family = AF_INET;
    else if (!network.empty() && network.back() == '6') hints.ai_family = AF_INET6;

    std::string cname(name);
    addrinfo* result = nullptr;
    int e, sysErr;
    {
        // getaddrinfo blocks its thread, which hands its processor to
        // another meanwhile.
        runtime::blockingCall b;
        errno = 0;
        e = ::getaddrinfo(cname.c_str(), nullptr, &hints, &result);
        sysErr = errno;
    }
    if (e == EAI_NONAME || e == EAI_NODATA) return {{}, newDNSError(errNoSuchHost, name, "")};
    if (e == EAI_SYSTEM) return {{}, newDNSError(errnoError(sysErr ? sysErr : EMFILE), name, "")};
    if (e != 0) {
        auto err = newDNSError(errors::New(std::string(::gai_strerror(e))), name, "");
        err->IsTemporary = e == EAI_AGAIN;
        return {{}, err};
    }
    std::vector<IPAddr> addrs;
    for (addrinfo* r = result; r; r = r->ai_next) {
        if (r->ai_socktype != SOCK_STREAM) continue;
        if (r->ai_family == AF_INET) {
            const auto* b = reinterpret_cast<const byte*>(&reinterpret_cast<const sockaddr_in*>(r->ai_addr)->sin_addr);
            addrs.push_back(IPAddr(IP(slice<byte>::of(std::span(b, IPv4len)))));
        } else if (r->ai_family == AF_INET6) {
            const auto* in6 = reinterpret_cast<const sockaddr_in6*>(r->ai_addr);
            const auto* b = reinterpret_cast<const byte*>(&in6->sin6_addr);
            addrs.push_back(IPAddr(IP(slice<byte>::of(std::span(b, IPv6len))), zoneName(in6->sin6_scope_id)));
        }
    }
    ::freeaddrinfo(result);
    return {addrs, nullptr};
}

}  // namespace gopp::net

#endif  // __APPLE__
