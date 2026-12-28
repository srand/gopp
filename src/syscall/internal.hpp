// The insides of syscall on Linux and macOS: Stat_t's, shared with
// internal/poll and os, and what the sources of the package share.
#pragma once

#include "../runtime/fileio.hpp"

#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include <sys/stat.h>

#include <cerrno>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gopp::syscall::detail {

#if defined(__linux__)
// Stat_t from struct statx.
void fromStatx(const struct statx& x, Stat_t* st) noexcept;
#endif
// Stat_t from struct stat.
void fromStat(const struct stat& s, Stat_t* st) noexcept;

// fstatat(2), through io_uring's statx if it can, and as a blocking call
// otherwise; returns 0 or the errno.
int statat(int dirfd, const char* name, Stat_t* st, int flags) noexcept;
// Likewise fstat(2).
int statfd(int fd, Stat_t* st) noexcept;

// A C string of s: false if it holds a NUL (Go's BytePtrFromString, which
// fails with EINVAL).
inline bool cstr(std::string_view s, std::string& out) {
    if (s.find('\0') != std::string_view::npos) return false;
    out.assign(s);
    return true;
}

// NUL-terminated copies of strings, and pointers to them; false if one
// holds a NUL (Go's SlicePtrFromStrings).
struct cstrings {
    std::vector<std::string> s;
    std::vector<char*> p;

    bool assign(std::span<const string> v) {
        s.reserve(v.size());
        for (const string& x : v) {
            if (x.find('\0') != string::npos) return false;
            s.emplace_back(x.view());
        }
        for (auto& x : s) p.push_back(x.data());
        p.push_back(nullptr);
        return true;
    }
};

// Runs a call that may wait as a blocking call, retrying after EINTR;
// returns its result, or -errno.
template <typename F>
long blockingSys(F&& f) {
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
long rawSys(F&& f) {
    for (;;) {
        long r = static_cast<long>(f());
        if (r >= 0) return r;
        if (errno != EINTR) return -errno;
    }
}

inline gopp::error errOf(long r) { return r < 0 ? errnoError(static_cast<int>(-r)) : nullptr; }

inline std::pair<int, gopp::error> intOf(long r) {
    if (r < 0) return {-1, errnoError(static_cast<int>(-r))};
    return {static_cast<int>(r), nullptr};
}

inline std::pair<int, gopp::error> countOf(long r) {
    if (r < 0) return {0, errnoError(static_cast<int>(-r))};
    return {static_cast<int>(r), nullptr};
}

}  // namespace gopp::syscall::detail
