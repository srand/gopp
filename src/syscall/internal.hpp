// The insides of syscall's Stat_t, shared with internal/poll and os.
#pragma once

#include <gopp/syscall.hpp>

#include <sys/stat.h>

namespace gopp::syscall::detail {

// Stat_t from struct statx and from struct stat.
void fromStatx(const struct statx& x, Stat_t* st) noexcept;
void fromStat(const struct stat& s, Stat_t* st) noexcept;

// fstatat(2), through io_uring's statx if it can, and as a blocking call
// otherwise; returns 0 or the errno.
int statat(int dirfd, const char* name, Stat_t* st, int flags) noexcept;

}  // namespace gopp::syscall::detail
