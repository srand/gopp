// Socket addresses, after Go's net/ipsock_posix.go (ipToSockaddr),
// sockaddr_posix.go, unixsock_posix.go and syscall's SockaddrUnix.
#include "fd.hpp"

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/un.h>
#endif

#include <cstddef>
#include <cstring>
#include <string>

namespace gopp::net {

string unixNet(int sotype) {
    switch (sotype) {
    case SOCK_DGRAM: return string::fromStatic("unixgram");
    case SOCK_SEQPACKET: return string::fromStatic("unixpacket");
    default: return string::fromStatic("unix");
    }
}

error unixSockaddr(std::string_view name, sockaddr_storage* sa, socklen_t* len) {
    std::memset(sa, 0, sizeof(*sa));
    auto* un = reinterpret_cast<sockaddr_un*>(sa);
    std::size_t n = name.size();
    if (n > sizeof(un->sun_path)) return syscall::EINVAL_;
#if defined(__APPLE__)
    // macOS has no abstract names and binds no address by itself; a path of
    // the longest length goes without its NUL, as in Go.
    if (n == 0) return syscall::EINVAL_;
    un->sun_family = AF_UNIX;
    std::memcpy(un->sun_path, name.data(), n);
    *len = static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + n + 1);
#else
    // A path needs room for its NUL; an abstract name doesn't.
    if (n == sizeof(un->sun_path) && name[0] != '@' && name[0] != '\0') return syscall::EINVAL_;
    un->sun_family = AF_UNIX;
    std::memcpy(un->sun_path, name.data(), n);
    socklen_t sl = sizeof(un->sun_family);
    if (n > 0) sl += static_cast<socklen_t>(n) + 1;
    if (un->sun_path[0] == '@' || (un->sun_path[0] == 0 && sl > 3)) {
        un->sun_path[0] = 0;
        sl--;  // an abstract name has no NUL
    }
    *len = sl;
#endif
    return nullptr;
}

ptr<Addr> sockaddrToAddr(const sockaddr_storage& sa, int sotype) {
    if (sa.ss_family == AF_UNIX) {
        // An abstract name shows with '@' for its leading NUL, and ends at
        // the next NUL, as in Go.
        auto* un = reinterpret_cast<const sockaddr_un*>(&sa);
        char path[sizeof(un->sun_path)];
        std::memcpy(path, un->sun_path, sizeof(path));
#if !defined(__APPLE__)  // an unnamed socket's name is empty there
        if (path[0] == 0) path[0] = '@';
#endif
        std::size_t n = 0;
        while (n < sizeof(path) && path[n] != 0) n++;
        return make_ptr<UnixAddr>(string(std::string_view(path, n)), unixNet(sotype));
    }
    IP ip;
    int port = 0;
    string zone;
    if (sa.ss_family == AF_INET) {
        auto* in = reinterpret_cast<const sockaddr_in*>(&sa);
        ip = IP(slice<byte>::of(std::span(reinterpret_cast<const byte*>(&in->sin_addr), 4)));
        port = ntohs(in->sin_port);
    } else if (sa.ss_family == AF_INET6) {
        auto* in6 = reinterpret_cast<const sockaddr_in6*>(&sa);
        ip = IP(slice<byte>::of(std::span(reinterpret_cast<const byte*>(&in6->sin6_addr), 16)));
        port = ntohs(in6->sin6_port);
        zone = zoneName(in6->sin6_scope_id);
    } else {
        return nullptr;
    }
    if (sotype == SOCK_DGRAM) return make_ptr<UDPAddr>(std::move(ip), port, std::move(zone));
    if (sotype == SOCK_RAW) return make_ptr<IPAddr>(std::move(ip), std::move(zone));
    return make_ptr<TCPAddr>(std::move(ip), port, std::move(zone));
}

error ipToSockaddr(int family, const IP& ip0, int port, std::string_view zone, sockaddr_storage* sa,
                     socklen_t* len) {
    std::memset(sa, 0, sizeof(*sa));
    IP ip = ip0;
    if (family == AF_INET) {
        if (ip.empty()) ip = IPv4zero;
        IP ip4 = ip.To4();
        if (ip4.empty()) return make_ptr<AddrError>(string::fromStatic("non-IPv4 address"), ip.String());
        auto* in = reinterpret_cast<sockaddr_in*>(sa);
        in->sin_family = AF_INET;
        in->sin_port = htons(static_cast<uint16_t>(port));
        std::memcpy(&in->sin_addr, ip4.data(), 4);
        *len = sizeof(sockaddr_in);
        return nullptr;
    }
    if (family == AF_INET6) {
        // An IPv4 wildcard as an IPv6 one, so that a dual-stack socket
        // listens on both.
        if (ip.empty() || ip.Equal(IPv4zero)) ip = IPv6zero;
        IP ip6 = ip.To16();
        if (ip6.empty()) return make_ptr<AddrError>(string::fromStatic("non-IPv6 address"), ip.String());
        auto* in6 = reinterpret_cast<sockaddr_in6*>(sa);
        in6->sin6_family = AF_INET6;
        in6->sin6_port = htons(static_cast<uint16_t>(port));
        in6->sin6_scope_id = zoneIndex(zone);
        std::memcpy(&in6->sin6_addr, ip6.data(), 16);
        *len = sizeof(sockaddr_in6);
        return nullptr;
    }
    return make_ptr<InvalidAddrError>(string::fromStatic("unexpected socket family"));
}

}  // namespace gopp::net
