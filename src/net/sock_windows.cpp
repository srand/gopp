// Sockets on Windows, after Go 1.27.3's net/sock_windows.go,
// sockopt_windows.go and ipsock_posix.go (ipStackCapabilities).
#if defined(_WIN32)

#include "dial.hpp"
#include "ipsock.hpp"
#include "sock.hpp"

namespace gopp::net {

// Go's maxListenerBacklog: with SOMAXCONN, Windows picks "a reasonable
// maximum value".
int listenerBacklog() { return SOMAXCONN; }

// Go's sysSocket: overlapped, and not inherited by child processes.
std::pair<sysSock, error> sysSocket(int family, int sotype, int proto) {
    if (error err = poll::InitWSA()) return {syscall::InvalidHandle, os::NewSyscallError("wsastartup", err)};
    auto [s, err] = syscall::WSASocket_(family, sotype, proto,
                                        syscall::WSA_FLAG_OVERLAPPED_ | syscall::WSA_FLAG_NO_HANDLE_INHERIT_);
    if (err) return {syscall::InvalidHandle, os::NewSyscallError("socket", err)};
    return {s, nullptr};
}

void closeSocket(sysSock s) { syscall::Closesocket(s); }

// Go's ipStackCapabilities.probe: IPv6 if ::1 binds on an IPv6-only
// socket; IPv4-mapped IPv6 if 127.0.0.1 binds on a dual-stack one. The
// probe neither blocks nor parks.
const ipStackCapabilities& ipStack() {
    static const ipStackCapabilities p = [] {
        ipStackCapabilities p;
        if (auto [s, err] = sysSocket(AF_INET, SOCK_STREAM, IPPROTO_TCP); !err) {
            closeSocket(s);
            p.ipv4Enabled = true;
        }
        struct {
            IP ip;
            int v6only;
        } probes[] = {{ParseIP("::1"), 1}, {IPv4(127, 0, 0, 1), 0}};
        for (int i = 0; i < 2; i++) {
            auto [s, err] = sysSocket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
            if (err) continue;
            syscall::SetsockoptInt(s, IPPROTO_IPV6, IPV6_V6ONLY, probes[i].v6only);
            sockaddr_storage sa;
            socklen_t len;
            bool ok = !ipToSockaddr(AF_INET6, probes[i].ip, 0, {}, &sa, &len) &&
                      ::bind(static_cast<SOCKET>(s), reinterpret_cast<sockaddr*>(&sa), len) == 0;
            closeSocket(s);
            if (!ok) continue;
            if (i == 0) p.ipv6Enabled = true;
            else p.ipv4MappedIPv6Enabled = true;
        }
        return p;
    }();
    return p;
}

// Go's setDefaultSockopts on Windows: no broadcast for IPv6 sockets.
error setDefaultSockopts(sysSock s, int family, int sotype, bool ipv6only) {
    if (family == AF_INET6 && sotype != SOCK_RAW) {
        // Allow both IP versions even if the OS default is otherwise.
        syscall::SetsockoptInt(s, IPPROTO_IPV6, IPV6_V6ONLY, ipv6only);
    }
    if ((sotype == SOCK_DGRAM || sotype == SOCK_RAW) && family != AF_UNIX && family != AF_INET6) {
        // Allow broadcast.
        if (error err = syscall::SetsockoptInt(s, SOL_SOCKET, SO_BROADCAST, 1)) {
            return os::NewSyscallError("setsockopt", err);
        }
    }
    return nullptr;
}

// Windows reuses recently used addresses by default; SO_REUSEADDR would
// let a socket bind to a port another one uses.
error setDefaultListenerSockopts(sysSock) { return nullptr; }

error setDefaultMulticastSockopts(sysSock s) {
    if (error err = syscall::SetsockoptInt(s, SOL_SOCKET, SO_REUSEADDR, 1)) return os::NewSyscallError("setsockopt", err);
    return nullptr;
}

error bindAddr(netfd& fd, const sockaddr_storage& sa, socklen_t len) {
    if (::bind(static_cast<SOCKET>(fd.sysfd()), reinterpret_cast<const sockaddr*>(&sa), len) != 0) {
        return os::NewSyscallError("bind", errnoError(::WSAGetLastError()));
    }
    fd.bound = true;
    return nullptr;
}

error listenFd(netfd& fd, int backlog) {
    if (error err = syscall::Listen(fd.sysfd(), backlog)) return os::NewSyscallError("listen", err);
    return nullptr;
}

// Windows has no Multipath TCP.
bool supportsMultipathTCP() { return false; }

bool isUsingMultipathTCP(netfd&) { return false; }

std::pair<ptr<TCPConn>, error> sysDialer::dialMPTCP(const ptr<context::Context>& ctx, const TCPAddr* laddr,
                                                    const TCPAddr* raddr) {
    return dialTCP(ctx, laddr, raddr);
}

std::pair<ptr<TCPListener>, error> sysListener::listenMPTCP(const ptr<context::Context>& ctx, const TCPAddr* laddr) {
    return listenTCP(ctx, laddr);
}

}  // namespace gopp::net

#endif  // _WIN32
