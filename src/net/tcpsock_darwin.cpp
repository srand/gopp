// TCP on macOS, after Go 1.27.3's net/tcpsockopt_darwin.go,
// tcpsockopt_unix.go, sendfile.go and splice_stub.go, and internal/poll's
// sendfile_unix.go.
#if defined(__APPLE__)

#include "dial.hpp"
#include "ipsock.hpp"
#include "tcpsock.hpp"

#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <mutex>

namespace gopp::net {

error setKeepAliveIdle(netfd& fd, time::Duration d) {
    if (d.ns == 0) d = defaultTCPKeepAliveIdle;
    else if (d.ns < 0) return nullptr;
    // TCP_KEEPALIVE is what other systems call TCP_KEEPIDLE.
    return fd.setsockoptInt(IPPROTO_TCP, TCP_KEEPALIVE, int(roundDurationUp(d, time::Second)));
}

error setKeepAliveInterval(netfd& fd, time::Duration d) {
    if (d.ns == 0) d = defaultTCPKeepAliveInterval;
    else if (d.ns < 0) return nullptr;
    return fd.setsockoptInt(IPPROTO_TCP, TCP_KEEPINTVL, int(roundDurationUp(d, time::Second)));
}

error setKeepAliveCount(netfd& fd, int n) {
    if (n == 0) n = defaultTCPKeepAliveCount;
    else if (n < 0) return nullptr;
    return fd.setsockoptInt(IPPROTO_TCP, TCP_KEEPCNT, n);
}

// macOS has no splice.
std::tuple<int64, error, bool> spliceFrom(netfd&, io::Reader&) { return {0, nullptr, false}; }
std::tuple<int64, error, bool> spliceTo(io::Writer&, netfd&) { return {0, nullptr, false}; }

namespace {

// A reference to a socket's descriptor that keeps Close from releasing it
// (Go's fdMutex references).
struct fdref {
    netfd& fd;
    bool ok;
    explicit fdref(netfd& f) : fd(f), ok(f.incref()) {}
    ~fdref() {
        if (ok) fd.decref();
    }
};

// Go's poll.sendFile: up to size bytes (0: to the end) of src from offset
// to c. What was sent, the error, and whether it was handled.
std::tuple<int64, error, bool> pollSendFile(netfd& c, int src, off_t offset, int64 size) {
    std::lock_guard l(c.writeLock());
    fdref ref(c);
    if (!ref.ok) return {0, ErrClosed, true};
    if (error err = c.prepare('w')) return {0, err, true};
    int64 written = 0;
    for (;;) {
        off_t n = (off_t(1) << 31) - 1;
        if (size > 0) n = off_t(std::min<int64>(size - written, int64(n)));
        // n becomes what was sent, also when sendfile fails with EAGAIN or
        // EINTR.
        int e = ::sendfile(src, c.sysfd(), offset + written, &n, nullptr, 0) < 0 ? errno : 0;
        if (e != 0 && e != EAGAIN && e != EINTR) {
            bool handled = !(e == ENOSYS || e == EOPNOTSUPP || e == ENOTSUP || e == EINVAL) || written > 0;
            return {written, wrapSyscallError("sendfile", errnoError(e)), handled};
        }
        written += n;
        if (size > 0 && written >= size) return {written, nullptr, true};
        if (e == 0 && n == 0) return {written, nullptr, true};  // the end of the file
        if (e == EAGAIN) {
            if (error err = c.wait('w')) return {written, err, true};
        }
    }
}

}  // namespace

// Go's sendFile: r is a regular os::File, maybe in a LimitedReader. macOS'
// sendfile(2) takes the offset to send from and leaves the file's alone,
// so it is looked up before and moved after.
std::tuple<int64, error, bool> sendFile(netfd& c, io::Reader& r0) {
    int64 remain = 0;  // 0: the whole file
    io::Reader* r = &r0;
    auto* lr = dynamic_cast<io::LimitedReader*>(r);
    if (lr) {
        remain = lr->N;
        r = lr->R.get();
        if (remain <= 0) return {0, nullptr, true};
    }
    auto* f = dynamic_cast<os::File*>(r);
    if (!f) return {0, nullptr, false};
    // Only regular files: Fd() would make a pipe's descriptor blocking.
    auto [fi, serr] = f->Stat();
    if (serr || !fi->Mode().IsRegular()) return {0, nullptr, false};
    int src = int(f->Fd());
    off_t start = ::lseek(src, 0, SEEK_CUR);
    if (start < 0) return {0, nullptr, false};

    auto [written, err, handled] = pollSendFile(c, src, start, remain);
    if (written > 0) ::lseek(src, start + written, SEEK_SET);
    if (lr) lr->N = remain - written;
    return {written, err, handled};
}

error TCPConn::SetKeepAliveConfig(const KeepAliveConfig& config) {
    auto fail = [&](error err) { return opError("set", fd_->network(), fd_->laddr, fd_->raddr, err); };
    if (error err = fd_->setsockoptInt(SOL_SOCKET, SO_KEEPALIVE, config.Enable)) return fail(err);
    if (error err = setKeepAliveIdle(*fd_, config.Idle)) return fail(err);
    if (error err = setKeepAliveInterval(*fd_, config.Interval)) return fail(err);
    if (error err = setKeepAliveCount(*fd_, config.Count)) return fail(err);
    return nullptr;
}

}  // namespace gopp::net

#endif  // __APPLE__
