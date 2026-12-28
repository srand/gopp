// The calls of Go's syscall_darwin.go that macOS makes in its own way;
// syscall_unix.cpp has those it shares with Linux. Through libSystem, as
// Go's: macOS' system calls have no stable numbers.
#if defined(__APPLE__)

#include "internal.hpp"

#include <gopp/runtime.hpp>

#include <fcntl.h>
#include <net/if.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/ttycom.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <iterator>
#include <string>

namespace gopp::syscall {

// The constants are macOS'.
static_assert(O_RDONLY_ == O_RDONLY && O_WRONLY_ == O_WRONLY && O_RDWR_ == O_RDWR && O_ACCMODE_ == O_ACCMODE &&
              O_CREAT_ == O_CREAT && O_EXCL_ == O_EXCL && O_NOCTTY_ == O_NOCTTY && O_TRUNC_ == O_TRUNC &&
              O_APPEND_ == O_APPEND && O_NONBLOCK_ == O_NONBLOCK && O_DSYNC_ == O_DSYNC && O_ASYNC_ == O_ASYNC &&
              O_DIRECTORY_ == O_DIRECTORY && O_NOFOLLOW_ == O_NOFOLLOW && O_CLOEXEC_ == O_CLOEXEC &&
              O_SYNC_ == O_SYNC && O_EVTONLY_ == O_EVTONLY && O_SYMLINK_ == O_SYMLINK && O_SHLOCK_ == O_SHLOCK &&
              O_EXLOCK_ == O_EXLOCK);
static_assert(S_IFMT_ == S_IFMT && S_IFSOCK_ == S_IFSOCK && S_IFLNK_ == S_IFLNK && S_IFREG_ == S_IFREG &&
              S_IFBLK_ == S_IFBLK && S_IFDIR_ == S_IFDIR && S_IFCHR_ == S_IFCHR && S_IFIFO_ == S_IFIFO &&
              S_ISUID_ == S_ISUID && S_ISGID_ == S_ISGID && S_ISVTX_ == S_ISVTX);
static_assert(LOCK_SH_ == LOCK_SH && LOCK_EX_ == LOCK_EX && LOCK_NB_ == LOCK_NB && LOCK_UN_ == LOCK_UN);
static_assert(F_OK_ == F_OK && F_GETFD_ == F_GETFD && F_SETFD_ == F_SETFD && F_GETFL_ == F_GETFL &&
              F_SETFL_ == F_SETFL && F_DUPFD_CLOEXEC_ == F_DUPFD_CLOEXEC && F_FULLFSYNC_ == F_FULLFSYNC &&
              F_NOCACHE_ == F_NOCACHE && FD_CLOEXEC_ == FD_CLOEXEC);
static_assert(WNOHANG_ == WNOHANG && WUNTRACED_ == WUNTRACED && WEXITED_ == WEXITED && WSTOPPED_ == WSTOPPED &&
              WCONTINUED_ == WCONTINUED && WNOWAIT_ == WNOWAIT);
static_assert(RUSAGE_SELF_ == RUSAGE_SELF && RUSAGE_CHILDREN_ == RUSAGE_CHILDREN);
static_assert(RLIMIT_NOFILE_ == RLIMIT_NOFILE && RLIMIT_AS_ == RLIMIT_AS && RLIMIT_CORE_ == RLIMIT_CORE &&
              RLIMIT_DATA_ == RLIMIT_DATA && RLIMIT_FSIZE_ == RLIMIT_FSIZE && RLIMIT_STACK_ == RLIMIT_STACK &&
              RLIMIT_CPU_ == RLIMIT_CPU && RLIM_INFINITY_ == RLIM_INFINITY);
static_assert(AF_UNIX_ == AF_UNIX && AF_INET_ == AF_INET && AF_INET6_ == AF_INET6 && AF_ROUTE_ == AF_ROUTE &&
              AF_LINK_ == AF_LINK && SOCK_STREAM_ == SOCK_STREAM && SOCK_DGRAM_ == SOCK_DGRAM &&
              SOCK_RAW_ == SOCK_RAW && SOCK_SEQPACKET_ == SOCK_SEQPACKET);
static_assert(TIOCGETA_ == TIOCGETA && TIOCSETA_ == TIOCSETA && TIOCGWINSZ_ == TIOCGWINSZ &&
              TIOCSWINSZ_ == TIOCSWINSZ && TIOCSCTTY_ == TIOCSCTTY && TIOCNOTTY_ == TIOCNOTTY &&
              TIOCGPGRP_ == TIOCGPGRP && TIOCSPGRP_ == TIOCSPGRP && TIOCOUTQ_ == TIOCOUTQ &&
              SIOCGIFFLAGS_ == SIOCGIFFLAGS && SIOCSIFFLAGS_ == SIOCSIFFLAGS);
static_assert(IFNAMSIZ_ == IFNAMSIZ && IFF_UP_ == IFF_UP && IFF_RUNNING_ == IFF_RUNNING &&
              IFF_LOOPBACK_ == IFF_LOOPBACK && IFF_MULTICAST_ == IFF_MULTICAST);
static_assert(sizeof(Stat_t) == sizeof(struct stat) && sizeof(Rusage) == sizeof(struct rusage));

namespace detail {

void fromStat(const struct stat& s, Stat_t* st) noexcept {
    *st = Stat_t{};
    st->Dev = s.st_dev;
    st->Mode = s.st_mode;
    st->Nlink = s.st_nlink;
    st->Ino = s.st_ino;
    st->Uid = s.st_uid;
    st->Gid = s.st_gid;
    st->Rdev = s.st_rdev;
    st->Atimespec = {s.st_atimespec.tv_sec, s.st_atimespec.tv_nsec};
    st->Mtimespec = {s.st_mtimespec.tv_sec, s.st_mtimespec.tv_nsec};
    st->Ctimespec = {s.st_ctimespec.tv_sec, s.st_ctimespec.tv_nsec};
    st->Birthtimespec = {s.st_birthtimespec.tv_sec, s.st_birthtimespec.tv_nsec};
    st->Size = s.st_size;
    st->Blocks = s.st_blocks;
    st->Blksize = s.st_blksize;
    st->Flags = s.st_flags;
    st->Gen = s.st_gen;
}

int statat(int dirfd, const char* name, Stat_t* st, int flags) noexcept {
    struct stat s;
    long r = runtime::fileSys([&] { return ::fstatat(dirfd, name, &s, flags); });
    if (r < 0) return static_cast<int>(-r);
    fromStat(s, st);
    return 0;
}

int statfd(int fd, Stat_t* st) noexcept {
    struct stat s;
    long r = runtime::fileSys([&] { return ::fstat(fd, &s); });
    if (r < 0) return static_cast<int>(-r);
    fromStat(s, st);
    return 0;
}

}  // namespace detail

using detail::blockingSys;
using detail::cstr;
using detail::errOf;
using detail::intOf;
using detail::rawSys;
using runtime::fileSys;

namespace {

void fromStatfs(const struct statfs& s, Statfs_t* buf) {
    *buf = Statfs_t{};
    buf->Bsize = s.f_bsize;
    buf->Iosize = s.f_iosize;
    buf->Blocks = s.f_blocks;
    buf->Bfree = s.f_bfree;
    buf->Bavail = s.f_bavail;
    buf->Files = s.f_files;
    buf->Ffree = s.f_ffree;
    std::memcpy(buf->Fsid.Val, &s.f_fsid, sizeof(buf->Fsid.Val));
    buf->Owner = s.f_owner;
    buf->Type = s.f_type;
    buf->Flags = s.f_flags;
    buf->Fssubtype = s.f_fssubtype;
    static_assert(sizeof(buf->Fstypename) == sizeof(s.f_fstypename) &&
                  sizeof(buf->Mntonname) == sizeof(s.f_mntonname) &&
                  sizeof(buf->Mntfromname) == sizeof(s.f_mntfromname));
    std::memcpy(buf->Fstypename, s.f_fstypename, sizeof(buf->Fstypename));
    std::memcpy(buf->Mntonname, s.f_mntonname, sizeof(buf->Mntonname));
    std::memcpy(buf->Mntfromname, s.f_mntfromname, sizeof(buf->Mntfromname));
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

gopp::error Mkfifo(std::string_view path, uint32 mode) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::mkfifo(p.c_str(), static_cast<mode_t>(mode)); }));
}

gopp::error Mknod(std::string_view path, uint32 mode, int dev) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::mknod(p.c_str(), static_cast<mode_t>(mode), static_cast<dev_t>(dev)); }));
}

std::pair<int, gopp::error> Open(std::string_view path, int mode, uint32 perm) {
    std::string p;
    if (!cstr(path, p)) return {-1, EINVAL_};
    return intOf(runtime::fileOpenat(AT_FDCWD, p.c_str(), mode, static_cast<mode_t>(perm)));
}

gopp::error Pipe(std::span<int> p) {
    if (p.size() != 2) return EINVAL_;
    int fds[2];
    if (gopp::error err = errOf(rawSys([&] { return ::pipe(fds); }))) return err;
    p[0] = fds[0];
    p[1] = fds[1];
    return nullptr;
}

gopp::error Fsync(int fd) { return errOf(fileSys([&] { return ::fsync(fd); })); }

gopp::error Chmod(std::string_view path, uint32 mode) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::chmod(p.c_str(), static_cast<mode_t>(mode)); }));
}

gopp::error Access(std::string_view path, uint32 mode) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(fileSys([&] { return ::access(p.c_str(), static_cast<int>(mode)); }));
}

gopp::error Unmount(std::string_view target, int flags) {
    std::string p;
    if (!cstr(target, p)) return EINVAL_;
    return errOf(blockingSys([&] { return ::unmount(p.c_str(), flags); }));
}

}  // namespace gopp::syscall

#endif  // __APPLE__
