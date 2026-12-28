// Sockets on macOS, after Go 1.27.3's net/sock_bsd.go, sys_cloexec.go,
// sockopt_bsd.go and mptcpsock_stub.go.
#if defined(__APPLE__)

#include "dial.hpp"
#include "sock.hpp"

#include <gopp/syscall.hpp>

#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include <cerrno>

namespace gopp::net {

// Go's listenerBacklog: kern.ipc.somaxconn, capped at 65535.
int listenerBacklog() {
    static int backlog = [] {
        int n = 0;
        std::size_t len = sizeof(n);
        if (::sysctlbyname("kern.ipc.somaxconn", &n, &len, nullptr, 0) < 0 || n <= 0) return SOMAXCONN;
        return n > 65535 ? 65535 : n;
    }();
    return backlog;
}

// Go's sysSocket: macOS has no SOCK_NONBLOCK and SOCK_CLOEXEC. ForkLock
// keeps a child from inheriting the socket in between.
std::pair<int, error> sysSocket(int family, int sotype, int proto) {
    syscall::ForkLock.RLock();
    int s = ::socket(family, sotype, proto);
    int e = s < 0 ? errno : 0;
    if (s >= 0) ::fcntl(s, F_SETFD, FD_CLOEXEC);
    syscall::ForkLock.RUnlock();
    if (e) return {-1, os::NewSyscallError("socket", errnoError(e))};
    if (::fcntl(s, F_SETFL, O_NONBLOCK) < 0) {
        e = errno;
        ::close(s);
        return {-1, os::NewSyscallError("setnonblock", errnoError(e))};
    }
    return {s, nullptr};
}

namespace {

error setsockoptOne(int s, int level, int name) {
    int one = 1;
    if (::setsockopt(s, level, name, &one, sizeof(one)) < 0) return os::NewSyscallError("setsockopt", errnoError(errno));
    return nullptr;
}

}  // namespace

// Go's setDefaultSockopts.
error setDefaultSockopts(int s, int family, int sotype, bool ipv6only) {
    if (family == AF_INET6 && sotype != SOCK_RAW) {
        // Allow both IP versions even if the OS default is otherwise.
        int v = ipv6only;
        ::setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &v, sizeof(v));
    }
    // Allow broadcast, which IPv6 sockets don't have.
    if ((sotype == SOCK_DGRAM || sotype == SOCK_RAW) && family != AF_UNIX && family != AF_INET6)
        return setsockoptOne(s, SOL_SOCKET, SO_BROADCAST);
    return nullptr;
}

error setDefaultListenerSockopts(int s) { return setsockoptOne(s, SOL_SOCKET, SO_REUSEADDR); }

error setDefaultMulticastSockopts(int s) {
    if (error err = setsockoptOne(s, SOL_SOCKET, SO_REUSEADDR)) return err;
    // Several sockets may listen on a group and port only with
    // SO_REUSEPORT too on the BSDs.
    return setsockoptOne(s, SOL_SOCKET, SO_REUSEPORT);
}

// Go has MPTCP on Linux only.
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

#endif  // __APPLE__
