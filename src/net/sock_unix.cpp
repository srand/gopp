// What Linux's and macOS' sockets share, after Go's net/ipsock_posix.go
// (ipStackCapabilities) and sock_posix.go: sock_linux.cpp and
// sock_darwin.cpp have the rest.
#if !defined(_WIN32)

#include "dial.hpp"
#include "ipsock.hpp"
#include "sock.hpp"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

namespace gopp::net {

void closeSocket(int s) { ::close(s); }

// Go's ipStackCapabilities.
const ipStackCapabilities& ipStack() {
    static ipStackCapabilities p = [] {
        ipStackCapabilities p;
        if (auto [s, err] = sysSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP); !err) {
            ::close(s);
            p.ipv4Enabled = true;
        }
        // IPv6 if ::1 binds on an IPv6-only socket; IPv4-mapped IPv6 if
        // 127.0.0.1 binds on a dual-stack one.
        struct {
            IP ip;
            int v6only;
        } probes[] = {{ParseIP("::1"), 1}, {IPv4(127, 0, 0, 1), 0}};
        for (int i = 0; i < 2; i++) {
            auto [s, err] = sysSocket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
            if (err) continue;
            ::setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &probes[i].v6only, sizeof(int));
            sockaddr_storage sa;
            socklen_t len;
            bool ok = !ipToSockaddr(AF_INET6, probes[i].ip, 0, {}, &sa, &len) &&
                      (::bind(s, reinterpret_cast<sockaddr*>(&sa), len) == 0 || errno == EPERM || errno == EACCES);
            ::close(s);
            if (!ok) continue;
            if (i == 0) p.ipv6Enabled = true;
            else p.ipv4MappedIPv6Enabled = true;
        }
        return p;
    }();
    return p;
}

error bindAddr(netfd& fd, const sockaddr_storage& sa, socklen_t len) {
    if (::bind(fd.sysfd(), reinterpret_cast<const sockaddr*>(&sa), len) < 0) {
        return os::NewSyscallError("bind", errnoError(errno));
    }
    return nullptr;
}

error listenFd(netfd& fd, int backlog) {
    if (::listen(fd.sysfd(), backlog) < 0) return os::NewSyscallError("listen", errnoError(errno));
    return nullptr;
}

}  // namespace gopp::net

#endif  // !_WIN32
