// The calls of Go's syscall_linux.go that are Linux's own, or that other
// systems make in another way; syscall_unix.cpp has the rest.
#include "internal.hpp"

#include <gopp/runtime.hpp>

#include <fcntl.h>
#include <net/if.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <sched.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>

#ifndef SYS_faccessat2
#define SYS_faccessat2 439
#endif
#ifndef SYS_fchmodat2
#define SYS_fchmodat2 452
#endif

namespace gopp::syscall {

// The constants are Linux's.
static_assert(O_RDONLY_ == O_RDONLY && O_WRONLY_ == O_WRONLY && O_RDWR_ == O_RDWR && O_CREAT_ == O_CREAT &&
              O_EXCL_ == O_EXCL && O_NOCTTY_ == O_NOCTTY && O_TRUNC_ == O_TRUNC && O_APPEND_ == O_APPEND &&
              O_NONBLOCK_ == O_NONBLOCK && O_DSYNC_ == O_DSYNC && O_ASYNC_ == O_ASYNC && O_DIRECT_ == O_DIRECT &&
              O_DIRECTORY_ == O_DIRECTORY && O_NOFOLLOW_ == O_NOFOLLOW && O_NOATIME_ == O_NOATIME &&
              O_CLOEXEC_ == O_CLOEXEC && O_SYNC_ == O_SYNC);
static_assert(S_IFMT_ == S_IFMT && S_IFSOCK_ == S_IFSOCK && S_IFLNK_ == S_IFLNK && S_IFREG_ == S_IFREG &&
              S_IFBLK_ == S_IFBLK && S_IFDIR_ == S_IFDIR && S_IFCHR_ == S_IFCHR && S_IFIFO_ == S_IFIFO &&
              S_ISUID_ == S_ISUID && S_ISGID_ == S_ISGID && S_ISVTX_ == S_ISVTX);
static_assert(LOCK_SH_ == LOCK_SH && LOCK_EX_ == LOCK_EX && LOCK_NB_ == LOCK_NB && LOCK_UN_ == LOCK_UN);
static_assert(F_OK_ == F_OK && F_GETFD_ == F_GETFD && F_SETFD_ == F_SETFD && F_GETFL_ == F_GETFL &&
              F_SETFL_ == F_SETFL && F_DUPFD_CLOEXEC_ == F_DUPFD_CLOEXEC && FD_CLOEXEC_ == FD_CLOEXEC);
static_assert(WNOHANG_ == WNOHANG && WUNTRACED_ == WUNTRACED && WEXITED_ == WEXITED && WCONTINUED_ == WCONTINUED &&
              WNOWAIT_ == WNOWAIT && WALL_ == static_cast<int>(__WALL) && WCLONE_ == static_cast<int>(__WCLONE));
static_assert(RUSAGE_SELF_ == RUSAGE_SELF && RUSAGE_CHILDREN_ == RUSAGE_CHILDREN && RUSAGE_THREAD_ == RUSAGE_THREAD);
static_assert(RLIMIT_NOFILE_ == RLIMIT_NOFILE && RLIMIT_AS_ == RLIMIT_AS && RLIMIT_CORE_ == RLIMIT_CORE &&
              RLIMIT_STACK_ == RLIMIT_STACK && RLIMIT_CPU_ == RLIMIT_CPU && RLIM_INFINITY_ == RLIM_INFINITY);
static_assert(AF_UNIX_ == AF_UNIX && AF_INET_ == AF_INET && AF_INET6_ == AF_INET6 && AF_NETLINK_ == AF_NETLINK &&
              SOCK_STREAM_ == SOCK_STREAM && SOCK_DGRAM_ == SOCK_DGRAM && SOCK_CLOEXEC_ == SOCK_CLOEXEC &&
              SOCK_NONBLOCK_ == SOCK_NONBLOCK);
static_assert(TCGETS_ == TCGETS && TCSETS_ == TCSETS && TIOCGWINSZ_ == TIOCGWINSZ && TIOCSWINSZ_ == TIOCSWINSZ &&
              TIOCSCTTY_ == TIOCSCTTY && TIOCGPTN_ == TIOCGPTN && TIOCSPTLCK_ == TIOCSPTLCK &&
              TIOCNOTTY_ == TIOCNOTTY && SIOCGIFFLAGS_ == SIOCGIFFLAGS && SIOCSIFFLAGS_ == SIOCSIFFLAGS);
static_assert(IFNAMSIZ_ == IFNAMSIZ && IFF_UP_ == IFF_UP && IFF_RUNNING_ == IFF_RUNNING &&
              IFF_LOOPBACK_ == IFF_LOOPBACK);
static_assert(MS_RDONLY_ == MS_RDONLY && MS_BIND_ == MS_BIND && MS_REC_ == MS_REC && MS_PRIVATE_ == MS_PRIVATE &&
              MS_SHARED_ == MS_SHARED && MNT_FORCE_ == MNT_FORCE && MNT_DETACH_ == MNT_DETACH);
static_assert(MS_RELATIME_ == MS_RELATIME && MS_STRICTATIME_ == MS_STRICTATIME && MS_UNBINDABLE_ == MS_UNBINDABLE &&
              MS_SILENT_ == MS_SILENT && MS_DIRSYNC_ == MS_DIRSYNC && MS_MANDLOCK_ == MS_MANDLOCK);

namespace detail {

void fromStatx(const struct statx& x, Stat_t* st) noexcept {
    *st = Stat_t{};
    st->Dev = makedev(x.stx_dev_major, x.stx_dev_minor);
    st->Ino = x.stx_ino;
    st->Nlink = x.stx_nlink;
    st->Mode = x.stx_mode;
    st->Uid = x.stx_uid;
    st->Gid = x.stx_gid;
    st->Rdev = makedev(x.stx_rdev_major, x.stx_rdev_minor);
    st->Size = static_cast<int64>(x.stx_size);
    st->Blksize = x.stx_blksize;
    st->Blocks = static_cast<int64>(x.stx_blocks);
    st->Atim = {x.stx_atime.tv_sec, x.stx_atime.tv_nsec};
    st->Mtim = {x.stx_mtime.tv_sec, x.stx_mtime.tv_nsec};
    st->Ctim = {x.stx_ctime.tv_sec, x.stx_ctime.tv_nsec};
}

void fromStat(const struct stat& s, Stat_t* st) noexcept {
    *st = Stat_t{};
    st->Dev = s.st_dev;
    st->Ino = s.st_ino;
    st->Nlink = s.st_nlink;
    st->Mode = s.st_mode;
    st->Uid = s.st_uid;
    st->Gid = s.st_gid;
    st->Rdev = s.st_rdev;
    st->Size = s.st_size;
    st->Blksize = s.st_blksize;
    st->Blocks = s.st_blocks;
    st->Atim = {s.st_atim.tv_sec, s.st_atim.tv_nsec};
    st->Mtim = {s.st_mtim.tv_sec, s.st_mtim.tv_nsec};
    st->Ctim = {s.st_ctim.tv_sec, s.st_ctim.tv_nsec};
}

int statat(int dirfd, const char* name, Stat_t* st, int flags) noexcept {
    if (!runtime::uringWorth(IORING_OP_STATX)) {
        for (;;) {
            struct stat s;
            int r, e;
            {
                runtime::inSyscall b;
                r = ::fstatat(dirfd, name, &s, flags);
                e = errno;
            }
            if (r == 0) {
                fromStat(s, st);
                return 0;
            }
            if (e != EINTR) return e;
        }
    }
    struct statx x;
    for (;;) {
        int r = runtime::uring([&](io_uring_sqe* sqe) {
            io_uring_prep_statx(sqe, dirfd, name, flags, STATX_BASIC_STATS, &x);
        });
        if (r == 0) {
            fromStatx(x, st);
            return 0;
        }
        if (r != -EINTR) return -r;
    }
}

int statfd(int fd, Stat_t* st) noexcept { return statat(fd, "", st, AT_EMPTY_PATH); }

}  // namespace detail

using detail::blockingSys;
using detail::cstr;
using detail::errOf;
using detail::intOf;
using detail::rawSys;
using runtime::fileSys;

// ---------------------------------------------------------------------------
// Files

namespace {

void fromStatfs(const struct statfs& s, Statfs_t* buf) {
    *buf = Statfs_t{};
    buf->Type = static_cast<int64>(s.f_type);
    buf->Bsize = static_cast<int64>(s.f_bsize);
    buf->Blocks = s.f_blocks;
    buf->Bfree = s.f_bfree;
    buf->Bavail = s.f_bavail;
    buf->Files = s.f_files;
    buf->Ffree = s.f_ffree;
    std::memcpy(buf->Fsid.X__val, &s.f_fsid, sizeof(buf->Fsid.X__val));
    buf->Namelen = static_cast<int64>(s.f_namelen);
    buf->Frsize = static_cast<int64>(s.f_frsize);
    buf->Flags = static_cast<int64>(s.f_flags);
}

}  // namespace

gopp::error Statfs(std::string_view path, Statfs_t* buf) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    struct statfs s;
    if (gopp::error err = errOf(fileSys([&] { return ::statfs(p.c_str(), &s); }))) return err;
    fromStatfs(s, buf);
    return nullptr;
}

gopp::error Fstatfs(int fd, Statfs_t* buf) {
    struct statfs s;
    if (gopp::error err = errOf(fileSys([&] { return ::fstatfs(fd, &s); }))) return err;
    fromStatfs(s, buf);
    return nullptr;
}

gopp::error Mkfifo(std::string_view path, uint32 mode) { return Mknod(path, mode | S_IFIFO_, 0); }

gopp::error Mknod(std::string_view path, uint32 mode, int dev) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::mknodat(AT_FDCWD, p.c_str(), mode, static_cast<dev_t>(dev)); }));
}

std::pair<int, gopp::error> Open(std::string_view path, int mode, uint32 perm) {
    return Openat(AT_FDCWD, path, mode | O_LARGEFILE_, perm);
}

std::pair<int, gopp::error> Openat(int dirfd, std::string_view path, int flags, uint32 mode) {
    std::string p;
    if (!cstr(path, p)) return {-1, EINVAL_};
    return intOf(runtime::fileOpenat(dirfd, p.c_str(), flags, mode));
}

gopp::error Dup3(int oldfd, int newfd, int flags) {
    return errOf(rawSys([&] { return ::syscall(SYS_dup3, oldfd, newfd, flags); }));
}

gopp::error Pipe(std::span<int> p) { return Pipe2(p, 0); }

gopp::error Pipe2(std::span<int> p, int flags) {
    if (p.size() != 2) return EINVAL_;
    int fds[2];
    if (gopp::error err = errOf(rawSys([&] { return ::pipe2(fds, flags); }))) return err;
    p[0] = fds[0];
    p[1] = fds[1];
    return nullptr;
}

gopp::error Fsync(int fd) { return errOf(runtime::fileFsync(fd)); }

gopp::error Fdatasync(int fd) { return errOf(runtime::fileFdatasync(fd)); }

gopp::error Chmod(std::string_view path, uint32 mode) { return Fchmodat(AT_FDCWD, path, mode, 0); }

gopp::error Fchmodat(int dirfd, std::string_view path, uint32 mode, int flags) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    if (flags == 0) return errOf(fileSys([&] { return ::syscall(SYS_fchmodat, dirfd, p.c_str(), mode); }));
    // Linux's fchmodat doesn't take flags, but fchmodat2 does.
    long r = fileSys([&] { return ::syscall(SYS_fchmodat2, dirfd, p.c_str(), mode, flags); });
    if (r == -ENOSYS) {
        // fchmodat2 isn't available. If the flags are known to be valid,
        // return EOPNOTSUPP to indicate that fchmodat doesn't support them.
        if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) return EINVAL_;
        if (flags & (AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) return EOPNOTSUPP_;
    }
    return errOf(r);
}

gopp::error Access(std::string_view path, uint32 mode) { return Faccessat(AT_FDCWD, path, mode, 0); }

namespace {

bool isGroupMember(int gid) {
    int n = ::getgroups(0, nullptr);
    if (n <= 0) return false;
    std::vector<gid_t> groups(static_cast<std::size_t>(n));
    n = ::getgroups(n, groups.data());
    for (int i = 0; i < n; ++i) {
        if (static_cast<int>(groups[static_cast<std::size_t>(i)]) == gid) return true;
    }
    return false;
}

bool isCapDacOverrideSet() {
    struct {
        uint32 version;
        int pid;
    } hdr{0x20080522, 0};  // _LINUX_CAPABILITY_VERSION_3
    struct {
        uint32 effective, permitted, inheritable;
    } data[2]{};
    return ::syscall(SYS_capget, &hdr, data) == 0 && (data[0].effective & (1u << 1)) != 0;  // CAP_DAC_OVERRIDE
}

}  // namespace

gopp::error Faccessat(int dirfd, std::string_view path, uint32 mode, int flags) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    if (flags == 0) return errOf(fileSys([&] { return ::syscall(SYS_faccessat, dirfd, p.c_str(), mode); }));

    // Attempt to use the newer faccessat2, which supports flags directly,
    // falling back if it doesn't exist.
    long r = fileSys([&] { return ::syscall(SYS_faccessat2, dirfd, p.c_str(), mode, flags); });
    if (r != -ENOSYS && r != -EPERM) return errOf(r);

    // The Linux kernel faccessat system call does not take any flags.
    // The glibc faccessat implements the flags itself; see
    // https://sourceware.org/git/?p=glibc.git;a=blob;f=sysdeps/unix/sysv/linux/faccessat.c;hb=HEAD
    // Because people naturally expect syscall.Faccessat to act
    // like C faccessat, we do the same.
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EACCESS)) return EINVAL_;

    Stat_t st;
    if (int e = detail::statat(dirfd, p.c_str(), &st, flags & AT_SYMLINK_NOFOLLOW)) return errnoError(e);

    mode &= 7;
    if (mode == 0) return nullptr;

    // Fallback to checking permission bits.
    int uid;
    if (flags & AT_EACCESS) {
        uid = Geteuid();
        // If CAP_DAC_OVERRIDE is set, file access check is done by the
        // kernel in the same way as for root.
        if (uid != 0 && isCapDacOverrideSet()) uid = 0;
    } else {
        uid = Getuid();
    }

    if (uid == 0) {
        // Root can read and write any file.
        if ((mode & 1) == 0) return nullptr;
        // Root can execute any file that anybody can execute.
        if (st.Mode & 0111) return nullptr;
        return EACCES_;
    }

    uint32 fmode;
    if (uint32(uid) == st.Uid) {
        fmode = (st.Mode >> 6) & 7;
    } else {
        int gid = (flags & AT_EACCESS) ? Getegid() : Getgid();
        if (uint32(gid) == st.Gid || isGroupMember(int(st.Gid))) {
            fmode = (st.Mode >> 3) & 7;
        } else {
            fmode = st.Mode & 7;
        }
    }
    if ((fmode & mode) == mode) return nullptr;
    return EACCES_;
}

// ---------------------------------------------------------------------------
// Namespaces, mounts and system calls by number

gopp::error Unshare(int flags) { return errOf(blockingSys([&] { return ::unshare(flags); })); }

gopp::error PivotRoot(std::string_view newroot, std::string_view putold) {
    std::string n, o;
    if (!cstr(newroot, n) || !cstr(putold, o)) return EINVAL_;
    return errOf(blockingSys([&] { return ::syscall(SYS_pivot_root, n.c_str(), o.c_str()); }));
}

gopp::error Mount(std::string_view source, std::string_view target, std::string_view fstype, uintptr flags,
                  std::string_view data) {
    std::string src, tgt, fst, dat;
    if (!cstr(source, src) || !cstr(target, tgt) || !cstr(fstype, fst) || !cstr(data, dat)) return EINVAL_;
    // Certain file systems get rather angry and EINVAL if you give them an
    // empty string of data, rather than NULL.
    const void* datap = data.empty() ? nullptr : dat.c_str();
    return errOf(blockingSys([&] { return ::mount(src.c_str(), tgt.c_str(), fst.c_str(), flags, datap); }));
}

gopp::error Unmount(std::string_view target, int flags) {
    std::string tgt;
    if (!cstr(target, tgt)) return EINVAL_;
    return errOf(blockingSys([&] { return ::umount2(tgt.c_str(), flags); }));
}

std::tuple<uintptr, uintptr, gopp::error> Syscall(uintptr trap, uintptr a1, uintptr a2, uintptr a3) {
    return Syscall6(trap, a1, a2, a3, 0, 0, 0);
}

std::tuple<uintptr, uintptr, gopp::error> Syscall6(uintptr trap, uintptr a1, uintptr a2, uintptr a3, uintptr a4,
                                                   uintptr a5, uintptr a6) {
    long r;
    int e;
    {
        runtime::inSyscall b;  // as Go's Syscall: entersyscall
        r = ::syscall(static_cast<long>(trap), a1, a2, a3, a4, a5, a6);
        e = errno;
    }
    if (r == -1) return {~uintptr(0), 0, errnoError(e)};
    return {static_cast<uintptr>(r), 0, nullptr};
}

std::tuple<uintptr, uintptr, gopp::error> RawSyscall(uintptr trap, uintptr a1, uintptr a2, uintptr a3) noexcept {
    return RawSyscall6(trap, a1, a2, a3, 0, 0, 0);
}

std::tuple<uintptr, uintptr, gopp::error> RawSyscall6(uintptr trap, uintptr a1, uintptr a2, uintptr a3, uintptr a4,
                                                      uintptr a5, uintptr a6) noexcept {
    long r = ::syscall(static_cast<long>(trap), a1, a2, a3, a4, a5, a6);
    if (r == -1) return {~uintptr(0), 0, errnoError(errno)};
    return {static_cast<uintptr>(r), 0, nullptr};
}

}  // namespace gopp::syscall
