// TCP on Linux, after Go's net/tcpsockopt_unix.go, tcpsock_unix.go,
// splice_linux.go, sendfile.go and internal/poll's splice_linux.go and
// sendfile_unix.go.
#include "dial.hpp"
#include "ipsock.hpp"
#include "tcpsock.hpp"

#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/sendfile.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <limits>
#include <mutex>
#include <string>

namespace gopp::net {

error setKeepAliveIdle(netfd& fd, time::Duration d) {
    if (d.ns == 0) d = defaultTCPKeepAliveIdle;
    else if (d.ns < 0) return nullptr;
    return fd.setsockoptInt(IPPROTO_TCP, TCP_KEEPIDLE, int(roundDurationUp(d, time::Second)));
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

namespace {

// Go's internal/poll splice pipes.
struct splicePipe {
    int rfd = -1, wfd = -1;
    int data = 0;  // bytes in the pipe
};

constexpr int maxSpliceSize = 1 << 20;

std::mutex pipeMu;
std::vector<splicePipe>& pipePool() {
    static auto* v = new std::vector<splicePipe>;
    return *v;
}

bool getPipe(splicePipe* p) {
    {
        std::lock_guard l(pipeMu);
        if (!pipePool().empty()) {
            *p = pipePool().back();
            pipePool().pop_back();
            return true;
        }
    }
    int fds[2];
    if (::pipe2(fds, O_CLOEXEC | O_NONBLOCK) < 0) return false;
    ::fcntl(fds[0], F_SETPIPE_SZ, maxSpliceSize);
    *p = {fds[0], fds[1], 0};
    return true;
}

void putPipe(const splicePipe& p) {
    // A pipe with data left in it can't be reused.
    if (p.data != 0) {
        ::close(p.rfd);
        ::close(p.wfd);
        return;
    }
    std::lock_guard l(pipeMu);
    pipePool().push_back(p);
}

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

// Go's spliceDrain: from the socket into the pipe.
std::pair<int, error> spliceDrain(int pipefd, netfd& sock, int max) {
    std::lock_guard l(sock.readLock());
    fdref ref(sock);
    if (!ref.ok) return {0, ErrClosed};
    if (error err = sock.prepare('r')) return {0, err};
    for (;;) {
        ssize_t n = ::splice(sock.sysfd(), nullptr, pipefd, nullptr, std::size_t(max), SPLICE_F_NONBLOCK);
        if (n >= 0) return {int(n), nullptr};
        int e = errno;
        if (e == EINTR) continue;
        if (e != EAGAIN) return {0, errnoError(e)};
        if (error err = sock.wait('r')) return {0, err};
    }
}

// Go's splicePump: from the pipe into the socket.
std::pair<int, error> splicePump(netfd& sock, int pipefd, int inPipe) {
    std::lock_guard l(sock.writeLock());
    fdref ref(sock);
    if (!ref.ok) return {0, ErrClosed};
    if (error err = sock.prepare('w')) return {0, err};
    int written = 0;
    while (inPipe > 0) {
        ssize_t n = ::splice(pipefd, nullptr, sock.sysfd(), nullptr, std::size_t(inPipe), SPLICE_F_NONBLOCK);
        if (n > 0) {
            inPipe -= int(n);
            written += int(n);
            continue;
        }
        int e = n < 0 ? errno : EAGAIN;
        if (e == EINTR) continue;
        if (e != EAGAIN) return {written, errnoError(e)};
        if (error err = sock.wait('w')) return {written, err};
    }
    return {written, nullptr};
}

// Go's poll.Splice: up to remain bytes from src to dst through a pipe.
std::tuple<int64, bool, error> pollSplice(netfd& dst, netfd& src, int64 remain) {
    splicePipe p;
    if (!getPipe(&p)) return {0, false, errnoError(EINVAL)};
    int64 written = 0;
    bool handled = false;
    error err;
    while (!err && remain > 0) {
        int max = int(std::min<int64>(maxSpliceSize, remain));
        int inPipe;
        std::tie(inPipe, err) = spliceDrain(p.wfd, src, max);
        // EINVAL: splice can't do these descriptors; let the caller copy.
        auto* e = errors::As<Errno>(err);
        handled = handled || !(e && e->Code == EINVAL);
        if (err || inPipe == 0) break;
        p.data += inPipe;
        int n;
        std::tie(n, err) = splicePump(dst, p.rfd, inPipe);
        if (n > 0) {
            written += n;
            remain -= n;
            p.data -= n;
        }
    }
    putPipe(p);
    if (err) return {written, handled, err};
    return {written, true, nullptr};
}

}  // namespace

// Go's spliceFrom: r is a TCP or Unix stream connection, maybe in a
// LimitedReader.
std::tuple<int64, error, bool> spliceFrom(netfd& c, io::Reader& r0) {
    int64 remain = std::numeric_limits<int64>::max();
    io::Reader* r = &r0;
    auto* lr = dynamic_cast<io::LimitedReader*>(r);
    if (lr) {
        remain = lr->N;
        r = lr->R.get();
        if (remain <= 0) return {0, nullptr, true};
    }
    netfd* s = nullptr;
    if (auto* t = dynamic_cast<TCPConn*>(r)) s = t->internalFd().get();
    else if (auto* u = dynamic_cast<UnixConn*>(r); u && u->internalFd()->network() == "unix") s = u->internalFd().get();
    if (!s) return {0, nullptr, false};
    auto [written, handled, err] = pollSplice(c, *s, remain);
    if (lr) lr->N -= written;
    return {written, wrapSyscallError("splice", err), handled};
}

// Go's sendFile: r is a regular os::File, maybe in a LimitedReader;
// sendfile(2) sends from its offset.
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

    std::lock_guard l(c.writeLock());
    fdref ref(c);
    if (!ref.ok) return {0, ErrClosed, true};
    if (error err = c.prepare('w')) return {0, err, true};
    int64 written = 0;
    for (;;) {
        std::size_t chunk = (std::size_t(1) << 31) - 1;
        if (remain > 0) chunk = std::size_t(std::min<int64>(remain - written, int64(chunk)));
        ssize_t n = ::sendfile(c.sysfd(), src, nullptr, chunk);
        int e = n < 0 ? errno : 0;
        if (n > 0) written += n;
        if (e == 0) {
            if (n == 0 || (remain > 0 && written >= remain)) break;
            continue;
        }
        if (e == EAGAIN) {
            if (remain > 0 && written >= remain) break;
            if (error err = c.wait('w')) {
                if (lr) lr->N = remain - written;
                return {written, err, true};
            }
            continue;
        }
        if (e == EINTR) continue;
        if (lr) lr->N = remain - written;
        bool handled = !(e == ENOSYS || e == EOPNOTSUPP || e == EINVAL) || written > 0;
        return {written, wrapSyscallError("sendfile", errnoError(e)), handled};
    }
    if (lr) lr->N = remain - written;
    return {written, nullptr, true};
}

std::tuple<int64, error, bool> spliceTo(io::Writer& w, netfd& c) {
    // Go's spliceTo: to a Unix stream connection.
    if (auto* uc = dynamic_cast<UnixConn*>(&w); uc && uc->internalFd()->network() == "unix") {
        auto [n, handled, err] = pollSplice(*uc->internalFd(), c, std::numeric_limits<int64>::max());
        return {n, wrapSyscallError("splice", err), handled};
    }
    return {0, nullptr, false};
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
