// Sockets on Linux, after Go's net/sock_linux.go, sock_cloexec.go,
// sockopt_linux.go, sockopt_posix.go and mptcpsock_linux.go; what macOS
// shares is in sock_unix.cpp.
#include "dial.hpp"
#include "sock.hpp"

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <mutex>

namespace gopp::net {

// Go's listenerBacklog: /proc/sys/net/core/somaxconn, capped at 65535.
int listenerBacklog() {
    static int backlog = [] {
        int n = SOMAXCONN;
        if (FILE* f = std::fopen("/proc/sys/net/core/somaxconn", "r")) {
            int v;
            if (std::fscanf(f, "%d", &v) == 1 && v > 0) n = v > 65535 ? 65535 : v;
            std::fclose(f);
        }
        return n;
    }();
    return backlog;
}

// Go's sysSocket: a non-blocking, close-on-exec socket.
std::pair<int, error> sysSocket(int family, int sotype, int proto) {
    int s = ::socket(family, sotype | SOCK_NONBLOCK | SOCK_CLOEXEC, proto);
    if (s < 0) return {-1, os::NewSyscallError("socket", errnoError(errno))};
    return {s, nullptr};
}

// Go's setDefaultSockopts.
error setDefaultSockopts(int s, int family, int sotype, bool ipv6only) {
    if (family == AF_INET6 && sotype != SOCK_RAW) {
        // Allow both IP versions even if the OS default is otherwise.
        int v = ipv6only;
        ::setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &v, sizeof(v));
    }
    if ((sotype == SOCK_DGRAM || sotype == SOCK_RAW) && family != AF_UNIX) {
        // Allow broadcast.
        int one = 1;
        if (::setsockopt(s, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one)) < 0) {
            return os::NewSyscallError("setsockopt", errnoError(errno));
        }
    }
    return nullptr;
}

error setsockoptOne(int s, int level, int name) {
    int one = 1;
    if (::setsockopt(s, level, name, &one, sizeof(one)) < 0) return os::NewSyscallError("setsockopt", errnoError(errno));
    return nullptr;
}

error setDefaultListenerSockopts(int s) { return setsockoptOne(s, SOL_SOCKET, SO_REUSEADDR); }

error setDefaultMulticastSockopts(int s) { return setsockoptOne(s, SOL_SOCKET, SO_REUSEADDR); }

namespace {

// MPTCP (mptcpsock_linux.go).
constexpr int _IPPROTO_MPTCP = 0x106;
constexpr int _SOL_MPTCP = 0x11c;
constexpr int _MPTCP_INFO = 0x1;

bool kernelVersionGE(int major, int minor) {
    utsname u;
    if (::uname(&u) != 0) return false;
    int ma = 0, mi = 0;
    if (std::sscanf(u.release, "%d.%d", &ma, &mi) < 2) return false;
    return ma > major || (ma == major && mi >= minor);
}

struct mptcpState {
    bool available = false;
    bool hasSOLMPTCP = false;  // only valid if available
};

const mptcpState& mptcp() {
    static mptcpState m = [] {
        mptcpState m;
        int family = ipStack().ipv4Enabled ? AF_INET : AF_INET6;
        int s = ::socket(family, SOCK_STREAM | SOCK_CLOEXEC, _IPPROTO_MPTCP);
        int e = s < 0 ? errno : 0;
        if (s >= 0) ::close(s);
        // EPROTONOSUPPORT: not supported (>= 5.6); EINVAL: (< 5.6).
        if (e == EPROTONOSUPPORT || e == EINVAL) return m;
        m.available = true;
        m.hasSOLMPTCP = kernelVersionGE(5, 16);
        return m;
    }();
    return m;
}

}  // namespace

bool supportsMultipathTCP() { return mptcp().available; }

bool isUsingMultipathTCP(netfd& fd) {
    if (!supportsMultipathTCP()) return false;
    if (mptcp().hasSOLMPTCP) {
        // A connection that fell back to TCP has no MPTCP_INFO.
        int v;
        error err = fd.getsockoptInt(_SOL_MPTCP, _MPTCP_INFO, &v);
        auto* e = errors::As<Errno>(err);
        return !(e && (e->Code == EOPNOTSUPP || e->Code == ENOPROTOOPT));
    }
    int proto = 0;
    fd.getsockoptInt(SOL_SOCKET, SO_PROTOCOL, &proto);
    return proto == _IPPROTO_MPTCP;
}

std::pair<ptr<TCPConn>, error> sysDialer::dialMPTCP(const ptr<context::Context>& ctx, const TCPAddr* laddr,
                                                    const TCPAddr* raddr) {
    // Plain TCP if MPTCP isn't there or fails.
    if (supportsMultipathTCP()) {
        auto [c, err] = dialTCP(ctx, laddr, raddr, _IPPROTO_MPTCP);
        if (!err) return {c, nullptr};
    }
    return dialTCP(ctx, laddr, raddr);
}

std::pair<ptr<TCPListener>, error> sysListener::listenMPTCP(const ptr<context::Context>& ctx, const TCPAddr* laddr) {
    if (supportsMultipathTCP()) {
        auto [ln, err] = listenTCP(ctx, laddr, _IPPROTO_MPTCP);
        if (!err) return {ln, nullptr};
    }
    return listenTCP(ctx, laddr);
}

}  // namespace gopp::net
