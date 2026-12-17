#include <gopp/io/fs.hpp>
#include <gopp/syscall.hpp>

#include <gopp/runtime.hpp>

#include <signal.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <iterator>
#include <string>
#include <string_view>

namespace gopp::syscall {

// Rusage has struct rusage's fields (os converts them one by one); musl's
// struct has reserved space after them.
static_assert(sizeof(Rusage) <= sizeof(struct rusage));
static_assert(SIGHUP_.value == SIGHUP && SIGINT_.value == SIGINT && SIGQUIT_.value == SIGQUIT &&
              SIGKILL_.value == SIGKILL && SIGTERM_.value == SIGTERM && SIGPIPE_.value == SIGPIPE &&
              SIGCHLD_.value == SIGCHLD && SIGUSR1_.value == SIGUSR1 && SIGWINCH_.value == SIGWINCH &&
              SIGURG_.value == SIGURG && SIGCONT_.value == SIGCONT && SIGTSTP_.value == SIGTSTP &&
              SIGSTOP_.value == SIGSTOP && SIGSYS_.value == SIGSYS && SIGTRAP_.value == SIGTRAP);

// Go's errno texts (syscall's errors table), which are glibc's strerror
// texts starting in lowercase. They're a table of their own rather than the C
// library's strerror, whose texts differ between C libraries: musl's ETIMEDOUT
// is "Operation timed out", glibc's and Go's "connection timed out". An empty
// entry is a code without a text.
constexpr std::string_view errnoTexts[] = {
    "",  // 0
    "operation not permitted",  // 1
    "no such file or directory",  // 2
    "no such process",  // 3
    "interrupted system call",  // 4
    "input/output error",  // 5
    "no such device or address",  // 6
    "argument list too long",  // 7
    "exec format error",  // 8
    "bad file descriptor",  // 9
    "no child processes",  // 10
    "resource temporarily unavailable",  // 11
    "cannot allocate memory",  // 12
    "permission denied",  // 13
    "bad address",  // 14
    "block device required",  // 15
    "device or resource busy",  // 16
    "file exists",  // 17
    "invalid cross-device link",  // 18
    "no such device",  // 19
    "not a directory",  // 20
    "is a directory",  // 21
    "invalid argument",  // 22
    "too many open files in system",  // 23
    "too many open files",  // 24
    "inappropriate ioctl for device",  // 25
    "text file busy",  // 26
    "file too large",  // 27
    "no space left on device",  // 28
    "illegal seek",  // 29
    "read-only file system",  // 30
    "too many links",  // 31
    "broken pipe",  // 32
    "numerical argument out of domain",  // 33
    "numerical result out of range",  // 34
    "resource deadlock avoided",  // 35
    "file name too long",  // 36
    "no locks available",  // 37
    "function not implemented",  // 38
    "directory not empty",  // 39
    "too many levels of symbolic links",  // 40
    "",  // 41
    "no message of desired type",  // 42
    "identifier removed",  // 43
    "channel number out of range",  // 44
    "level 2 not synchronized",  // 45
    "level 3 halted",  // 46
    "level 3 reset",  // 47
    "link number out of range",  // 48
    "protocol driver not attached",  // 49
    "no CSI structure available",  // 50
    "level 2 halted",  // 51
    "invalid exchange",  // 52
    "invalid request descriptor",  // 53
    "exchange full",  // 54
    "no anode",  // 55
    "invalid request code",  // 56
    "invalid slot",  // 57
    "",  // 58
    "bad font file format",  // 59
    "device not a stream",  // 60
    "no data available",  // 61
    "timer expired",  // 62
    "out of streams resources",  // 63
    "machine is not on the network",  // 64
    "package not installed",  // 65
    "object is remote",  // 66
    "link has been severed",  // 67
    "advertise error",  // 68
    "srmount error",  // 69
    "communication error on send",  // 70
    "protocol error",  // 71
    "multihop attempted",  // 72
    "RFS specific error",  // 73
    "bad message",  // 74
    "value too large for defined data type",  // 75
    "name not unique on network",  // 76
    "file descriptor in bad state",  // 77
    "remote address changed",  // 78
    "can not access a needed shared library",  // 79
    "accessing a corrupted shared library",  // 80
    ".lib section in a.out corrupted",  // 81
    "attempting to link in too many shared libraries",  // 82
    "cannot exec a shared library directly",  // 83
    "invalid or incomplete multibyte or wide character",  // 84
    "interrupted system call should be restarted",  // 85
    "streams pipe error",  // 86
    "too many users",  // 87
    "socket operation on non-socket",  // 88
    "destination address required",  // 89
    "message too long",  // 90
    "protocol wrong type for socket",  // 91
    "protocol not available",  // 92
    "protocol not supported",  // 93
    "socket type not supported",  // 94
    "operation not supported",  // 95
    "protocol family not supported",  // 96
    "address family not supported by protocol",  // 97
    "address already in use",  // 98
    "cannot assign requested address",  // 99
    "network is down",  // 100
    "network is unreachable",  // 101
    "network dropped connection on reset",  // 102
    "software caused connection abort",  // 103
    "connection reset by peer",  // 104
    "no buffer space available",  // 105
    "transport endpoint is already connected",  // 106
    "transport endpoint is not connected",  // 107
    "cannot send after transport endpoint shutdown",  // 108
    "too many references: cannot splice",  // 109
    "connection timed out",  // 110
    "connection refused",  // 111
    "host is down",  // 112
    "no route to host",  // 113
    "operation already in progress",  // 114
    "operation now in progress",  // 115
    "stale file handle",  // 116
    "structure needs cleaning",  // 117
    "not a XENIX named type file",  // 118
    "no XENIX semaphores available",  // 119
    "is a named type file",  // 120
    "remote I/O error",  // 121
    "disk quota exceeded",  // 122
    "no medium found",  // 123
    "wrong medium type",  // 124
    "operation canceled",  // 125
    "required key not available",  // 126
    "key has expired",  // 127
    "key has been revoked",  // 128
    "key was rejected by service",  // 129
    "owner died",  // 130
    "state not recoverable",  // 131
    "operation not possible due to RF-kill",  // 132
    "memory page has hardware error",  // 133
};

string Errno::Error() const {
    if (Code > 0 && static_cast<std::size_t>(Code) < std::size(errnoTexts) && !errnoTexts[Code].empty())
        return string(errnoTexts[Code]);
    // glibc's text for a code it has none for; Go's is "errno <n>".
    return string("unknown error " + std::to_string(Code));
}

bool Errno::Timeout() const noexcept { return Code == EAGAIN || Code == ETIMEDOUT; }

bool Errno::Is(const errorInterface* target) const noexcept {
    if (target == fs::ErrPermission.get()) return Code == EACCES || Code == EPERM;
    if (target == fs::ErrExist.get()) return Code == EEXIST || Code == ENOTEMPTY;
    if (target == fs::ErrNotExist.get()) return Code == ENOENT;
    if (target == errors::ErrUnsupported.get()) return Code == ENOSYS || Code == ENOTSUP || Code == EOPNOTSUPP;
    if (auto* e = dynamic_cast<const Errno*>(target)) return e->Code == Code;
    return false;
}

namespace {

// One error per errno Linux defines, made on first use and kept.
constexpr int nerrno = 134;

const error* errnoTable() {
    static const error* table = [] {
        auto* t = new error[nerrno];
        for (int i = 0; i < nerrno; i++) t[i] = make_ptr<Errno>(i);
        return t;
    }();
    return table;
}

}  // namespace

gopp::error errnoError(int code) {
    if (code >= 0 && code < nerrno) return errnoTable()[code];
    return make_ptr<Errno>(code);
}

const error E2BIG_ = errnoError(E2BIG);
const error EACCES_ = errnoError(EACCES);
const error EAGAIN_ = errnoError(EAGAIN);
const error EBADF_ = errnoError(EBADF);
const error ECHILD_ = errnoError(ECHILD);
const error EEXIST_ = errnoError(EEXIST);
const error EINTR_ = errnoError(EINTR);
const error EINVAL_ = errnoError(EINVAL);
const error EISDIR_ = errnoError(EISDIR);
const error ENOENT_ = errnoError(ENOENT);
const error ENOEXEC_ = errnoError(ENOEXEC);
const error ENOSYS_ = errnoError(ENOSYS);
const error ENOTDIR_ = errnoError(ENOTDIR);
const error EPERM_ = errnoError(EPERM);
const error EPIPE_ = errnoError(EPIPE);
const error ESRCH_ = errnoError(ESRCH);
const error EADDRINUSE_ = errnoError(EADDRINUSE);
const error EADDRNOTAVAIL_ = errnoError(EADDRNOTAVAIL);
const error EAFNOSUPPORT_ = errnoError(EAFNOSUPPORT);
const error ECONNREFUSED_ = errnoError(ECONNREFUSED);
const error ECONNRESET_ = errnoError(ECONNRESET);
const error EBUSY_ = errnoError(EBUSY);
const error ELOOP_ = errnoError(ELOOP);
const error ENAMETOOLONG_ = errnoError(ENAMETOOLONG);
const error ENOSPC_ = errnoError(ENOSPC);
const error ENOTEMPTY_ = errnoError(ENOTEMPTY);
const error ENOTSUP_ = errnoError(ENOTSUP);
const error ENOTTY_ = errnoError(ENOTTY);
const error EOPNOTSUPP_ = errnoError(EOPNOTSUPP);
const error EROFS_ = errnoError(EROFS);
const error ESPIPE_ = errnoError(ESPIPE);
const error ETIMEDOUT_ = errnoError(ETIMEDOUT);
const error EWOULDBLOCK_ = errnoError(EWOULDBLOCK);
const error EXDEV_ = errnoError(EXDEV);

namespace {

// Go's zerrors_linux_amd64.go signals table.
constexpr const char* signalNames[] = {
    nullptr,
    "hangup",
    "interrupt",
    "quit",
    "illegal instruction",
    "trace/breakpoint trap",
    "aborted",
    "bus error",
    "floating point exception",
    "killed",
    "user defined signal 1",
    "segmentation fault",
    "user defined signal 2",
    "broken pipe",
    "alarm clock",
    "terminated",
    "stack fault",
    "child exited",
    "continued",
    "stopped (signal)",
    "stopped",
    "stopped (tty input)",
    "stopped (tty output)",
    "urgent I/O condition",
    "CPU time limit exceeded",
    "file size limit exceeded",
    "virtual timer expired",
    "profiling timer expired",
    "window changed",
    "I/O possible",
    "power failure",
    "bad system call",
};

}  // namespace

string Signal::String() const {
    if (value >= 0 && value < static_cast<int>(std::size(signalNames)) && signalNames[value]) {
        return string::fromStatic(signalNames[value]);
    }
    return string("signal " + std::to_string(value));
}

sync::RWMutex ForkLock;

int Getpid() noexcept { return static_cast<int>(::getpid()); }
int Getppid() noexcept { return static_cast<int>(::getppid()); }
int Getuid() noexcept { return static_cast<int>(::getuid()); }
int Geteuid() noexcept { return static_cast<int>(::geteuid()); }
int Getgid() noexcept { return static_cast<int>(::getgid()); }
int Getegid() noexcept { return static_cast<int>(::getegid()); }

gopp::error Kill(int pid, Signal sig) {
    if (::kill(static_cast<pid_t>(pid), sig.value) < 0) return errnoError(errno);
    return nullptr;
}

static_assert(MS_RDONLY_ == MS_RDONLY && MS_BIND_ == MS_BIND && MS_REC_ == MS_REC && MS_PRIVATE_ == MS_PRIVATE &&
              MS_SHARED_ == MS_SHARED && MNT_FORCE_ == MNT_FORCE && MNT_DETACH_ == MNT_DETACH);

namespace {

// A C string of s: false if it holds a NUL (Go's BytePtrFromString, which
// fails with EINVAL).
bool cstr(std::string_view s, std::string& out) {
    if (s.find('\0') != std::string_view::npos) return false;
    out.assign(s);
    return true;
}

// Runs a call that may block, retrying after EINTR; nil or its errno.
template <typename F>
gopp::error blocking(F&& f) {
    for (;;) {
        int r, e;
        {
            runtime::blockingCall b;
            r = f();
            e = errno;
        }
        if (r == 0) return nullptr;
        if (e != EINTR) return errnoError(e);
    }
}

}  // namespace

gopp::error Chroot(std::string_view path) {
    std::string p;
    if (!cstr(path, p)) return EINVAL_;
    return blocking([&] { return ::chroot(p.c_str()); });
}

gopp::error Mount(std::string_view source, std::string_view target, std::string_view fstype, uintptr flags,
                  std::string_view data) {
    std::string src, tgt, fst, dat;
    if (!cstr(source, src) || !cstr(target, tgt) || !cstr(fstype, fst) || !cstr(data, dat)) return EINVAL_;
    // Certain file systems get rather angry and EINVAL if you give them an
    // empty string of data, rather than NULL.
    const void* datap = data.empty() ? nullptr : dat.c_str();
    return blocking([&] { return ::mount(src.c_str(), tgt.c_str(), fst.c_str(), flags, datap); });
}

gopp::error Unmount(std::string_view target, int flags) {
    std::string tgt;
    if (!cstr(target, tgt)) return EINVAL_;
    return blocking([&] { return ::umount2(tgt.c_str(), flags); });
}

int CmsgLen(int datalen) { return static_cast<int>(CMSG_LEN(static_cast<unsigned>(datalen))); }
int CmsgSpace(int datalen) { return static_cast<int>(CMSG_SPACE(static_cast<unsigned>(datalen))); }

namespace {

constexpr std::size_t cmsgAlign(std::size_t n) { return (n + sizeof(std::size_t) - 1) & ~(sizeof(std::size_t) - 1); }

}  // namespace

std::pair<std::vector<SocketControlMessage>, gopp::error> ParseSocketControlMessage(std::span<const byte> b) {
    std::vector<SocketControlMessage> msgs;
    std::size_t i = 0;
    while (i + CMSG_LEN(0) <= b.size()) {
        cmsghdr h;
        std::memcpy(&h, b.data() + i, sizeof(h));
        if (h.cmsg_len < sizeof(cmsghdr) || h.cmsg_len > b.size() - i) return {{}, errnoError(EINVAL)};
        SocketControlMessage m;
        m.Header = {static_cast<uint64_t>(h.cmsg_len), h.cmsg_level, h.cmsg_type};
        m.Data = slice<byte>::of(b.subspan(i + cmsgAlign(sizeof(cmsghdr)), h.cmsg_len - cmsgAlign(sizeof(cmsghdr))));
        msgs.push_back(std::move(m));
        i += cmsgAlign(h.cmsg_len);
    }
    return {msgs, nullptr};
}

slice<byte> UnixRights(std::initializer_list<int> fds) {
    std::size_t datalen = fds.size() * sizeof(int);
    auto b = slice<byte>::make(CMSG_SPACE(datalen));
    cmsghdr h{};
    h.cmsg_level = SOL_SOCKET;
    h.cmsg_type = SCM_RIGHTS;
    h.cmsg_len = CMSG_LEN(datalen);
    std::memcpy(b.data(), &h, sizeof(h));
    std::memcpy(b.data() + cmsgAlign(sizeof(cmsghdr)), fds.begin(), datalen);
    return b;
}

std::pair<std::vector<int>, gopp::error> ParseUnixRights(const SocketControlMessage& m) {
    if (m.Header.Level != SOL_SOCKET || m.Header.Type != SCM_RIGHTS) return {{}, errnoError(EINVAL)};
    std::vector<int> fds(m.Data.size() / sizeof(int));
    std::memcpy(fds.data(), m.Data.data(), fds.size() * sizeof(int));
    return {fds, nullptr};
}

std::pair<std::array<int, 2>, gopp::error> Socketpair(int domain, int typ, int proto) {
    std::array<int, 2> fd{-1, -1};
    if (::socketpair(domain, typ, proto, fd.data()) < 0) return {{-1, -1}, errnoError(errno)};
    return {fd, nullptr};
}

}  // namespace gopp::syscall
