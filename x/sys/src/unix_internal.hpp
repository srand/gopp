// What the sources of x/sys/unix share.
#pragma once

#include <gopp/runtime.hpp>
#include <gopp/sys/unix.hpp>

#include <sys/ioctl.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <utility>

namespace gopp::unix::detail {

inline error errnoErr(int e) { return syscall::errnoError(e); }

// A C string of s: false if it holds a NUL (Go's BytePtrFromString, which
// fails with EINVAL).
inline bool cstr(std::string_view s, std::string& out) {
    if (s.find('\0') != std::string_view::npos) return false;
    out.assign(s);
    return true;
}

// Runs a call that may wait as a blocking call, retrying after EINTR;
// returns its result, or -errno.
template <typename F>
long blocking(F&& f) {
    for (;;) {
        long r;
        int e;
        {
            runtime::blockingCall b;
            r = static_cast<long>(f());
            e = errno;
        }
        if (r >= 0) return r;
        if (e != EINTR) return -e;
    }
}

// A call that doesn't wait, retrying after EINTR; its result, or -errno.
template <typename F>
long raw(F&& f) {
    for (;;) {
        long r = static_cast<long>(f());
        if (r >= 0) return r;
        if (errno != EINTR) return -errno;
    }
}

inline error errOf(long r) { return r < 0 ? errnoErr(static_cast<int>(-r)) : nullptr; }

inline std::pair<int, error> intOf(long r) {
    if (r < 0) return {-1, errnoErr(static_cast<int>(-r))};
    return {static_cast<int>(r), nullptr};
}

// An ioctl, as a blocking call: some wait (TCSETSW drains the output, a
// seccomp listener's NOTIF_RECV waits for a notification).
inline long ioctlPtr(int fd, uintptr req, void* arg) {
    return blocking([&] { return ::ioctl(fd, static_cast<unsigned long>(req), arg); });
}

inline long ioctlVal(int fd, uintptr req, uintptr arg) {
    return blocking([&] { return ::ioctl(fd, static_cast<unsigned long>(req), arg); });
}

}  // namespace gopp::unix::detail
