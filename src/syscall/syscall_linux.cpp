// The file system, descriptor, process and resource calls of Go's
// syscall_linux.go and syscall_unix.go.
#include "internal.hpp"

#include "../runtime/liburing.hpp"
#include "../runtime/uring.hpp"

#include <gopp/runtime.hpp>

#include <fcntl.h>
#include <net/if.h>
#include <sys/file.h>
#include <sys/ioctl.h>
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

}  // namespace detail

namespace {

// A C string of s: false if it holds a NUL (Go's BytePtrFromString, which
// fails with EINVAL).
bool cstr(std::string_view s, std::string& out) {
    if (s.find('\0') != std::string_view::npos) return false;
    out.assign(s);
    return true;
}

// Runs a file system call that usually returns at once (runtime::inSyscall:
// its thread keeps its processor unless the call lasts), retrying after
// EINTR; returns its result, or -errno.
template <typename F>
long fileSys(F&& f) {
    for (;;) {
        long r;
        int e;
        {
            runtime::inSyscall b;
            r = static_cast<long>(f());
            e = errno;
        }
        if (r >= 0) return r;
        if (e != EINTR) return -e;
    }
}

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

gopp::error errOf(long r) { return r < 0 ? errnoError(static_cast<int>(-r)) : nullptr; }

std::pair<int, gopp::error> intOf(long r) {
    if (r < 0) return {-1, errnoError(static_cast<int>(-r))};
    return {static_cast<int>(r), nullptr};
}

std::pair<int, gopp::error> countOf(long r) {
    if (r < 0) return {0, errnoError(static_cast<int>(-r))};
    return {static_cast<int>(r), nullptr};
}

// A read or write of fd at off (-1: the descriptor's offset), through
// io_uring if it can; the count or -errno.
long rw(bool write, int fd, void* p, std::size_t n, int64 off) {
    auto len = static_cast<unsigned>(std::min<std::size_t>(n, std::size_t(1) << 30));
    auto uoff = static_cast<__u64>(off);
    if (write) {
        return runtime::uringOrBlocking(
            IORING_OP_WRITE, [&](io_uring_sqe* sqe) { io_uring_prep_write(sqe, fd, p, len, uoff); },
            [&] { return off < 0 ? ::write(fd, p, len) : ::pwrite(fd, p, len, off); });
    }
    return runtime::uringOrBlocking(
        IORING_OP_READ, [&](io_uring_sqe* sqe) { io_uring_prep_read(sqe, fd, p, len, uoff); },
        [&] { return off < 0 ? ::read(fd, p, len) : ::pread(fd, p, len, off); });
}

}  // namespace

// ---------------------------------------------------------------------------
// Files

gopp::error Stat(std::string_view path, Stat_t* stat) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    int e = detail::statat(AT_FDCWD, p.c_str(), stat, 0);
    return e ? errnoError(e) : nullptr;
}

gopp::error Lstat(std::string_view path, Stat_t* stat) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    int e = detail::statat(AT_FDCWD, p.c_str(), stat, AT_SYMLINK_NOFOLLOW);
    return e ? errnoError(e) : nullptr;
}

gopp::error Fstat(int fd, Stat_t* stat) {
    int e = detail::statat(fd, "", stat, AT_EMPTY_PATH);
    return e ? errnoError(e) : nullptr;
}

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

gopp::error Flock(int fd, int how) {
    // A lock that may wait is a blocking call; one that can't is not.
    if (how & LOCK_NB_) return errOf(rawSys([&] { return ::flock(fd, how); }));
    return errOf(blockingSys([&] { return ::flock(fd, how); }));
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
    long r = runtime::uringOrBlocking(
        IORING_OP_OPENAT, [&](io_uring_sqe* sqe) { io_uring_prep_openat(sqe, dirfd, p.c_str(), flags, mode); },
        [&] { return ::openat(dirfd, p.c_str(), flags, mode); });
    return intOf(r);
}

gopp::error Close(int fd) {
    // A system call the scheduler knows of, as Go's is a Syscall: closing
    // a file may wait for the disk (see poll::FD's close), and sysmon then
    // hands the P off. close(2) mustn't be retried after
    // EINTR: the descriptor is gone.
    int e;
    {
        runtime::inSyscall b;
        e = ::close(fd) < 0 ? errno : 0;
    }
    if (e != 0 && e != EINTR) return errnoError(e);
    return nullptr;
}

std::pair<int, gopp::error> Read(int fd, std::span<byte> p) { return countOf(rw(false, fd, p.data(), p.size(), -1)); }

std::pair<int, gopp::error> Write(int fd, std::span<const byte> p) {
    return countOf(rw(true, fd, const_cast<byte*>(p.data()), p.size(), -1));
}

std::pair<int, gopp::error> Pread(int fd, std::span<byte> p, int64 offset) {
    if (offset < 0) return {0, EINVAL_};
    return countOf(rw(false, fd, p.data(), p.size(), offset));
}

std::pair<int, gopp::error> Pwrite(int fd, std::span<const byte> p, int64 offset) {
    if (offset < 0) return {0, EINVAL_};
    return countOf(rw(true, fd, const_cast<byte*>(p.data()), p.size(), offset));
}

std::pair<int64, gopp::error> Seek(int fd, int64 offset, int whence) {
    off_t r = ::lseek(fd, offset, whence);
    if (r < 0) return {0, errnoError(errno)};
    return {static_cast<int64>(r), nullptr};
}

std::pair<int, gopp::error> Dup(int oldfd) { return intOf(rawSys([&] { return ::dup(oldfd); })); }

gopp::error Dup2(int oldfd, int newfd) { return errOf(rawSys([&] { return ::dup2(oldfd, newfd); })); }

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

gopp::error SetNonblock(int fd, bool nonblocking) {
    int flag = ::fcntl(fd, F_GETFL);
    if (flag < 0) return errnoError(errno);
    if (((flag & O_NONBLOCK) != 0) == nonblocking) return nullptr;
    flag = nonblocking ? flag | O_NONBLOCK : flag & ~O_NONBLOCK;
    if (::fcntl(fd, F_SETFL, flag) < 0) return errnoError(errno);
    return nullptr;
}

gopp::error Fsync(int fd) {
    return errOf(runtime::uringOrBlocking(
        IORING_OP_FSYNC, [&](io_uring_sqe* sqe) { io_uring_prep_fsync(sqe, fd, 0); }, [&] { return ::fsync(fd); }));
}

gopp::error Fdatasync(int fd) {
    return errOf(runtime::uringOrBlocking(
        IORING_OP_FSYNC, [&](io_uring_sqe* sqe) { io_uring_prep_fsync(sqe, fd, IORING_FSYNC_DATASYNC); },
        [&] { return ::fdatasync(fd); }));
}

gopp::error Ftruncate(int fd, int64 length) {
    return errOf(runtime::uringOrBlocking(
        IORING_OP_FTRUNCATE, [&](io_uring_sqe* sqe) { io_uring_prep_ftruncate(sqe, fd, length); },
        [&] { return ::ftruncate(fd, length); }));
}

gopp::error Truncate(std::string_view path, int64 length) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::truncate(p.c_str(), length); }));
}

gopp::error UtimesNano(std::string_view path, std::span<const Timespec> ts) {
    if (ts.size() != 2) return EINVAL_;
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    struct timespec t[2] = {{ts[0].Sec, ts[0].Nsec}, {ts[1].Sec, ts[1].Nsec}};
    return errOf(fileSys([&] { return ::utimensat(AT_FDCWD, p.c_str(), t, 0); }));
}

gopp::error Chmod(std::string_view path, uint32 mode) { return Fchmodat(AT_FDCWD, path, mode, 0); }

gopp::error Fchmod(int fd, uint32 mode) { return errOf(fileSys([&] { return ::fchmod(fd, mode); })); }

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

gopp::error Fchown(int fd, int uid, int gid) {
    return errOf(fileSys([&] { return ::fchown(fd, static_cast<uid_t>(uid), static_cast<gid_t>(gid)); }));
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

gopp::error Chdir(std::string_view path) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::chdir(p.c_str()); }));
}

gopp::error Fchdir(int fd) { return errOf(fileSys([&] { return ::fchdir(fd); })); }

int Umask(int mask) noexcept { return static_cast<int>(::umask(static_cast<mode_t>(mask))); }

// ---------------------------------------------------------------------------
// Resources and processes

gopp::error Getrusage(int who, Rusage* rusage) {
    struct rusage ru;
    if (::getrusage(who, &ru) < 0) return errnoError(errno);
    *rusage = Rusage{
        .Utime = {ru.ru_utime.tv_sec, ru.ru_utime.tv_usec},
        .Stime = {ru.ru_stime.tv_sec, ru.ru_stime.tv_usec},
        .Maxrss = ru.ru_maxrss,
        .Ixrss = ru.ru_ixrss,
        .Idrss = ru.ru_idrss,
        .Isrss = ru.ru_isrss,
        .Minflt = ru.ru_minflt,
        .Majflt = ru.ru_majflt,
        .Nswap = ru.ru_nswap,
        .Inblock = ru.ru_inblock,
        .Oublock = ru.ru_oublock,
        .Msgsnd = ru.ru_msgsnd,
        .Msgrcv = ru.ru_msgrcv,
        .Nsignals = ru.ru_nsignals,
        .Nvcsw = ru.ru_nvcsw,
        .Nivcsw = ru.ru_nivcsw,
    };
    return nullptr;
}

gopp::error Getrlimit(int resource, Rlimit* rlim) {
    struct rlimit r;
    if (::getrlimit(resource, &r) < 0) return errnoError(errno);
    *rlim = {r.rlim_cur, r.rlim_max};
    return nullptr;
}

gopp::error Setrlimit(int resource, const Rlimit* rlim) {
    struct rlimit r{rlim->Cur, rlim->Max};
    if (::setrlimit(resource, &r) < 0) return errnoError(errno);
    return nullptr;
}

gopp::error Gettimeofday(Timeval* tv) {
    struct timeval t;
    if (::gettimeofday(&t, nullptr) < 0) return errnoError(errno);
    *tv = {t.tv_sec, t.tv_usec};
    return nullptr;
}

int Getpagesize() noexcept { return static_cast<int>(::sysconf(_SC_PAGESIZE)); }

std::pair<int, gopp::error> Wait4(int pid, WaitStatus* wstatus, int options, Rusage* rusage) {
    int status = 0;
    struct rusage ru;
    auto call = [&] { return ::wait4(pid, &status, options, rusage ? &ru : nullptr); };
    long r = (options & WNOHANG_) ? rawSys(call) : blockingSys(call);
    if (r < 0) return {-1, errnoError(static_cast<int>(-r))};
    if (wstatus) *wstatus = WaitStatus(static_cast<uint32>(status));
    if (rusage && r > 0) {
        *rusage = Rusage{
            .Utime = {ru.ru_utime.tv_sec, ru.ru_utime.tv_usec},
            .Stime = {ru.ru_stime.tv_sec, ru.ru_stime.tv_usec},
            .Maxrss = ru.ru_maxrss,
            .Ixrss = ru.ru_ixrss,
            .Idrss = ru.ru_idrss,
            .Isrss = ru.ru_isrss,
            .Minflt = ru.ru_minflt,
            .Majflt = ru.ru_majflt,
            .Nswap = ru.ru_nswap,
            .Inblock = ru.ru_inblock,
            .Oublock = ru.ru_oublock,
            .Msgsnd = ru.ru_msgsnd,
            .Msgrcv = ru.ru_msgrcv,
            .Nsignals = ru.ru_nsignals,
            .Nvcsw = ru.ru_nvcsw,
            .Nivcsw = ru.ru_nivcsw,
        };
    }
    return {static_cast<int>(r), nullptr};
}

std::pair<int, gopp::error> Setsid() { return intOf(rawSys([] { return ::setsid(); })); }

gopp::error Setpgid(int pid, int pgid) { return errOf(rawSys([&] { return ::setpgid(pid, pgid); })); }

std::pair<int, gopp::error> Getpgid(int pid) { return intOf(rawSys([&] { return ::getpgid(pid); })); }

gopp::error Unshare(int flags) { return errOf(blockingSys([&] { return ::unshare(flags); })); }

gopp::error PivotRoot(std::string_view newroot, std::string_view putold) {
    std::string n, o;
    if (!cstr(newroot, n) || !cstr(putold, o)) return EINVAL_;
    return errOf(blockingSys([&] { return ::syscall(SYS_pivot_root, n.c_str(), o.c_str()); }));
}

std::pair<int, gopp::error> Socket(int domain, int typ, int proto) {
    return intOf(rawSys([&] { return ::socket(domain, typ, proto); }));
}

uint32 SockaddrInet4::raw(std::span<byte> buf) const {
    if (Port < 0 || Port > 0xffff || buf.size() < sizeof(sockaddr_in)) return 0;
    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(Port));
    std::memcpy(&sa.sin_addr, Addr.data(), Addr.size());
    std::memcpy(buf.data(), &sa, sizeof sa);
    return sizeof sa;
}

uint32 SockaddrInet6::raw(std::span<byte> buf) const {
    if (Port < 0 || Port > 0xffff || buf.size() < sizeof(sockaddr_in6)) return 0;
    sockaddr_in6 sa{};
    sa.sin6_family = AF_INET6;
    sa.sin6_port = htons(static_cast<uint16_t>(Port));
    sa.sin6_scope_id = ZoneId;
    std::memcpy(&sa.sin6_addr, Addr.data(), Addr.size());
    std::memcpy(buf.data(), &sa, sizeof sa);
    return sizeof sa;
}

uint32 SockaddrUnix::raw(std::span<byte> buf) const {
    sockaddr_un sa{};
    std::string_view name = Name.view();
    // As Go's: the name, NUL-terminated unless it fills sun_path; an
    // abstract name's '@' is a NUL byte.
    if (name.size() > sizeof sa.sun_path || buf.size() < sizeof sa) return 0;
    sa.sun_family = AF_UNIX;
    std::memcpy(sa.sun_path, name.data(), name.size());
    if (!name.empty() && name[0] == '@') sa.sun_path[0] = 0;
    uint32 n = static_cast<uint32>(offsetof(sockaddr_un, sun_path) + name.size());
    if (!name.empty() && name[0] != '@' && name.size() < sizeof sa.sun_path) n++;  // the NUL
    std::memcpy(buf.data(), &sa, sizeof sa);
    return n;
}

namespace {

// The Sockaddr of a struct sockaddr the kernel filled in; nil for another
// family.
ptr<Sockaddr> anyToSockaddr(const sockaddr_storage& ss, socklen_t len) {
    switch (ss.ss_family) {
    case AF_INET: {
        if (len < sizeof(sockaddr_in)) return nullptr;
        const auto* in = reinterpret_cast<const sockaddr_in*>(&ss);
        auto sa = make_ptr<SockaddrInet4>();
        sa->Port = ntohs(in->sin_port);
        std::memcpy(sa->Addr.data(), &in->sin_addr, sa->Addr.size());
        return sa;
    }
    case AF_INET6: {
        if (len < sizeof(sockaddr_in6)) return nullptr;
        const auto* in = reinterpret_cast<const sockaddr_in6*>(&ss);
        auto sa = make_ptr<SockaddrInet6>();
        sa->Port = ntohs(in->sin6_port);
        sa->ZoneId = in->sin6_scope_id;
        std::memcpy(sa->Addr.data(), &in->sin6_addr, sa->Addr.size());
        return sa;
    }
    case AF_UNIX: {
        const auto* un = reinterpret_cast<const sockaddr_un*>(&ss);
        auto sa = make_ptr<SockaddrUnix>();
        std::size_t n = len > offsetof(sockaddr_un, sun_path) ? len - offsetof(sockaddr_un, sun_path) : 0;
        std::string name(un->sun_path, std::min(n, sizeof un->sun_path));
        if (!name.empty() && name[0] == 0) {
            name[0] = '@';  // an abstract name
        } else if (auto nul = name.find('\0'); nul != std::string::npos) {
            name.resize(nul);
        }
        sa->Name = string(name);
        return sa;
    }
    }
    return nullptr;
}

}  // namespace

gopp::error Bind(int fd, const Sockaddr& sa) {
    sockaddr_storage ss{};
    std::span<byte> buf(reinterpret_cast<byte*>(&ss), sizeof ss);
    uint32 n = sa.raw(buf);
    if (n == 0) return EINVAL_;
    return errOf(rawSys([&] { return ::bind(fd, reinterpret_cast<const sockaddr*>(&ss), n); }));
}

std::tuple<int, ptr<Sockaddr>, gopp::error> Recvfrom(int fd, std::span<byte> p, int flags) {
    sockaddr_storage ss{};
    socklen_t len = sizeof ss;
    long r = blockingSys([&] { return ::recvfrom(fd, p.data(), p.size(), flags, reinterpret_cast<sockaddr*>(&ss), &len); });
    if (r < 0) return {0, nullptr, errnoError(static_cast<int>(-r))};
    return {static_cast<int>(r), anyToSockaddr(ss, len), nullptr};
}

gopp::error Sendto(int fd, std::span<const byte> p, int flags, const Sockaddr& to) {
    sockaddr_storage ss{};
    std::span<byte> buf(reinterpret_cast<byte*>(&ss), sizeof ss);
    uint32 n = to.raw(buf);
    if (n == 0) return EINVAL_;
    long r = blockingSys([&] { return ::sendto(fd, p.data(), p.size(), flags, reinterpret_cast<const sockaddr*>(&ss), n); });
    return errOf(r);
}

gopp::error Exec(std::string_view argv0, std::span<const string> argv, std::span<const string> envv) {
    std::string a0;
    if (!cstr(argv0, a0)) return EINVAL_;
    std::vector<std::string> args, env;
    for (const auto& a : argv) {
        if (!cstr(a.view(), args.emplace_back())) return EINVAL_;
    }
    for (const auto& e : envv) {
        if (!cstr(e.view(), env.emplace_back())) return EINVAL_;
    }
    std::vector<char*> argp, envp;
    for (auto& a : args) argp.push_back(a.data());
    argp.push_back(nullptr);
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    ::execve(a0.c_str(), argp.data(), envp.data());
    return errnoError(errno);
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
