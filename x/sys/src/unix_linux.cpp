// x/sys/unix for Linux, after golang.org/x/sys v0.49.0's unix package
// (syscall_linux.go, affinity_linux.go, ifreq_linux.go, ioctl_linux.go).
#include <gopp/sys/unix.hpp>

#include <gopp/runtime.hpp>

#include <fcntl.h>
#include <linux/filter.h>
#include <linux/fs.h>
#include <linux/openat2.h>
#include <linux/seccomp.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sched.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <termios.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <string>

namespace gopp::unix {

// The constants are Linux's.
static_assert(AT_FDCWD_ == AT_FDCWD && AT_SYMLINK_NOFOLLOW_ == AT_SYMLINK_NOFOLLOW && AT_EMPTY_PATH_ == AT_EMPTY_PATH &&
              AT_REMOVEDIR_ == AT_REMOVEDIR && AT_EACCESS_ == AT_EACCESS && AT_SYMLINK_FOLLOW_ == AT_SYMLINK_FOLLOW);
static_assert(O_PATH_ == O_PATH && O_TMPFILE_ == O_TMPFILE);
static_assert(POLLIN_ == POLLIN && POLLOUT_ == POLLOUT && POLLHUP_ == POLLHUP && POLLERR_ == POLLERR &&
              POLLNVAL_ == POLLNVAL && POLLPRI_ == POLLPRI && POLLRDHUP_ == POLLRDHUP);
static_assert(FADV_DONTNEED_ == POSIX_FADV_DONTNEED && FADV_NOREUSE_ == POSIX_FADV_NOREUSE &&
              FADV_WILLNEED_ == POSIX_FADV_WILLNEED && FADV_SEQUENTIAL_ == POSIX_FADV_SEQUENTIAL);
static_assert(PR_SET_NO_NEW_PRIVS_ == PR_SET_NO_NEW_PRIVS && PR_SET_PDEATHSIG_ == PR_SET_PDEATHSIG &&
              PR_SET_CHILD_SUBREAPER_ == PR_SET_CHILD_SUBREAPER && PR_GET_NAME_ == PR_GET_NAME &&
              PR_SET_SECCOMP_ == PR_SET_SECCOMP && PR_CAP_AMBIENT_ == PR_CAP_AMBIENT);
static_assert(SIOCGIFADDR_ == SIOCGIFADDR && SIOCGIFINDEX_ == SIOCGIFINDEX);
static_assert(TCSETSW_ == TCSETSW && TCSETSF_ == TCSETSF && TIOCGPTPEER_ == TIOCGPTPEER);
static_assert(IGNBRK_ == IGNBRK && BRKINT_ == BRKINT && PARMRK_ == PARMRK && ISTRIP_ == ISTRIP && INLCR_ == INLCR &&
              IGNCR_ == IGNCR && ICRNL_ == ICRNL && IXON_ == IXON && OPOST_ == OPOST && ECHO_ == ECHO &&
              ECHONL_ == ECHONL && ICANON_ == ICANON && ISIG_ == ISIG && IEXTEN_ == IEXTEN && CSIZE_ == CSIZE &&
              PARENB_ == PARENB && CS8_ == CS8 && VMIN_ == VMIN && VTIME_ == VTIME);
static_assert(STATX_BASIC_STATS_ == STATX_BASIC_STATS && STATX_BTIME_ == STATX_BTIME && STATX_MNT_ID_ == 0x1000);
static_assert(UTIME_NOW_ == UTIME_NOW && UTIME_OMIT_ == UTIME_OMIT);
static_assert(IN_ACCESS_ == IN_ACCESS && IN_MODIFY_ == IN_MODIFY && IN_ATTRIB_ == IN_ATTRIB && IN_CLOSE_ == IN_CLOSE &&
              IN_OPEN_ == IN_OPEN && IN_MOVE_ == IN_MOVE && IN_CREATE_ == IN_CREATE && IN_DELETE_ == IN_DELETE &&
              IN_DELETE_SELF_ == IN_DELETE_SELF && IN_MOVE_SELF_ == IN_MOVE_SELF && IN_ALL_EVENTS_ == IN_ALL_EVENTS &&
              IN_UNMOUNT_ == IN_UNMOUNT && IN_Q_OVERFLOW_ == IN_Q_OVERFLOW && IN_IGNORED_ == IN_IGNORED &&
              IN_ONLYDIR_ == IN_ONLYDIR && IN_DONT_FOLLOW_ == IN_DONT_FOLLOW && IN_EXCL_UNLINK_ == IN_EXCL_UNLINK &&
              IN_MASK_CREATE_ == IN_MASK_CREATE && IN_MASK_ADD_ == IN_MASK_ADD && IN_ISDIR_ == IN_ISDIR &&
              IN_ONESHOT_ == IN_ONESHOT && IN_CLOEXEC_ == IN_CLOEXEC && IN_NONBLOCK_ == IN_NONBLOCK);
static_assert(sizeof(InotifyEvent) == SizeofInotifyEvent && sizeof(struct inotify_event) == SizeofInotifyEvent &&
              offsetof(InotifyEvent, Len) == offsetof(struct inotify_event, len));
static_assert(BPF_LD_ == BPF_LD && BPF_W_ == BPF_W && BPF_ABS_ == BPF_ABS && BPF_JMP_ == BPF_JMP && BPF_JEQ_ == BPF_JEQ &&
              BPF_K_ == BPF_K && BPF_RET_ == BPF_RET && BPF_JGE_ == BPF_JGE && BPF_ALU_ == BPF_ALU && BPF_AND_ == BPF_AND);
static_assert(SECCOMP_SET_MODE_FILTER_ == SECCOMP_SET_MODE_FILTER &&
              SECCOMP_FILTER_FLAG_NEW_LISTENER_ == SECCOMP_FILTER_FLAG_NEW_LISTENER &&
              SECCOMP_FILTER_FLAG_TSYNC_ == SECCOMP_FILTER_FLAG_TSYNC && SECCOMP_RET_ALLOW_ == SECCOMP_RET_ALLOW &&
              SECCOMP_RET_ERRNO_ == SECCOMP_RET_ERRNO && SECCOMP_RET_USER_NOTIF_ == SECCOMP_RET_USER_NOTIF &&
              SECCOMP_RET_KILL_PROCESS_ == SECCOMP_RET_KILL_PROCESS && SECCOMP_RET_TRAP_ == SECCOMP_RET_TRAP &&
              SECCOMP_USER_NOTIF_FLAG_CONTINUE_ == SECCOMP_USER_NOTIF_FLAG_CONTINUE &&
              SECCOMP_GET_NOTIF_SIZES_ == SECCOMP_GET_NOTIF_SIZES);
static_assert(SECCOMP_IOCTL_NOTIF_RECV_ == SECCOMP_IOCTL_NOTIF_RECV &&
              SECCOMP_IOCTL_NOTIF_SEND_ == SECCOMP_IOCTL_NOTIF_SEND &&
              SECCOMP_IOCTL_NOTIF_ID_VALID_ == SECCOMP_IOCTL_NOTIF_ID_VALID &&
              SECCOMP_IOCTL_NOTIF_ADDFD_ == SECCOMP_IOCTL_NOTIF_ADDFD);

// The structs are the kernel's.
static_assert(sizeof(OpenHow) == sizeof(struct open_how) && RESOLVE_IN_ROOT_ == RESOLVE_IN_ROOT &&
              RESOLVE_NO_MAGICLINKS_ == RESOLVE_NO_MAGICLINKS && RESOLVE_BENEATH_ == RESOLVE_BENEATH);
static_assert(sizeof(Iovec) == sizeof(struct iovec) && sizeof(RemoteIovec) == sizeof(struct iovec));
static_assert(sizeof(Statx_t) == sizeof(struct statx) && offsetof(Statx_t, Mtime) == offsetof(struct statx, stx_mtime) &&
              offsetof(Statx_t, Dev_minor) == offsetof(struct statx, stx_dev_minor));
static_assert(sizeof(PollFd) == sizeof(struct pollfd));
static_assert(sizeof(Winsize) == sizeof(struct winsize));
static_assert(sizeof(Ifreq) == sizeof(struct ifreq) && offsetof(Ifreq, Ifru) == offsetof(struct ifreq, ifr_ifru));
static_assert(sizeof(SockFilter) == sizeof(struct sock_filter) && sizeof(SockFprog) == sizeof(struct sock_fprog) &&
              offsetof(SockFprog, Filter) == offsetof(struct sock_fprog, filter));
static_assert(sizeof(SeccompData) == sizeof(struct seccomp_data) && sizeof(SeccompNotif) == sizeof(struct seccomp_notif) &&
              sizeof(SeccompNotifResp) == sizeof(struct seccomp_notif_resp) &&
              sizeof(SeccompNotifSizes) == sizeof(struct seccomp_notif_sizes));
static_assert(sizeof(SeccompNotifAddfd) == 24);
static_assert(sizeof(CPUSet) == 128);
// The kernel's struct termios (asm/termbits.h): 19 control characters.
static_assert(sizeof(Termios) == 44 && offsetof(Termios, Ispeed) == 36);

namespace {

error errnoErr(int e) { return syscall::errnoError(e); }

// A C string of s: false if it holds a NUL (Go's BytePtrFromString, which
// fails with EINVAL).
bool cstr(std::string_view s, std::string& out) {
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

error errOf(long r) { return r < 0 ? errnoErr(static_cast<int>(-r)) : nullptr; }

std::pair<int, error> intOf(long r) {
    if (r < 0) return {-1, errnoErr(static_cast<int>(-r))};
    return {static_cast<int>(r), nullptr};
}

}  // namespace

// ---------------------------------------------------------------------------
// Files

error Fstatat(int dirfd, std::string_view path, Stat_t* stat, int flags) {
    // syscall's Stat and Lstat go through io_uring.
    if (dirfd == AT_FDCWD_ && flags == 0) return syscall::Stat(path, stat);
    if (dirfd == AT_FDCWD_ && flags == AT_SYMLINK_NOFOLLOW_) return syscall::Lstat(path, stat);
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    struct stat st;
    if (error err = errOf(blocking([&] { return ::fstatat(dirfd, p.c_str(), &st, flags); }))) return err;
    *stat = Stat_t{};
    stat->Dev = st.st_dev;
    stat->Ino = st.st_ino;
    stat->Nlink = st.st_nlink;
    stat->Mode = st.st_mode;
    stat->Uid = st.st_uid;
    stat->Gid = st.st_gid;
    stat->Rdev = st.st_rdev;
    stat->Size = st.st_size;
    stat->Blksize = st.st_blksize;
    stat->Blocks = st.st_blocks;
    stat->Atim = {st.st_atim.tv_sec, st.st_atim.tv_nsec};
    stat->Mtim = {st.st_mtim.tv_sec, st.st_mtim.tv_nsec};
    stat->Ctim = {st.st_ctim.tv_sec, st.st_ctim.tv_nsec};
    return nullptr;
}

error Statx(int dirfd, std::string_view path, int flags, int mask, Statx_t* stat) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return errOf(blocking([&] {
        return ::syscall(SYS_statx, dirfd, p.c_str(), flags, static_cast<unsigned>(mask), stat);
    }));
}

error UtimesNanoAt(int dirfd, std::string_view path, std::span<const Timespec> ts, int flags) {
    if (ts.size() != 2) return EINVAL_;
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    struct timespec t[2] = {{ts[0].Sec, ts[0].Nsec}, {ts[1].Sec, ts[1].Nsec}};
    return errOf(blocking([&] { return ::utimensat(dirfd, p.c_str(), t, flags); }));
}

error Renameat(int olddirfd, std::string_view oldpath, int newdirfd, std::string_view newpath) {
    std::string o, n;
    if (!cstr(oldpath, o) || !cstr(newpath, n)) return EINVAL_;
    return errOf(blocking([&] { return ::renameat(olddirfd, o.c_str(), newdirfd, n.c_str()); }));
}

std::pair<int, error> Lgetxattr(std::string_view path, std::string_view attr, std::span<byte> dest) {
    std::string p, a;
    if (!cstr(path, p) || !cstr(attr, a)) return {-1, EINVAL_};
    return intOf(blocking([&] { return ::syscall(SYS_lgetxattr, p.c_str(), a.c_str(), dest.empty() ? nullptr : dest.data(), dest.size()); }));
}

error Lsetxattr(std::string_view path, std::string_view attr, std::span<const byte> data, int flags) {
    std::string p, a;
    if (!cstr(path, p) || !cstr(attr, a)) return EINVAL_;
    return errOf(blocking([&] { return ::syscall(SYS_lsetxattr, p.c_str(), a.c_str(), data.empty() ? nullptr : data.data(), data.size(), flags); }));
}

std::pair<int, error> Openat2(int dirfd, std::string_view path, const OpenHow* how) {
    std::string p;
    if (!cstr(path, p)) return {-1, EINVAL_};
    return intOf(blocking([&] { return ::syscall(SYS_openat2, dirfd, p.c_str(), how, sizeof(OpenHow)); }));
}

error Fadvise(int fd, int64 offset, int64 length, int advice) {
    // posix_fadvise returns the error rather than setting errno.
    int e;
    {
        runtime::blockingCall b;
        e = ::posix_fadvise(fd, offset, length, advice);
    }
    return e ? errnoErr(e) : nullptr;
}

error CloseRange(uintptr first, uintptr last, uintptr flags) {
    return errOf(raw([&] {
        return ::syscall(SYS_close_range, static_cast<unsigned>(first), static_cast<unsigned>(last),
                         static_cast<unsigned>(flags));
    }));
}

std::pair<int, error> FcntlInt(uintptr fd, int cmd, int arg) {
    return intOf(raw([&] { return ::fcntl(static_cast<int>(fd), cmd, arg); }));
}

// ---------------------------------------------------------------------------
// inotify

std::pair<int, error> InotifyInit() { return InotifyInit1(0); }

std::pair<int, error> InotifyInit1(int flags) { return intOf(raw([&] { return ::inotify_init1(flags); })); }

std::pair<int, error> InotifyAddWatch(int fd, std::string_view pathname, uint32 mask) {
    std::string p;
    if (!cstr(pathname, p)) return {-1, EINVAL_};
    // It resolves the path: a blocking call, as a stat is.
    return intOf(blocking([&] { return ::inotify_add_watch(fd, p.c_str(), mask); }));
}

std::pair<int, error> InotifyRmWatch(int fd, uint32 watchdesc) {
    return intOf(raw([&] { return ::inotify_rm_watch(fd, static_cast<int>(watchdesc)); }));
}

// ---------------------------------------------------------------------------
// Polling

std::pair<int, error> Poll(std::span<PollFd> fds, int timeout) {
    auto* p = reinterpret_cast<struct pollfd*>(fds.data());
    auto n = static_cast<nfds_t>(fds.size());
    long r;
    if (timeout == 0) {
        r = raw([&] { return ::poll(p, n, 0); });
    } else {
        // Unlike Go's, a call that EINTR interrupted isn't returned: it's
        // made again, for what's left of the timeout.
        int64 deadline = timeout > 0 ? runtime::nanotime() + int64(timeout) * 1000000 : 0;
        for (;;) {
            int t = timeout;
            if (timeout > 0) {
                int64 left = deadline - runtime::nanotime();
                t = left <= 0 ? 0 : static_cast<int>((left + 999999) / 1000000);
            }
            int e;
            {
                runtime::blockingCall b;
                r = ::poll(p, n, t);
                e = errno;
            }
            if (r >= 0) break;
            if (e != EINTR) {
                r = -e;
                break;
            }
        }
    }
    return intOf(r);
}

// ---------------------------------------------------------------------------
// Processes

error Prctl(int option, uintptr arg2, uintptr arg3, uintptr arg4, uintptr arg5) {
    return errOf(raw([&] { return ::prctl(option, arg2, arg3, arg4, arg5); }));
}

std::pair<int, error> PrctlRetInt(int option, uintptr arg2, uintptr arg3, uintptr arg4, uintptr arg5) {
    return intOf(raw([&] { return ::prctl(option, arg2, arg3, arg4, arg5); }));
}

error Setns(int fd, int nstype) {
    return errOf(blocking([&] { return ::syscall(SYS_setns, fd, nstype); }));
}

std::pair<int, error> PidfdOpen(int pid, int flags) {
    return intOf(raw([&] { return ::syscall(SYS_pidfd_open, pid, static_cast<unsigned>(flags)); }));
}

std::pair<int, error> PidfdGetfd(int pidfd, int targetfd, int flags) {
    return intOf(raw([&] { return ::syscall(SYS_pidfd_getfd, pidfd, targetfd, static_cast<unsigned>(flags)); }));
}

std::pair<int, error> ProcessVMReadv(int pid, std::span<const Iovec> localIov, std::span<const RemoteIovec> remoteIov,
                                     uint64 flags) {
    return intOf(raw([&] {
        return ::syscall(SYS_process_vm_readv, pid, localIov.data(), localIov.size(), remoteIov.data(),
                         remoteIov.size(), static_cast<unsigned long>(flags));
    }));
}

int Gettid() noexcept { return static_cast<int>(::syscall(SYS_gettid)); }

error Prlimit(int pid, int resource, const Rlimit* newlimit, Rlimit* old) {
    struct rlimit n, o;
    if (newlimit) n = {newlimit->Cur, newlimit->Max};
    long r = raw([&] {
        return ::syscall(SYS_prlimit64, pid, resource, newlimit ? &n : nullptr, old ? &o : nullptr);
    });
    if (r < 0) return errnoErr(static_cast<int>(-r));
    if (old) *old = {o.rlim_cur, o.rlim_max};
    return nullptr;
}

error SchedGetaffinity(int pid, CPUSet* set) {
    // The system call (not glibc's or musl's wrapper) fills in only as
    // many bytes as the kernel's mask has.
    *set = CPUSet{};
    return errOf(raw([&] { return ::syscall(SYS_sched_getaffinity, pid, sizeof(*set), set); }));
}

error SchedSetaffinity(int pid, const CPUSet* set) {
    return errOf(raw([&] { return ::syscall(SYS_sched_setaffinity, pid, sizeof(*set), set); }));
}

// ---------------------------------------------------------------------------
// ioctls

namespace {

// An ioctl, as a blocking call: some wait (TCSETSW_ drains the output, a
// seccomp listener's NOTIF_RECV waits for a notification).
long ioctlPtr(int fd, uintptr req, void* arg) {
    return blocking([&] { return ::ioctl(fd, static_cast<unsigned long>(req), arg); });
}

long ioctlVal(int fd, uintptr req, uintptr arg) {
    return blocking([&] { return ::ioctl(fd, static_cast<unsigned long>(req), arg); });
}

}  // namespace

std::pair<int, error> IoctlGetInt(int fd, uintptr req) {
    int v = 0;
    long r = ioctlPtr(fd, req, &v);
    if (r < 0) return {0, errnoErr(static_cast<int>(-r))};
    return {v, nullptr};
}

error IoctlSetInt(int fd, uintptr req, int value) { return errOf(ioctlVal(fd, req, static_cast<uintptr>(value))); }

error IoctlSetPointerInt(int fd, uintptr req, int value) {
    int v = value;
    return errOf(ioctlPtr(fd, req, &v));
}

std::pair<int, error> IoctlRetInt(int fd, uintptr req) { return intOf(ioctlVal(fd, req, 0)); }

std::pair<uint32, error> IoctlGetUint32(int fd, uintptr req) {
    uint32 v = 0;
    long r = ioctlPtr(fd, req, &v);
    if (r < 0) return {0, errnoErr(static_cast<int>(-r))};
    return {v, nullptr};
}

std::pair<Termios, error> IoctlGetTermios(int fd, uintptr req) {
    Termios t;
    long r = ioctlPtr(fd, req, &t);
    if (r < 0) return {Termios{}, errnoErr(static_cast<int>(-r))};
    return {t, nullptr};
}

error IoctlSetTermios(int fd, uintptr req, const Termios* value) {
    return errOf(ioctlPtr(fd, req, const_cast<Termios*>(value)));
}

std::pair<Winsize, error> IoctlGetWinsize(int fd, uintptr req) {
    Winsize w;
    long r = ioctlPtr(fd, req, &w);
    if (r < 0) return {Winsize{}, errnoErr(static_cast<int>(-r))};
    return {w, nullptr};
}

error IoctlSetWinsize(int fd, uintptr req, const Winsize* value) {
    return errOf(ioctlPtr(fd, req, const_cast<Winsize*>(value)));
}

string Ifreq::Name() const {
    std::size_t n = 0;
    while (n < sizeof(Ifrn) && Ifrn[n]) ++n;
    return string(std::string_view(Ifrn, n));
}

std::pair<slice<byte>, error> Ifreq::Inet4Addr() const {
    struct sockaddr_in sa;
    std::memcpy(&sa, Ifru, sizeof(sa));
    if (sa.sin_family != AF_INET) return {slice<byte>(), EINVAL_};
    auto b = slice<byte>::make(4);
    std::memcpy(b.data(), &sa.sin_addr, 4);
    return {b, nullptr};
}

error Ifreq::SetInet4Addr(std::span<const byte> v) {
    if (v.size() != 4) return EINVAL_;
    struct sockaddr_in sa{};
    sa.sin_family = AF_INET;
    std::memcpy(&sa.sin_addr, v.data(), 4);
    std::memset(Ifru, 0, sizeof(Ifru));
    std::memcpy(Ifru, &sa, sizeof(sa));
    return nullptr;
}

uint16 Ifreq::Uint16() const noexcept {
    uint16 v;
    std::memcpy(&v, Ifru, sizeof(v));
    return v;
}

void Ifreq::SetUint16(uint16 v) noexcept {
    std::memset(Ifru, 0, sizeof(Ifru));
    std::memcpy(Ifru, &v, sizeof(v));
}

uint32 Ifreq::Uint32() const noexcept {
    uint32 v;
    std::memcpy(&v, Ifru, sizeof(v));
    return v;
}

void Ifreq::SetUint32(uint32 v) noexcept {
    std::memset(Ifru, 0, sizeof(Ifru));
    std::memcpy(Ifru, &v, sizeof(v));
}

std::pair<Ifreq, error> NewIfreq(std::string_view name) {
    // Leave room for the terminating NUL.
    if (name.size() >= std::size_t(IFNAMSIZ_)) return {Ifreq{}, EINVAL_};
    Ifreq ifr;
    std::memcpy(ifr.Ifrn, name.data(), name.size());
    return {ifr, nullptr};
}

error IoctlIfreq(int fd, uintptr req, Ifreq* value) { return errOf(ioctlPtr(fd, req, value)); }

static_assert(FICLONE_ == FICLONE && FICLONERANGE_ == FICLONERANGE);
static_assert(sizeof(FileCloneRange) == sizeof(struct file_clone_range) &&
              offsetof(FileCloneRange, Dest_offset) == offsetof(struct file_clone_range, dest_offset));

// x/sys's ioctlFileClone passes the source descriptor by value.
error IoctlFileClone(int destFd, int srcFd) { return errOf(ioctlVal(destFd, FICLONE_, static_cast<uintptr>(srcFd))); }

error IoctlFileCloneRange(int destFd, const FileCloneRange* value) {
    return errOf(ioctlPtr(destFd, FICLONERANGE_, const_cast<FileCloneRange*>(value)));
}

// ---------------------------------------------------------------------------
// seccomp

std::pair<int, error> SeccompSetModeFilter(uintptr flags, const SockFprog* prog) {
    return intOf(raw([&] {
        return ::syscall(SYS_seccomp, static_cast<unsigned>(SECCOMP_SET_MODE_FILTER_), static_cast<unsigned>(flags), prog);
    }));
}

error SeccompGetNotifSizes(SeccompNotifSizes* sizes) {
    return errOf(raw([&] { return ::syscall(SYS_seccomp, static_cast<unsigned>(SECCOMP_GET_NOTIF_SIZES_), 0U, sizes); }));
}

error IoctlSeccompNotifRecv(int fd, SeccompNotif* req) {
    // The kernel wants the struct zeroed.
    *req = SeccompNotif{};
    return errOf(ioctlPtr(fd, SECCOMP_IOCTL_NOTIF_RECV_, req));
}

error IoctlSeccompNotifSend(int fd, const SeccompNotifResp* resp) {
    return errOf(ioctlPtr(fd, SECCOMP_IOCTL_NOTIF_SEND_, const_cast<SeccompNotifResp*>(resp)));
}

error IoctlSeccompNotifIDValid(int fd, uint64 id) {
    uint64 v = id;
    return errOf(ioctlPtr(fd, SECCOMP_IOCTL_NOTIF_ID_VALID_, &v));
}

error IoctlSeccompNotifSetFlags(int fd, uintptr flags) {
    // The flags are the argument itself, not what it points to.
    return errOf(ioctlVal(fd, SECCOMP_IOCTL_NOTIF_SET_FLAGS_, flags));
}

std::pair<int, error> IoctlSeccompNotifAddfd(int fd, const SeccompNotifAddfd* addfd) {
    return intOf(ioctlPtr(fd, SECCOMP_IOCTL_NOTIF_ADDFD_, const_cast<SeccompNotifAddfd*>(addfd)));
}

}  // namespace gopp::unix
