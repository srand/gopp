// github.com/creack/pty v1.1.24: pty_linux.go.
#if defined(__linux__)

#include "pty_internal.hpp"

#include <gopp/syscall.hpp>

#include <string>

namespace gopp::pty {

namespace {

std::pair<string, error> ptsname(const ptr<os::File>& f) {
    unsigned n = 0;
    if (error err = detail::ioctl(f, syscall::TIOCGPTN_, &n)) return {string(), err};
    return {string("/dev/pts/" + std::to_string(n)), nullptr};
}

error unlockpt(const ptr<os::File>& f) {
    int u = 0;
    // use TIOCSPTLCK with a pointer to zero to clear the lock.
    return detail::ioctl(f, syscall::TIOCSPTLCK_, &u);
}

}  // namespace

std::tuple<ptr<os::File>, ptr<os::File>, error> Open() {
    auto [p, err] = os::OpenFile("/dev/ptmx", os::O_RDWR_, 0);
    if (err) return {nullptr, nullptr, err};

    auto [sname, nerr] = ptsname(p);
    if (nerr) {
        p->Close();
        return {nullptr, nullptr, nerr};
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

#endif  // __linux__
