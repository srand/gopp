// Errors and signals on macOS, after Go's zerrors_darwin_arm64.go and
// syscall_unix.go: what syscall.cpp has for Linux. The rest of the package
// (files, processes, sockets) isn't ported yet (docs/macos-port.md).
#if defined(__APPLE__)

#include <gopp/io/fs.hpp>
#include <gopp/syscall.hpp>

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <iterator>
#include <string>
#include <string_view>

namespace gopp::syscall {

static_assert(SIGABRT_.value == SIGABRT &&
              SIGALRM_.value == SIGALRM &&
              SIGBUS_.value == SIGBUS &&
              SIGCHLD_.value == SIGCHLD &&
              SIGCONT_.value == SIGCONT &&
              SIGEMT_.value == SIGEMT &&
              SIGFPE_.value == SIGFPE &&
              SIGHUP_.value == SIGHUP &&
              SIGILL_.value == SIGILL &&
              SIGINFO_.value == SIGINFO &&
              SIGINT_.value == SIGINT &&
              SIGIO_.value == SIGIO &&
              SIGIOT_.value == SIGIOT &&
              SIGKILL_.value == SIGKILL &&
              SIGPIPE_.value == SIGPIPE &&
              SIGPROF_.value == SIGPROF &&
              SIGQUIT_.value == SIGQUIT &&
              SIGSEGV_.value == SIGSEGV &&
              SIGSTOP_.value == SIGSTOP &&
              SIGSYS_.value == SIGSYS &&
              SIGTERM_.value == SIGTERM &&
              SIGTRAP_.value == SIGTRAP &&
              SIGTSTP_.value == SIGTSTP &&
              SIGTTIN_.value == SIGTTIN &&
              SIGTTOU_.value == SIGTTOU &&
              SIGURG_.value == SIGURG &&
              SIGUSR1_.value == SIGUSR1 &&
              SIGUSR2_.value == SIGUSR2 &&
              SIGVTALRM_.value == SIGVTALRM &&
              SIGWINCH_.value == SIGWINCH &&
              SIGXCPU_.value == SIGXCPU &&
              SIGXFSZ_.value == SIGXFSZ);

// Go's errno texts (syscall's errors table).
constexpr std::string_view errnoTexts[] = {
    "",  // 0
    "operation not permitted",  // 1
    "no such file or directory",  // 2
    "no such process",  // 3
    "interrupted system call",  // 4
    "input/output error",  // 5
    "device not configured",  // 6
    "argument list too long",  // 7
    "exec format error",  // 8
    "bad file descriptor",  // 9
    "no child processes",  // 10
    "resource deadlock avoided",  // 11
    "cannot allocate memory",  // 12
    "permission denied",  // 13
    "bad address",  // 14
    "block device required",  // 15
    "resource busy",  // 16
    "file exists",  // 17
    "cross-device link",  // 18
    "operation not supported by device",  // 19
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
    "result too large",  // 34
    "resource temporarily unavailable",  // 35
    "operation now in progress",  // 36
    "operation already in progress",  // 37
    "socket operation on non-socket",  // 38
    "destination address required",  // 39
    "message too long",  // 40
    "protocol wrong type for socket",  // 41
    "protocol not available",  // 42
    "protocol not supported",  // 43
    "socket type not supported",  // 44
    "operation not supported",  // 45
    "protocol family not supported",  // 46
    "address family not supported by protocol family",  // 47
    "address already in use",  // 48
    "can't assign requested address",  // 49
    "network is down",  // 50
    "network is unreachable",  // 51
    "network dropped connection on reset",  // 52
    "software caused connection abort",  // 53
    "connection reset by peer",  // 54
    "no buffer space available",  // 55
    "socket is already connected",  // 56
    "socket is not connected",  // 57
    "can't send after socket shutdown",  // 58
    "too many references: can't splice",  // 59
    "operation timed out",  // 60
    "connection refused",  // 61
    "too many levels of symbolic links",  // 62
    "file name too long",  // 63
    "host is down",  // 64
    "no route to host",  // 65
    "directory not empty",  // 66
    "too many processes",  // 67
    "too many users",  // 68
    "disc quota exceeded",  // 69
    "stale NFS file handle",  // 70
    "too many levels of remote in path",  // 71
    "RPC struct is bad",  // 72
    "RPC version wrong",  // 73
    "RPC prog. not avail",  // 74
    "program version wrong",  // 75
    "bad procedure for program",  // 76
    "no locks available",  // 77
    "function not implemented",  // 78
    "inappropriate file type or format",  // 79
    "authentication error",  // 80
    "need authenticator",  // 81
    "device power is off",  // 82
    "device error",  // 83
    "value too large to be stored in data type",  // 84
    "bad executable (or shared library)",  // 85
    "bad CPU type in executable",  // 86
    "shared library version mismatch",  // 87
    "malformed Mach-o file",  // 88
    "operation canceled",  // 89
    "identifier removed",  // 90
    "no message of desired type",  // 91
    "illegal byte sequence",  // 92
    "attribute not found",  // 93
    "bad message",  // 94
    "EMULTIHOP (Reserved)",  // 95
    "no message available on STREAM",  // 96
    "ENOLINK (Reserved)",  // 97
    "no STREAM resources",  // 98
    "not a STREAM",  // 99
    "protocol error",  // 100
    "STREAM ioctl timeout",  // 101
    "operation not supported on socket",  // 102
    "policy not found",  // 103
    "state not recoverable",  // 104
    "previous owner died",  // 105
    "interface output queue is full",  // 106
};

string Errno::Error() const {
    if (Code > 0 && static_cast<std::size_t>(Code) < std::size(errnoTexts)) return string(errnoTexts[Code]);
    return string("errno " + std::to_string(Code));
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

// One error per errno macOS defines, made on first use and kept.
constexpr int nerrno = std::size(errnoTexts);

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

// Go's signals table.
constexpr const char* signalNames[] = {
    nullptr,
    "hangup",
    "interrupt",
    "quit",
    "illegal instruction",
    "trace/BPT trap",
    "abort trap",
    "EMT trap",
    "floating point exception",
    "killed",
    "bus error",
    "segmentation fault",
    "bad system call",
    "broken pipe",
    "alarm clock",
    "terminated",
    "urgent I/O condition",
    "suspended (signal)",
    "suspended",
    "continued",
    "child exited",
    "stopped (tty input)",
    "stopped (tty output)",
    "I/O possible",
    "cputime limit exceeded",
    "filesize limit exceeded",
    "virtual timer expired",
    "profiling timer expired",
    "window size changes",
    "information request",
    "user defined signal 1",
    "user defined signal 2",
};

}  // namespace

string Signal::String() const {
    if (value >= 0 && value < static_cast<int>(std::size(signalNames)) && signalNames[value]) {
        return string::fromStatic(signalNames[value]);
    }
    return string("signal " + std::to_string(value));
}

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

}  // namespace gopp::syscall

#endif  // __APPLE__
