// The unix package of golang.org/x/sys (x/sys/unix), for Linux and macOS: the
// system calls and types that Go's syscall package doesn't have (Statx,
// Fstatat, Prctl, Setns, Poll, the ioctls of terminals and interfaces,
// CPU affinity, seccomp, ...), and, as in Go, the ones it does: those are
// syscall's own, under unix's names (unix::Stat_t is syscall::Stat_t).
//
//     unix::Statx_t stx;
//     err = unix::Statx(unix::AT_FDCWD_, path, 0, unix::STATX_MNT_ID_, &stx);
//
// On macOS it has the calls that x/sys has there: Fstatat, Openat, Poll, the
// ioctls of terminals, extended attributes, kqueue (Kqueue, Kevent) and
// Clonefile; what only Linux has isn't declared.
//
// Go's constants are C macros, so they carry a trailing _ here, as
// syscall's do: unix::POLLIN_, unix::TCGETS_, unix::SECCOMP_RET_ALLOW_.
//
// Calls that can wait for long (Poll with a timeout, Flock without
// LOCK_NB_, the ioctls, IoctlSeccompNotifRecv, ...) are blocking calls:
// their thread hands its processor to another meanwhile, as Go's
// entersyscall does. File calls go through io_uring where it has them
// (Statx, Fstatat, Fadvise), which parks only the calling fiber.
//
// Where go++ differs from x/sys: functions that return a pointer to a
// struct in Go (IoctlGetTermios, IoctlGetWinsize, NewIfreq) return the
// struct; Syscall and friends return a nil error rather than Errno 0; the
// seccomp structs and helpers (SeccompData, SeccompNotif,
// SeccompSetModeFilter, IoctlSeccompNotifRecv, ...), which x/sys doesn't
// have, are go++'s, after <linux/seccomp.h>.
#pragma once

#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>
#include <gopp/syscall.hpp>

#include <array>
#include <bit>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
#endif

namespace gopp::unix {

// ---------------------------------------------------------------------------
// What Go's syscall has too.

using syscall::Errno;
using syscall::Fsid;
using syscall::Rlimit;
using syscall::Rusage;
using syscall::Signal;
using syscall::Stat_t;
using syscall::Statfs_t;
using syscall::Timespec;
using syscall::Timeval;
using syscall::WaitStatus;

using syscall::Access;
using syscall::Chdir;
using syscall::Chmod;
using syscall::Close;
using syscall::Dup;
using syscall::Dup2;
using syscall::Exec;
using syscall::Fchdir;
using syscall::Fchmod;
using syscall::Fchown;
using syscall::Flock;
using syscall::Fstat;
using syscall::Fstatfs;
using syscall::Fsync;
using syscall::Ftruncate;
using syscall::Getegid;
using syscall::Geteuid;
using syscall::Getgid;
using syscall::Getpagesize;
using syscall::Getpgid;
using syscall::Getpid;
using syscall::Getppid;
using syscall::Getrlimit;
using syscall::Getrusage;
using syscall::Gettimeofday;
using syscall::Getuid;
using syscall::Kill;
using syscall::Lstat;
using syscall::Mkfifo;
using syscall::Mknod;
using syscall::NsecToTimespec;
using syscall::NsecToTimeval;
using syscall::Open;
using syscall::Pipe;
using syscall::Pread;
using syscall::Pwrite;
using syscall::Read;
using syscall::Seek;
using syscall::SetNonblock;
using syscall::Setpgid;
using syscall::Setrlimit;
using syscall::Setsid;
using syscall::Bind;
using syscall::Recvfrom;
using syscall::Sendto;
using syscall::Sockaddr;
using syscall::SockaddrInet4;
using syscall::SockaddrInet6;
using syscall::SockaddrUnix;
using syscall::Socket;
using syscall::Socketpair;
using syscall::Stat;
using syscall::Statfs;
using syscall::TimespecToNsec;
using syscall::Truncate;
using syscall::Umask;
using syscall::Unmount;
using syscall::UtimesNano;
using syscall::Wait4;
using syscall::Write;
#if defined(__linux__)
using syscall::Dup3;
using syscall::Faccessat;
using syscall::Fchmodat;
using syscall::Fdatasync;
using syscall::Mount;
using syscall::Openat;
using syscall::Pipe2;
using syscall::PivotRoot;
using syscall::RawSyscall;
using syscall::RawSyscall6;
using syscall::Syscall;
using syscall::Syscall6;
using syscall::Unshare;
#endif

// ---------------------------------------------------------------------------
// Constants (the system's own; the C library defines them as macros).

using syscall::E2BIG_;
using syscall::EACCES_;
using syscall::EADDRNOTAVAIL_;
using syscall::EAGAIN_;
using syscall::EBADF_;
using syscall::EBUSY_;
using syscall::ECHILD_;
using syscall::EEXIST_;
using syscall::EINTR_;
using syscall::EINVAL_;
using syscall::EISDIR_;
using syscall::ELOOP_;
using syscall::ENAMETOOLONG_;
using syscall::ENOENT_;
using syscall::ENOEXEC_;
using syscall::ENOSPC_;
using syscall::ENOSYS_;
using syscall::ENOTDIR_;
using syscall::ENOTEMPTY_;
using syscall::ENOTSUP_;
using syscall::ENOTTY_;
using syscall::EOPNOTSUPP_;
using syscall::EPERM_;
using syscall::EPIPE_;
using syscall::EROFS_;
using syscall::ESPIPE_;
using syscall::ESRCH_;
using syscall::ETIMEDOUT_;
using syscall::EWOULDBLOCK_;
using syscall::EXDEV_;

using syscall::O_ACCMODE_;
using syscall::O_APPEND_;
using syscall::O_ASYNC_;
using syscall::O_CLOEXEC_;
using syscall::O_CREAT_;
using syscall::O_DIRECTORY_;
using syscall::O_DSYNC_;
using syscall::O_EXCL_;
using syscall::O_NOCTTY_;
using syscall::O_NOFOLLOW_;
using syscall::O_NONBLOCK_;
using syscall::O_RDONLY_;
using syscall::O_RDWR_;
using syscall::O_SYNC_;
using syscall::O_TRUNC_;
using syscall::O_WRONLY_;
#if defined(__linux__)
using syscall::O_DIRECT_;
using syscall::O_LARGEFILE_;
using syscall::O_NOATIME_;
inline constexpr int O_PATH_ = 0x200000;
inline constexpr int O_TMPFILE_ = 0x410000;
#else
using syscall::O_EVTONLY_;
using syscall::O_EXLOCK_;
using syscall::O_SHLOCK_;
using syscall::O_SYMLINK_;
#endif

using syscall::S_IFBLK_;
using syscall::S_IFCHR_;
using syscall::S_IFDIR_;
using syscall::S_IFIFO_;
using syscall::S_IFLNK_;
using syscall::S_IFMT_;
using syscall::S_IFREG_;
using syscall::S_IFSOCK_;
using syscall::S_IRGRP_;
using syscall::S_IROTH_;
using syscall::S_IRUSR_;
using syscall::S_IRWXG_;
using syscall::S_IRWXO_;
using syscall::S_IRWXU_;
using syscall::S_ISGID_;
using syscall::S_ISUID_;
using syscall::S_ISVTX_;
using syscall::S_IWGRP_;
using syscall::S_IWOTH_;
using syscall::S_IWUSR_;
using syscall::S_IXGRP_;
using syscall::S_IXOTH_;
using syscall::S_IXUSR_;

using syscall::LOCK_EX_;
using syscall::LOCK_NB_;
using syscall::LOCK_SH_;
using syscall::LOCK_UN_;

using syscall::F_OK_;
inline constexpr uint32 R_OK_ = 0x4;
inline constexpr uint32 W_OK_ = 0x2;
inline constexpr uint32 X_OK_ = 0x1;

using syscall::F_DUPFD_;
using syscall::F_DUPFD_CLOEXEC_;
using syscall::F_GETFD_;
using syscall::F_GETFL_;
using syscall::F_SETFD_;
using syscall::F_SETFL_;
using syscall::FD_CLOEXEC_;

using syscall::WCONTINUED_;
using syscall::WEXITED_;
using syscall::WNOHANG_;
using syscall::WNOWAIT_;
using syscall::WSTOPPED_;
using syscall::WUNTRACED_;
#if defined(__linux__)
using syscall::WALL_;
using syscall::WCLONE_;
using syscall::WNOTHREAD_;
#endif

using syscall::RUSAGE_CHILDREN_;
using syscall::RUSAGE_SELF_;
#if defined(__linux__)
using syscall::RUSAGE_THREAD_;
#endif

using syscall::RLIM_INFINITY_;
using syscall::RLIMIT_AS_;
using syscall::RLIMIT_CORE_;
using syscall::RLIMIT_CPU_;
using syscall::RLIMIT_DATA_;
using syscall::RLIMIT_FSIZE_;
using syscall::RLIMIT_NOFILE_;
using syscall::RLIMIT_STACK_;

using syscall::AF_INET6_;
using syscall::AF_INET_;
using syscall::AF_UNIX_;
using syscall::AF_UNSPEC_;
using syscall::SOCK_DGRAM_;
using syscall::SOCK_RAW_;
using syscall::SOCK_SEQPACKET_;
using syscall::SOCK_STREAM_;
#if defined(__linux__)
using syscall::AF_NETLINK_;
using syscall::AF_PACKET_;
using syscall::SOCK_CLOEXEC_;
using syscall::SOCK_NONBLOCK_;
#endif

using syscall::MNT_FORCE_;

#if defined(__linux__)
using syscall::CLONE_FILES_;
using syscall::CLONE_FS_;
using syscall::CLONE_NEWCGROUP_;
using syscall::CLONE_NEWIPC_;
using syscall::CLONE_NEWNET_;
using syscall::CLONE_NEWNS_;
using syscall::CLONE_NEWPID_;
using syscall::CLONE_NEWTIME_;
using syscall::CLONE_NEWUSER_;
using syscall::CLONE_NEWUTS_;
using syscall::CLONE_SYSVSEM_;

using syscall::MNT_DETACH_;
using syscall::MNT_EXPIRE_;
using syscall::MS_BIND_;
using syscall::MS_DIRSYNC_;
using syscall::MS_MANDLOCK_;
using syscall::MS_MOVE_;
using syscall::MS_NOATIME_;
using syscall::MS_NODEV_;
using syscall::MS_NODIRATIME_;
using syscall::MS_NOEXEC_;
using syscall::MS_NOSUID_;
using syscall::MS_PRIVATE_;
using syscall::MS_RDONLY_;
using syscall::MS_REC_;
using syscall::MS_RELATIME_;
using syscall::MS_REMOUNT_;
using syscall::MS_SHARED_;
using syscall::MS_SILENT_;
using syscall::MS_SLAVE_;
using syscall::MS_STRICTATIME_;
using syscall::MS_SYNCHRONOUS_;
using syscall::MS_UNBINDABLE_;
inline constexpr uintptr MS_NOSYMFOLLOW_ = 0x100;
inline constexpr uintptr MS_LAZYTIME_ = 0x2000000;
#endif

using syscall::IFF_ALLMULTI_;
using syscall::IFF_BROADCAST_;
using syscall::IFF_DEBUG_;
using syscall::IFF_LOOPBACK_;
using syscall::IFF_MULTICAST_;
using syscall::IFF_NOARP_;
using syscall::IFF_NOTRAILERS_;
using syscall::IFF_POINTOPOINT_;
using syscall::IFF_PROMISC_;
using syscall::IFF_RUNNING_;
using syscall::IFF_UP_;
using syscall::IFNAMSIZ_;
using syscall::SIOCGIFFLAGS_;
using syscall::SIOCSIFFLAGS_;
using syscall::TIOCGPGRP_;
using syscall::TIOCGWINSZ_;
using syscall::TIOCNOTTY_;
using syscall::TIOCOUTQ_;
using syscall::TIOCSCTTY_;
using syscall::TIOCSPGRP_;
using syscall::TIOCSWINSZ_;

#if defined(__linux__)
using syscall::TCGETS_;
using syscall::TCSETS_;
using syscall::TIOCGPTN_;
using syscall::TIOCINQ_;
using syscall::TIOCSPTLCK_;
inline constexpr uintptr SIOCGIFADDR_ = 0x8915;
inline constexpr uintptr SIOCGIFINDEX_ = 0x8933;
inline constexpr uintptr TCSETSW_ = 0x5403;
inline constexpr uintptr TCSETSF_ = 0x5404;
inline constexpr uintptr TIOCGPTPEER_ = 0x5441;
// The ioctls of IoctlFileClone and IoctlFileCloneRange (<linux/fs.h>).
inline constexpr uintptr FICLONE_ = 0x40049409;
inline constexpr uintptr FICLONERANGE_ = 0x4020940d;

// The dirfd and flags of the *at calls.
inline constexpr int AT_FDCWD_ = -0x64;
inline constexpr int AT_SYMLINK_NOFOLLOW_ = 0x100;
inline constexpr int AT_REMOVEDIR_ = 0x200;
inline constexpr int AT_EACCESS_ = 0x200;
inline constexpr int AT_SYMLINK_FOLLOW_ = 0x400;
inline constexpr int AT_NO_AUTOMOUNT_ = 0x800;
inline constexpr int AT_EMPTY_PATH_ = 0x1000;
inline constexpr int AT_STATX_SYNC_AS_STAT_ = 0x0;
inline constexpr int AT_STATX_FORCE_SYNC_ = 0x2000;
inline constexpr int AT_STATX_DONT_SYNC_ = 0x4000;
inline constexpr int AT_RECURSIVE_ = 0x8000;

// Statx's mask.
inline constexpr int STATX_TYPE_ = 0x1;
inline constexpr int STATX_MODE_ = 0x2;
inline constexpr int STATX_NLINK_ = 0x4;
inline constexpr int STATX_UID_ = 0x8;
inline constexpr int STATX_GID_ = 0x10;
inline constexpr int STATX_ATIME_ = 0x20;
inline constexpr int STATX_MTIME_ = 0x40;
inline constexpr int STATX_CTIME_ = 0x80;
inline constexpr int STATX_INO_ = 0x100;
inline constexpr int STATX_SIZE_ = 0x200;
inline constexpr int STATX_BLOCKS_ = 0x400;
inline constexpr int STATX_BASIC_STATS_ = 0x7ff;
inline constexpr int STATX_BTIME_ = 0x800;
inline constexpr int STATX_ALL_ = 0xfff;
inline constexpr int STATX_MNT_ID_ = 0x1000;
inline constexpr int STATX_DIOALIGN_ = 0x2000;
inline constexpr int STATX_MNT_ID_UNIQUE_ = 0x4000;
inline constexpr int STATX_SUBVOL_ = 0x8000;
inline constexpr uint64 STATX_ATTR_COMPRESSED_ = 0x4;
inline constexpr uint64 STATX_ATTR_IMMUTABLE_ = 0x10;
inline constexpr uint64 STATX_ATTR_APPEND_ = 0x20;
inline constexpr uint64 STATX_ATTR_NODUMP_ = 0x40;
inline constexpr uint64 STATX_ATTR_AUTOMOUNT_ = 0x1000;
inline constexpr uint64 STATX_ATTR_MOUNT_ROOT_ = 0x2000;

// Statfs_t's Flags.
inline constexpr int64 ST_RDONLY_ = 0x1;
inline constexpr int64 ST_NOSUID_ = 0x2;
inline constexpr int64 ST_NODEV_ = 0x4;
inline constexpr int64 ST_NOEXEC_ = 0x8;
inline constexpr int64 ST_SYNCHRONOUS_ = 0x10;
inline constexpr int64 ST_MANDLOCK_ = 0x40;
inline constexpr int64 ST_NOATIME_ = 0x400;
inline constexpr int64 ST_NODIRATIME_ = 0x800;
inline constexpr int64 ST_RELATIME_ = 0x1000;

// UtimesNanoAt's special Nsecs.
inline constexpr int64 UTIME_NOW_ = 0x3fffffff;
inline constexpr int64 UTIME_OMIT_ = 0x3ffffffe;

// CloseRange's flags.
inline constexpr uintptr CLOSE_RANGE_UNSHARE_ = 0x2;
inline constexpr uintptr CLOSE_RANGE_CLOEXEC_ = 0x4;

// inotify's events, the flags of InotifyAddWatch's mask and of
// InotifyInit1.
inline constexpr uint32 IN_ACCESS_ = 0x1;
inline constexpr uint32 IN_MODIFY_ = 0x2;
inline constexpr uint32 IN_ATTRIB_ = 0x4;
inline constexpr uint32 IN_CLOSE_WRITE_ = 0x8;
inline constexpr uint32 IN_CLOSE_NOWRITE_ = 0x10;
inline constexpr uint32 IN_CLOSE_ = 0x18;
inline constexpr uint32 IN_OPEN_ = 0x20;
inline constexpr uint32 IN_MOVED_FROM_ = 0x40;
inline constexpr uint32 IN_MOVED_TO_ = 0x80;
inline constexpr uint32 IN_MOVE_ = 0xc0;
inline constexpr uint32 IN_CREATE_ = 0x100;
inline constexpr uint32 IN_DELETE_ = 0x200;
inline constexpr uint32 IN_DELETE_SELF_ = 0x400;
inline constexpr uint32 IN_MOVE_SELF_ = 0x800;
inline constexpr uint32 IN_ALL_EVENTS_ = 0xfff;
inline constexpr uint32 IN_UNMOUNT_ = 0x2000;
inline constexpr uint32 IN_Q_OVERFLOW_ = 0x4000;
inline constexpr uint32 IN_IGNORED_ = 0x8000;
inline constexpr uint32 IN_ONLYDIR_ = 0x1000000;
inline constexpr uint32 IN_DONT_FOLLOW_ = 0x2000000;
inline constexpr uint32 IN_EXCL_UNLINK_ = 0x4000000;
inline constexpr uint32 IN_MASK_CREATE_ = 0x10000000;
inline constexpr uint32 IN_MASK_ADD_ = 0x20000000;
inline constexpr uint32 IN_ISDIR_ = 0x40000000;
inline constexpr uint32 IN_ONESHOT_ = 0x80000000;
inline constexpr int IN_CLOEXEC_ = 0x80000;
inline constexpr int IN_NONBLOCK_ = 0x800;

// unix.InotifyEvent: struct inotify_event, which Len bytes of the watched
// directory's entry's name, NUL-padded, follow when read.
struct InotifyEvent {
    int32 Wd = 0;
    uint32 Mask = 0;
    uint32 Cookie = 0;
    uint32 Len = 0;
};
inline constexpr int SizeofInotifyEvent = 0x10;

// Fadvise's advice.
inline constexpr int FADV_NORMAL_ = 0x0;
inline constexpr int FADV_RANDOM_ = 0x1;
inline constexpr int FADV_SEQUENTIAL_ = 0x2;
inline constexpr int FADV_WILLNEED_ = 0x3;
inline constexpr int FADV_DONTNEED_ = 0x4;
inline constexpr int FADV_NOREUSE_ = 0x5;

#else  // macOS

using syscall::TIOCGETA_;
using syscall::TIOCSETA_;
inline constexpr uintptr TIOCSETAW_ = 0x80487415;
inline constexpr uintptr TIOCSETAF_ = 0x80487416;

// The dirfd and flags of the *at calls.
inline constexpr int AT_FDCWD_ = -0x2;
inline constexpr int AT_EACCESS_ = 0x10;
inline constexpr int AT_SYMLINK_NOFOLLOW_ = 0x20;
inline constexpr int AT_SYMLINK_FOLLOW_ = 0x40;
inline constexpr int AT_REMOVEDIR_ = 0x80;

// UtimesNanoAt's special Nsecs.
inline constexpr int64 UTIME_NOW_ = -0x1;
inline constexpr int64 UTIME_OMIT_ = -0x2;

// Lsetxattr's flags.
inline constexpr int XATTR_NOFOLLOW_ = 0x1;
inline constexpr int XATTR_CREATE_ = 0x2;
inline constexpr int XATTR_REPLACE_ = 0x4;

// Clonefile's and Fclonefileat's flags.
inline constexpr int CLONE_NOFOLLOW_ = 0x1;
inline constexpr int CLONE_NOOWNERCOPY_ = 0x2;

// Kevent_t's Filter, Flags and Fflags.
inline constexpr int EVFILT_READ_ = -0x1;
inline constexpr int EVFILT_WRITE_ = -0x2;
inline constexpr int EVFILT_VNODE_ = -0x4;
inline constexpr int EVFILT_PROC_ = -0x5;
inline constexpr int EVFILT_SIGNAL_ = -0x6;
inline constexpr int EVFILT_TIMER_ = -0x7;
inline constexpr int EVFILT_USER_ = -0xa;
inline constexpr int EV_ADD_ = 0x1;
inline constexpr int EV_DELETE_ = 0x2;
inline constexpr int EV_ENABLE_ = 0x4;
inline constexpr int EV_DISABLE_ = 0x8;
inline constexpr int EV_ONESHOT_ = 0x10;
inline constexpr int EV_CLEAR_ = 0x20;
inline constexpr int EV_RECEIPT_ = 0x40;
inline constexpr int EV_DISPATCH_ = 0x80;
inline constexpr int EV_ERROR_ = 0x4000;
inline constexpr int EV_EOF_ = 0x8000;
inline constexpr uint32 NOTE_DELETE_ = 0x1;
inline constexpr uint32 NOTE_WRITE_ = 0x2;
inline constexpr uint32 NOTE_EXTEND_ = 0x4;
inline constexpr uint32 NOTE_ATTRIB_ = 0x8;
inline constexpr uint32 NOTE_LINK_ = 0x10;
inline constexpr uint32 NOTE_RENAME_ = 0x20;
inline constexpr uint32 NOTE_REVOKE_ = 0x40;
inline constexpr uint32 NOTE_TRIGGER_ = 0x1000000;
inline constexpr uint32 NOTE_FORK_ = 0x40000000;
inline constexpr uint32 NOTE_EXEC_ = 0x20000000;
inline constexpr uint32 NOTE_EXIT_ = 0x80000000;

#endif

// PollFd's Events and Revents.
inline constexpr int16 POLLIN_ = 0x1;
inline constexpr int16 POLLPRI_ = 0x2;
inline constexpr int16 POLLOUT_ = 0x4;
inline constexpr int16 POLLERR_ = 0x8;
inline constexpr int16 POLLHUP_ = 0x10;
inline constexpr int16 POLLNVAL_ = 0x20;
#if defined(__linux__)
inline constexpr int16 POLLRDHUP_ = 0x2000;

// Prctl's options.
inline constexpr int PR_SET_PDEATHSIG_ = 0x1;
inline constexpr int PR_GET_PDEATHSIG_ = 0x2;
inline constexpr int PR_GET_DUMPABLE_ = 0x3;
inline constexpr int PR_SET_DUMPABLE_ = 0x4;
inline constexpr int PR_GET_KEEPCAPS_ = 0x7;
inline constexpr int PR_SET_KEEPCAPS_ = 0x8;
inline constexpr int PR_SET_NAME_ = 0xf;
inline constexpr int PR_GET_NAME_ = 0x10;
inline constexpr int PR_GET_SECCOMP_ = 0x15;
inline constexpr int PR_SET_SECCOMP_ = 0x16;
inline constexpr int PR_CAPBSET_READ_ = 0x17;
inline constexpr int PR_CAPBSET_DROP_ = 0x18;
inline constexpr int PR_SET_CHILD_SUBREAPER_ = 0x24;
inline constexpr int PR_GET_CHILD_SUBREAPER_ = 0x25;
inline constexpr int PR_SET_NO_NEW_PRIVS_ = 0x26;
inline constexpr int PR_GET_NO_NEW_PRIVS_ = 0x27;
inline constexpr int PR_CAP_AMBIENT_ = 0x2f;
inline constexpr int PR_CAP_AMBIENT_IS_SET_ = 0x1;
inline constexpr int PR_CAP_AMBIENT_RAISE_ = 0x2;
inline constexpr int PR_CAP_AMBIENT_LOWER_ = 0x3;
inline constexpr int PR_CAP_AMBIENT_CLEAR_ALL_ = 0x4;

// Termios's flags and the indexes of its Cc.
inline constexpr uint32 IGNBRK_ = 0x1;
inline constexpr uint32 BRKINT_ = 0x2;
inline constexpr uint32 IGNPAR_ = 0x4;
inline constexpr uint32 PARMRK_ = 0x8;
inline constexpr uint32 INPCK_ = 0x10;
inline constexpr uint32 ISTRIP_ = 0x20;
inline constexpr uint32 INLCR_ = 0x40;
inline constexpr uint32 IGNCR_ = 0x80;
inline constexpr uint32 ICRNL_ = 0x100;
inline constexpr uint32 IXON_ = 0x400;
inline constexpr uint32 IXANY_ = 0x800;
inline constexpr uint32 IXOFF_ = 0x1000;
inline constexpr uint32 IMAXBEL_ = 0x2000;
inline constexpr uint32 IUTF8_ = 0x4000;
inline constexpr uint32 OPOST_ = 0x1;
inline constexpr uint32 ONLCR_ = 0x4;
inline constexpr uint32 CSIZE_ = 0x30;
inline constexpr uint32 CS5_ = 0x0;
inline constexpr uint32 CS6_ = 0x10;
inline constexpr uint32 CS7_ = 0x20;
inline constexpr uint32 CS8_ = 0x30;
inline constexpr uint32 CSTOPB_ = 0x40;
inline constexpr uint32 CREAD_ = 0x80;
inline constexpr uint32 PARENB_ = 0x100;
inline constexpr uint32 PARODD_ = 0x200;
inline constexpr uint32 HUPCL_ = 0x400;
inline constexpr uint32 CLOCAL_ = 0x800;
inline constexpr uint32 ISIG_ = 0x1;
inline constexpr uint32 ICANON_ = 0x2;
inline constexpr uint32 ECHO_ = 0x8;
inline constexpr uint32 ECHOE_ = 0x10;
inline constexpr uint32 ECHOK_ = 0x20;
inline constexpr uint32 ECHONL_ = 0x40;
inline constexpr uint32 NOFLSH_ = 0x80;
inline constexpr uint32 TOSTOP_ = 0x100;
inline constexpr uint32 ECHOCTL_ = 0x200;
inline constexpr uint32 ECHOKE_ = 0x800;
inline constexpr uint32 IEXTEN_ = 0x8000;
inline constexpr int VINTR_ = 0x0;
inline constexpr int VQUIT_ = 0x1;
inline constexpr int VERASE_ = 0x2;
inline constexpr int VKILL_ = 0x3;
inline constexpr int VEOF_ = 0x4;
inline constexpr int VTIME_ = 0x5;
inline constexpr int VMIN_ = 0x6;
inline constexpr int VSTART_ = 0x8;
inline constexpr int VSTOP_ = 0x9;
inline constexpr int VSUSP_ = 0xa;

#else  // macOS

// Termios's flags and the indexes of its Cc.
inline constexpr uint64 IGNBRK_ = 0x1;
inline constexpr uint64 BRKINT_ = 0x2;
inline constexpr uint64 IGNPAR_ = 0x4;
inline constexpr uint64 PARMRK_ = 0x8;
inline constexpr uint64 INPCK_ = 0x10;
inline constexpr uint64 ISTRIP_ = 0x20;
inline constexpr uint64 INLCR_ = 0x40;
inline constexpr uint64 IGNCR_ = 0x80;
inline constexpr uint64 ICRNL_ = 0x100;
inline constexpr uint64 IXON_ = 0x200;
inline constexpr uint64 IXANY_ = 0x800;
inline constexpr uint64 IXOFF_ = 0x400;
inline constexpr uint64 IMAXBEL_ = 0x2000;
inline constexpr uint64 IUTF8_ = 0x4000;
inline constexpr uint64 OPOST_ = 0x1;
inline constexpr uint64 ONLCR_ = 0x2;
inline constexpr uint64 CSIZE_ = 0x300;
inline constexpr uint64 CS5_ = 0x0;
inline constexpr uint64 CS6_ = 0x100;
inline constexpr uint64 CS7_ = 0x200;
inline constexpr uint64 CS8_ = 0x300;
inline constexpr uint64 CSTOPB_ = 0x400;
inline constexpr uint64 CREAD_ = 0x800;
inline constexpr uint64 PARENB_ = 0x1000;
inline constexpr uint64 PARODD_ = 0x2000;
inline constexpr uint64 HUPCL_ = 0x4000;
inline constexpr uint64 CLOCAL_ = 0x8000;
inline constexpr uint64 ISIG_ = 0x80;
inline constexpr uint64 ICANON_ = 0x100;
inline constexpr uint64 ECHO_ = 0x8;
inline constexpr uint64 ECHOE_ = 0x2;
inline constexpr uint64 ECHOK_ = 0x4;
inline constexpr uint64 ECHONL_ = 0x10;
inline constexpr uint64 NOFLSH_ = 0x80000000;
inline constexpr uint64 TOSTOP_ = 0x400000;
inline constexpr uint64 ECHOCTL_ = 0x40;
inline constexpr uint64 ECHOKE_ = 0x1;
inline constexpr uint64 IEXTEN_ = 0x400;
inline constexpr int VINTR_ = 0x8;
inline constexpr int VQUIT_ = 0x9;
inline constexpr int VERASE_ = 0x3;
inline constexpr int VKILL_ = 0x5;
inline constexpr int VEOF_ = 0x0;
inline constexpr int VTIME_ = 0x11;
inline constexpr int VMIN_ = 0x10;
inline constexpr int VSTART_ = 0xc;
inline constexpr int VSTOP_ = 0xd;
inline constexpr int VSUSP_ = 0xa;

#endif

// ---------------------------------------------------------------------------
// Files

// unix.Fstatat: the Stat_t of path, relative to the directory dirfd
// (AT_FDCWD_ for the working directory), with AT_SYMLINK_NOFOLLOW_ or
// AT_EMPTY_PATH_ in flags.
gopp::error Fstatat(int dirfd, std::string_view path, Stat_t* stat, int flags);

#if defined(__linux__)
// unix.StatxTimestamp
struct StatxTimestamp {
    int64 Sec = 0;
    uint32 Nsec = 0;
    int32 X_ = 0;
    friend constexpr bool operator==(const StatxTimestamp& a, const StatxTimestamp& b) noexcept {
        return a.Sec == b.Sec && a.Nsec == b.Nsec;
    }
};

// unix.Statx_t: struct statx. Mask says which fields the kernel filled in.
struct Statx_t {
    uint32 Mask = 0;
    uint32 Blksize = 0;
    uint64 Attributes = 0;
    uint32 Nlink = 0;
    uint32 Uid = 0;
    uint32 Gid = 0;
    uint16 Mode = 0;
    uint16 X_0 = 0;
    uint64 Ino = 0;
    uint64 Size = 0;
    uint64 Blocks = 0;
    uint64 Attributes_mask = 0;
    StatxTimestamp Atime;
    StatxTimestamp Btime;
    StatxTimestamp Ctime;
    StatxTimestamp Mtime;
    uint32 Rdev_major = 0;
    uint32 Rdev_minor = 0;
    uint32 Dev_major = 0;
    uint32 Dev_minor = 0;
    uint64 Mnt_id = 0;
    uint32 Dio_mem_align = 0;
    uint32 Dio_offset_align = 0;
    uint64 Subvol = 0;
    uint32 Atomic_write_unit_min = 0;
    uint32 Atomic_write_unit_max = 0;
    uint32 Atomic_write_segments_max = 0;
    uint32 Dio_read_offset_align = 0;
    uint32 Atomic_write_unit_max_opt = 0;
    uint32 X_1 = 0;
    uint64 X_2[8]{};
};

// unix.Statx: statx(2), the extended status of path (relative to dirfd)
// with the fields of mask (STATX_BASIC_STATS_, STATX_MNT_ID_, ...); flags
// are AT_ flags. Through io_uring where it can.
gopp::error Statx(int dirfd, std::string_view path, int flags, int mask, Statx_t* stat);

// unix.Mkdev, Major and Minor: a device number and its parts.
constexpr uint64 Mkdev(uint32 major, uint32 minor) noexcept {
    return ((uint64(major) & 0x00000fff) << 8) | ((uint64(major) & 0xfffff000) << 32) |
           ((uint64(minor) & 0x000000ff) << 0) | ((uint64(minor) & 0xffffff00) << 12);
}
constexpr uint32 Major(uint64 dev) noexcept {
    return static_cast<uint32>(((dev & 0x00000000000fff00) >> 8) | ((dev & 0xfffff00000000000) >> 32));
}
constexpr uint32 Minor(uint64 dev) noexcept {
    return static_cast<uint32>(((dev & 0x00000000000000ff) >> 0) | ((dev & 0x00000ffffff00000) >> 12));
}
#else
// unix.Mkdev, Major and Minor: a device number and its parts.
constexpr uint64 Mkdev(uint32 major, uint32 minor) noexcept { return (uint64(major) << 24) | uint64(minor); }
constexpr uint32 Major(uint64 dev) noexcept { return static_cast<uint32>((dev >> 24) & 0xff); }
constexpr uint32 Minor(uint64 dev) noexcept { return static_cast<uint32>(dev & 0xffffff); }

// unix.Openat, Faccessat and Fchmodat: Open, Access and Chmod of path
// relative to the directory dirfd (AT_FDCWD_ for the working directory),
// with AT_ flags for the latter two.
std::pair<int, gopp::error> Openat(int dirfd, std::string_view path, int flags, uint32 mode);
gopp::error Faccessat(int dirfd, std::string_view path, uint32 mode, int flags);
gopp::error Fchmodat(int dirfd, std::string_view path, uint32 mode, int flags);

// unix.Clonefile: makes dst a new file that shares the blocks of src, on a
// file system that can, such as APFS (clonefile(2)); Fclonefileat clones
// the open file srcDirfd to dst, relative to dstDirfd. ENOTSUP_ where the
// file system can't, EXDEV_ across file systems, EEXIST_ if dst exists.
gopp::error Clonefile(std::string_view src, std::string_view dst, int flags);
gopp::error Fclonefileat(int srcDirfd, int dstDirfd, std::string_view dst, int flags);

// unix.CloseOnExec: marks fd close-on-exec.
void CloseOnExec(int fd);

// unix.Sysctl, SysctlUint32, SysctlUint64 and SysctlRaw: the kernel's value
// of that name (sysctl(3)), such as hw.memsize, as text, as a number of
// that size (EIO if it has another) or as it is; args follow the name in
// the MIB, as the process id after kern.procargs2. ENOENT_ for an unknown
// name.
std::pair<string, gopp::error> Sysctl(std::string_view name, std::initializer_list<int> args = {});
std::pair<uint32, gopp::error> SysctlUint32(std::string_view name, std::initializer_list<int> args = {});
std::pair<uint64, gopp::error> SysctlUint64(std::string_view name, std::initializer_list<int> args = {});
std::pair<std::vector<byte>, gopp::error> SysctlRaw(std::string_view name, std::initializer_list<int> args = {});

// unix.KinfoProc: a process as the kernel's table has it (struct
// kinfo_proc). Unlike Go's, it holds only these fields.
struct ExternProc {
    int32 P_pid = 0;
    int8 P_stat = 0;  // 5 (SZOMB) for one that exited and wasn't waited for
    string P_comm;    // the name of its program, at most 16 bytes
};
struct Eproc {
    int32 Ppid = 0;
    int32 Pgid = 0;
    uint32 Uid = 0;  // its effective user (Go's Ucred.Uid)
};
struct KinfoProc {
    ExternProc Proc;
    unix::Eproc Eproc;
};

// unix.SysctlKinfoProc and SysctlKinfoProcSlice: the process of name and
// args, as of kern.proc.pid (EIO if it doesn't exist), and the processes,
// as of kern.proc.all or kern.proc.pgrp.
std::pair<KinfoProc, gopp::error> SysctlKinfoProc(std::string_view name, std::initializer_list<int> args = {});
std::pair<std::vector<KinfoProc>, gopp::error> SysctlKinfoProcSlice(std::string_view name, std::initializer_list<int> args = {});

// go++: confines this process, and those it starts from now on, with a
// sandbox profile (sandbox_init(3)): the text of one, in Seatbelt's
// language (SBPL), such as "(version 1)(allow default)(deny network*)". It
// can't be undone, and a profile that denies it keeps the process from
// applying another. The error is sandbox_init's text.
gopp::error SandboxInit(std::string_view profile);

// unix.Kevent_t: struct kevent.
struct Kevent_t {
    uint64 Ident = 0;
    int16 Filter = 0;
    uint16 Flags = 0;
    uint32 Fflags = 0;
    int64 Data = 0;
    byte* Udata = nullptr;
};

// unix.SetKevent: sets k's Ident, Filter and Flags.
void SetKevent(Kevent_t* k, int fd, int mode, int flags) noexcept;

// unix.Kqueue: a new kernel event queue's descriptor.
std::pair<int, gopp::error> Kqueue();

// unix.Kevent: makes changes to the queue kq, and waits for events until
// timeout (forever if null): how many it got. Without room for events it
// doesn't wait. A wait is a blocking call, as Poll's is.
std::pair<int, gopp::error> Kevent(int kq, std::span<const Kevent_t> changes, std::span<Kevent_t> events,
                                   const Timespec* timeout);
#endif

// unix.UtimesNanoAt: sets the access and modification times (ts, two of
// them; UTIME_OMIT_ in Nsec keeps one) of path relative to dirfd; flags
// may be AT_SYMLINK_NOFOLLOW_.
gopp::error UtimesNanoAt(int dirfd, std::string_view path, std::span<const Timespec> ts, int flags);

// unix.Lgetxattr and Lsetxattr: an extended attribute of path, without
// following a symbolic link there. Lgetxattr reads the value into dest and
// returns its size; with an empty dest, the size only. It fails with the
// errno ENODATA (macOS: ENOATTR) if path has no such attribute.
std::pair<int, gopp::error> Lgetxattr(std::string_view path, std::string_view attr, std::span<byte> dest);
gopp::error Lsetxattr(std::string_view path, std::string_view attr, std::span<const byte> data, int flags);

// unix.Renameat
gopp::error Renameat(int olddirfd, std::string_view oldpath, int newdirfd, std::string_view newpath);

#if defined(__linux__)
// unix.OpenHow: how Openat2 opens a file (struct open_how).
struct OpenHow {
    uint64 Flags = 0;
    uint64 Mode = 0;
    uint64 Resolve = 0;
};

// OpenHow's Resolve: how Openat2 resolves the path.
inline constexpr uint64 RESOLVE_NO_XDEV_ = 0x1;
inline constexpr uint64 RESOLVE_NO_MAGICLINKS_ = 0x2;
inline constexpr uint64 RESOLVE_NO_SYMLINKS_ = 0x4;
inline constexpr uint64 RESOLVE_BENEATH_ = 0x8;
inline constexpr uint64 RESOLVE_IN_ROOT_ = 0x10;
inline constexpr uint64 RESOLVE_CACHED_ = 0x20;

// unix.Openat2: openat2(2), the descriptor of path relative to dirfd,
// opened as how says; with RESOLVE_IN_ROOT_, dirfd is the root that path
// and the symbolic links on its way resolve in.
std::pair<int, gopp::error> Openat2(int dirfd, std::string_view path, const OpenHow* how);

// unix.Fadvise: posix_fadvise(2), advice (FADV_DONTNEED_, ...) about the
// bytes [offset, offset+length) of fd (to the end if length is 0).
gopp::error Fadvise(int fd, int64 offset, int64 length, int advice);

// unix.CloseRange: closes, or with CLOSE_RANGE_CLOEXEC_ marks
// close-on-exec, the descriptors first to last.
gopp::error CloseRange(uintptr first, uintptr last, uintptr flags);

#endif

// unix.FcntlInt: fcntl(2) with an int argument (F_GETFL_, F_SETFD_, ...).
std::pair<int, gopp::error> FcntlInt(uintptr fd, int cmd, int arg);

#if defined(__linux__)
// ---------------------------------------------------------------------------
// inotify

// unix.InotifyInit and InotifyInit1: a new inotify instance's descriptor;
// InotifyInit1's flags may be IN_CLOEXEC_ and IN_NONBLOCK_. Its events are
// read from it, as InotifyEvents, with Read (or an os::File on it).
std::pair<int, gopp::error> InotifyInit();
std::pair<int, gopp::error> InotifyInit1(int flags);

// unix.InotifyAddWatch: watches pathname for the events of mask (IN_ACCESS_,
// IN_MODIFY_, ...); returns the watch descriptor, the same one again for
// the same file.
std::pair<int, gopp::error> InotifyAddWatch(int fd, std::string_view pathname, uint32 mask);

// unix.InotifyRmWatch: removes the watch, which reports IN_IGNORED_.
std::pair<int, gopp::error> InotifyRmWatch(int fd, uint32 watchdesc);
#endif

// ---------------------------------------------------------------------------
// Polling

// unix.PollFd: struct pollfd.
struct PollFd {
    int32 Fd = 0;
    int16 Events = 0;
    int16 Revents = 0;
};

// unix.Poll: poll(2), waiting up to timeout milliseconds (forever if
// negative) for an event on fds. A wait is a blocking call; go++'s
// netpoller (os::File, net) waits without one, for the descriptors it
// can. Returns the number of fds with events.
std::pair<int, gopp::error> Poll(std::span<PollFd> fds, int timeout);

#if defined(__linux__)
// ---------------------------------------------------------------------------
// Processes

// unix.Prctl and PrctlRetInt: prctl(2) (PR_SET_NO_NEW_PRIVS_, ...);
// PrctlRetInt returns the call's result.
gopp::error Prctl(int option, uintptr arg2, uintptr arg3, uintptr arg4, uintptr arg5);
std::pair<int, gopp::error> PrctlRetInt(int option, uintptr arg2, uintptr arg3, uintptr arg4, uintptr arg5);

// unix.Setns: joins the namespace that fd (a /proc/<pid>/ns/ file or a
// pidfd) refers to; nstype is 0 or the CLONE_NEW* flag it must be.
gopp::error Setns(int fd, int nstype);

// unix.PidfdOpen and PidfdGetfd: a pidfd of the process pid, and a copy
// of the descriptor targetfd of the process that pidfd refers to.
std::pair<int, gopp::error> PidfdOpen(int pid, int flags);
std::pair<int, gopp::error> PidfdGetfd(int pidfd, int targetfd, int flags);

// unix.Iovec and RemoteIovec: a buffer of this process, and one of
// another process's memory, for ProcessVMReadv.
struct Iovec {
    byte* Base = nullptr;
    uint64 Len = 0;
};
struct RemoteIovec {
    uintptr Base = 0;
    int Len = 0;
};

// unix.ProcessVMReadv: process_vm_readv(2), reads the memory of the process
// pid at remoteIov into localIov; the number of bytes read, which stops
// short at the first remote buffer that isn't wholly readable. Needs the
// right to trace pid.
std::pair<int, gopp::error> ProcessVMReadv(int pid, std::span<const Iovec> localIov,
                                           std::span<const RemoteIovec> remoteIov, uint64 flags);

// unix.Gettid
int Gettid() noexcept;

// unix.Prlimit: prlimit(2), the limit of a resource of the process pid
// (0 for this one): sets it to newlimit if not null, and returns the
// previous one in old if not null.
gopp::error Prlimit(int pid, int resource, const Rlimit* newlimit, Rlimit* old);

// unix.CPUSet: a set of CPUs (up to 1024), for SchedGetaffinity and
// SchedSetaffinity.
struct CPUSet {
    std::array<uint64, 16> bits{};

    // Zero empties the set; Fill puts every CPU in it.
    void Zero() noexcept { bits.fill(0); }
    void Fill() noexcept { bits.fill(~uint64(0)); }
    // Set adds cpu, Clear removes it, and IsSet tells whether it's in.
    void Set(int cpu) noexcept {
        if (cpu >= 0 && std::size_t(cpu / 64) < bits.size()) bits[std::size_t(cpu / 64)] |= uint64(1) << (cpu % 64);
    }
    void Clear(int cpu) noexcept {
        if (cpu >= 0 && std::size_t(cpu / 64) < bits.size()) bits[std::size_t(cpu / 64)] &= ~(uint64(1) << (cpu % 64));
    }
    bool IsSet(int cpu) const noexcept {
        return cpu >= 0 && std::size_t(cpu / 64) < bits.size() && (bits[std::size_t(cpu / 64)] >> (cpu % 64)) & 1;
    }
    // The number of CPUs in the set.
    int Count() const noexcept {
        int c = 0;
        for (uint64 b : bits) c += std::popcount(b);
        return c;
    }
    // Go's len(s): the number of uint64 masks.
    constexpr std::size_t size() const noexcept { return bits.size(); }

    friend constexpr bool operator==(const CPUSet&, const CPUSet&) = default;
};

// unix.SchedGetaffinity and SchedSetaffinity: the CPUs the thread pid (0
// for the calling thread, whose fibers can move to other threads when they
// park) may run on. A new thread gets its creator's set.
gopp::error SchedGetaffinity(int pid, CPUSet* set);
gopp::error SchedSetaffinity(int pid, const CPUSet* set);
#endif

// ---------------------------------------------------------------------------
// ioctls

// unix.Termios: the kernel's struct termios (TCGETS_ and TCSETS_; on macOS
// TIOCGETA_ and TIOCSETA_).
struct Termios {
#if defined(__APPLE__)
    uint64 Iflag = 0;
    uint64 Oflag = 0;
    uint64 Cflag = 0;
    uint64 Lflag = 0;
    uint8 Cc[20]{};
    uint64 Ispeed = 0;
    uint64 Ospeed = 0;
#else
    uint32 Iflag = 0;
    uint32 Oflag = 0;
    uint32 Cflag = 0;
    uint32 Lflag = 0;
    uint8 Line = 0;
    uint8 Cc[19]{};
    uint32 Ispeed = 0;
    uint32 Ospeed = 0;
#endif
    friend bool operator==(const Termios&, const Termios&) = default;
};

// unix.Winsize
struct Winsize {
    uint16 Row = 0;
    uint16 Col = 0;
    uint16 Xpixel = 0;
    uint16 Ypixel = 0;
    friend constexpr bool operator==(const Winsize&, const Winsize&) = default;
};

// unix.IoctlGetInt, IoctlSetInt, IoctlSetPointerInt and, on Linux,
// IoctlRetInt and IoctlGetUint32: ioctls with an int: one the kernel fills
// in, one passed by value, one passed by pointer, and the call's result.
std::pair<int, gopp::error> IoctlGetInt(int fd, uintptr req);
gopp::error IoctlSetInt(int fd, uintptr req, int value);
gopp::error IoctlSetPointerInt(int fd, uintptr req, int value);
#if defined(__linux__)
std::pair<int, gopp::error> IoctlRetInt(int fd, uintptr req);
std::pair<uint32, gopp::error> IoctlGetUint32(int fd, uintptr req);
#endif

// unix.IoctlGetTermios and IoctlSetTermios (TCGETS_, TCSETS_, ...), and
// IoctlGetWinsize and IoctlSetWinsize (TIOCGWINSZ_, TIOCSWINSZ_). Go's
// getters return a pointer; these return the value.
std::pair<Termios, gopp::error> IoctlGetTermios(int fd, uintptr req);
gopp::error IoctlSetTermios(int fd, uintptr req, const Termios* value);
std::pair<Winsize, gopp::error> IoctlGetWinsize(int fd, uintptr req);
gopp::error IoctlSetWinsize(int fd, uintptr req, const Winsize* value);

#if defined(__linux__)
// unix.Ifreq: struct ifreq, a network interface's name and one value, for
// IoctlIfreq.
struct alignas(8) Ifreq {
    char Ifrn[16]{};   // the name, NUL-terminated
    byte Ifru[24]{};   // the value (Go's raw.Ifru)

    // The interface's name.
    string Name() const;
    // The IPv4 address the value holds: EINVAL if it isn't one (AF_INET).
    std::pair<slice<byte>, gopp::error> Inet4Addr() const;
    // Sets the value to an IPv4 address (four bytes, EINVAL otherwise).
    gopp::error SetInet4Addr(std::span<const byte> v);
    // The value as a uint16 (such as SIOCGIFFLAGS_'s flags) or uint32;
    // the setters clear the rest of it.
    uint16 Uint16() const noexcept;
    void SetUint16(uint16 v) noexcept;
    uint32 Uint32() const noexcept;
    void SetUint32(uint32 v) noexcept;
};

// unix.NewIfreq: an Ifreq for the interface name: EINVAL if it's
// IFNAMSIZ_ bytes or longer. Go returns a pointer.
std::pair<Ifreq, gopp::error> NewIfreq(std::string_view name);

// unix.IoctlIfreq: an ioctl with an Ifreq (SIOCGIFFLAGS_, SIOCSIFFLAGS_,
// ...), on a socket's descriptor:
//
//     auto [s, err] = unix::Socket(unix::AF_INET_, unix::SOCK_DGRAM_ | unix::SOCK_CLOEXEC_, 0);
//     auto [ifr, err] = unix::NewIfreq("lo");
//     err = unix::IoctlIfreq(s, unix::SIOCGIFFLAGS_, &ifr);
//     ifr.SetUint16(ifr.Uint16() | unix::IFF_UP_ | unix::IFF_RUNNING_);
//     err = unix::IoctlIfreq(s, unix::SIOCSIFFLAGS_, &ifr);
gopp::error IoctlIfreq(int fd, uintptr req, Ifreq* value);

// unix.IoctlFileClone: makes the file destFd refers to share the blocks of
// srcFd's (FICLONE_, a reflink), where both lie on one file system that
// can, such as Btrfs and XFS. EOPNOTSUPP_ where the file system can't,
// EXDEV_ across file systems, EINVAL_ for a file that isn't a regular one.
gopp::error IoctlFileClone(int destFd, int srcFd);

// unix.FileCloneRange: struct file_clone_range, for IoctlFileCloneRange.
struct FileCloneRange {
    int64 Src_fd = 0;
    uint64 Src_offset = 0;
    uint64 Src_length = 0;  // 0: to the end of the source
    uint64 Dest_offset = 0;
};

// unix.IoctlFileCloneRange: IoctlFileClone of a range (FICLONERANGE_).
gopp::error IoctlFileCloneRange(int destFd, const FileCloneRange* value);

// ---------------------------------------------------------------------------
// seccomp(2): BPF filters and user notification (<linux/filter.h>,
// <linux/seccomp.h>).

// unix.SockFilter and SockFprog: a classic BPF instruction and program.
struct SockFilter {
    uint16 Code = 0;
    uint8 Jt = 0;
    uint8 Jf = 0;
    uint32 K = 0;
};
struct SockFprog {
    uint16 Len = 0;
    SockFilter* Filter = nullptr;
};

// The parts of classic BPF instructions.
inline constexpr uint16 BPF_LD_ = 0x0;
inline constexpr uint16 BPF_LDX_ = 0x1;
inline constexpr uint16 BPF_ST_ = 0x2;
inline constexpr uint16 BPF_STX_ = 0x3;
inline constexpr uint16 BPF_ALU_ = 0x4;
inline constexpr uint16 BPF_JMP_ = 0x5;
inline constexpr uint16 BPF_RET_ = 0x6;
inline constexpr uint16 BPF_MISC_ = 0x7;
inline constexpr uint16 BPF_W_ = 0x0;
inline constexpr uint16 BPF_H_ = 0x8;
inline constexpr uint16 BPF_B_ = 0x10;
inline constexpr uint16 BPF_IMM_ = 0x0;
inline constexpr uint16 BPF_ABS_ = 0x20;
inline constexpr uint16 BPF_IND_ = 0x40;
inline constexpr uint16 BPF_MEM_ = 0x60;
inline constexpr uint16 BPF_LEN_ = 0x80;
inline constexpr uint16 BPF_MSH_ = 0xa0;
inline constexpr uint16 BPF_ADD_ = 0x0;
inline constexpr uint16 BPF_SUB_ = 0x10;
inline constexpr uint16 BPF_MUL_ = 0x20;
inline constexpr uint16 BPF_DIV_ = 0x30;
inline constexpr uint16 BPF_OR_ = 0x40;
inline constexpr uint16 BPF_AND_ = 0x50;
inline constexpr uint16 BPF_LSH_ = 0x60;
inline constexpr uint16 BPF_RSH_ = 0x70;
inline constexpr uint16 BPF_NEG_ = 0x80;
inline constexpr uint16 BPF_MOD_ = 0x90;
inline constexpr uint16 BPF_XOR_ = 0xa0;
inline constexpr uint16 BPF_JA_ = 0x0;
inline constexpr uint16 BPF_JEQ_ = 0x10;
inline constexpr uint16 BPF_JGT_ = 0x20;
inline constexpr uint16 BPF_JGE_ = 0x30;
inline constexpr uint16 BPF_JSET_ = 0x40;
inline constexpr uint16 BPF_K_ = 0x0;
inline constexpr uint16 BPF_X_ = 0x8;
inline constexpr uint16 BPF_A_ = 0x10;
inline constexpr uint16 BPF_TAX_ = 0x0;
inline constexpr uint16 BPF_TXA_ = 0x80;
inline constexpr uint16 BPF_MAXINSNS_ = 0x1000;

// The architectures of SeccompData's Arch.
inline constexpr uint32 AUDIT_ARCH_I386_ = 0x40000003;
inline constexpr uint32 AUDIT_ARCH_X86_64_ = 0xc000003e;
inline constexpr uint32 AUDIT_ARCH_AARCH64_ = 0xc00000b7;

inline constexpr uintptr SECCOMP_MODE_DISABLED_ = 0x0;
inline constexpr uintptr SECCOMP_MODE_STRICT_ = 0x1;
inline constexpr uintptr SECCOMP_MODE_FILTER_ = 0x2;
inline constexpr uintptr SECCOMP_SET_MODE_STRICT_ = 0x0;
inline constexpr uintptr SECCOMP_SET_MODE_FILTER_ = 0x1;
inline constexpr uintptr SECCOMP_GET_ACTION_AVAIL_ = 0x2;
inline constexpr uintptr SECCOMP_GET_NOTIF_SIZES_ = 0x3;
inline constexpr uintptr SECCOMP_FILTER_FLAG_TSYNC_ = 0x1;
inline constexpr uintptr SECCOMP_FILTER_FLAG_LOG_ = 0x2;
inline constexpr uintptr SECCOMP_FILTER_FLAG_SPEC_ALLOW_ = 0x4;
inline constexpr uintptr SECCOMP_FILTER_FLAG_NEW_LISTENER_ = 0x8;
inline constexpr uintptr SECCOMP_FILTER_FLAG_TSYNC_ESRCH_ = 0x10;
inline constexpr uintptr SECCOMP_FILTER_FLAG_WAIT_KILLABLE_RECV_ = 0x20;
inline constexpr uint32 SECCOMP_RET_KILL_PROCESS_ = 0x80000000;
inline constexpr uint32 SECCOMP_RET_KILL_THREAD_ = 0x0;
inline constexpr uint32 SECCOMP_RET_KILL_ = 0x0;
inline constexpr uint32 SECCOMP_RET_TRAP_ = 0x30000;
inline constexpr uint32 SECCOMP_RET_ERRNO_ = 0x50000;
inline constexpr uint32 SECCOMP_RET_USER_NOTIF_ = 0x7fc00000;
inline constexpr uint32 SECCOMP_RET_TRACE_ = 0x7ff00000;
inline constexpr uint32 SECCOMP_RET_LOG_ = 0x7ffc0000;
inline constexpr uint32 SECCOMP_RET_ALLOW_ = 0x7fff0000;
inline constexpr uint32 SECCOMP_RET_ACTION_FULL_ = 0xffff0000;
inline constexpr uint32 SECCOMP_RET_ACTION_ = 0x7fff0000;
inline constexpr uint32 SECCOMP_RET_DATA_ = 0xffff;
inline constexpr uint32 SECCOMP_USER_NOTIF_FLAG_CONTINUE_ = 0x1;
// For IoctlSeccompNotifSetFlags (Linux 6.6): the supervisor is woken on the
// notifying thread's CPU, and that thread on the supervisor's when it
// answers, as for a synchronous call between the two.
inline constexpr uintptr SECCOMP_USER_NOTIF_FD_SYNC_WAKE_UP_ = 0x1;
inline constexpr uint32 SECCOMP_ADDFD_FLAG_SETFD_ = 0x1;
inline constexpr uint32 SECCOMP_ADDFD_FLAG_SEND_ = 0x2;
inline constexpr uintptr SECCOMP_IOCTL_NOTIF_RECV_ = 0xc0502100;
inline constexpr uintptr SECCOMP_IOCTL_NOTIF_SEND_ = 0xc0182101;
inline constexpr uintptr SECCOMP_IOCTL_NOTIF_ID_VALID_ = 0x40082102;
inline constexpr uintptr SECCOMP_IOCTL_NOTIF_ADDFD_ = 0x40182103;
inline constexpr uintptr SECCOMP_IOCTL_NOTIF_SET_FLAGS_ = 0x40082104;

// struct seccomp_data: what a filter sees of a system call. The offsets
// of its fields are what a filter's BPF_LD_|BPF_W_|BPF_ABS_ loads.
struct SeccompData {
    int32 Nr = 0;
    uint32 Arch = 0;
    uint64 Instruction_pointer = 0;
    uint64 Args[6]{};
};

// struct seccomp_notif: a system call a filter returned
// SECCOMP_RET_USER_NOTIF_ for, read from the listener with
// IoctlSeccompNotifRecv.
struct SeccompNotif {
    uint64 Id = 0;
    uint32 Pid = 0;
    uint32 Flags = 0;
    SeccompData Data;
};

// struct seccomp_notif_resp: the answer to a SeccompNotif: the call's
// result Val or error -Error, or, with SECCOMP_USER_NOTIF_FLAG_CONTINUE_,
// letting the call go ahead.
struct SeccompNotifResp {
    uint64 Id = 0;
    int64 Val = 0;
    int32 Error = 0;
    uint32 Flags = 0;
};

// struct seccomp_notif_addfd: installs the supervisor's descriptor Srcfd
// in the notifying process.
struct SeccompNotifAddfd {
    uint64 Id = 0;
    uint32 Flags = 0;
    uint32 Srcfd = 0;
    uint32 Newfd = 0;
    uint32 Newfd_flags = 0;
};

// struct seccomp_notif_sizes
struct SeccompNotifSizes {
    uint16 Seccomp_notif = 0;
    uint16 Seccomp_notif_resp = 0;
    uint16 Seccomp_data = 0;
};

// seccomp(SECCOMP_SET_MODE_FILTER): installs the filter prog for the
// calling thread (and, with SECCOMP_FILTER_FLAG_TSYNC_, every thread of
// the process: go++ runs fibers on several). Unless the process has
// CAP_SYS_ADMIN, it needs Prctl(PR_SET_NO_NEW_PRIVS_, 1, 0, 0, 0) first.
// With SECCOMP_FILTER_FLAG_NEW_LISTENER_ it returns the listener's
// descriptor; otherwise 0.
std::pair<int, gopp::error> SeccompSetModeFilter(uintptr flags, const SockFprog* prog);
// seccomp(SECCOMP_GET_NOTIF_SIZES): the kernel's sizes of the structs.
gopp::error SeccompGetNotifSizes(SeccompNotifSizes* sizes);

// The ioctls of a seccomp listener. IoctlSeccompNotifRecv waits for a
// notification as a blocking call. The listener is readable (POLLIN_)
// when one is pending, so a supervisor can instead wait in the netpoller
// with os::NewFile(fd) after SetNonblock, and receive from its
// SyscallConn's Read once Poll says it's readable. IoctlSeccompNotifIDValid
// tells whether the notifying call is still waiting (ENOENT if not).
// IoctlSeccompNotifSetFlags sets the listener's flags
// (SECCOMP_USER_NOTIF_FD_...); EINVAL from a kernel that has none (before
// Linux 6.6) or doesn't know one of them.
gopp::error IoctlSeccompNotifRecv(int fd, SeccompNotif* req);
gopp::error IoctlSeccompNotifSend(int fd, const SeccompNotifResp* resp);
gopp::error IoctlSeccompNotifIDValid(int fd, uint64 id);
gopp::error IoctlSeccompNotifSetFlags(int fd, uintptr flags);
std::pair<int, gopp::error> IoctlSeccompNotifAddfd(int fd, const SeccompNotifAddfd* addfd);

#endif  // __linux__

}  // namespace gopp::unix
