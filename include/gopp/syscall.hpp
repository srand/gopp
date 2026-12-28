// The syscall package: the errors of system calls, signals, wait statuses
// and the attributes of new processes, the socket control
// messages of Unix domain sockets (Go's sockcmsg_unix.go), and the calls
// on files, descriptors, processes, resources and namespaces of Go's
// syscall_linux.go (Stat, Statfs, Flock, Pipe2, Wait4, Unshare, ...).
//
// Go's names of errno and signal constants are C macros, so they carry a
// trailing _ here, as io::EOF_ does: syscall::SIGTERM_, syscall::ECHILD_.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/base.hpp>
#include <gopp/errors.hpp>
#include <gopp/slice.hpp>
#include <gopp/string.hpp>
#include <gopp/sync.hpp>

#include <array>
#include <cstdint>
#include <format>
#include <functional>
#include <initializer_list>
#include <optional>
#include <ostream>
#include <span>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#endif

namespace gopp::syscall {

// syscall.Errno: an errno from a system call. errors::Is matches it with
// the fs errors: ENOENT is fs::ErrNotExist, EEXIST and ENOTEMPTY are
// fs::ErrExist, and EACCES and EPERM are fs::ErrPermission; ENOSYS,
// ENOTSUP and EOPNOTSUPP are errors::ErrUnsupported (Linux's and macOS' mapping; see
// the Windows section for Windows'); and with another Errno of the same code, such as syscall::ECHILD_. Compare codes
// with errors::As<syscall::Errno>(err)->Code.
struct Errno : errorInterface {
    int Code;
    explicit Errno(int c) : Code(c) {}
    string Error() const override;
    bool Timeout() const noexcept override;
    bool Is(const errorInterface* target) const noexcept override;
};

// An Errno error for code. The codes Linux defines have one error each,
// so that err == syscall::ECHILD_ holds for an error made from ECHILD.
gopp::error errnoError(int code);

#if !defined(_WIN32)
// syscall.Cmsghdr: the header of a socket control message.
struct Cmsghdr {
#if defined(__APPLE__)
    uint32_t Len = 0;
#else
    uint64_t Len = 0;
#endif
    int32_t Level = 0;
    int32_t Type = 0;
};

// syscall.SocketControlMessage
struct SocketControlMessage {
    Cmsghdr Header;
    slice<byte> Data;
};

// The length of a control message with datalen bytes of data, and the
// room it takes in a buffer (CMSG_LEN and CMSG_SPACE).
int CmsgLen(int datalen);
int CmsgSpace(int datalen);

// syscall.ParseSocketControlMessage: the messages in the out-of-band data
// of a ReadMsgUnix; EINVAL if they're malformed.
std::pair<std::vector<SocketControlMessage>, gopp::error> ParseSocketControlMessage(std::span<const byte> b);

// syscall.UnixRights: an SCM_RIGHTS message passing the descriptors fds,
// for WriteMsgUnix.
slice<byte> UnixRights(std::initializer_list<int> fds);

// syscall.ParseUnixRights: the descriptors of an SCM_RIGHTS message.
std::pair<std::vector<int>, gopp::error> ParseUnixRights(const SocketControlMessage& m);

// syscall.Socketpair: a connected pair of sockets, as socketpair(2).
std::pair<std::array<int, 2>, gopp::error> Socketpair(int domain, int typ, int proto);

#endif

// syscall.RawConn: access to a descriptor (the SyscallConn of net's
// connections and os::File, and Dialer::Control).
struct RawConn : public virtual object {
    // Calls f with the descriptor, which stays open meanwhile.
    virtual gopp::error Control(std::function<void(uintptr)> f) = 0;
    // Calls f with the descriptor until it returns true; after each false
    // it waits until the descriptor is readable.
    virtual gopp::error Read(std::function<bool(uintptr)> f) = 0;
    // Likewise, waiting until it's writable.
    virtual gopp::error Write(std::function<bool(uintptr)> f) = 0;
};

// syscall.Conn: something with a descriptor (net's connections and
// listeners, os::File).
struct Conn : public virtual object {
    virtual std::pair<ptr<RawConn>, gopp::error> SyscallConn() = 0;
};

// Go's errno constants, as errors (Linux's codes; on Windows, Go's
// invented ones).
extern const error E2BIG_;
extern const error EACCES_;
extern const error EAGAIN_;
extern const error EBADF_;
extern const error ECHILD_;
extern const error EEXIST_;
extern const error EINTR_;
extern const error EINVAL_;
extern const error EISDIR_;
extern const error ENOENT_;
extern const error ENOEXEC_;
extern const error ENOSYS_;
extern const error ENOTDIR_;
extern const error EPERM_;
extern const error EPIPE_;
extern const error ESRCH_;
extern const error EADDRINUSE_;
extern const error EADDRNOTAVAIL_;
extern const error EAFNOSUPPORT_;
extern const error ECONNREFUSED_;
extern const error ECONNRESET_;
extern const error EBUSY_;
extern const error ELOOP_;
extern const error ENAMETOOLONG_;
extern const error ENOSPC_;
extern const error ENOTEMPTY_;
extern const error ENOTSUP_;      // the same code as EOPNOTSUPP
extern const error ENOTTY_;
extern const error EOPNOTSUPP_;
extern const error EROFS_;
extern const error ESPIPE_;
extern const error ETIMEDOUT_;
extern const error EWOULDBLOCK_;  // the same code as EAGAIN
extern const error EXDEV_;

// syscall.Signal: a signal number. Its String is Linux's description:
// "interrupt", "terminated", or "signal 99" for others. It converts to
// os::Signal.
struct Signal {
    int value = 0;

    constexpr Signal() noexcept = default;
    constexpr explicit Signal(int v) noexcept : value(v) {}
    constexpr explicit operator int() const noexcept { return value; }

    string String() const;

    friend constexpr bool operator==(Signal a, Signal b) noexcept { return a.value == b.value; }
    friend std::ostream& operator<<(std::ostream& os, Signal s) { return os << s.String(); }
};

// syscall.Sockaddr: a socket's address, for Bind, Sendto and Recvfrom:
// a SockaddrInet4, SockaddrInet6 or SockaddrUnix.
class Sockaddr : public object {
public:
    // The address as the system's struct sockaddr, written to buf (at
    // least 112 bytes, a sockaddr_un); its length, or 0 if it can't be
    // one.
    virtual uint32 raw(std::span<byte> buf) const = 0;
};

// syscall.SockaddrInet4
class SockaddrInet4 : public Sockaddr {
public:
    int Port = 0;
    std::array<byte, 4> Addr{};
    uint32 raw(std::span<byte> buf) const override;
};

// syscall.SockaddrInet6
class SockaddrInet6 : public Sockaddr {
public:
    int Port = 0;
    uint32 ZoneId = 0;
    std::array<byte, 16> Addr{};
    uint32 raw(std::span<byte> buf) const override;
};

// syscall.SockaddrUnix: a path, or an abstract name that starts with '@'
// (Linux).
class SockaddrUnix : public Sockaddr {
public:
    string Name;
    uint32 raw(std::span<byte> buf) const override;
};

#if defined(_WIN32)

// ---------------------------------------------------------------------------
// Windows (Go's syscall_windows.go, types_windows.go and
// zerrors_windows.go). An Errno's Code is a Windows error code
// (ERROR_FILE_NOT_FOUND, ...), or one of the errno values Go invents for
// the names other systems have (E2BIG_ and friends, from
// APPLICATION_ERROR_ on; ENOENT_ and ENOTDIR_ are ERROR_FILE_NOT_FOUND_
// and ERROR_PATH_NOT_FOUND_). Its Error is Go's text for an invented
// value and Windows' message (FormatMessageW, in US English if Windows
// has it) for the others. errors::Is matches it as Go's does:
// ERROR_ACCESS_DENIED is fs::ErrPermission, ERROR_ALREADY_EXISTS,
// ERROR_FILE_EXISTS and ERROR_DIR_NOT_EMPTY are fs::ErrExist,
// ERROR_FILE_NOT_FOUND, ERROR_PATH_NOT_FOUND and ERROR_BAD_NETPATH are
// fs::ErrNotExist, and ERROR_NOT_SUPPORTED, ERROR_CALL_NOT_IMPLEMENTED,
// ENOSYS_, ENOTSUP_, EOPNOTSUPP_ and EWINDOWS_ are
// errors::ErrUnsupported.

// syscall.Handle: a Windows HANDLE, as an integer.
using Handle = uintptr;
// syscall.InvalidHandle: INVALID_HANDLE_VALUE.
inline constexpr Handle InvalidHandle = ~Handle(0);

// syscall.APPLICATION_ERROR: the first error code Windows leaves to
// applications, where Go's invented errno values start.
inline constexpr int APPLICATION_ERROR_ = 1 << 29;

// More of Go's invented errno values.
extern const error EBADFD_;
extern const error EIO_;
extern const error EMFILE_;
extern const error ENOMEM_;
extern const error ENOTCONN_;
extern const error ERANGE_;
// syscall.EWINDOWS: "not supported by windows", the error of the calls
// Windows doesn't have (Fchown, Link of syscall, ...).
extern const error EWINDOWS_;

// The Windows error codes Go names, as errors.
extern const error ERROR_FILE_NOT_FOUND_;       // 2
extern const error ERROR_PATH_NOT_FOUND_;       // 3
extern const error ERROR_ACCESS_DENIED_;        // 5
extern const error ERROR_NO_MORE_FILES_;        // 18
extern const error ERROR_HANDLE_EOF_;           // 38
extern const error ERROR_NETNAME_DELETED_;      // 64
extern const error ERROR_FILE_EXISTS_;          // 80
extern const error ERROR_BROKEN_PIPE_;          // 109
extern const error ERROR_BUFFER_OVERFLOW_;      // 111
extern const error ERROR_INSUFFICIENT_BUFFER_;  // 122
extern const error ERROR_MOD_NOT_FOUND_;        // 126
extern const error ERROR_PROC_NOT_FOUND_;       // 127
extern const error ERROR_DIR_NOT_EMPTY_;        // 145
extern const error ERROR_ALREADY_EXISTS_;       // 183
extern const error ERROR_ENVVAR_NOT_FOUND_;     // 203
extern const error ERROR_MORE_DATA_;            // 234
extern const error ERROR_OPERATION_ABORTED_;    // 995
extern const error ERROR_IO_PENDING_;           // 997
extern const error ERROR_NOT_FOUND_;            // 1168
extern const error ERROR_PRIVILEGE_NOT_HELD_;   // 1314
extern const error WSAEACCES_;                  // 10013
extern const error WSAENOPROTOOPT_;             // 10042
extern const error WSAECONNABORTED_;            // 10053
extern const error WSAECONNRESET_;              // 10054

// syscall.GetLastError: the thread's last error as an Errno, or nil.
gopp::error GetLastError() noexcept;

// Go's invented signal numbers: os/signal turns the console's control
// events into SIGINT_ and SIGTERM_; the others exist for portable code.
inline constexpr Signal SIGHUP_{0x1};
inline constexpr Signal SIGINT_{0x2};
inline constexpr Signal SIGQUIT_{0x3};
inline constexpr Signal SIGILL_{0x4};
inline constexpr Signal SIGTRAP_{0x5};
inline constexpr Signal SIGABRT_{0x6};
inline constexpr Signal SIGBUS_{0x7};
inline constexpr Signal SIGFPE_{0x8};
inline constexpr Signal SIGKILL_{0x9};
inline constexpr Signal SIGSEGV_{0xb};
inline constexpr Signal SIGPIPE_{0xd};
inline constexpr Signal SIGALRM_{0xe};
inline constexpr Signal SIGTERM_{0xf};

// Go's invented open flags, which syscall::Open maps to CreateFileW's
// arguments. The high 12 bits may carry FILE_FLAG_ values (FILE_FLAG_
// OVERLAPPED_, ...), which Open passes on.
inline constexpr int O_RDONLY_ = 0x00000;
inline constexpr int O_WRONLY_ = 0x00001;
inline constexpr int O_RDWR_ = 0x00002;
inline constexpr int O_CREAT_ = 0x00040;
inline constexpr int O_EXCL_ = 0x00080;
inline constexpr int O_NOCTTY_ = 0x00100;
inline constexpr int O_TRUNC_ = 0x00200;
inline constexpr int O_NONBLOCK_ = 0x00800;
inline constexpr int O_APPEND_ = 0x00400;
inline constexpr int O_SYNC_ = 0x01000;
inline constexpr int O_ASYNC_ = 0x02000;
inline constexpr int O_CLOEXEC_ = 0x80000;

// The CreateFileW flags Open passes on from its flag's high bits.
inline constexpr int FILE_FLAG_OPEN_REPARSE_POINT_ = 0x00200000;
inline constexpr int FILE_FLAG_BACKUP_SEMANTICS_ = 0x02000000;
inline constexpr int FILE_FLAG_OVERLAPPED_ = 0x40000000;

// The mode bits Go's Windows calls look at: S_IWRITE_ (a file without it
// is read-only).
inline constexpr uint32 S_IFMT_ = 0x1f000;
inline constexpr uint32 S_IFIFO_ = 0x1000;
inline constexpr uint32 S_IFCHR_ = 0x2000;
inline constexpr uint32 S_IFDIR_ = 0x4000;
inline constexpr uint32 S_IFREG_ = 0x8000;
inline constexpr uint32 S_IFLNK_ = 0xa000;
inline constexpr uint32 S_IRUSR_ = 0x100;
inline constexpr uint32 S_IWRITE_ = 0x80;
inline constexpr uint32 S_IWUSR_ = 0x80;
inline constexpr uint32 S_IXUSR_ = 0x40;

// File attributes (GetFileAttributesExW and friends).
inline constexpr uint32 FILE_ATTRIBUTE_READONLY_ = 0x00000001;
inline constexpr uint32 FILE_ATTRIBUTE_HIDDEN_ = 0x00000002;
inline constexpr uint32 FILE_ATTRIBUTE_SYSTEM_ = 0x00000004;
inline constexpr uint32 FILE_ATTRIBUTE_DIRECTORY_ = 0x00000010;
inline constexpr uint32 FILE_ATTRIBUTE_ARCHIVE_ = 0x00000020;
inline constexpr uint32 FILE_ATTRIBUTE_NORMAL_ = 0x00000080;
inline constexpr uint32 FILE_ATTRIBUTE_REPARSE_POINT_ = 0x00000400;

// GetFileType's results.
inline constexpr uint32 FILE_TYPE_UNKNOWN_ = 0x0000;
inline constexpr uint32 FILE_TYPE_DISK_ = 0x0001;
inline constexpr uint32 FILE_TYPE_CHAR_ = 0x0002;
inline constexpr uint32 FILE_TYPE_PIPE_ = 0x0003;
inline constexpr uint32 FILE_TYPE_REMOTE_ = 0x8000;

// syscall.Filetime: a FILETIME, 100-nanosecond intervals since 1601.
struct Filetime {
    uint32 LowDateTime = 0;
    uint32 HighDateTime = 0;
    // Nanoseconds since the Unix epoch.
    constexpr int64 Nanoseconds() const noexcept {
        int64 nsec = static_cast<int64>(uint64(HighDateTime) << 32 | LowDateTime);
        nsec -= 116444736000000000LL;  // change starting time to the Unix epoch
        return nsec * 100;
    }
    friend constexpr bool operator==(const Filetime&, const Filetime&) = default;
};

// syscall.NsecToFiletime
constexpr Filetime NsecToFiletime(int64 nsec) noexcept {
    nsec /= 100;
    nsec += 116444736000000000LL;
    return Filetime{static_cast<uint32>(nsec & 0xffffffff), static_cast<uint32>(uint64(nsec) >> 32 & 0xffffffff)};
}

// syscall.Timeval: Windows' (winsock's) struct timeval.
struct Timeval {
    int32 Sec = 0;
    int32 Usec = 0;
    constexpr int64 Nanoseconds() const noexcept { return (int64(Sec) * 1000000 + int64(Usec)) * 1000; }
    constexpr int64 Nano() const noexcept { return Nanoseconds(); }
};

// syscall.Timespec
struct Timespec {
    int64 Sec = 0;
    int64 Nsec = 0;
    constexpr std::pair<int64, int64> Unix() const noexcept { return {Sec, Nsec}; }
    constexpr int64 Nano() const noexcept { return Sec * 1000000000 + Nsec; }
    friend constexpr bool operator==(const Timespec&, const Timespec&) = default;
};

// syscall.TimespecToNsec
constexpr int64 TimespecToNsec(Timespec ts) noexcept { return ts.Nano(); }
// syscall.NsecToTimespec: rounds toward minus infinity.
constexpr Timespec NsecToTimespec(int64 nsec) noexcept {
    int64 sec = nsec / 1000000000;
    nsec %= 1000000000;
    if (nsec < 0) {
        nsec += 1000000000;
        --sec;
    }
    return Timespec{sec, nsec};
}
// syscall.NsecToTimeval
constexpr Timeval NsecToTimeval(int64 nsec) noexcept {
    return Timeval{static_cast<int32>(nsec / 1000000000), static_cast<int32>(nsec % 1000000000 / 1000)};
}

// syscall.WaitStatus: how a process ended, its exit code. A Windows
// process always exits; Go's methods for signals report none.
struct WaitStatus {
    uint32 ExitCode = 0;
    constexpr bool Exited() const noexcept { return true; }
    constexpr int ExitStatus() const noexcept { return static_cast<int>(ExitCode); }
    constexpr syscall::Signal Signal() const noexcept { return syscall::Signal(-1); }
    constexpr bool CoreDump() const noexcept { return false; }
    constexpr bool Stopped() const noexcept { return false; }
    constexpr bool Continued() const noexcept { return false; }
    constexpr syscall::Signal StopSignal() const noexcept { return syscall::Signal(-1); }
    constexpr bool Signaled() const noexcept { return false; }
    constexpr int TrapCause() const noexcept { return -1; }
    friend constexpr bool operator==(WaitStatus a, WaitStatus b) noexcept { return a.ExitCode == b.ExitCode; }
};

// syscall.Rusage: the times of a process (GetProcessTimes).
struct Rusage {
    Filetime CreationTime;
    Filetime ExitTime;
    Filetime KernelTime;
    Filetime UserTime;
};

// go++: an attribute of a new process's attribute list
// (UpdateProcThreadAttribute), for SysProcAttr's ProcThreadAttributes:
// Attribute is a PROC_THREAD_ATTRIBUTE_ value (x/sys/windows names them),
// Value and Size the attribute's value, which must stay valid until
// StartProcess returns.
struct ProcThreadAttribute {
    uintptr Attribute = 0;
    const void* Value = nullptr;
    uintptr Size = 0;
};

// syscall.SysProcAttr: Windows' attributes of a new process (os/exec).
// (Go's ProcessAttributes and ThreadAttributes, security descriptors for
// the new process and thread, aren't ported.) ProcThreadAttributes and
// JobObject are go++'s: Go's SysProcAttr has neither.
struct SysProcAttr {
    // Starts the process with its window hidden (SW_HIDE).
    bool HideWindow = false;
    // The command line, if not empty, instead of the one made from the
    // arguments with EscapeArg.
    string CmdLine{};
    // CreateProcessW's creation flags (CREATE_NEW_PROCESS_GROUP_, ...),
    // besides the ones StartProcess sets itself.
    uint32 CreationFlags = 0;
    // If set, the process runs in this token's security context
    // (CreateProcessAsUserW).
    Handle Token = 0;
    // The process inherits no handle, not even its standard handles.
    bool NoInheritHandles = false;
    // More handles for the process to inherit, already inheritable.
    std::vector<Handle> AdditionalInheritedHandles{};
    // If set, the process's parent is this process instead of the caller
    // (PROC_THREAD_ATTRIBUTE_PARENT_PROCESS); AdditionalInheritedHandles
    // must then be handles of that process.
    Handle ParentProcess = 0;
    // go++: more attributes for the process's attribute list, after the
    // handle list and the parent process, which StartProcess sets itself
    // (don't repeat those): for example an AppContainer's
    // SECURITY_CAPABILITIES (x/sys/windows's SECURITY_CAPABILITIES,
    // PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES). Go has no such field;
    // x/sys/windows's ProcThreadAttributeListContainer serves its own
    // CreateProcess instead.
    std::vector<ProcThreadAttribute> ProcThreadAttributes{};
    // go++: a job object (x/sys/windows's CreateJobObject) the process
    // joins before it runs any code: StartProcess creates it suspended,
    // assigns it to the job (AssignProcessToJobObject), then resumes its
    // first thread. With CreationFlags's CREATE_SUSPENDED_ too,
    // StartProcess fails with EINVAL_: it returns no handle of the thread
    // (as in Go), so the process could never be resumed. If the process
    // can't join the job, StartProcess
    // terminates it and returns the error. Go has no such field: a Go
    // program assigns the process after it started, which races with the
    // process's own children, or uses PROC_THREAD_ATTRIBUTE_JOB_LIST
    // (Windows 10 and later) through x/sys's CreateProcess.
    Handle JobObject = 0;
};

// syscall.ProcAttr: the attributes of StartProcess.
struct ProcAttr {
    string Dir{};                  // the working directory, if not empty
    slice<string> Env{};           // the environment
    std::vector<uintptr> Files{};  // the standard input, output and error (three handles; 0 for none)
    const SysProcAttr* Sys = nullptr;
};

// CreateProcessW's creation flags Go names.
inline constexpr uint32 CREATE_NEW_PROCESS_GROUP_ = 0x00000200;
inline constexpr uint32 CREATE_UNICODE_ENVIRONMENT_ = 0x00000400;
inline constexpr uint32 CREATE_NEW_CONSOLE_ = 0x00000010;
inline constexpr uint32 CREATE_SUSPENDED_ = 0x00000004;
inline constexpr uint32 DETACHED_PROCESS_ = 0x00000008;

// The access rights of a process handle Go names (OpenProcess).
inline constexpr uint32 PROCESS_TERMINATE_ = 0x0001;
inline constexpr uint32 PROCESS_QUERY_INFORMATION_ = 0x0400;
inline constexpr uint32 PROCESS_QUERY_LIMITED_INFORMATION_ = 0x1000;
inline constexpr uint32 SYNCHRONIZE_ = 0x00100000;
inline constexpr uint32 STANDARD_RIGHTS_READ_ = 0x00020000;

// syscall.StartProcess: starts the program argv0 with CreateProcessW, the
// command line made from argv by makeCmdLine (EscapeArg and spaces) unless
// attr->Sys->CmdLine is set, and returns its pid and process handle,
// which the caller closes. attr->Files must hold three handles; the
// process inherits them, as its standard handles, and
// attr->Sys->AdditionalInheritedHandles, and no other handle
// (PROC_THREAD_ATTRIBUTE_HANDLE_LIST). The environment block is
// attr->Env, sorted by name as Windows wants; with attr->Dir, argv0 is
// taken relative to it, as on Unix. More than three files is EWINDOWS_,
// fewer EINVAL_, as in Go.
std::tuple<int, Handle, gopp::error> StartProcess(std::string_view argv0, std::span<const string> argv,
                                                  const ProcAttr* attr);
// syscall.OpenProcess
std::pair<Handle, gopp::error> OpenProcess(uint32 access, bool inheritHandle, uint32 pid);
// syscall.TerminateProcess
gopp::error TerminateProcess(Handle h, uint32 exitCode);
// syscall.GetExitCodeProcess
gopp::error GetExitCodeProcess(Handle h, uint32* exitCode);
// syscall.GetProcessTimes
gopp::error GetProcessTimes(Handle h, Filetime* creationTime, Filetime* exitTime, Filetime* kernelTime,
                            Filetime* userTime);
// syscall.GetCurrentProcess: the pseudo-handle of this process.
Handle GetCurrentProcess() noexcept;
// syscall.DuplicateHandle (DUPLICATE_SAME_ACCESS_ and
// DUPLICATE_CLOSE_SOURCE_ for options).
inline constexpr uint32 DUPLICATE_CLOSE_SOURCE_ = 0x1;
inline constexpr uint32 DUPLICATE_SAME_ACCESS_ = 0x2;
gopp::error DuplicateHandle(Handle srcProcess, Handle src, Handle dstProcess, Handle* dst, uint32 access,
                            bool inheritHandle, uint32 options);
// syscall.WaitForSingleObject: WAIT_OBJECT_0_, WAIT_TIMEOUT_, or
// WAIT_FAILED_ and the error. It blocks its thread, which hands its
// processor to another meanwhile.
inline constexpr uint32 INFINITE_ = 0xffffffff;
inline constexpr uint32 WAIT_OBJECT_0_ = 0x00000000;
inline constexpr uint32 WAIT_TIMEOUT_ = 0x00000102;
inline constexpr uint32 WAIT_FAILED_ = 0xffffffff;
std::pair<uint32, gopp::error> WaitForSingleObject(Handle h, uint32 milliseconds);
// syscall.CTRL_BREAK_EVENT and friends: the console's control events.
inline constexpr uint32 CTRL_C_EVENT_ = 0;
inline constexpr uint32 CTRL_BREAK_EVENT_ = 1;
inline constexpr uint32 CTRL_CLOSE_EVENT_ = 2;
inline constexpr uint32 CTRL_LOGOFF_EVENT_ = 5;
inline constexpr uint32 CTRL_SHUTDOWN_EVENT_ = 6;
// syscall.GenerateConsoleCtrlEvent: sends a console's control event to the
// process group pid (0: the console's processes).
gopp::error GenerateConsoleCtrlEvent(uint32 event, uint32 pid);
// syscall.CloseOnExec: the handle is no longer inheritable.
void CloseOnExec(Handle fd);
// syscall.SetHandleInformation's HANDLE_FLAG_INHERIT, and
// GetHandleInformation: whether a handle is inheritable.
inline constexpr uint32 HANDLE_FLAG_INHERIT_ = 0x1;
gopp::error SetHandleInformation(Handle h, uint32 mask, uint32 flags);
std::pair<uint32, gopp::error> GetHandleInformation(Handle h);

// syscall.Win32FileAttributeData: WIN32_FILE_ATTRIBUTE_DATA, which
// os::FileInfo's Sys() points to, as in Go.
struct Win32FileAttributeData {
    uint32 FileAttributes = 0;
    Filetime CreationTime;
    Filetime LastAccessTime;
    Filetime LastWriteTime;
    uint32 FileSizeHigh = 0;
    uint32 FileSizeLow = 0;
};

// syscall.ByHandleFileInformation: BY_HANDLE_FILE_INFORMATION.
struct ByHandleFileInformation {
    uint32 FileAttributes = 0;
    Filetime CreationTime;
    Filetime LastAccessTime;
    Filetime LastWriteTime;
    uint32 VolumeSerialNumber = 0;
    uint32 FileSizeHigh = 0;
    uint32 FileSizeLow = 0;
    uint32 NumberOfLinks = 0;
    uint32 FileIndexHigh = 0;
    uint32 FileIndexLow = 0;
};

// syscall.UTF16FromString: s in UTF-16, with a terminating NUL;
// EINVAL_ if s holds a NUL. Unpaired surrogates, which Windows' names may
// have, are taken from WTF-8, as Go does.
std::pair<std::vector<uint16>, gopp::error> UTF16FromString(std::string_view s);
// syscall.UTF16ToString: the UTF-8 (WTF-8 for unpaired surrogates) of s,
// up to its first NUL.
string UTF16ToString(std::span<const uint16> s);

// syscall.Open: CreateFileW for Go's open flags (O_RDONLY_ and friends);
// perm without S_IWRITE_ makes a new file read-only. Without O_CLOEXEC_
// the handle is inheritable.
std::pair<Handle, gopp::error> Open(std::string_view path, int mode, uint32 perm);
// syscall.Read and Write: one ReadFile or WriteFile on a handle that
// isn't overlapped. Read returns 0 and no error for ERROR_BROKEN_PIPE,
// the end of a pipe, as Go does. They block their thread, which hands
// its processor to another meanwhile.
std::pair<int, gopp::error> Read(Handle fd, std::span<byte> p);
std::pair<int, gopp::error> Write(Handle fd, std::span<const byte> p);
// syscall.Seek: SetFilePointerEx.
std::pair<int64, gopp::error> Seek(Handle fd, int64 offset, int whence);
// syscall.Close: CloseHandle.
gopp::error Close(Handle fd);
// syscall.Pipe: an anonymous pipe, inheritable; p gets the read and the
// write end (EINVAL_ unless it holds two).
gopp::error Pipe(std::span<Handle> p);
// syscall.Fsync and Ftruncate.
gopp::error Fsync(Handle fd);
gopp::error Ftruncate(Handle fd, int64 length);
// syscall.Getwd, Chdir, Mkdir, Rmdir, Unlink and Rename (MoveFileW,
// which doesn't replace newpath).
std::pair<string, gopp::error> Getwd();
gopp::error Chdir(std::string_view path);
gopp::error Mkdir(std::string_view path, uint32 mode);
gopp::error Rmdir(std::string_view path);
gopp::error Unlink(std::string_view path);
gopp::error Rename(std::string_view oldpath, std::string_view newpath);
// syscall.Chmod: sets or clears the read-only attribute after S_IWRITE_.
gopp::error Chmod(std::string_view path, uint32 mode);
// syscall.UtimesNano: the access and modification times (ts must hold
// two); a Nsec of -1 (Go's _UTIME_OMIT) keeps one.
gopp::error UtimesNano(std::string_view path, std::span<const Timespec> ts);
// syscall.Gettimeofday
gopp::error Gettimeofday(Timeval* tv);
// syscall.GetFileType: FILE_TYPE_DISK_, FILE_TYPE_PIPE_, ...
std::pair<uint32, gopp::error> GetFileType(Handle fd);
// syscall.GetFileAttributesEx (with GetFileExInfoStandard) and
// GetFileInformationByHandle.
gopp::error GetFileAttributesEx(std::string_view name, Win32FileAttributeData* data);
gopp::error GetFileInformationByHandle(Handle fd, ByHandleFileInformation* data);
// syscall.FullPath: GetFullPathNameW, the absolute path of name.
std::pair<string, gopp::error> FullPath(std::string_view name);
// syscall.ComputerName: GetComputerNameW.
std::pair<string, gopp::error> ComputerName();
// syscall.CancelIoEx: cancels the handle's I/O (all of it, as Go's
// callers pass a nil OVERLAPPED).
gopp::error CancelIoEx(Handle fd);

// syscall.Getenv, Setenv, Unsetenv, Clearenv and Environ: the process's
// environment, through the Win32 calls (GetEnvironmentVariableW, ...).
std::pair<string, bool> Getenv(std::string_view key);
gopp::error Setenv(std::string_view key, std::string_view value);
gopp::error Unsetenv(std::string_view key);
void Clearenv();
std::vector<string> Environ();

// syscall.Getpid and friends: Windows has no users or groups, whose ids
// are -1, as in Go.
int Getpid() noexcept;
int Getppid() noexcept;
int Getuid() noexcept;
int Geteuid() noexcept;
int Getgid() noexcept;
int Getegid() noexcept;
// syscall.Getpagesize
int Getpagesize() noexcept;
// syscall.Exit: ExitProcess.
[[noreturn]] void Exit(int code);

// syscall.EscapeArg: arg quoted for a command line, as the C runtime's
// argument parsing (CommandLineToArgvW) reads it back.
string EscapeArg(std::string_view arg);


// ---------------------------------------------------------------------------
// Winsock (Go's syscall_windows.go and types_windows.go, and
// internal/syscall/windows's WSASocket). A socket is a Handle (a SOCKET);
// the calls start Winsock (WSAStartup, version 2.2) once, on first use, as
// Go's internal/poll.InitWSA does when net is initialized. Their errors
// are Winsock's codes (WSAECONNREFUSED, 10061, ...) as Errnos.

inline constexpr int AF_UNSPEC_ = 0;
inline constexpr int AF_UNIX_ = 1;
inline constexpr int AF_INET_ = 2;
inline constexpr int AF_INET6_ = 23;
inline constexpr int SOCK_STREAM_ = 1;
inline constexpr int SOCK_DGRAM_ = 2;
inline constexpr int SOCK_RAW_ = 3;
inline constexpr int SOCK_SEQPACKET_ = 5;
inline constexpr int IPPROTO_IP_ = 0;
inline constexpr int IPPROTO_TCP_ = 6;
inline constexpr int IPPROTO_UDP_ = 17;
inline constexpr int IPPROTO_IPV6_ = 0x29;
inline constexpr int SOL_SOCKET_ = 0xffff;
inline constexpr int SO_REUSEADDR_ = 4;
inline constexpr int SO_KEEPALIVE_ = 8;
inline constexpr int SO_DONTROUTE_ = 16;
inline constexpr int SO_BROADCAST_ = 32;
inline constexpr int SO_LINGER_ = 128;
inline constexpr int SO_RCVBUF_ = 0x1002;
inline constexpr int SO_SNDBUF_ = 0x1001;
inline constexpr int SO_ERROR_ = 0x1007;
inline constexpr int SO_TYPE_ = 0x1008;
inline constexpr int SO_UPDATE_ACCEPT_CONTEXT_ = 0x700b;
inline constexpr int SO_UPDATE_CONNECT_CONTEXT_ = 0x7010;
inline constexpr int IPV6_V6ONLY_ = 0x1b;
inline constexpr int TCP_NODELAY_ = 0x01;
inline constexpr int SOMAXCONN_ = 0x7fffffff;
inline constexpr int SHUT_RD_ = 0;
inline constexpr int SHUT_WR_ = 1;
inline constexpr int SHUT_RDWR_ = 2;
// WSASocket's flags.
inline constexpr uint32 WSA_FLAG_OVERLAPPED_ = 0x01;
inline constexpr uint32 WSA_FLAG_NO_HANDLE_INHERIT_ = 0x80;

// Winsock's errors Go names.
extern const error WSAEINVAL_;          // 10022
extern const error WSAEMSGSIZE_;        // 10040
extern const error WSAEAFNOSUPPORT_;    // 10047
extern const error WSAEADDRINUSE_;      // 10048
extern const error WSAEADDRNOTAVAIL_;   // 10049
extern const error WSAENETUNREACH_;     // 10051
extern const error WSAENOTCONN_;        // 10057
extern const error WSAETIMEDOUT_;       // 10060
extern const error WSAECONNREFUSED_;    // 10061
extern const error WSAEHOSTUNREACH_;    // 10065

// syscall.WSAStartup: starts Winsock for this process (versions as
// MAKEWORD(major, minor)). The calls below do it themselves.
gopp::error WSAStartup(uint32 verreq);

// syscall.Socket: socket(2)'s counterpart, a socket whose handle is
// inheritable, as Windows makes them. net uses WSASocket.
std::pair<Handle, gopp::error> Socket(int domain, int typ, int proto);
// internal/syscall/windows.WSASocket (WSASocket is a macro of
// <winsock2.h>): WSASocketW with flags
// (WSA_FLAG_OVERLAPPED_, WSA_FLAG_NO_HANDLE_INHERIT_). Where Windows lacks
// WSA_FLAG_NO_HANDLE_INHERIT_ (before Windows 7 SP1), the socket is made
// without it and then made uninheritable (SetHandleInformation), as Go
// did.
std::pair<Handle, gopp::error> WSASocket_(int domain, int typ, int proto, uint32 flags);
// syscall.Closesocket
gopp::error Closesocket(Handle s);
// syscall.Bind, Connect (a blocking call), Listen and Shutdown.
gopp::error Bind(Handle s, const Sockaddr& sa);
gopp::error Connect(Handle s, const Sockaddr& sa);
gopp::error Listen(Handle s, int backlog);
gopp::error Shutdown(Handle s, int how);
// syscall.Getsockname and Getpeername.
std::pair<ptr<Sockaddr>, gopp::error> Getsockname(Handle s);
std::pair<ptr<Sockaddr>, gopp::error> Getpeername(Handle s);
// syscall.Setsockopt and Getsockopt with the option's bytes, and
// SetsockoptInt and GetsockoptInt for an int option.
gopp::error Setsockopt(Handle s, int level, int opt, std::span<const byte> value);
std::pair<int, gopp::error> Getsockopt(Handle s, int level, int opt, std::span<byte> value);
gopp::error SetsockoptInt(Handle s, int level, int opt, int value);
std::pair<int, gopp::error> GetsockoptInt(Handle s, int level, int opt);
// syscall.WSAIoctl, without overlapped I/O: the bytes written to out.
std::pair<uint32, gopp::error> WSAIoctl(Handle s, uint32 code, std::span<const byte> in, std::span<byte> out);

// syscall.RawSockaddrAny: room for any socket address (a
// SOCKADDR_STORAGE), as Winsock fills it in.
struct RawSockaddrAny {
    alignas(8) std::array<byte, 128> Raw{};
    // The Sockaddr it holds (its first len bytes); EAFNOSUPPORT_ for an
    // address of another family.
    std::pair<ptr<syscall::Sockaddr>, gopp::error> Sockaddr(int len = 128) const;
};

// syscall.LoadConnectEx: finds the ConnectEx and AcceptEx extension
// functions (WSAIoctl's SIO_GET_EXTENSION_FUNCTION_POINTER), once.
gopp::error LoadConnectEx();
// syscall.ConnectEx: starts an overlapped connect of the bound socket s
// to sa; overlapped is the OVERLAPPED of the call. Returns its error
// (ERROR_IO_PENDING_ while it goes on).
gopp::error ConnectEx(Handle s, const Sockaddr& sa, void* overlapped);
// syscall.AcceptEx: starts an overlapped accept on ls into the new
// socket as, with no data: buf gets the local and remote addresses, each
// in addrlen bytes (16 more than a RawSockaddrAny). recvd gets the bytes
// received.
gopp::error AcceptEx(Handle ls, Handle as, std::span<byte> buf, uint32 addrlen, uint32* recvd, void* overlapped);
// syscall.GetAcceptExSockaddrs: the local and remote addresses in the
// buffer of an AcceptEx that completed.
std::pair<ptr<Sockaddr>, ptr<Sockaddr>> GetAcceptExSockaddrs(std::span<const byte> buf, uint32 addrlen);

#else  // Linux and macOS

#if defined(__APPLE__)
inline constexpr Signal SIGABRT_{0x6};
inline constexpr Signal SIGALRM_{0xe};
inline constexpr Signal SIGBUS_{0xa};
inline constexpr Signal SIGCHLD_{0x14};
inline constexpr Signal SIGCONT_{0x13};
inline constexpr Signal SIGEMT_{0x7};
inline constexpr Signal SIGFPE_{0x8};
inline constexpr Signal SIGHUP_{0x1};
inline constexpr Signal SIGILL_{0x4};
inline constexpr Signal SIGINFO_{0x1d};
inline constexpr Signal SIGINT_{0x2};
inline constexpr Signal SIGIO_{0x17};
inline constexpr Signal SIGIOT_{0x6};
inline constexpr Signal SIGKILL_{0x9};
inline constexpr Signal SIGPIPE_{0xd};
inline constexpr Signal SIGPROF_{0x1b};
inline constexpr Signal SIGQUIT_{0x3};
inline constexpr Signal SIGSEGV_{0xb};
inline constexpr Signal SIGSTOP_{0x11};
inline constexpr Signal SIGSYS_{0xc};
inline constexpr Signal SIGTERM_{0xf};
inline constexpr Signal SIGTRAP_{0x5};
inline constexpr Signal SIGTSTP_{0x12};
inline constexpr Signal SIGTTIN_{0x15};
inline constexpr Signal SIGTTOU_{0x16};
inline constexpr Signal SIGURG_{0x10};
inline constexpr Signal SIGUSR1_{0x1e};
inline constexpr Signal SIGUSR2_{0x1f};
inline constexpr Signal SIGVTALRM_{0x1a};
inline constexpr Signal SIGWINCH_{0x1c};
inline constexpr Signal SIGXCPU_{0x18};
inline constexpr Signal SIGXFSZ_{0x19};
#else
inline constexpr Signal SIGABRT_{0x6};
inline constexpr Signal SIGALRM_{0xe};
inline constexpr Signal SIGBUS_{0x7};
inline constexpr Signal SIGCHLD_{0x11};
inline constexpr Signal SIGCLD_{0x11};
inline constexpr Signal SIGCONT_{0x12};
inline constexpr Signal SIGFPE_{0x8};
inline constexpr Signal SIGHUP_{0x1};
inline constexpr Signal SIGILL_{0x4};
inline constexpr Signal SIGINT_{0x2};
inline constexpr Signal SIGIO_{0x1d};
inline constexpr Signal SIGIOT_{0x6};
inline constexpr Signal SIGKILL_{0x9};
inline constexpr Signal SIGPIPE_{0xd};
inline constexpr Signal SIGPOLL_{0x1d};
inline constexpr Signal SIGPROF_{0x1b};
inline constexpr Signal SIGPWR_{0x1e};
inline constexpr Signal SIGQUIT_{0x3};
inline constexpr Signal SIGSEGV_{0xb};
inline constexpr Signal SIGSTKFLT_{0x10};
inline constexpr Signal SIGSTOP_{0x13};
inline constexpr Signal SIGSYS_{0x1f};
inline constexpr Signal SIGTERM_{0xf};
inline constexpr Signal SIGTRAP_{0x5};
inline constexpr Signal SIGTSTP_{0x14};
inline constexpr Signal SIGTTIN_{0x15};
inline constexpr Signal SIGTTOU_{0x16};
inline constexpr Signal SIGUNUSED_{0x1f};
inline constexpr Signal SIGURG_{0x17};
inline constexpr Signal SIGUSR1_{0xa};
inline constexpr Signal SIGUSR2_{0xc};
inline constexpr Signal SIGVTALRM_{0x1a};
inline constexpr Signal SIGWINCH_{0x1c};
inline constexpr Signal SIGXCPU_{0x18};
inline constexpr Signal SIGXFSZ_{0x19};
#endif  // __APPLE__

// syscall.WaitStatus: a status of wait(2).
struct WaitStatus {
    uint32 value = 0;

    constexpr WaitStatus() noexcept = default;
    constexpr explicit WaitStatus(uint32 v) noexcept : value(v) {}

    constexpr bool Exited() const noexcept { return (value & 0x7f) == 0; }
    constexpr bool Signaled() const noexcept { return (value & 0x7f) != 0x7f && (value & 0x7f) != 0; }
#if defined(__APPLE__)
    // As Go's syscall_bsd.go has them.
    constexpr bool Stopped() const noexcept { return (value & 0x7f) == 0x7f && value >> 8 != uint32(SIGSTOP_.value); }
    constexpr bool Continued() const noexcept { return (value & 0x7f) == 0x7f && value >> 8 == uint32(SIGSTOP_.value); }
#else
    constexpr bool Stopped() const noexcept { return (value & 0xff) == 0x7f; }
    constexpr bool Continued() const noexcept { return value == 0xffff; }
#endif
    constexpr bool CoreDump() const noexcept { return Signaled() && (value & 0x80) != 0; }
    // The exit code, or -1 if the process didn't exit.
    constexpr int ExitStatus() const noexcept { return Exited() ? static_cast<int>((value >> 8) & 0xff) : -1; }
    // The signal that ended the process, or -1.
    constexpr syscall::Signal Signal() const noexcept {
        return syscall::Signal(Signaled() ? static_cast<int>(value & 0x7f) : -1);
    }
    // The signal that stopped the process, or -1.
    constexpr syscall::Signal StopSignal() const noexcept {
        return syscall::Signal(Stopped() ? static_cast<int>((value >> 8) & 0xff) : -1);
    }
#if defined(__APPLE__)
    constexpr int TrapCause() const noexcept { return -1; }
#else
    constexpr int TrapCause() const noexcept {
        return StopSignal() == SIGTRAP_ ? static_cast<int>((value >> 8) >> 8) : -1;
    }
#endif

    friend constexpr bool operator==(WaitStatus a, WaitStatus b) noexcept { return a.value == b.value; }
};

// syscall.Timeval
struct Timeval {
    int64 Sec = 0;
#if defined(__APPLE__)
    int32 Usec = 0;
#else
    int64 Usec = 0;
#endif
    constexpr int64 Nano() const noexcept { return Sec * 1000000000 + int64(Usec) * 1000; }
};

// syscall.Rusage: struct rusage of getrusage(2) (Maxrss is in KiB on Linux,
// in bytes on macOS).
struct Rusage {
    Timeval Utime;
    Timeval Stime;
    int64 Maxrss = 0;
    int64 Ixrss = 0;
    int64 Idrss = 0;
    int64 Isrss = 0;
    int64 Minflt = 0;
    int64 Majflt = 0;
    int64 Nswap = 0;
    int64 Inblock = 0;
    int64 Oublock = 0;
    int64 Msgsnd = 0;
    int64 Msgrcv = 0;
    int64 Nsignals = 0;
    int64 Nvcsw = 0;
    int64 Nivcsw = 0;
};

#if defined(__linux__)
// The flags of clone(2) and unshare(2), for SysProcAttr's Cloneflags and
// Unshareflags.
inline constexpr uintptr CLONE_NEWTIME_ = 0x00000080;  // clone3 and unshare only
inline constexpr uintptr CLONE_VM_ = 0x00000100;
inline constexpr uintptr CLONE_FS_ = 0x00000200;
inline constexpr uintptr CLONE_FILES_ = 0x00000400;
inline constexpr uintptr CLONE_SIGHAND_ = 0x00000800;
inline constexpr uintptr CLONE_PIDFD_ = 0x00001000;
inline constexpr uintptr CLONE_PTRACE_ = 0x00002000;
inline constexpr uintptr CLONE_VFORK_ = 0x00004000;
inline constexpr uintptr CLONE_PARENT_ = 0x00008000;
inline constexpr uintptr CLONE_THREAD_ = 0x00010000;
inline constexpr uintptr CLONE_NEWNS_ = 0x00020000;
inline constexpr uintptr CLONE_SYSVSEM_ = 0x00040000;
inline constexpr uintptr CLONE_NEWCGROUP_ = 0x02000000;
inline constexpr uintptr CLONE_NEWUTS_ = 0x04000000;
inline constexpr uintptr CLONE_NEWIPC_ = 0x08000000;
inline constexpr uintptr CLONE_NEWUSER_ = 0x10000000;
inline constexpr uintptr CLONE_NEWPID_ = 0x20000000;
inline constexpr uintptr CLONE_NEWNET_ = 0x40000000;
inline constexpr uintptr CLONE_IO_ = 0x80000000;
#endif

// syscall.Credential: the user and groups a new process runs as.
struct Credential {
    uint32 Uid = 0;
    uint32 Gid = 0;
    std::vector<uint32> Groups{};  // supplementary groups
    bool NoSetGroups = false;    // don't set the supplementary groups
};

#if defined(__APPLE__)

// syscall.SysProcAttr: macOS' attributes of a new process.
struct SysProcAttr {
    string Chroot{};
    std::optional<syscall::Credential> Credential{};
    // Ptrace makes the child call ptrace(PT_TRACE_ME).
    bool Ptrace = false;
    bool Setsid = false;  // create a session
    // Setpgid sets the process group of the child to Pgid, or, if Pgid
    // is 0, to the child's pid.
    bool Setpgid = false;
    // Setctty makes Ctty, a descriptor of the child (an index into
    // ProcAttr's Files), its controlling terminal. Only with Setsid.
    bool Setctty = false;
    bool Noctty = false;  // detach descriptor 0 from the controlling terminal
    int Ctty = 0;
    // Foreground puts the child's process group in the foreground of the
    // terminal Ctty, a descriptor of the parent. Implies Setpgid.
    bool Foreground = false;
    int Pgid = 0;
};

#else

// syscall.SysProcIDMap: a mapping of IDs in a user namespace to IDs
// outside it (user_namespaces(7)).
struct SysProcIDMap {
    int ContainerID = 0;  // the first ID in the namespace
    int HostID = 0;       // the first ID outside it
    int Size = 0;         // how many
};

// syscall.SysProcAttr: Linux's attributes of a new process.
struct SysProcAttr {
    string Chroot{};
    std::optional<syscall::Credential> Credential{};
    // Ptrace makes the child call ptrace(PTRACE_TRACEME).
    bool Ptrace = false;
    bool Setsid = false;  // create a session
    // Setpgid sets the process group of the child to Pgid, or, if Pgid
    // is 0, to the child's pid.
    bool Setpgid = false;
    // Setctty makes Ctty, a descriptor of the child (an index into
    // ProcAttr's Files), its controlling terminal. Only with Setsid.
    bool Setctty = false;
    bool Noctty = false;  // detach descriptor 0 from the controlling terminal
    int Ctty = 0;
    // Foreground puts the child's process group in the foreground of the
    // terminal Ctty, a descriptor of the parent. Implies Setpgid.
    bool Foreground = false;
    int Pgid = 0;
    // Pdeathsig: the signal the child gets when the thread that started
    // it ends. The runtime's threads don't end, so in practice that's when
    // this process ends.
    syscall::Signal Pdeathsig;
    uintptr Cloneflags = 0;    // more flags for clone(2)
    uintptr Unshareflags = 0;  // flags for unshare(2), in the child
    // UidMappings and GidMappings: the ID mappings of the child's new user
    // namespace (CLONE_NEWUSER in Cloneflags or Unshareflags), written by
    // the parent before the child goes on, or by the child itself after
    // unshare. Empty is none (Go's nil).
    std::vector<SysProcIDMap> UidMappings{};
    std::vector<SysProcIDMap> GidMappings{};
    // GidMappingsEnableSetgroups allows setgroups(2) in the namespace;
    // unprivileged processes can only map their gid with it off.
    bool GidMappingsEnableSetgroups = false;
    // AmbientCaps: capabilities the child keeps across exec, after a
    // Credential change too (raised in its ambient set).
    std::vector<uintptr> AmbientCaps{};
    // UseCgroupFD starts the child in the cgroup of the directory
    // descriptor CgroupFD (clone3 with CLONE_INTO_CGROUP).
    bool UseCgroupFD = false;
    int CgroupFD = 0;
    // PidFD, if not null, receives the pidfd of the child, or -1.
    int* PidFD = nullptr;
};

#endif

// syscall.ProcAttr: the attributes of ForkExec.
struct ProcAttr {
    string Dir{};                // the working directory, if not empty
    slice<string> Env{};         // the environment
    std::vector<uintptr> Files{};  // descriptors 0, 1, 2, ...; ~uintptr(0) closes one
    const SysProcAttr* Sys = nullptr;
};

// syscall.ForkExec: starts the program argv0 with the arguments argv, and
// returns its pid. The child is made with clone(CLONE_VM|CLONE_VFORK), on
// a stack of its own, and makes only system calls until it execs; an
// error it meets on the way comes back through a close-on-exec pipe, as
// in Go. If attr->Sys->PidFD is set, it receives a pidfd of the child.
// Unlike Go, a child that clones into a new user namespace, and waits for
// the parent to write its ID mappings, isn't a copy of the process either:
// it is made with CLONE_VM alone, and the parent returns once it has
// exec'd. Only CLONE_NEWTIME, which can't share memory, makes a copy.
// On macOS the child is made with fork, as Go's.
std::pair<int, gopp::error> ForkExec(std::string_view argv0, std::span<const string> argv, const ProcAttr* attr);

// syscall.ForkLock: held for writing while a process is started, so that
// a descriptor made without close-on-exec can be marked before a child
// inherits it. go++ makes its descriptors close-on-exec when it makes
// them; code that can't, as on macOS, takes the lock for reading.
extern sync::RWMutex ForkLock;

// syscall.Getpid and friends.
int Getpid() noexcept;
int Getppid() noexcept;
int Getuid() noexcept;
int Geteuid() noexcept;
int Getgid() noexcept;
int Getegid() noexcept;

// syscall.Kill: sends sig to the process pid (or group, if negative).
gopp::error Kill(int pid, Signal sig);

#if defined(__linux__)
// The flags of Mount (mount(2)) and Unmount (umount2(2)), with an underscore:
// the C library may define them as macros (musl does).
inline constexpr uintptr MS_RDONLY_ = 0x1;
inline constexpr uintptr MS_NOSUID_ = 0x2;
inline constexpr uintptr MS_NODEV_ = 0x4;
inline constexpr uintptr MS_NOEXEC_ = 0x8;
inline constexpr uintptr MS_SYNCHRONOUS_ = 0x10;
inline constexpr uintptr MS_REMOUNT_ = 0x20;
inline constexpr uintptr MS_MANDLOCK_ = 0x40;
inline constexpr uintptr MS_DIRSYNC_ = 0x80;
inline constexpr uintptr MS_NOATIME_ = 0x400;
inline constexpr uintptr MS_NODIRATIME_ = 0x800;
inline constexpr uintptr MS_BIND_ = 0x1000;
inline constexpr uintptr MS_MOVE_ = 0x2000;
inline constexpr uintptr MS_REC_ = 0x4000;
inline constexpr uintptr MS_SILENT_ = 0x8000;
inline constexpr uintptr MS_UNBINDABLE_ = 0x20000;
inline constexpr uintptr MS_PRIVATE_ = 0x40000;
inline constexpr uintptr MS_SLAVE_ = 0x80000;
inline constexpr uintptr MS_SHARED_ = 0x100000;
inline constexpr uintptr MS_RELATIME_ = 0x200000;
inline constexpr uintptr MS_STRICTATIME_ = 0x1000000;
inline constexpr int MNT_FORCE_ = 0x1;
inline constexpr int MNT_DETACH_ = 0x2;
inline constexpr int MNT_EXPIRE_ = 0x4;
#else
// The flag of Unmount (unmount(2)).
inline constexpr int MNT_FORCE_ = 0x80000;
#endif

// syscall.Chroot: changes the root directory of this process.
gopp::error Chroot(std::string_view path);
#if defined(__linux__)
// syscall.Mount: mounts source on target, a file system of type fstype,
// with flags and data (none if empty, as some file systems want).
gopp::error Mount(std::string_view source, std::string_view target, std::string_view fstype, uintptr flags,
                  std::string_view data);
#endif
// syscall.Unmount: unmounts target, with umount2(2)'s flags (MNT_FORCE_,
// MNT_DETACH_, ...; on macOS unmount(2)'s, MNT_FORCE_).
gopp::error Unmount(std::string_view target, int flags);

// ---------------------------------------------------------------------------
// File systems, descriptors, processes and resources (Go's syscall_linux.go,
// syscall_darwin.go and syscall_unix.go). The calls that can wait go through io_uring where
// it has the operation (Stat, Fstat, Read, Write, Pread, Pwrite, Openat,
// Fsync, Ftruncate), which parks only the calling fiber. Of the others,
// those that wait (Flock, Wait4, ...) hand their thread's processor to
// another at once; file system calls (Statfs, Fchmod, ...) keep it unless
// they last (runtime::inSyscall). Dup2, Pipe2, ... are plain system calls.
// macOS has no io_uring: there every call that can wait does as the others
// do. Calls that only Linux has (Openat, Pipe2, Unshare, Syscall, ...)
// aren't declared there, as in Go.
//
// Unlike Go's, these retry a call that EINTR interrupted: go++'s
// preemption signal (SIGURG) would otherwise make EINTR common.

// syscall.Timespec
struct Timespec {
    int64 Sec = 0;
    int64 Nsec = 0;
    // The time in seconds and nanoseconds since the Unix epoch.
    constexpr std::pair<int64, int64> Unix() const noexcept { return {Sec, Nsec}; }
    // The time in nanoseconds since the Unix epoch.
    constexpr int64 Nano() const noexcept { return Sec * 1000000000 + Nsec; }
    friend constexpr bool operator==(const Timespec&, const Timespec&) = default;
};

// syscall.TimespecToNsec
constexpr int64 TimespecToNsec(Timespec ts) noexcept { return ts.Nano(); }
// syscall.NsecToTimespec: rounds toward minus infinity.
constexpr Timespec NsecToTimespec(int64 nsec) noexcept {
    int64 sec = nsec / 1000000000;
    nsec %= 1000000000;
    if (nsec < 0) {
        nsec += 1000000000;
        --sec;
    }
    return Timespec{sec, nsec};
}
// syscall.NsecToTimeval: rounds to the nearest microsecond, then toward
// minus infinity.
constexpr Timeval NsecToTimeval(int64 nsec) noexcept {
    nsec += 999;  // round up to microsecond
    int64 usec = nsec % 1000000000 / 1000;
    int64 sec = nsec / 1000000000;
    if (usec < 0) {
        usec += 1000000;
        --sec;
    }
    return Timeval{sec, static_cast<decltype(Timeval::Usec)>(usec)};
}

#if defined(__APPLE__)
// syscall.Stat_t: struct stat. os::FileInfo's Sys() points to one, as in
// Go:
//
//     auto* st = static_cast<const syscall::Stat_t*>(fi->Sys());
//     st->Ino, st->Ctimespec.Nano(), st->Nlink, ...
struct Stat_t {
    int32 Dev = 0;
    uint16 Mode = 0;
    uint16 Nlink = 0;
    uint64 Ino = 0;
    uint32 Uid = 0;
    uint32 Gid = 0;
    int32 Rdev = 0;
    byte Pad_cgo_0[4]{};
    Timespec Atimespec;
    Timespec Mtimespec;
    Timespec Ctimespec;
    Timespec Birthtimespec;
    int64 Size = 0;
    int64 Blocks = 0;
    int32 Blksize = 0;
    uint32 Flags = 0;
    uint32 Gen = 0;
    int32 Lspare = 0;
    int64 Qspare[2]{};
};

// syscall.Fsid
struct Fsid {
    int32 Val[2]{};
};

// syscall.Statfs_t: struct statfs. The names are NUL-terminated.
struct Statfs_t {
    uint32 Bsize = 0;
    int32 Iosize = 0;
    uint64 Blocks = 0;
    uint64 Bfree = 0;
    uint64 Bavail = 0;
    uint64 Files = 0;
    uint64 Ffree = 0;
    syscall::Fsid Fsid;
    uint32 Owner = 0;
    uint32 Type = 0;
    uint32 Flags = 0;
    uint32 Fssubtype = 0;
    int8 Fstypename[16]{};
    int8 Mntonname[1024]{};
    int8 Mntfromname[1024]{};
    uint32 Reserved[8]{};
};
#else
// syscall.Stat_t: struct stat, in linux/amd64's layout on every
// architecture (go++ fills it in, from statx(2), rather than handing it to
// the kernel). os::FileInfo's Sys() points to one, as in Go:
//
//     auto* st = static_cast<const syscall::Stat_t*>(fi->Sys());
//     st->Ino, st->Ctim.Nano(), st->Nlink, ...
struct Stat_t {
    uint64 Dev = 0;
    uint64 Ino = 0;
    uint64 Nlink = 0;
    uint32 Mode = 0;
    uint32 Uid = 0;
    uint32 Gid = 0;
    int32 X__pad0 = 0;
    uint64 Rdev = 0;
    int64 Size = 0;
    int64 Blksize = 0;
    int64 Blocks = 0;
    Timespec Atim;
    Timespec Mtim;
    Timespec Ctim;
    int64 X__unused[3]{};
};

// syscall.Fsid
struct Fsid {
    int32 X__val[2]{};
};

// syscall.Statfs_t: struct statfs. Flags holds the mount's ST_ flags
// (unix::ST_RDONLY_, ...), as statvfs(3)'s f_flag does.
struct Statfs_t {
    int64 Type = 0;
    int64 Bsize = 0;
    uint64 Blocks = 0;
    uint64 Bfree = 0;
    uint64 Bavail = 0;
    uint64 Files = 0;
    uint64 Ffree = 0;
    syscall::Fsid Fsid;
    int64 Namelen = 0;
    int64 Frsize = 0;
    int64 Flags = 0;
    int64 Spare[4]{};
};
#endif

// syscall.Rlimit
struct Rlimit {
    uint64 Cur = 0;
    uint64 Max = 0;
    friend constexpr bool operator==(const Rlimit&, const Rlimit&) = default;
};

#if defined(__APPLE__)
// The flags of Open (macOS' values), with an underscore: <fcntl.h>
// defines Go's names as macros.
inline constexpr int O_RDONLY_ = 0x0;
inline constexpr int O_WRONLY_ = 0x1;
inline constexpr int O_RDWR_ = 0x2;
inline constexpr int O_ACCMODE_ = 0x3;
inline constexpr int O_CREAT_ = 0x200;
inline constexpr int O_EXCL_ = 0x800;
inline constexpr int O_NOCTTY_ = 0x20000;
inline constexpr int O_EVTONLY_ = 0x8000;
inline constexpr int O_SYMLINK_ = 0x200000;
inline constexpr int O_SHLOCK_ = 0x10;
inline constexpr int O_EXLOCK_ = 0x20;
inline constexpr int O_TRUNC_ = 0x400;
inline constexpr int O_APPEND_ = 0x8;
inline constexpr int O_NONBLOCK_ = 0x4;
inline constexpr int O_NDELAY_ = 0x4;
inline constexpr int O_DSYNC_ = 0x400000;
inline constexpr int O_ASYNC_ = 0x40;
inline constexpr int O_DIRECTORY_ = 0x100000;
inline constexpr int O_NOFOLLOW_ = 0x100;
inline constexpr int O_CLOEXEC_ = 0x1000000;
inline constexpr int O_SYNC_ = 0x80;
inline constexpr int O_FSYNC_ = 0x80;

// The file types and permission bits of Stat_t's Mode.
inline constexpr uint32 S_IFMT_ = 0xf000;
inline constexpr uint32 S_IFSOCK_ = 0xc000;
inline constexpr uint32 S_IFLNK_ = 0xa000;
inline constexpr uint32 S_IFREG_ = 0x8000;
inline constexpr uint32 S_IFBLK_ = 0x6000;
inline constexpr uint32 S_IFDIR_ = 0x4000;
inline constexpr uint32 S_IFCHR_ = 0x2000;
inline constexpr uint32 S_IFIFO_ = 0x1000;
inline constexpr uint32 S_ISUID_ = 0x800;
inline constexpr uint32 S_ISGID_ = 0x400;
inline constexpr uint32 S_ISVTX_ = 0x200;
inline constexpr uint32 S_IRWXU_ = 0x1c0;
inline constexpr uint32 S_IRUSR_ = 0x100;
inline constexpr uint32 S_IWUSR_ = 0x80;
inline constexpr uint32 S_IXUSR_ = 0x40;
inline constexpr uint32 S_IRWXG_ = 0x38;
inline constexpr uint32 S_IRGRP_ = 0x20;
inline constexpr uint32 S_IWGRP_ = 0x10;
inline constexpr uint32 S_IXGRP_ = 0x8;
inline constexpr uint32 S_IRWXO_ = 0x7;
inline constexpr uint32 S_IROTH_ = 0x4;
inline constexpr uint32 S_IWOTH_ = 0x2;
inline constexpr uint32 S_IXOTH_ = 0x1;

// Flock's operations.
inline constexpr int LOCK_SH_ = 0x1;
inline constexpr int LOCK_EX_ = 0x2;
inline constexpr int LOCK_NB_ = 0x4;
inline constexpr int LOCK_UN_ = 0x8;

// Access's mode F_OK_ (Go's syscall has no R_OK, W_OK or X_OK; unix has
// them, or use 4, 2 and 1).
inline constexpr uint32 F_OK_ = 0x0;

// The commands and flags of fcntl(2).
inline constexpr int F_DUPFD_ = 0x0;
inline constexpr int F_GETFD_ = 0x1;
inline constexpr int F_SETFD_ = 0x2;
inline constexpr int F_GETFL_ = 0x3;
inline constexpr int F_SETFL_ = 0x4;
inline constexpr int F_DUPFD_CLOEXEC_ = 0x43;
inline constexpr int F_NOCACHE_ = 0x30;
inline constexpr int F_FULLFSYNC_ = 0x33;
inline constexpr int FD_CLOEXEC_ = 0x1;

// Wait4's options.
inline constexpr int WNOHANG_ = 0x1;
inline constexpr int WUNTRACED_ = 0x2;
inline constexpr int WSTOPPED_ = 0x8;
inline constexpr int WEXITED_ = 0x4;
inline constexpr int WCONTINUED_ = 0x10;
inline constexpr int WNOWAIT_ = 0x20;

// Getrusage's who.
inline constexpr int RUSAGE_SELF_ = 0x0;
inline constexpr int RUSAGE_CHILDREN_ = -0x1;

// Getrlimit's and Setrlimit's resources.
inline constexpr int RLIMIT_CPU_ = 0x0;
inline constexpr int RLIMIT_FSIZE_ = 0x1;
inline constexpr int RLIMIT_DATA_ = 0x2;
inline constexpr int RLIMIT_STACK_ = 0x3;
inline constexpr int RLIMIT_CORE_ = 0x4;
inline constexpr int RLIMIT_NOFILE_ = 0x8;
inline constexpr int RLIMIT_AS_ = 0x5;
inline constexpr uint64 RLIM_INFINITY_ = 0x7fffffffffffffff;

// Socket's domains and types.
inline constexpr int AF_UNSPEC_ = 0x0;
inline constexpr int AF_UNIX_ = 0x1;
inline constexpr int AF_INET_ = 0x2;
inline constexpr int AF_INET6_ = 0x1e;
inline constexpr int AF_ROUTE_ = 0x11;
inline constexpr int AF_LINK_ = 0x12;
inline constexpr int AF_SYSTEM_ = 0x20;
inline constexpr int SOCK_STREAM_ = 0x1;
inline constexpr int SOCK_DGRAM_ = 0x2;
inline constexpr int SOCK_RAW_ = 0x3;
inline constexpr int SOCK_SEQPACKET_ = 0x5;

// ioctl(2) requests of terminals and network interfaces, and the flags of
// interfaces.
inline constexpr uintptr TIOCGETA_ = 0x40487413;
inline constexpr uintptr TIOCSETA_ = 0x80487414;
inline constexpr uintptr TIOCSCTTY_ = 0x20007461;
inline constexpr uintptr TIOCGPGRP_ = 0x40047477;
inline constexpr uintptr TIOCSPGRP_ = 0x80047476;
inline constexpr uintptr TIOCOUTQ_ = 0x40047473;
inline constexpr uintptr TIOCGWINSZ_ = 0x40087468;
inline constexpr uintptr TIOCSWINSZ_ = 0x80087467;
inline constexpr uintptr TIOCNOTTY_ = 0x20007471;
inline constexpr uintptr SIOCGIFFLAGS_ = 0xc0206911;
inline constexpr uintptr SIOCSIFFLAGS_ = 0x80206910;
inline constexpr int IFNAMSIZ_ = 0x10;
inline constexpr int IFF_UP_ = 0x1;
inline constexpr int IFF_BROADCAST_ = 0x2;
inline constexpr int IFF_DEBUG_ = 0x4;
inline constexpr int IFF_LOOPBACK_ = 0x8;
inline constexpr int IFF_POINTOPOINT_ = 0x10;
inline constexpr int IFF_NOTRAILERS_ = 0x20;
inline constexpr int IFF_RUNNING_ = 0x40;
inline constexpr int IFF_NOARP_ = 0x80;
inline constexpr int IFF_PROMISC_ = 0x100;
inline constexpr int IFF_ALLMULTI_ = 0x200;
inline constexpr int IFF_MULTICAST_ = 0x8000;
#else
// The flags of Open and Openat (Linux's values), with an underscore: <fcntl.h>
// defines Go's names as macros.
inline constexpr int O_RDONLY_ = 0x0;
inline constexpr int O_WRONLY_ = 0x1;
inline constexpr int O_RDWR_ = 0x2;
inline constexpr int O_ACCMODE_ = 0x3;
inline constexpr int O_CREAT_ = 0x40;
inline constexpr int O_EXCL_ = 0x80;
inline constexpr int O_NOCTTY_ = 0x100;
inline constexpr int O_TRUNC_ = 0x200;
inline constexpr int O_APPEND_ = 0x400;
inline constexpr int O_NONBLOCK_ = 0x800;
inline constexpr int O_NDELAY_ = 0x800;
inline constexpr int O_DSYNC_ = 0x1000;
inline constexpr int O_ASYNC_ = 0x2000;
inline constexpr int O_DIRECT_ = 0x4000;
inline constexpr int O_LARGEFILE_ = 0x8000;
inline constexpr int O_DIRECTORY_ = 0x10000;
inline constexpr int O_NOFOLLOW_ = 0x20000;
inline constexpr int O_NOATIME_ = 0x40000;
inline constexpr int O_CLOEXEC_ = 0x80000;
inline constexpr int O_SYNC_ = 0x101000;
inline constexpr int O_FSYNC_ = 0x101000;
inline constexpr int O_RSYNC_ = 0x101000;

// The file types and permission bits of Stat_t's Mode.
inline constexpr uint32 S_IFMT_ = 0xf000;
inline constexpr uint32 S_IFSOCK_ = 0xc000;
inline constexpr uint32 S_IFLNK_ = 0xa000;
inline constexpr uint32 S_IFREG_ = 0x8000;
inline constexpr uint32 S_IFBLK_ = 0x6000;
inline constexpr uint32 S_IFDIR_ = 0x4000;
inline constexpr uint32 S_IFCHR_ = 0x2000;
inline constexpr uint32 S_IFIFO_ = 0x1000;
inline constexpr uint32 S_ISUID_ = 0x800;
inline constexpr uint32 S_ISGID_ = 0x400;
inline constexpr uint32 S_ISVTX_ = 0x200;
inline constexpr uint32 S_IRWXU_ = 0x1c0;
inline constexpr uint32 S_IRUSR_ = 0x100;
inline constexpr uint32 S_IWUSR_ = 0x80;
inline constexpr uint32 S_IXUSR_ = 0x40;
inline constexpr uint32 S_IRWXG_ = 0x38;
inline constexpr uint32 S_IRGRP_ = 0x20;
inline constexpr uint32 S_IWGRP_ = 0x10;
inline constexpr uint32 S_IXGRP_ = 0x8;
inline constexpr uint32 S_IRWXO_ = 0x7;
inline constexpr uint32 S_IROTH_ = 0x4;
inline constexpr uint32 S_IWOTH_ = 0x2;
inline constexpr uint32 S_IXOTH_ = 0x1;

// Flock's operations.
inline constexpr int LOCK_SH_ = 0x1;
inline constexpr int LOCK_EX_ = 0x2;
inline constexpr int LOCK_NB_ = 0x4;
inline constexpr int LOCK_UN_ = 0x8;

// Access's mode F_OK_ (Go's syscall has no R_OK, W_OK or X_OK; unix has
// them, or use 4, 2 and 1).
inline constexpr uint32 F_OK_ = 0x0;

// The commands and flags of fcntl(2), for unix::FcntlInt.
inline constexpr int F_DUPFD_ = 0x0;
inline constexpr int F_GETFD_ = 0x1;
inline constexpr int F_SETFD_ = 0x2;
inline constexpr int F_GETFL_ = 0x3;
inline constexpr int F_SETFL_ = 0x4;
inline constexpr int F_DUPFD_CLOEXEC_ = 0x406;
inline constexpr int FD_CLOEXEC_ = 0x1;

// Wait4's options.
inline constexpr int WNOHANG_ = 0x1;
inline constexpr int WUNTRACED_ = 0x2;
inline constexpr int WSTOPPED_ = 0x2;
inline constexpr int WEXITED_ = 0x4;
inline constexpr int WCONTINUED_ = 0x8;
inline constexpr int WNOWAIT_ = 0x1000000;
inline constexpr int WNOTHREAD_ = 0x20000000;
inline constexpr int WALL_ = 0x40000000;
inline constexpr int WCLONE_ = static_cast<int>(0x80000000);

// Getrusage's who.
inline constexpr int RUSAGE_SELF_ = 0x0;
inline constexpr int RUSAGE_CHILDREN_ = -0x1;
inline constexpr int RUSAGE_THREAD_ = 0x1;

// Getrlimit's and Setrlimit's resources.
inline constexpr int RLIMIT_CPU_ = 0x0;
inline constexpr int RLIMIT_FSIZE_ = 0x1;
inline constexpr int RLIMIT_DATA_ = 0x2;
inline constexpr int RLIMIT_STACK_ = 0x3;
inline constexpr int RLIMIT_CORE_ = 0x4;
inline constexpr int RLIMIT_NOFILE_ = 0x7;
inline constexpr int RLIMIT_AS_ = 0x9;
inline constexpr uint64 RLIM_INFINITY_ = ~uint64(0);

// Socket's domains and types.
inline constexpr int AF_UNSPEC_ = 0x0;
inline constexpr int AF_UNIX_ = 0x1;
inline constexpr int AF_INET_ = 0x2;
inline constexpr int AF_INET6_ = 0xa;
inline constexpr int AF_NETLINK_ = 0x10;
inline constexpr int AF_PACKET_ = 0x11;
inline constexpr int SOCK_STREAM_ = 0x1;
inline constexpr int SOCK_DGRAM_ = 0x2;
inline constexpr int SOCK_RAW_ = 0x3;
inline constexpr int SOCK_SEQPACKET_ = 0x5;
inline constexpr int SOCK_NONBLOCK_ = 0x800;
inline constexpr int SOCK_CLOEXEC_ = 0x80000;

// ioctl(2) requests of terminals and network interfaces, and the flags of
// interfaces (unix::IoctlIfreq, unix::IoctlGetTermios, ...).
inline constexpr uintptr TCGETS_ = 0x5401;
inline constexpr uintptr TCSETS_ = 0x5402;
inline constexpr uintptr TIOCSCTTY_ = 0x540e;
inline constexpr uintptr TIOCGPGRP_ = 0x540f;
inline constexpr uintptr TIOCSPGRP_ = 0x5410;
inline constexpr uintptr TIOCOUTQ_ = 0x5411;
inline constexpr uintptr TIOCGWINSZ_ = 0x5413;
inline constexpr uintptr TIOCSWINSZ_ = 0x5414;
inline constexpr uintptr TIOCINQ_ = 0x541b;
inline constexpr uintptr TIOCNOTTY_ = 0x5422;
inline constexpr uintptr TIOCGPTN_ = 0x80045430;
inline constexpr uintptr TIOCSPTLCK_ = 0x40045431;
inline constexpr uintptr SIOCGIFFLAGS_ = 0x8913;
inline constexpr uintptr SIOCSIFFLAGS_ = 0x8914;
inline constexpr int IFNAMSIZ_ = 0x10;
inline constexpr int IFF_UP_ = 0x1;
inline constexpr int IFF_BROADCAST_ = 0x2;
inline constexpr int IFF_DEBUG_ = 0x4;
inline constexpr int IFF_LOOPBACK_ = 0x8;
inline constexpr int IFF_POINTOPOINT_ = 0x10;
inline constexpr int IFF_NOTRAILERS_ = 0x20;
inline constexpr int IFF_RUNNING_ = 0x40;
inline constexpr int IFF_NOARP_ = 0x80;
inline constexpr int IFF_PROMISC_ = 0x100;
inline constexpr int IFF_ALLMULTI_ = 0x200;
inline constexpr int IFF_MULTICAST_ = 0x1000;
#endif

// syscall.Stat, Lstat and Fstat: the Stat_t of a file, following symbolic
// links or not, and of an open descriptor.
gopp::error Stat(std::string_view path, Stat_t* stat);
gopp::error Lstat(std::string_view path, Stat_t* stat);
gopp::error Fstat(int fd, Stat_t* stat);

// syscall.Statfs and Fstatfs: the file system that holds a file.
gopp::error Statfs(std::string_view path, Statfs_t* buf);
gopp::error Fstatfs(int fd, Statfs_t* buf);

// syscall.Flock: applies or removes an advisory lock (LOCK_SH_, LOCK_EX_,
// LOCK_UN_, or'ed with LOCK_NB_ to fail with EAGAIN rather than wait).
gopp::error Flock(int fd, int how);

// syscall.Mkfifo: makes a named pipe; Mknod a special file.
gopp::error Mkfifo(std::string_view path, uint32 mode);
gopp::error Mknod(std::string_view path, uint32 mode, int dev);

// syscall.Open and Openat: the descriptor of a file, opened with flags
// (O_RDONLY_ and friends; Go adds O_LARGEFILE) and, when created, mode.
std::pair<int, gopp::error> Open(std::string_view path, int mode, uint32 perm);
#if defined(__linux__)
std::pair<int, gopp::error> Openat(int dirfd, std::string_view path, int flags, uint32 mode);
#endif
// syscall.Close
gopp::error Close(int fd);
// syscall.Read, Write, Pread and Pwrite: one read(2), write(2), pread(2)
// or pwrite(2). A read or write that waits for a pipe or terminal parks
// the fiber (through io_uring), unless fd is non-blocking.
std::pair<int, gopp::error> Read(int fd, std::span<byte> p);
std::pair<int, gopp::error> Write(int fd, std::span<const byte> p);
std::pair<int, gopp::error> Pread(int fd, std::span<byte> p, int64 offset);
std::pair<int, gopp::error> Pwrite(int fd, std::span<const byte> p, int64 offset);
// syscall.Seek: lseek(2).
std::pair<int64, gopp::error> Seek(int fd, int64 offset, int whence);

// syscall.Dup, Dup2 and Dup3: copies of a descriptor; Dup3's flags may be
// O_CLOEXEC_ (Dup3 fails with EINVAL if oldfd == newfd).
std::pair<int, gopp::error> Dup(int oldfd);
gopp::error Dup2(int oldfd, int newfd);
#if defined(__linux__)
gopp::error Dup3(int oldfd, int newfd, int flags);
#endif

// syscall.Pipe and Pipe2: p, which must hold two descriptors (EINVAL
// otherwise), gets the read and the write end of a new pipe. Pipe2's
// flags may be O_CLOEXEC_ and O_NONBLOCK_.
gopp::error Pipe(std::span<int> p);
#if defined(__linux__)
gopp::error Pipe2(std::span<int> p, int flags);
#endif

// syscall.SetNonblock: puts fd in non-blocking mode, or takes it out.
gopp::error SetNonblock(int fd, bool nonblocking);

// syscall.Fsync, Fdatasync, Ftruncate and Truncate. macOS' fsync(2) leaves
// the data in the disk's cache; os::File's Sync doesn't.
gopp::error Fsync(int fd);
#if defined(__linux__)
gopp::error Fdatasync(int fd);
#endif
gopp::error Ftruncate(int fd, int64 length);
gopp::error Truncate(std::string_view path, int64 length);

// syscall.UtimesNano: sets the access and modification times (ts, which
// must hold two) of a file, following symbolic links.
gopp::error UtimesNano(std::string_view path, std::span<const Timespec> ts);

// syscall.Chmod, Fchmod and Fchmodat (whose flags need fchmodat2(2): with
// AT_SYMLINK_NOFOLLOW on an older kernel it fails with EOPNOTSUPP), and
// Fchown.
gopp::error Chmod(std::string_view path, uint32 mode);
gopp::error Fchmod(int fd, uint32 mode);
#if defined(__linux__)
gopp::error Fchmodat(int dirfd, std::string_view path, uint32 mode, int flags);
#endif
gopp::error Fchown(int fd, int uid, int gid);

// syscall.Access and Faccessat: whether the file may be accessed with mode
// (4, 2, 1 or F_OK_). Faccessat's flags (AT_EACCESS, AT_SYMLINK_NOFOLLOW)
// use faccessat2(2), or, without it, are emulated as the C library does.
gopp::error Access(std::string_view path, uint32 mode);
#if defined(__linux__)
gopp::error Faccessat(int dirfd, std::string_view path, uint32 mode, int flags);
#endif

// syscall.Chdir and Fchdir: the working directory of this process.
gopp::error Chdir(std::string_view path);
gopp::error Fchdir(int fd);

// syscall.Umask: sets the file mode creation mask and returns the old one.
int Umask(int mask) noexcept;

// syscall.Getrusage: the resource usage of this process (RUSAGE_SELF_),
// its waited-for children (RUSAGE_CHILDREN_) or this thread.
gopp::error Getrusage(int who, Rusage* rusage);

// syscall.Getrlimit and Setrlimit: this process's limit of a resource
// (RLIMIT_NOFILE_, ...).
gopp::error Getrlimit(int resource, Rlimit* rlim);
gopp::error Setrlimit(int resource, const Rlimit* rlim);

// syscall.Gettimeofday
gopp::error Gettimeofday(Timeval* tv);

// syscall.Getpagesize
int Getpagesize() noexcept;

// syscall.Wait4: waits for a child (pid > 0), any child (-1) or one of a
// process group to change state, unless options has WNOHANG_, and fills
// in its status and resource usage (either may be null). Returns its pid,
// or 0 with WNOHANG_ if none has. Waiting is a blocking call: its thread
// hands its processor to another. os::Process's Wait parks on a pidfd
// instead.
std::pair<int, gopp::error> Wait4(int pid, WaitStatus* wstatus, int options, Rusage* rusage);

// syscall.Setsid, Setpgid and Getpgid.
std::pair<int, gopp::error> Setsid();
gopp::error Setpgid(int pid, int pgid);
std::pair<int, gopp::error> Getpgid(int pid);

#if defined(__linux__)
// syscall.Unshare: moves this process (the calling thread, for some
// flags) into new namespaces (CLONE_NEWNS_, CLONE_NEWUSER_, ...).
// SysProcAttr's Unshareflags does this in a child before it execs.
gopp::error Unshare(int flags);
// syscall.PivotRoot: makes newroot the root file system of this mount
// namespace and moves the old one to putold (pivot_root(2)).
gopp::error PivotRoot(std::string_view newroot, std::string_view putold);
#endif

// syscall.Socket: a socket's descriptor (AF_INET_, SOCK_DGRAM_ |
// SOCK_CLOEXEC_, ...). net's Dial and Listen are what programs use; this
// is for ioctls such as unix::IoctlIfreq.
std::pair<int, gopp::error> Socket(int domain, int typ, int proto);

// syscall.Bind: binds the socket fd to sa (bind(2)).
gopp::error Bind(int fd, const Sockaddr& sa);

// syscall.Recvfrom: receives a datagram, or what's there, into p; the
// number of bytes and the sender's address (nil if it has none of the
// three kinds). A blocking call unless fd is non-blocking.
std::tuple<int, ptr<Sockaddr>, gopp::error> Recvfrom(int fd, std::span<byte> p, int flags);

// syscall.Sendto: sends p to to (sendto(2)).
gopp::error Sendto(int fd, std::span<const byte> p, int flags, const Sockaddr& to);

// syscall.Exec: replaces this program with argv0, run with argv and the
// environment envv (execve(2)). Returns only on failure.
gopp::error Exec(std::string_view argv0, std::span<const string> argv, std::span<const string> envv);

#if defined(__linux__)
// syscall.Syscall, Syscall6, RawSyscall and RawSyscall6: a system call by
// number (SYS_ constants of <sys/syscall.h>, or unix::SYS_...). Syscall
// may wait (its thread loses its processor if the call lasts); RawSyscall
// is for calls that don't wait. Go returns err as an Errno that is 0 on
// success; go++ returns a nil error then.
std::tuple<uintptr, uintptr, gopp::error> Syscall(uintptr trap, uintptr a1, uintptr a2, uintptr a3);
std::tuple<uintptr, uintptr, gopp::error> Syscall6(uintptr trap, uintptr a1, uintptr a2, uintptr a3, uintptr a4,
                                                   uintptr a5, uintptr a6);
std::tuple<uintptr, uintptr, gopp::error> RawSyscall(uintptr trap, uintptr a1, uintptr a2, uintptr a3) noexcept;
std::tuple<uintptr, uintptr, gopp::error> RawSyscall6(uintptr trap, uintptr a1, uintptr a2, uintptr a3, uintptr a4,
                                                      uintptr a5, uintptr a6) noexcept;
#endif  // __linux__

#endif  // _WIN32

}  // namespace gopp::syscall

template <>
struct std::formatter<gopp::syscall::Signal> : std::formatter<std::string_view> {
    auto format(gopp::syscall::Signal s, auto& ctx) const {
        return std::formatter<std::string_view>::format(s.String().view(), ctx);
    }
};
