// github.com/creack/pty v1.1.24: pty_darwin.go.
#if defined(__APPLE__)

#include "pty_internal.hpp"

#include <gopp/syscall.hpp>

#include <sys/ttycom.h>

#include <cstring>

namespace gopp::pty {

namespace {

std::pair<string, error> ptsname(const ptr<os::File>& f) {
    char name[IOCPARM_LEN(TIOCPTYGNAME)]{};
    if (error err = detail::ioctl(f, TIOCPTYGNAME, name)) return {string(), err};
    std::size_t n = ::strnlen(name, sizeof(name));
    if (n == sizeof(name)) return {string(), errors::New("TIOCPTYGNAME string not NUL-terminated")};
    return {string(std::string_view(name, n)), nullptr};
}

error grantpt(const ptr<os::File>& f) { return detail::ioctl(f, TIOCPTYGRANT, nullptr); }

error unlockpt(const ptr<os::File>& f) { return detail::ioctl(f, TIOCPTYUNLK, nullptr); }

}  // namespace

std::tuple<ptr<os::File>, ptr<os::File>, error> Open() {
    // Not os::OpenFile, as in creack/pty: the pty stays in blocking mode and
    // off the poller, as kqueue doesn't tell of all that happens to a pty
    // (https://go.dev/issue/22099).
    auto [fd, err] = syscall::Open("/dev/ptmx", syscall::O_RDWR_ | syscall::O_CLOEXEC_, 0);
    if (err) return {nullptr, nullptr, err};
    auto p = os::NewFile(uintptr(fd), "/dev/ptmx");

    auto [sname, nerr] = ptsname(p);
    if (nerr) {
        p->Close();
        return {nullptr, nullptr, nerr};
    }
    if (error gerr = grantpt(p)) {
        p->Close();
        return {nullptr, nullptr, gerr};
    }
    if (error uerr = unlockpt(p)) {
        p->Close();
        return {nullptr, nullptr, uerr};
    }

    auto [t, terr] = os::OpenFile(sname.view(), os::O_RDWR_ | syscall::O_NOCTTY_, 0);
    if (terr) {
        p->Close();
        return {nullptr, nullptr, terr};
    }
    return {p, t, nullptr};
}

}  // namespace gopp::pty

#endif  // __APPLE__
