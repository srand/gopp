// The syscall package on Windows, after Go 1.27.3's syscall_windows.go,
// env_windows.go, exec_windows.go (EscapeArg), wtf8_windows.go and
// zerrors_windows.go: Errno with Windows' error codes and Go's invented
// errno values, UTF-16 conversions, and the Win32 calls os needs.
#if defined(_WIN32)

#include <gopp/errors.hpp>
#include <gopp/io/fs.hpp>
#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>
#include <gopp/unicode/utf8.hpp>

#include "../runtime/windows.hpp"

#include <tlhelp32.h>

#include <atomic>
#include <iterator>
#include <string>
#include <string_view>

namespace gopp::syscall {

namespace {

// Go's invented errno values (zerrors_windows.go), from APPLICATION_ERROR_
// on, and their texts.
namespace code {
enum : int {
    E2BIG_ = APPLICATION_ERROR_ + 0,
    EACCES_ = APPLICATION_ERROR_ + 1,
    EADDRINUSE_ = APPLICATION_ERROR_ + 2,
    EADDRNOTAVAIL_ = APPLICATION_ERROR_ + 3,
    EADV_ = APPLICATION_ERROR_ + 4,
    EAFNOSUPPORT_ = APPLICATION_ERROR_ + 5,
    EAGAIN_ = APPLICATION_ERROR_ + 6,
    EALREADY_ = APPLICATION_ERROR_ + 7,
    EBADE_ = APPLICATION_ERROR_ + 8,
    EBADF_ = APPLICATION_ERROR_ + 9,
    EBADFD_ = APPLICATION_ERROR_ + 10,
    EBADMSG_ = APPLICATION_ERROR_ + 11,
    EBADR_ = APPLICATION_ERROR_ + 12,
    EBADRQC_ = APPLICATION_ERROR_ + 13,
    EBADSLT_ = APPLICATION_ERROR_ + 14,
    EBFONT_ = APPLICATION_ERROR_ + 15,
    EBUSY_ = APPLICATION_ERROR_ + 16,
    ECANCELED_ = APPLICATION_ERROR_ + 17,
    ECHILD_ = APPLICATION_ERROR_ + 18,
    ECHRNG_ = APPLICATION_ERROR_ + 19,
    ECOMM_ = APPLICATION_ERROR_ + 20,
    ECONNABORTED_ = APPLICATION_ERROR_ + 21,
    ECONNREFUSED_ = APPLICATION_ERROR_ + 22,
    ECONNRESET_ = APPLICATION_ERROR_ + 23,
    EDEADLK_ = APPLICATION_ERROR_ + 24,
    EDEADLOCK_ = APPLICATION_ERROR_ + 25,
    EDESTADDRREQ_ = APPLICATION_ERROR_ + 26,
    EDOM_ = APPLICATION_ERROR_ + 27,
    EDOTDOT_ = APPLICATION_ERROR_ + 28,
    EDQUOT_ = APPLICATION_ERROR_ + 29,
    EEXIST_ = APPLICATION_ERROR_ + 30,
    EFAULT_ = APPLICATION_ERROR_ + 31,
    EFBIG_ = APPLICATION_ERROR_ + 32,
    EHOSTDOWN_ = APPLICATION_ERROR_ + 33,
    EHOSTUNREACH_ = APPLICATION_ERROR_ + 34,
    EIDRM_ = APPLICATION_ERROR_ + 35,
    EILSEQ_ = APPLICATION_ERROR_ + 36,
    EINPROGRESS_ = APPLICATION_ERROR_ + 37,
    EINTR_ = APPLICATION_ERROR_ + 38,
    EINVAL_ = APPLICATION_ERROR_ + 39,
    EIO_ = APPLICATION_ERROR_ + 40,
    EISCONN_ = APPLICATION_ERROR_ + 41,
    EISDIR_ = APPLICATION_ERROR_ + 42,
    EISNAM_ = APPLICATION_ERROR_ + 43,
    EKEYEXPIRED_ = APPLICATION_ERROR_ + 44,
    EKEYREJECTED_ = APPLICATION_ERROR_ + 45,
    EKEYREVOKED_ = APPLICATION_ERROR_ + 46,
    EL2HLT_ = APPLICATION_ERROR_ + 47,
    EL2NSYNC_ = APPLICATION_ERROR_ + 48,
    EL3HLT_ = APPLICATION_ERROR_ + 49,
    EL3RST_ = APPLICATION_ERROR_ + 50,
    ELIBACC_ = APPLICATION_ERROR_ + 51,
    ELIBBAD_ = APPLICATION_ERROR_ + 52,
    ELIBEXEC_ = APPLICATION_ERROR_ + 53,
    ELIBMAX_ = APPLICATION_ERROR_ + 54,
    ELIBSCN_ = APPLICATION_ERROR_ + 55,
    ELNRNG_ = APPLICATION_ERROR_ + 56,
    ELOOP_ = APPLICATION_ERROR_ + 57,
    EMEDIUMTYPE_ = APPLICATION_ERROR_ + 58,
    EMFILE_ = APPLICATION_ERROR_ + 59,
    EMLINK_ = APPLICATION_ERROR_ + 60,
    EMSGSIZE_ = APPLICATION_ERROR_ + 61,
    EMULTIHOP_ = APPLICATION_ERROR_ + 62,
    ENAMETOOLONG_ = APPLICATION_ERROR_ + 63,
    ENAVAIL_ = APPLICATION_ERROR_ + 64,
    ENETDOWN_ = APPLICATION_ERROR_ + 65,
    ENETRESET_ = APPLICATION_ERROR_ + 66,
    ENETUNREACH_ = APPLICATION_ERROR_ + 67,
    ENFILE_ = APPLICATION_ERROR_ + 68,
    ENOANO_ = APPLICATION_ERROR_ + 69,
    ENOBUFS_ = APPLICATION_ERROR_ + 70,
    ENOCSI_ = APPLICATION_ERROR_ + 71,
    ENODATA_ = APPLICATION_ERROR_ + 72,
    ENODEV_ = APPLICATION_ERROR_ + 73,
    ENOEXEC_ = APPLICATION_ERROR_ + 74,
    ENOKEY_ = APPLICATION_ERROR_ + 75,
    ENOLCK_ = APPLICATION_ERROR_ + 76,
    ENOLINK_ = APPLICATION_ERROR_ + 77,
    ENOMEDIUM_ = APPLICATION_ERROR_ + 78,
    ENOMEM_ = APPLICATION_ERROR_ + 79,
    ENOMSG_ = APPLICATION_ERROR_ + 80,
    ENONET_ = APPLICATION_ERROR_ + 81,
    ENOPKG_ = APPLICATION_ERROR_ + 82,
    ENOPROTOOPT_ = APPLICATION_ERROR_ + 83,
    ENOSPC_ = APPLICATION_ERROR_ + 84,
    ENOSR_ = APPLICATION_ERROR_ + 85,
    ENOSTR_ = APPLICATION_ERROR_ + 86,
    ENOSYS_ = APPLICATION_ERROR_ + 87,
    ENOTBLK_ = APPLICATION_ERROR_ + 88,
    ENOTCONN_ = APPLICATION_ERROR_ + 89,
    ENOTEMPTY_ = APPLICATION_ERROR_ + 90,
    ENOTNAM_ = APPLICATION_ERROR_ + 91,
    ENOTRECOVERABLE_ = APPLICATION_ERROR_ + 92,
    ENOTSOCK_ = APPLICATION_ERROR_ + 93,
    ENOTSUP_ = APPLICATION_ERROR_ + 94,
    ENOTTY_ = APPLICATION_ERROR_ + 95,
    ENOTUNIQ_ = APPLICATION_ERROR_ + 96,
    ENXIO_ = APPLICATION_ERROR_ + 97,
    EOPNOTSUPP_ = APPLICATION_ERROR_ + 98,
    EOVERFLOW_ = APPLICATION_ERROR_ + 99,
    EOWNERDEAD_ = APPLICATION_ERROR_ + 100,
    EPERM_ = APPLICATION_ERROR_ + 101,
    EPFNOSUPPORT_ = APPLICATION_ERROR_ + 102,
    EPIPE_ = APPLICATION_ERROR_ + 103,
    EPROTO_ = APPLICATION_ERROR_ + 104,
    EPROTONOSUPPORT_ = APPLICATION_ERROR_ + 105,
    EPROTOTYPE_ = APPLICATION_ERROR_ + 106,
    ERANGE_ = APPLICATION_ERROR_ + 107,
    EREMCHG_ = APPLICATION_ERROR_ + 108,
    EREMOTE_ = APPLICATION_ERROR_ + 109,
    EREMOTEIO_ = APPLICATION_ERROR_ + 110,
    ERESTART_ = APPLICATION_ERROR_ + 111,
    EROFS_ = APPLICATION_ERROR_ + 112,
    ESHUTDOWN_ = APPLICATION_ERROR_ + 113,
    ESOCKTNOSUPPORT_ = APPLICATION_ERROR_ + 114,
    ESPIPE_ = APPLICATION_ERROR_ + 115,
    ESRCH_ = APPLICATION_ERROR_ + 116,
    ESRMNT_ = APPLICATION_ERROR_ + 117,
    ESTALE_ = APPLICATION_ERROR_ + 118,
    ESTRPIPE_ = APPLICATION_ERROR_ + 119,
    ETIME_ = APPLICATION_ERROR_ + 120,
    ETIMEDOUT_ = APPLICATION_ERROR_ + 121,
    ETOOMANYREFS_ = APPLICATION_ERROR_ + 122,
    ETXTBSY_ = APPLICATION_ERROR_ + 123,
    EUCLEAN_ = APPLICATION_ERROR_ + 124,
    EUNATCH_ = APPLICATION_ERROR_ + 125,
    EUSERS_ = APPLICATION_ERROR_ + 126,
    EWOULDBLOCK_ = APPLICATION_ERROR_ + 127,
    EXDEV_ = APPLICATION_ERROR_ + 128,
    EXFULL_ = APPLICATION_ERROR_ + 129,
    EWINDOWS_ = APPLICATION_ERROR_ + 130,
};
}  // namespace code
constexpr std::string_view inventedTexts[] = {
    "argument list too long",  // E2BIG
    "permission denied",  // EACCES
    "address already in use",  // EADDRINUSE
    "cannot assign requested address",  // EADDRNOTAVAIL
    "advertise error",  // EADV
    "address family not supported by protocol",  // EAFNOSUPPORT
    "resource temporarily unavailable",  // EAGAIN
    "operation already in progress",  // EALREADY
    "invalid exchange",  // EBADE
    "bad file descriptor",  // EBADF
    "file descriptor in bad state",  // EBADFD
    "bad message",  // EBADMSG
    "invalid request descriptor",  // EBADR
    "invalid request code",  // EBADRQC
    "invalid slot",  // EBADSLT
    "bad font file format",  // EBFONT
    "device or resource busy",  // EBUSY
    "operation canceled",  // ECANCELED
    "no child processes",  // ECHILD
    "channel number out of range",  // ECHRNG
    "communication error on send",  // ECOMM
    "software caused connection abort",  // ECONNABORTED
    "connection refused",  // ECONNREFUSED
    "connection reset by peer",  // ECONNRESET
    "resource deadlock avoided",  // EDEADLK
    "resource deadlock avoided",  // EDEADLOCK
    "destination address required",  // EDESTADDRREQ
    "numerical argument out of domain",  // EDOM
    "RFS specific error",  // EDOTDOT
    "disk quota exceeded",  // EDQUOT
    "file exists",  // EEXIST
    "bad address",  // EFAULT
    "file too large",  // EFBIG
    "host is down",  // EHOSTDOWN
    "no route to host",  // EHOSTUNREACH
    "identifier removed",  // EIDRM
    "invalid or incomplete multibyte or wide character",  // EILSEQ
    "operation now in progress",  // EINPROGRESS
    "interrupted system call",  // EINTR
    "invalid argument",  // EINVAL
    "input/output error",  // EIO
    "transport endpoint is already connected",  // EISCONN
    "is a directory",  // EISDIR
    "is a named type file",  // EISNAM
    "key has expired",  // EKEYEXPIRED
    "key was rejected by service",  // EKEYREJECTED
    "key has been revoked",  // EKEYREVOKED
    "level 2 halted",  // EL2HLT
    "level 2 not synchronized",  // EL2NSYNC
    "level 3 halted",  // EL3HLT
    "level 3 reset",  // EL3RST
    "can not access a needed shared library",  // ELIBACC
    "accessing a corrupted shared library",  // ELIBBAD
    "cannot exec a shared library directly",  // ELIBEXEC
    "attempting to link in too many shared libraries",  // ELIBMAX
    ".lib section in a.out corrupted",  // ELIBSCN
    "link number out of range",  // ELNRNG
    "too many levels of symbolic links",  // ELOOP
    "wrong medium type",  // EMEDIUMTYPE
    "too many open files",  // EMFILE
    "too many links",  // EMLINK
    "message too long",  // EMSGSIZE
    "multihop attempted",  // EMULTIHOP
    "file name too long",  // ENAMETOOLONG
    "no XENIX semaphores available",  // ENAVAIL
    "network is down",  // ENETDOWN
    "network dropped connection on reset",  // ENETRESET
    "network is unreachable",  // ENETUNREACH
    "too many open files in system",  // ENFILE
    "no anode",  // ENOANO
    "no buffer space available",  // ENOBUFS
    "no CSI structure available",  // ENOCSI
    "no data available",  // ENODATA
    "no such device",  // ENODEV
    "exec format error",  // ENOEXEC
    "required key not available",  // ENOKEY
    "no locks available",  // ENOLCK
    "link has been severed",  // ENOLINK
    "no medium found",  // ENOMEDIUM
    "cannot allocate memory",  // ENOMEM
    "no message of desired type",  // ENOMSG
    "machine is not on the network",  // ENONET
    "package not installed",  // ENOPKG
    "protocol not available",  // ENOPROTOOPT
    "no space left on device",  // ENOSPC
    "out of streams resources",  // ENOSR
    "device not a stream",  // ENOSTR
    "function not implemented",  // ENOSYS
    "block device required",  // ENOTBLK
    "transport endpoint is not connected",  // ENOTCONN
    "directory not empty",  // ENOTEMPTY
    "not a XENIX named type file",  // ENOTNAM
    "state not recoverable",  // ENOTRECOVERABLE
    "socket operation on non-socket",  // ENOTSOCK
    "operation not supported",  // ENOTSUP
    "inappropriate ioctl for device",  // ENOTTY
    "name not unique on network",  // ENOTUNIQ
    "no such device or address",  // ENXIO
    "operation not supported",  // EOPNOTSUPP
    "value too large for defined data type",  // EOVERFLOW
    "owner died",  // EOWNERDEAD
    "operation not permitted",  // EPERM
    "protocol family not supported",  // EPFNOSUPPORT
    "broken pipe",  // EPIPE
    "protocol error",  // EPROTO
    "protocol not supported",  // EPROTONOSUPPORT
    "protocol wrong type for socket",  // EPROTOTYPE
    "numerical result out of range",  // ERANGE
    "remote address changed",  // EREMCHG
    "object is remote",  // EREMOTE
    "remote I/O error",  // EREMOTEIO
    "interrupted system call should be restarted",  // ERESTART
    "read-only file system",  // EROFS
    "cannot send after transport endpoint shutdown",  // ESHUTDOWN
    "socket type not supported",  // ESOCKTNOSUPPORT
    "illegal seek",  // ESPIPE
    "no such process",  // ESRCH
    "srmount error",  // ESRMNT
    "stale NFS file handle",  // ESTALE
    "streams pipe error",  // ESTRPIPE
    "timer expired",  // ETIME
    "connection timed out",  // ETIMEDOUT
    "too many references: cannot splice",  // ETOOMANYREFS
    "text file busy",  // ETXTBSY
    "structure needs cleaning",  // EUCLEAN
    "protocol driver not attached",  // EUNATCH
    "too many users",  // EUSERS
    "resource temporarily unavailable",  // EWOULDBLOCK
    "invalid cross-device link",  // EXDEV
    "exchange full",  // EXFULL
    "not supported by windows",  // EWINDOWS
};

// The Windows error codes Go's Is and Timeout look at.
constexpr int errFileNotFound = 2;
constexpr int errPathNotFound = 3;
constexpr int errAccessDenied = 5;
constexpr int errNotEnoughMemory = 8;
constexpr int errNotSupported = 50;
constexpr int errBadNetpath = 53;
constexpr int errFileExists = 80;
constexpr int errInvalidParameter = 87;
constexpr int errCallNotImplemented = 120;
constexpr int errDirNotEmpty = 145;
constexpr int errAlreadyExists = 183;

// One error per code below nsys (Windows' codes, Winsock's among them)
// and per invented value, made on first use and kept, so that errors
// made from the same code compare equal, as Go's Errno values do.
constexpr int nsys = 16384;
constexpr int ninvented = static_cast<int>(std::size(inventedTexts));
std::atomic<const errorInterface*> sysErrs[nsys];
std::atomic<const errorInterface*> inventedErrs[ninvented];

// The UTF-8 encoding of r, appended to s.
void appendRune(std::string& s, uint32_t r) {
    if (r < 0x80) {
        s += static_cast<char>(r);
    } else if (r < 0x800) {
        s += static_cast<char>(0xC0 | (r >> 6));
        s += static_cast<char>(0x80 | (r & 0x3F));
    } else if (r < 0x10000) {
        s += static_cast<char>(0xE0 | (r >> 12));
        s += static_cast<char>(0x80 | ((r >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (r & 0x3F));
    } else {
        s += static_cast<char>(0xF0 | (r >> 18));
        s += static_cast<char>(0x80 | ((r >> 12) & 0x3F));
        s += static_cast<char>(0x80 | ((r >> 6) & 0x3F));
        s += static_cast<char>(0x80 | (r & 0x3F));
    }
}

// FormatMessageW's text for code, or "" if it has none.
std::string formatMessage(DWORD code, DWORD lang) {
    wchar_t b[300];
    DWORD n = ::FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ARGUMENT_ARRAY | FORMAT_MESSAGE_IGNORE_INSERTS,
                               nullptr, code, lang, b, static_cast<DWORD>(std::size(b)), nullptr);
    if (n == 0) return {};
    // Trim the terminating \r and \n.
    while (n > 0 && (b[n - 1] == L'\n' || b[n - 1] == L'\r')) n--;
    return std::string(UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(b), n)).view());
}

}  // namespace

// ---------------------------------------------------------------------------
// Errno

string Errno::Error() const {
    // Go's special errors.
    if (int idx = Code - APPLICATION_ERROR_; idx >= 0 && idx < ninvented) return string(inventedTexts[idx]);
    // Ask Windows for the others.
    std::string s = formatMessage(static_cast<DWORD>(Code), MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US));
    if (s.empty()) s = formatMessage(static_cast<DWORD>(Code), 0);
    if (s.empty()) return string("winapi error #" + std::to_string(Code));
    return string(s);
}

bool Errno::Timeout() const noexcept { return Code == code::EAGAIN_ || Code == code::EWOULDBLOCK_ || Code == code::ETIMEDOUT_; }

bool Errno::Is(const errorInterface* target) const noexcept {
    if (target == fs::ErrPermission.get()) return Code == errAccessDenied || Code == code::EACCES_ || Code == code::EPERM_;
    if (target == fs::ErrExist.get()) {
        return Code == errAlreadyExists || Code == errDirNotEmpty || Code == errFileExists || Code == code::EEXIST_ ||
               Code == code::ENOTEMPTY_;
    }
    if (target == fs::ErrNotExist.get()) {
        return Code == errFileNotFound || Code == errBadNetpath || Code == errPathNotFound;
    }
    if (target == errors::ErrUnsupported.get()) {
        return Code == errNotSupported || Code == errCallNotImplemented || Code == code::ENOSYS_ ||
               Code == code::ENOTSUP_ || Code == code::EOPNOTSUPP_ || Code == code::EWINDOWS_;
    }
    if (auto* e = dynamic_cast<const Errno*>(target)) return e->Code == Code;
    return false;
}

gopp::error errnoError(int code) {
    std::atomic<const errorInterface*>* slot = nullptr;
    if (code >= 0 && code < nsys) slot = &sysErrs[code];
    else if (code >= APPLICATION_ERROR_ && code - APPLICATION_ERROR_ < ninvented) slot = &inventedErrs[code - APPLICATION_ERROR_];
    if (!slot) return make_ptr<Errno>(code);
    const errorInterface* e = slot->load(std::memory_order_acquire);
    if (!e) {
        auto p = make_ptr<Errno>(code);
        p->addRef();  // kept forever
        const errorInterface* want = p.get();
        if (slot->compare_exchange_strong(e, want, std::memory_order_acq_rel)) {
            e = want;
        } else {
            want->releaseRef();
        }
    }
    return error(ptr<const errorInterface>(e));
}

gopp::error GetLastError() noexcept {
    DWORD e = ::GetLastError();
    if (e == 0) return nullptr;
    return errnoError(static_cast<int>(e));
}

// Go's names for Windows' codes.
const error ENOENT_ = errnoError(errFileNotFound);
const error ENOTDIR_ = errnoError(errPathNotFound);

const error E2BIG_ = errnoError(code::E2BIG_);
const error EACCES_ = errnoError(code::EACCES_);
const error EAGAIN_ = errnoError(code::EAGAIN_);
const error EBADF_ = errnoError(code::EBADF_);
const error EBADFD_ = errnoError(code::EBADFD_);
const error ECHILD_ = errnoError(code::ECHILD_);
const error EEXIST_ = errnoError(code::EEXIST_);
const error EINTR_ = errnoError(code::EINTR_);
const error EINVAL_ = errnoError(code::EINVAL_);
const error EISDIR_ = errnoError(code::EISDIR_);
const error ENOEXEC_ = errnoError(code::ENOEXEC_);
const error ENOSYS_ = errnoError(code::ENOSYS_);
const error EPERM_ = errnoError(code::EPERM_);
const error EPIPE_ = errnoError(code::EPIPE_);
const error ESRCH_ = errnoError(code::ESRCH_);
const error EADDRINUSE_ = errnoError(code::EADDRINUSE_);
const error EADDRNOTAVAIL_ = errnoError(code::EADDRNOTAVAIL_);
const error EAFNOSUPPORT_ = errnoError(code::EAFNOSUPPORT_);
const error ECONNREFUSED_ = errnoError(code::ECONNREFUSED_);
const error ECONNRESET_ = errnoError(code::ECONNRESET_);
const error EBUSY_ = errnoError(code::EBUSY_);
const error ELOOP_ = errnoError(code::ELOOP_);
const error ENAMETOOLONG_ = errnoError(code::ENAMETOOLONG_);
const error ENOSPC_ = errnoError(code::ENOSPC_);
const error ENOTEMPTY_ = errnoError(code::ENOTEMPTY_);
const error ENOTSUP_ = errnoError(code::ENOTSUP_);
const error ENOTTY_ = errnoError(code::ENOTTY_);
const error EOPNOTSUPP_ = errnoError(code::EOPNOTSUPP_);
const error EROFS_ = errnoError(code::EROFS_);
const error ESPIPE_ = errnoError(code::ESPIPE_);
const error ETIMEDOUT_ = errnoError(code::ETIMEDOUT_);
const error EWOULDBLOCK_ = errnoError(code::EWOULDBLOCK_);
const error EXDEV_ = errnoError(code::EXDEV_);
const error EIO_ = errnoError(code::EIO_);
const error EMFILE_ = errnoError(code::EMFILE_);
const error ENOMEM_ = errnoError(code::ENOMEM_);
const error ENOTCONN_ = errnoError(code::ENOTCONN_);
const error ERANGE_ = errnoError(code::ERANGE_);
const error EWINDOWS_ = errnoError(code::EWINDOWS_);

const error ERROR_FILE_NOT_FOUND_ = errnoError(2);
const error ERROR_PATH_NOT_FOUND_ = errnoError(3);
const error ERROR_ACCESS_DENIED_ = errnoError(5);
const error ERROR_NO_MORE_FILES_ = errnoError(18);
const error ERROR_HANDLE_EOF_ = errnoError(38);
const error ERROR_NETNAME_DELETED_ = errnoError(64);
const error ERROR_FILE_EXISTS_ = errnoError(80);
const error ERROR_BROKEN_PIPE_ = errnoError(109);
const error ERROR_BUFFER_OVERFLOW_ = errnoError(111);
const error ERROR_INSUFFICIENT_BUFFER_ = errnoError(122);
const error ERROR_MOD_NOT_FOUND_ = errnoError(126);
const error ERROR_PROC_NOT_FOUND_ = errnoError(127);
const error ERROR_DIR_NOT_EMPTY_ = errnoError(145);
const error ERROR_ALREADY_EXISTS_ = errnoError(183);
const error ERROR_ENVVAR_NOT_FOUND_ = errnoError(203);
const error ERROR_MORE_DATA_ = errnoError(234);
const error ERROR_OPERATION_ABORTED_ = errnoError(995);
const error ERROR_IO_PENDING_ = errnoError(997);
const error ERROR_NOT_FOUND_ = errnoError(1168);
const error ERROR_PRIVILEGE_NOT_HELD_ = errnoError(1314);
const error WSAEACCES_ = errnoError(10013);
const error WSAENOPROTOOPT_ = errnoError(10042);
const error WSAECONNABORTED_ = errnoError(10053);
const error WSAECONNRESET_ = errnoError(10054);

// ---------------------------------------------------------------------------
// Signals

namespace {

// Go's signals table of types_windows.go.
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
};

}  // namespace

string Signal::String() const {
    if (value >= 0 && static_cast<std::size_t>(value) < std::size(signalNames) && signalNames[value])
        return string::fromStatic(signalNames[value]);
    return string("signal " + std::to_string(value));
}

// ---------------------------------------------------------------------------
// UTF-16

std::pair<std::vector<uint16>, gopp::error> UTF16FromString(std::string_view s) {
    if (s.find('\0') != std::string_view::npos) return {{}, EINVAL_};
    std::vector<uint16> buf;
    buf.reserve(s.size() + 1);
    for (std::size_t i = 0; i < s.size();) {
        auto [r, size] = utf8::DecodeRuneInString(s.substr(i));
        if (r == utf8::RuneError) {
            // A WTF-8 encoded surrogate?
            std::string_view sc = s.substr(i);
            auto b = [&](std::size_t k) { return static_cast<unsigned char>(sc[k]); };
            if (sc.size() >= 3 && b(0) == 0xED && 0xA0 <= b(1) && b(1) <= 0xBF && 0x80 <= b(2) && b(2) <= 0xBF) {
                buf.push_back(static_cast<uint16>((b(0) & 0x0F) << 12 | (b(1) & 0x3F) << 6 | (b(2) & 0x3F)));
                i += 3;
                continue;
            }
        }
        i += static_cast<std::size_t>(size);
        uint32_t u = static_cast<uint32_t>(r);
        if (u >= 0x10000 && u <= 0x10FFFF) {
            u -= 0x10000;
            buf.push_back(static_cast<uint16>(0xD800 + (u >> 10)));
            buf.push_back(static_cast<uint16>(0xDC00 + (u & 0x3FF)));
        } else {
            buf.push_back(static_cast<uint16>(u));
        }
    }
    buf.push_back(0);
    return {std::move(buf), nullptr};
}

string UTF16ToString(std::span<const uint16> s) {
    std::string b;
    b.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); i++) {
        uint32_t r = s[i];
        if (r == 0) break;
        if (r < 0xD800 || r >= 0xE000) {
            appendRune(b, r);
        } else if (r < 0xDC00 && i + 1 < s.size() && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            appendRune(b, 0x10000 + ((r - 0xD800) << 10) + (s[i + 1] - 0xDC00));
            i++;
        } else {
            // WTF-8: an unpaired surrogate's three bytes.
            b += static_cast<char>(0xE0 | (r >> 12));
            b += static_cast<char>(0x80 | ((r >> 6) & 0x3F));
            b += static_cast<char>(0x80 | (r & 0x3F));
        }
    }
    return string(b);
}

namespace {

// A path for a W call; false if it has a NUL.
bool wide(std::string_view s, std::vector<uint16>& out) {
    auto [w, err] = UTF16FromString(s);
    if (err) return false;
    out = std::move(w);
    return true;
}

const wchar_t* wp(const std::vector<uint16>& v) { return reinterpret_cast<const wchar_t*>(v.data()); }

// The last error of a failed call as an error.
gopp::error lastErr() {
    DWORD e = ::GetLastError();
    return errnoError(static_cast<int>(e ? e : ERROR_INVALID_FUNCTION));
}

// Runs a Win32 call that may block as a blocking call; its BOOL result.
template <typename F>
bool blockingWin(F&& f) {
    runtime::blockingCall b;
    return f();
}

SECURITY_ATTRIBUTES* inheritSa() {
    static SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    return &sa;
}

constexpr uint32 fileFlagsMask = 0xFFF00000;
constexpr uint32 validFileFlagsMask = FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED |
                                      FILE_FLAG_OPEN_NO_RECALL | FILE_FLAG_SESSION_AWARE | FILE_FLAG_POSIX_SEMANTICS |
                                      FILE_FLAG_DELETE_ON_CLOSE | FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_NO_BUFFERING |
                                      FILE_FLAG_RANDOM_ACCESS | FILE_FLAG_WRITE_THROUGH;
constexpr int oDirectory = 0x04000;  // Go's o_DIRECTORY

}  // namespace

// ---------------------------------------------------------------------------
// Files

std::pair<Handle, gopp::error> Open(std::string_view path, int flag, uint32 perm) {
    if (path.empty()) return {InvalidHandle, ERROR_FILE_NOT_FOUND_};
    std::vector<uint16> name;
    if (!wide(path, name)) return {InvalidHandle, EINVAL_};
    int accessFlags = flag & (O_RDONLY_ | O_WRONLY_ | O_RDWR_);
    DWORD access = 0;
    switch (accessFlags) {
    case O_RDONLY_: access = GENERIC_READ; break;
    case O_WRONLY_: access = GENERIC_WRITE; break;
    case O_RDWR_: access = GENERIC_READ | GENERIC_WRITE; break;
    }
    if (flag & O_CREAT_) access |= GENERIC_WRITE;
    if (flag & O_APPEND_) {
        // Remove GENERIC_WRITE unless O_TRUNC is set, in which case it's
        // needed to truncate the file; GENERIC_WRITE without
        // FILE_WRITE_DATA would append at the start of the file.
        if (!(flag & O_TRUNC_)) access &= ~DWORD(GENERIC_WRITE);
        // All the rights GENERIC_WRITE grants but FILE_WRITE_DATA.
        access |= FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA | STANDARD_RIGHTS_WRITE | SYNCHRONIZE;
    }
    DWORD sharemode = FILE_SHARE_READ | FILE_SHARE_WRITE;
    SECURITY_ATTRIBUTES* sa = (flag & O_CLOEXEC_) ? nullptr : inheritSa();
    DWORD attrs = FILE_ATTRIBUTE_NORMAL;
    if (!(perm & S_IWRITE_)) attrs = FILE_ATTRIBUTE_READONLY;
    // The high 12 bits of flag may be FILE_FLAG_ values.
    if (uint32 fileFlags = static_cast<uint32>(flag) & fileFlagsMask; (fileFlags & ~validFileFlagsMask) == 0) {
        attrs |= fileFlags;
    } else {
        return {InvalidHandle, fs::ErrInvalid};
    }
    if (accessFlags != O_WRONLY_ && accessFlags != O_RDWR_) {
        // Reading a directory needs FILE_FLAG_BACKUP_SEMANTICS. (Unix
        // doesn't open a directory for writing: without the flag
        // CreateFileW fails with ERROR_ACCESS_DENIED, which becomes EISDIR.)
        attrs |= FILE_FLAG_BACKUP_SEMANTICS;
    }
    if (flag & O_SYNC_) attrs |= FILE_FLAG_WRITE_THROUGH;
    // Not CREATE_ALWAYS, which would replace an existing file with a new,
    // read-only one with FILE_ATTRIBUTE_READONLY (go.dev/issue/38225):
    // O_TRUNC truncates after opening.
    DWORD createmode;
    if ((flag & (O_CREAT_ | O_EXCL_)) == (O_CREAT_ | O_EXCL_)) {
        createmode = CREATE_NEW;
        attrs |= FILE_FLAG_OPEN_REPARSE_POINT;  // don't follow symlinks
    } else if (flag & O_CREAT_) {
        createmode = OPEN_ALWAYS;
    } else {
        createmode = OPEN_EXISTING;
    }
    HANDLE h;
    DWORD e;
    {
        runtime::blockingCall b;
        h = ::CreateFileW(wp(name), access, sharemode, sa, createmode, attrs, nullptr);
        e = ::GetLastError();
    }
    if (h == INVALID_HANDLE_VALUE) {
        if (e == ERROR_ACCESS_DENIED && !(attrs & FILE_FLAG_BACKUP_SEMANTICS)) {
            // EISDIR when opening a directory for writing.
            DWORD fa = ::GetFileAttributesW(wp(name));
            if (fa != INVALID_FILE_ATTRIBUTES && (fa & FILE_ATTRIBUTE_DIRECTORY)) return {InvalidHandle, EISDIR_};
        }
        return {InvalidHandle, errnoError(static_cast<int>(e))};
    }
    Handle fd = reinterpret_cast<Handle>(h);
    if (flag & oDirectory) {
        BY_HANDLE_FILE_INFORMATION fi;
        if (!::GetFileInformationByHandle(h, &fi)) {
            gopp::error err = lastErr();
            ::CloseHandle(h);
            return {InvalidHandle, err};
        }
        if (!(fi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            ::CloseHandle(h);
            return {InvalidHandle, ENOTDIR_};
        }
    }
    // O_TRUNC, unless the file has just been made.
    if ((flag & O_TRUNC_) && (createmode == OPEN_EXISTING || (createmode == OPEN_ALWAYS && e == ERROR_ALREADY_EXISTS))) {
        gopp::error err = Ftruncate(fd, 0);
        if (err && (errors::As<Errno>(err)->Code == errInvalidParameter ||
                    errors::As<Errno>(err)->Code == ERROR_INVALID_HANDLE)) {
            // Truncation isn't supported on this handle: Unix ignores
            // O_TRUNC on named pipes and terminals, and so does Go. (Wine
            // fails with ERROR_INVALID_HANDLE where Windows fails with
            // ERROR_INVALID_PARAMETER.)
            if (auto [t, err1] = GetFileType(fd); !err1 && (t == FILE_TYPE_PIPE_ || t == FILE_TYPE_CHAR_)) err = nullptr;
        }
        if (err) {
            ::CloseHandle(h);
            return {InvalidHandle, err};
        }
    }
    return {fd, nullptr};
}

std::pair<int, gopp::error> Read(Handle fd, std::span<byte> p) {
    DWORD done = 0;
    DWORD n = static_cast<DWORD>(std::min<std::size_t>(p.size(), 0x7fffffff));
    if (!blockingWin([&] { return ::ReadFile(reinterpret_cast<HANDLE>(fd), p.data(), n, &done, nullptr); })) {
        DWORD e = ::GetLastError();
        // ERROR_BROKEN_PIPE is the end of a pipe (and of stdin).
        if (e == ERROR_BROKEN_PIPE) return {0, nullptr};
        return {0, errnoError(static_cast<int>(e))};
    }
    return {static_cast<int>(done), nullptr};
}

std::pair<int, gopp::error> Write(Handle fd, std::span<const byte> p) {
    DWORD done = 0;
    DWORD n = static_cast<DWORD>(std::min<std::size_t>(p.size(), 0x7fffffff));
    if (!blockingWin([&] { return ::WriteFile(reinterpret_cast<HANDLE>(fd), p.data(), n, &done, nullptr); })) {
        return {0, lastErr()};
    }
    return {static_cast<int>(done), nullptr};
}

std::pair<int64, gopp::error> Seek(Handle fd, int64 offset, int whence) {
    DWORD w = FILE_BEGIN;
    switch (whence) {
    case 0: w = FILE_BEGIN; break;
    case 1: w = FILE_CURRENT; break;
    case 2: w = FILE_END; break;
    }
    LARGE_INTEGER dist, pos{};
    dist.QuadPart = offset;
    if (!::SetFilePointerEx(reinterpret_cast<HANDLE>(fd), dist, &pos, w)) return {0, lastErr()};
    return {pos.QuadPart, nullptr};
}

gopp::error Close(Handle fd) {
    if (!::CloseHandle(reinterpret_cast<HANDLE>(fd))) return lastErr();
    return nullptr;
}

gopp::error Pipe(std::span<Handle> p) {
    if (p.size() != 2) return EINVAL_;
    HANDLE r, w;
    if (!::CreatePipe(&r, &w, inheritSa(), 0)) return lastErr();
    p[0] = reinterpret_cast<Handle>(r);
    p[1] = reinterpret_cast<Handle>(w);
    return nullptr;
}

gopp::error Fsync(Handle fd) {
    if (!blockingWin([&] { return ::FlushFileBuffers(reinterpret_cast<HANDLE>(fd)); })) return lastErr();
    return nullptr;
}

gopp::error Ftruncate(Handle fd, int64 length) {
    FILE_END_OF_FILE_INFO info;
    info.EndOfFile.QuadPart = length;
    if (!blockingWin([&] {
            return ::SetFileInformationByHandle(reinterpret_cast<HANDLE>(fd), FileEndOfFileInfo, &info, sizeof(info));
        }))
        return lastErr();
    return nullptr;
}

std::pair<string, gopp::error> Getwd() {
    std::vector<uint16> b(300);
    // The directory may change, and grow, between calls: retry until it
    // fits.
    for (;;) {
        DWORD n = ::GetCurrentDirectoryW(static_cast<DWORD>(b.size()), reinterpret_cast<wchar_t*>(b.data()));
        if (n == 0) return {{}, lastErr()};
        if (n < b.size()) return {UTF16ToString(std::span<const uint16>(b.data(), n)), nullptr};
        b.resize(n);
    }
}

namespace {

// A call on one path: f(the path in UTF-16) returns its BOOL.
template <typename F>
gopp::error pathCall(std::string_view path, F&& f) {
    std::vector<uint16> p;
    if (!wide(path, p)) return EINVAL_;
    if (!blockingWin([&] { return f(wp(p)); })) return lastErr();
    return nullptr;
}

}  // namespace

gopp::error Chdir(std::string_view path) {
    return pathCall(path, [](const wchar_t* p) { return ::SetCurrentDirectoryW(p); });
}

gopp::error Mkdir(std::string_view path, uint32) {
    return pathCall(path, [](const wchar_t* p) { return ::CreateDirectoryW(p, nullptr); });
}

gopp::error Rmdir(std::string_view path) {
    return pathCall(path, [](const wchar_t* p) { return ::RemoveDirectoryW(p); });
}

gopp::error Unlink(std::string_view path) {
    return pathCall(path, [](const wchar_t* p) { return ::DeleteFileW(p); });
}

gopp::error Rename(std::string_view oldpath, std::string_view newpath) {
    std::vector<uint16> from, to;
    if (!wide(oldpath, from) || !wide(newpath, to)) return EINVAL_;
    if (!blockingWin([&] { return ::MoveFileW(wp(from), wp(to)); })) return lastErr();
    return nullptr;
}

gopp::error Chmod(std::string_view path, uint32 mode) {
    std::vector<uint16> p;
    if (!wide(path, p)) return EINVAL_;
    DWORD attrs = ::GetFileAttributesW(wp(p));
    if (attrs == INVALID_FILE_ATTRIBUTES) return lastErr();
    if (mode & S_IWRITE_) attrs &= ~DWORD(FILE_ATTRIBUTE_READONLY);
    else attrs |= FILE_ATTRIBUTE_READONLY;
    if (!::SetFileAttributesW(wp(p), attrs)) return lastErr();
    return nullptr;
}

gopp::error UtimesNano(std::string_view path, std::span<const Timespec> ts) {
    if (ts.size() != 2) return EINVAL_;
    std::vector<uint16> p;
    if (!wide(path, p)) return EINVAL_;
    HANDLE h = ::CreateFileW(wp(p), FILE_WRITE_ATTRIBUTES, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return lastErr();
    // A zero FILETIME leaves a time as it is.
    Filetime a, w;
    if (ts[0].Nsec != -1) a = NsecToFiletime(TimespecToNsec(ts[0]));
    if (ts[1].Nsec != -1) w = NsecToFiletime(TimespecToNsec(ts[1]));
    FILETIME fa{a.LowDateTime, a.HighDateTime}, fw{w.LowDateTime, w.HighDateTime};
    gopp::error err;
    if (!::SetFileTime(h, nullptr, &fa, &fw)) err = lastErr();
    ::CloseHandle(h);
    return err;
}

gopp::error Gettimeofday(Timeval* tv) {
    FILETIME ft;
    ::GetSystemTimeAsFileTime(&ft);
    *tv = NsecToTimeval(Filetime{ft.dwLowDateTime, ft.dwHighDateTime}.Nanoseconds());
    return nullptr;
}

std::pair<uint32, gopp::error> GetFileType(Handle fd) {
    DWORD t = ::GetFileType(reinterpret_cast<HANDLE>(fd));
    if (t == FILE_TYPE_UNKNOWN) {
        if (DWORD e = ::GetLastError(); e != NO_ERROR) return {t, errnoError(static_cast<int>(e))};
    }
    return {t, nullptr};
}

gopp::error GetFileAttributesEx(std::string_view name, Win32FileAttributeData* data) {
    std::vector<uint16> p;
    if (!wide(name, p)) return EINVAL_;
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!blockingWin([&] { return ::GetFileAttributesExW(wp(p), GetFileExInfoStandard, &d); })) return lastErr();
    data->FileAttributes = d.dwFileAttributes;
    data->CreationTime = {d.ftCreationTime.dwLowDateTime, d.ftCreationTime.dwHighDateTime};
    data->LastAccessTime = {d.ftLastAccessTime.dwLowDateTime, d.ftLastAccessTime.dwHighDateTime};
    data->LastWriteTime = {d.ftLastWriteTime.dwLowDateTime, d.ftLastWriteTime.dwHighDateTime};
    data->FileSizeHigh = d.nFileSizeHigh;
    data->FileSizeLow = d.nFileSizeLow;
    return nullptr;
}

gopp::error GetFileInformationByHandle(Handle fd, ByHandleFileInformation* data) {
    BY_HANDLE_FILE_INFORMATION d;
    if (!blockingWin([&] { return ::GetFileInformationByHandle(reinterpret_cast<HANDLE>(fd), &d); })) return lastErr();
    data->FileAttributes = d.dwFileAttributes;
    data->CreationTime = {d.ftCreationTime.dwLowDateTime, d.ftCreationTime.dwHighDateTime};
    data->LastAccessTime = {d.ftLastAccessTime.dwLowDateTime, d.ftLastAccessTime.dwHighDateTime};
    data->LastWriteTime = {d.ftLastWriteTime.dwLowDateTime, d.ftLastWriteTime.dwHighDateTime};
    data->VolumeSerialNumber = d.dwVolumeSerialNumber;
    data->FileSizeHigh = d.nFileSizeHigh;
    data->FileSizeLow = d.nFileSizeLow;
    data->NumberOfLinks = d.nNumberOfLinks;
    data->FileIndexHigh = d.nFileIndexHigh;
    data->FileIndexLow = d.nFileIndexLow;
    return nullptr;
}

std::pair<string, gopp::error> FullPath(std::string_view name) {
    std::vector<uint16> p;
    if (!wide(name, p)) return {{}, EINVAL_};
    std::vector<uint16> buf(100);
    for (;;) {
        DWORD n = ::GetFullPathNameW(wp(p), static_cast<DWORD>(buf.size()), reinterpret_cast<wchar_t*>(buf.data()), nullptr);
        if (n == 0) return {{}, lastErr()};
        if (n < buf.size()) return {UTF16ToString(std::span<const uint16>(buf.data(), n)), nullptr};
        buf.resize(n);
    }
}

std::pair<string, gopp::error> ComputerName() {
    wchar_t b[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD n = static_cast<DWORD>(std::size(b));
    if (!::GetComputerNameW(b, &n)) return {{}, lastErr()};
    return {UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(b), n)), nullptr};
}

gopp::error CancelIoEx(Handle fd) {
    if (!::CancelIoEx(reinterpret_cast<HANDLE>(fd), nullptr)) return lastErr();
    return nullptr;
}

// ---------------------------------------------------------------------------
// The environment

std::pair<string, bool> Getenv(std::string_view key) {
    std::vector<uint16> k;
    if (!wide(key, k)) return {{}, false};
    std::vector<uint16> b(100);
    for (;;) {
        ::SetLastError(0);
        // An empty value returns 0 too, without setting the last error.
        ::SetLastError(0);
        DWORD n = ::GetEnvironmentVariableW(wp(k), reinterpret_cast<wchar_t*>(b.data()), static_cast<DWORD>(b.size()));
        if (n == 0 && ::GetLastError() == ERROR_ENVVAR_NOT_FOUND) return {{}, false};
        if (n < b.size()) return {UTF16ToString(std::span<const uint16>(b.data(), n)), true};
        b.resize(n);
    }
}

gopp::error Setenv(std::string_view key, std::string_view value) {
    std::vector<uint16> k, v;
    if (!wide(value, v) || !wide(key, k)) return EINVAL_;
    if (!::SetEnvironmentVariableW(wp(k), wp(v))) return lastErr();
    return nullptr;
}

gopp::error Unsetenv(std::string_view key) {
    std::vector<uint16> k;
    if (!wide(key, k)) return EINVAL_;
    if (!::SetEnvironmentVariableW(wp(k), nullptr)) return lastErr();
    return nullptr;
}

void Clearenv() {
    for (const string& s : Environ()) {
        // Names may begin with '=': look for the separator from 1 on.
        std::string_view v = s.view();
        if (auto j = v.find('=', 1); j != std::string_view::npos) Unsetenv(v.substr(0, j));
    }
}

std::vector<string> Environ() {
    wchar_t* envp = ::GetEnvironmentStringsW();
    if (!envp) return {};
    std::vector<string> r;
    for (const wchar_t* e = envp; *e;) {
        std::size_t n = std::wcslen(e);
        r.push_back(UTF16ToString(std::span<const uint16>(reinterpret_cast<const uint16*>(e), n)));
        e += n + 1;
    }
    ::FreeEnvironmentStringsW(envp);
    return r;
}

// ---------------------------------------------------------------------------
// Processes

int Getpid() noexcept { return static_cast<int>(::GetCurrentProcessId()); }

int Getppid() noexcept {
    HANDLE snapshot = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    DWORD pid = ::GetCurrentProcessId();
    int ppid = -1;
    for (BOOL ok = ::Process32FirstW(snapshot, &pe); ok; ok = ::Process32NextW(snapshot, &pe)) {
        if (pe.th32ProcessID == pid) {
            ppid = static_cast<int>(pe.th32ParentProcessID);
            break;
        }
    }
    ::CloseHandle(snapshot);
    return ppid;
}

int Getuid() noexcept { return -1; }
int Geteuid() noexcept { return -1; }
int Getgid() noexcept { return -1; }
int Getegid() noexcept { return -1; }

int Getpagesize() noexcept {
    SYSTEM_INFO si;
    ::GetSystemInfo(&si);
    return static_cast<int>(si.dwPageSize);
}

void Exit(int code) { ::ExitProcess(static_cast<UINT>(code)); }

string EscapeArg(std::string_view s) {
    if (s.empty()) return string::fromStatic("\"\"");
    bool needsBackslash = false, hasSpace = false;
    for (char c : s) {
        if (c == '"' || c == '\\') needsBackslash = true;
        else if (c == ' ' || c == '\t') hasSpace = true;
    }
    if (!needsBackslash && !hasSpace) return string(s);
    std::string b;
    if (!needsBackslash) {
        b += '"';
        b += s;
        b += '"';
        return string(b);
    }
    if (hasSpace) b += '"';
    int slashes = 0;
    for (char c : s) {
        switch (c) {
        default:
            slashes = 0;
            break;
        case '\\':
            slashes++;
            break;
        case '"':
            for (; slashes > 0; slashes--) b += '\\';
            b += '\\';
            break;
        }
        b += c;
    }
    if (hasSpace) {
        for (; slashes > 0; slashes--) b += '\\';
        b += '"';
    }
    return string(b);
}

}  // namespace gopp::syscall

#endif  // _WIN32
