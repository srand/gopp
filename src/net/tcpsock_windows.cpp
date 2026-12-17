// TCP on Windows, after Go 1.27.3's net/tcpsockopt_windows.go and
// tcpsock_windows.go: keep-alives through TCP_KEEPIDLE and TCP_KEEPINTVL
// where Windows has them (10.0.16299 and later), else SIO_KEEPALIVE_VALS.
#if defined(_WIN32)

#include "dial.hpp"
#include "tcpsock.hpp"

#include <mstcpip.h>

namespace gopp::net {

namespace {

// Windows' default interval between keep-alive probes when only the idle
// time is set (Go's defaultKeepAliveInterval).
constexpr time::Duration defaultKeepAliveInterval = time::Second;

// The option numbers of ws2ipdef.h (TCP_KEEPALIVE is TCP_KEEPIDLE).
constexpr int tcpKeepIdle = 3;
constexpr int tcpKeepCnt = 16;
constexpr int tcpKeepIntvl = 17;

// Go's windows.SupportTCPKeepAliveIdle and SupportTCPKeepAliveInterval:
// whether getsockopt knows the option. The probe doesn't park.
bool supportsOption(int opt) {
    sysSock s;
    {
        auto [ps, err] = syscall::WSASocket_(AF_INET, SOCK_STREAM, IPPROTO_TCP, syscall::WSA_FLAG_NO_HANDLE_INHERIT_);
        if (err) return false;
        s = ps;
    }
    auto [v, err] = syscall::GetsockoptInt(s, IPPROTO_TCP, opt);
    syscall::Closesocket(s);
    return !err;
}

bool supportTCPKeepAliveIdle() {
    static const bool ok = supportsOption(tcpKeepIdle);
    return ok;
}

bool supportTCPKeepAliveInterval() {
    static const bool ok = supportsOption(tcpKeepIntvl);
    return ok;
}

// Go's setKeepAliveIdleAndInterval: SIO_KEEPALIVE_VALS, which sets both.
error setKeepAliveIdleAndInterval(netfd& fd, time::Duration idle, time::Duration interval) {
    if (idle.ns < 0 && interval.ns >= 0) return syscall::WSAENOPROTOOPT_;
    if (idle.ns >= 0 && interval.ns < 0) interval = defaultKeepAliveInterval;
    if (idle.ns < 0 && interval.ns < 0) return nullptr;
    if (idle.ns == 0) idle = defaultTCPKeepAliveIdle;
    if (interval.ns == 0) interval = defaultTCPKeepAliveInterval;
    tcp_keepalive ka{};
    ka.onoff = 1;
    ka.keepalivetime = static_cast<ULONG>(roundDurationUp(idle, time::Millisecond));
    ka.keepaliveinterval = static_cast<ULONG>(roundDurationUp(interval, time::Millisecond));
    auto [n, err] = fd.wsaIoctl(SIO_KEEPALIVE_VALS, std::span(reinterpret_cast<const byte*>(&ka), sizeof ka), {});
    return err ? os::NewSyscallError("wsaioctl", err) : nullptr;
}

}  // namespace

error setKeepAliveIdle(netfd& fd, time::Duration d) {
    if (!supportTCPKeepAliveIdle()) return setKeepAliveIdleAndInterval(fd, d, time::Duration(-1));
    if (d.ns == 0) d = defaultTCPKeepAliveIdle;
    else if (d.ns < 0) return nullptr;
    return fd.setsockoptInt(IPPROTO_TCP, tcpKeepIdle, int(roundDurationUp(d, time::Second)));
}

error setKeepAliveInterval(netfd& fd, time::Duration d) {
    if (!supportTCPKeepAliveInterval()) return setKeepAliveIdleAndInterval(fd, time::Duration(-1), d);
    if (d.ns == 0) d = defaultTCPKeepAliveInterval;
    else if (d.ns < 0) return nullptr;
    return fd.setsockoptInt(IPPROTO_TCP, tcpKeepIntvl, int(roundDurationUp(d, time::Second)));
}

error setKeepAliveCount(netfd& fd, int n) {
    if (n == 0) n = defaultTCPKeepAliveCount;
    else if (n < 0) return nullptr;
    return fd.setsockoptInt(IPPROTO_TCP, tcpKeepCnt, n);
}

error TCPConn::SetKeepAliveConfig(const KeepAliveConfig& config) {
    auto fail = [&](error err) { return opError("set", fd_->network(), fd_->laddr, fd_->raddr, err); };
    if (error err = fd_->setsockoptInt(SOL_SOCKET, SO_KEEPALIVE, config.Enable)) return fail(err);
    if (supportTCPKeepAliveIdle() && supportTCPKeepAliveInterval()) {
        if (error err = setKeepAliveIdle(*fd_, config.Idle)) return fail(err);
        if (error err = setKeepAliveInterval(*fd_, config.Interval)) return fail(err);
    } else if (error err = setKeepAliveIdleAndInterval(*fd_, config.Idle, config.Interval)) {
        return fail(err);
    }
    if (error err = setKeepAliveCount(*fd_, config.Count)) return fail(err);
    return nullptr;
}

// Windows has no splice; Go's sendFile (TransmitFile) isn't ported:
// TCPConn's ReadFrom and WriteTo copy through io.Copy.
std::tuple<int64, error, bool> spliceFrom(netfd&, io::Reader&) { return {0, nullptr, false}; }
std::tuple<int64, error, bool> sendFile(netfd&, io::Reader&) { return {0, nullptr, false}; }
std::tuple<int64, error, bool> spliceTo(io::Writer&, netfd&) { return {0, nullptr, false}; }

}  // namespace gopp::net

#endif  // _WIN32
