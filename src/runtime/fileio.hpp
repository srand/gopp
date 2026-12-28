// The file system calls that can wait for a disk, for internal/poll, os and
// syscall: on Linux through io_uring when it's worth it (uring.hpp),
// elsewhere as blocking calls. They retry after EINTR, and return the
// call's result, or -errno.
#pragma once

#include <gopp/runtime.hpp>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdio>

#if defined(__linux__)
#include "liburing.hpp"
#include "uring.hpp"
#endif

namespace gopp::runtime {

// Runs a file system call, one that usually returns at once (inSyscall:
// its thread keeps its processor unless the call lasts).
template <typename F>
long fileSys(F&& f) {
    for (;;) {
        long r;
        int e;
        {
            inSyscall b;
            r = static_cast<long>(f());
            e = errno;  // before exitsyscall, which may move the fiber
        }
        if (r >= 0) return r;
        if (e != EINTR) return -e;
    }
}

#if defined(__linux__)

// off is the offset, or -1 for the descriptor's. Without useUring it's a
// plain system call, which honors O_NONBLOCK.
inline long fileRead(int fd, void* p, std::size_t n, int64 off, bool useUring = true) {
    return uringOrBlocking(
        useUring ? IORING_OP_READ : -1,
        [&](io_uring_sqe* sqe) { io_uring_prep_read(sqe, fd, p, static_cast<unsigned>(n), static_cast<__u64>(off)); },
        [&] { return off < 0 ? ::read(fd, p, n) : ::pread(fd, p, n, off); });
}

inline long fileWrite(int fd, const void* p, std::size_t n, int64 off, bool useUring = true) {
    return uringOrBlocking(
        useUring ? IORING_OP_WRITE : -1,
        [&](io_uring_sqe* sqe) { io_uring_prep_write(sqe, fd, p, static_cast<unsigned>(n), static_cast<__u64>(off)); },
        [&] { return off < 0 ? ::write(fd, p, n) : ::pwrite(fd, p, n, off); });
}

inline long fileOpenat(int dirfd, const char* path, int flags, mode_t mode) {
    return uringOrBlocking(
        IORING_OP_OPENAT, [&](io_uring_sqe* sqe) { io_uring_prep_openat(sqe, dirfd, path, flags, mode); },
        [&] { return ::openat(dirfd, path, flags, mode); });
}

inline long fileFtruncate(int fd, int64 size) {
    return uringOrBlocking(
        IORING_OP_FTRUNCATE, [&](io_uring_sqe* sqe) { io_uring_prep_ftruncate(sqe, fd, size); },
        [&] { return ::ftruncate(fd, size); });
}

inline long fileFsync(int fd) {
    return uringOrBlocking(
        IORING_OP_FSYNC, [&](io_uring_sqe* sqe) { io_uring_prep_fsync(sqe, fd, 0); }, [&] { return ::fsync(fd); });
}

inline long fileFdatasync(int fd) {
    return uringOrBlocking(
        IORING_OP_FSYNC, [&](io_uring_sqe* sqe) { io_uring_prep_fsync(sqe, fd, IORING_FSYNC_DATASYNC); },
        [&] { return ::fdatasync(fd); });
}

inline long fileUnlinkat(int dirfd, const char* path, int flags) {
    return uringOrBlocking(
        IORING_OP_UNLINKAT, [&](io_uring_sqe* sqe) { io_uring_prep_unlinkat(sqe, dirfd, path, flags); },
        [&] { return ::unlinkat(dirfd, path, flags); });
}

inline long fileMkdir(const char* path, mode_t mode) {
    return uringOrBlocking(
        IORING_OP_MKDIRAT, [&](io_uring_sqe* sqe) { io_uring_prep_mkdirat(sqe, AT_FDCWD, path, mode); },
        [&] { return ::mkdir(path, mode); });
}

inline long fileRename(const char* oldpath, const char* newpath) {
    return uringOrBlocking(
        IORING_OP_RENAMEAT,
        [&](io_uring_sqe* sqe) { io_uring_prep_renameat(sqe, AT_FDCWD, oldpath, AT_FDCWD, newpath, 0); },
        [&] { return ::rename(oldpath, newpath); });
}

inline long fileLink(const char* oldpath, const char* newpath) {
    return uringOrBlocking(
        IORING_OP_LINKAT,
        [&](io_uring_sqe* sqe) { io_uring_prep_linkat(sqe, AT_FDCWD, oldpath, AT_FDCWD, newpath, 0); },
        [&] { return ::link(oldpath, newpath); });
}

inline long fileSymlink(const char* target, const char* newpath) {
    return uringOrBlocking(
        IORING_OP_SYMLINKAT, [&](io_uring_sqe* sqe) { io_uring_prep_symlinkat(sqe, target, AT_FDCWD, newpath); },
        [&] { return ::symlink(target, newpath); });
}

#else

inline long fileRead(int fd, void* p, std::size_t n, int64 off, bool = true) {
    return fileSys([&] { return off < 0 ? ::read(fd, p, n) : ::pread(fd, p, n, off); });
}

inline long fileWrite(int fd, const void* p, std::size_t n, int64 off, bool = true) {
    return fileSys([&] { return off < 0 ? ::write(fd, p, n) : ::pwrite(fd, p, n, off); });
}

inline long fileOpenat(int dirfd, const char* path, int flags, mode_t mode) {
    return fileSys([&] { return ::openat(dirfd, path, flags, mode); });
}

inline long fileFtruncate(int fd, int64 size) {
    return fileSys([&] { return ::ftruncate(fd, size); });
}

inline long fileUnlinkat(int dirfd, const char* path, int flags) {
    return fileSys([&] { return ::unlinkat(dirfd, path, flags); });
}

inline long fileMkdir(const char* path, mode_t mode) {
    return fileSys([&] { return ::mkdir(path, mode); });
}

inline long fileRename(const char* oldpath, const char* newpath) {
    return fileSys([&] { return ::rename(oldpath, newpath); });
}

inline long fileLink(const char* oldpath, const char* newpath) {
    return fileSys([&] { return ::link(oldpath, newpath); });
}

inline long fileSymlink(const char* target, const char* newpath) {
    return fileSys([&] { return ::symlink(target, newpath); });
}

#endif

}  // namespace gopp::runtime
