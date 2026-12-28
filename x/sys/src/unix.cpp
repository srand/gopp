// x/sys/unix, after golang.org/x/sys v0.49.0's unix package: the calls that
// Linux and macOS share (syscall_unix.go, ioctl_unsigned.go).
#if !defined(_WIN32)

#include "unix_internal.hpp"

#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>

#include <cstdio>

namespace gopp::unix {

using namespace detail;

// The constants are the system's, and so are the structs.
static_assert(POLLIN_ == POLLIN && POLLOUT_ == POLLOUT && POLLHUP_ == POLLHUP && POLLERR_ == POLLERR &&
              POLLNVAL_ == POLLNVAL && POLLPRI_ == POLLPRI);
static_assert(IGNBRK_ == IGNBRK && BRKINT_ == BRKINT && PARMRK_ == PARMRK && ISTRIP_ == ISTRIP && INLCR_ == INLCR &&
              IGNCR_ == IGNCR && ICRNL_ == ICRNL && IXON_ == IXON && OPOST_ == OPOST && ECHO_ == ECHO &&
              ECHONL_ == ECHONL && ICANON_ == ICANON && ISIG_ == ISIG && IEXTEN_ == IEXTEN && CSIZE_ == CSIZE &&
              PARENB_ == PARENB && CS8_ == CS8 && VMIN_ == VMIN && VTIME_ == VTIME);
static_assert(UTIME_NOW_ == UTIME_NOW && UTIME_OMIT_ == UTIME_OMIT);
static_assert(sizeof(PollFd) == sizeof(struct pollfd));
static_assert(sizeof(Winsize) == sizeof(struct winsize));

// ---------------------------------------------------------------------------
// Files

error UtimesNanoAt(int dirfd, std::string_view path, std::span<const Timespec> ts, int flags) {
    if (ts.size() != 2) return EINVAL_;
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    struct timespec t[2] = {{ts[0].Sec, ts[0].Nsec}, {ts[1].Sec, ts[1].Nsec}};
    return errOf(blocking([&] { return ::utimensat(dirfd, p.c_str(), t, flags); }));
}

error Renameat(int olddirfd, std::string_view oldpath, int newdirfd, std::string_view newpath) {
    std::string o, n;
    if (!cstr(oldpath, o) || !cstr(newpath, n)) return EINVAL_;
    return errOf(blocking([&] { return ::renameat(olddirfd, o.c_str(), newdirfd, n.c_str()); }));
}

std::pair<int, error> FcntlInt(uintptr fd, int cmd, int arg) {
    return intOf(raw([&] { return ::fcntl(static_cast<int>(fd), cmd, arg); }));
}

// ---------------------------------------------------------------------------
// Polling

std::pair<int, error> Poll(std::span<PollFd> fds, int timeout) {
    auto* p = reinterpret_cast<struct pollfd*>(fds.data());
    auto n = static_cast<nfds_t>(fds.size());
    long r;
    if (timeout == 0) {
        r = raw([&] { return ::poll(p, n, 0); });
    } else {
        // Unlike Go's, a call that EINTR interrupted isn't returned: it's
        // made again, for what's left of the timeout.
        int64 deadline = timeout > 0 ? runtime::nanotime() + int64(timeout) * 1000000 : 0;
        for (;;) {
            int t = timeout;
            if (timeout > 0) {
                int64 left = deadline - runtime::nanotime();
                t = left <= 0 ? 0 : static_cast<int>((left + 999999) / 1000000);
            }
            int e;
            {
                runtime::blockingCall b;
                r = ::poll(p, n, t);
                e = errno;
            }
            if (r >= 0) break;
            if (e != EINTR) {
                r = -e;
                break;
            }
        }
    }
    return intOf(r);
}

// ---------------------------------------------------------------------------
// ioctls

std::pair<int, error> IoctlGetInt(int fd, uintptr req) {
    int v = 0;
    long r = ioctlPtr(fd, req, &v);
    if (r < 0) return {0, errnoErr(static_cast<int>(-r))};
    return {v, nullptr};
}

error IoctlSetInt(int fd, uintptr req, int value) { return errOf(ioctlVal(fd, req, static_cast<uintptr>(value))); }

error IoctlSetPointerInt(int fd, uintptr req, int value) {
    int v = value;
    return errOf(ioctlPtr(fd, req, &v));
}

std::pair<Termios, error> IoctlGetTermios(int fd, uintptr req) {
    Termios t;
    long r = ioctlPtr(fd, req, &t);
    if (r < 0) return {Termios{}, errnoErr(static_cast<int>(-r))};
    return {t, nullptr};
}

error IoctlSetTermios(int fd, uintptr req, const Termios* value) {
    return errOf(ioctlPtr(fd, req, const_cast<Termios*>(value)));
}

std::pair<Winsize, error> IoctlGetWinsize(int fd, uintptr req) {
    Winsize w;
    long r = ioctlPtr(fd, req, &w);
    if (r < 0) return {Winsize{}, errnoErr(static_cast<int>(-r))};
    return {w, nullptr};
}

error IoctlSetWinsize(int fd, uintptr req, const Winsize* value) {
    return errOf(ioctlPtr(fd, req, const_cast<Winsize*>(value)));
}

}  // namespace gopp::unix

#endif  // !_WIN32
