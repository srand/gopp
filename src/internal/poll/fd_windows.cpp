// internal/poll's FD on Windows, after Go 1.27.3's internal/poll/
// fd_windows.go, fd_poll_runtime.go and fd_posix.go: overlapped I/O parked
// on the runtime's completion port (netpoll_windows.cpp), synchronous I/O
// as blocking calls, and the console in UTF-16.
#if defined(_WIN32)

#include "fd.hpp"

#include "../../runtime/runtime.hpp"

#include <gopp/errors.hpp>
#include <gopp/io.hpp>
#include <gopp/os.hpp>
#include <gopp/runtime.hpp>
#include <gopp/unicode/utf8.hpp>

#include "../../runtime/windows.hpp"

#include <winternl.h>

#include <algorithm>
#include <cstring>
#include <mutex>

namespace gopp::poll {

const error ErrFileClosing = errors::detail::forever(errors::New("use of closed file"));
const error ErrNetClosing = errors::detail::forever(errors::New("use of closed network connection"));

static_assert(sizeof(OVERLAPPED) == sizeof(runtime::pollOperation::overlapped));

namespace {

constexpr uint64_t closedBit = uint64_t(1) << 63;
// ReadFile and WSARecv take a DWORD length: Go's maxRW.
constexpr std::size_t maxRw = std::size_t(1) << 30;

HANDLE h(syscall::Handle fd) noexcept { return reinterpret_cast<HANDLE>(fd); }

error winError(DWORD e) { return syscall::errnoError(static_cast<int>(e)); }

OVERLAPPED* ov(operation& o) noexcept { return reinterpret_cast<OVERLAPPED*>(o.overlapped()); }

// The ntdll calls for the completion modes of NewFile's handles and for
// DisassociateIOCP (Go's internal/syscall/windows).
using ntQueryInformationFileFn = NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
using ntSetInformationFileFn = NTSTATUS(NTAPI*)(HANDLE, PIO_STATUS_BLOCK, PVOID, ULONG, ULONG);
constexpr ULONG fileIoCompletionNotificationInformation = 41;
constexpr ULONG fileReplaceCompletionInformation = 61;

template <typename F>
F ntdllProc(const char* name) noexcept {
    HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
    return ntdll ? reinterpret_cast<F>(reinterpret_cast<void*>(::GetProcAddress(ntdll, name))) : nullptr;
}

// Both locks, for files, whose offset reads and writes share (Go's
// readWriteLock).
struct rwLock {
    sync::Mutex& r;
    sync::Mutex& w;
    rwLock(sync::Mutex& r, sync::Mutex& w) : r(r), w(w) {
        r.lock();
        w.lock();
    }
    ~rwLock() {
        w.unlock();
        r.unlock();
    }
};

}  // namespace

void operation::setOffset(int64 off) noexcept {
    auto* o = reinterpret_cast<OVERLAPPED*>(op.overlapped);
    o->Offset = static_cast<DWORD>(off);
    o->OffsetHigh = static_cast<DWORD>(uint64(off) >> 32);
}

FD::~FD() {
    // Normally closed through Close; this handles a File that wasn't.
    if (!(state_.load(std::memory_order_relaxed) & closedBit) && sysfd_ != syscall::InvalidHandle) {
        if (pd_) {
            runtime::pollUnblock(pd_);
            runtime::pollClose(pd_);
        }
        ::CloseHandle(h(sysfd_));
    }
}

error FD::Init(fileKind kind, bool pollable, bool keepCompletionModes) {
    kind_ = kind;
    blocking_ = !pollable;
    if (!pollable) return nullptr;
    waitOnSuccess_ = true;
    if (keepCompletionModes) {
        // Keep the handle's completion modes, which other users of its
        // file object may rely on (go.dev/issue/80979): wait for a packet
        // after a call that completes at once unless they skip it.
        static auto query = ntdllProc<ntQueryInformationFileFn>("NtQueryInformationFile");
        UCHAR flags = 0;  // FILE_IO_COMPLETION_NOTIFICATION_INFORMATION
        IO_STATUS_BLOCK iosb{};
        if (!query || query(h(sysfd_), &iosb, &flags, sizeof(flags), fileIoCompletionNotificationInformation) != 0) {
            // Not knowing whether a packet comes, the handle can't be
            // waited for on the port.
            waitOnSuccess_ = false;
            blocking_ = true;
            return nullptr;
        }
        waitOnSuccess_ = !(flags & FILE_SKIP_COMPLETION_PORT_ON_SUCCESS);
    }
    int err = 0;
    pd_ = runtime::pollOpen(sysfd_, &err);
    if (!pd_) {
        blocking_ = true;
        return winError(static_cast<DWORD>(err));
    }
    associated_ = true;
    if (!keepCompletionModes) {
        UCHAR modes = FILE_SKIP_SET_EVENT_ON_HANDLE;
        // Sockets may have layered providers that don't support skipping
        // the packet; files and pipes do.
        if (kind != fileKind::net) modes |= FILE_SKIP_COMPLETION_PORT_ON_SUCCESS;
        if (::SetFileCompletionNotificationModes(h(sysfd_), modes) && (modes & FILE_SKIP_COMPLETION_PORT_ON_SUCCESS)) {
            waitOnSuccess_ = false;
        }
    }
    return nullptr;
}

error FD::incref() noexcept {
    uint64_t s = state_.load(std::memory_order_relaxed);
    for (;;) {
        if (s & closedBit) return closingError();
        if (state_.compare_exchange_weak(s, s + 1, std::memory_order_acquire)) return nullptr;
    }
}

error FD::decref() noexcept {
    uint64_t s = state_.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (s == closedBit) return destroy();
    return nullptr;
}

error FD::destroy() noexcept {
    if (pd_) runtime::pollClose(pd_);
    pd_ = nullptr;
    error err;
    if (!::CloseHandle(h(sysfd_))) err = winError(::GetLastError());
    sysfd_ = syscall::InvalidHandle;
    runtime::semrelease(&csema_);
    return err;
}

error FD::closingError() const { return kind_ == fileKind::net ? ErrNetClosing : ErrFileClosing; }

error FD::Close() {
    uint64_t s = state_.load(std::memory_order_relaxed);
    for (;;) {
        if (s & closedBit) return closingError();
        // The open reference becomes Close's own until decref below.
        if (state_.compare_exchange_weak(s, s | closedBit, std::memory_order_acq_rel)) break;
    }
    bool wasPollable = pd_ != nullptr;
    // A pipe's synchronous read may be waiting in another thread: cancel
    // it, as Go does.
    if (kind_ == fileKind::pipe) ::CancelIoEx(h(sysfd_), nullptr);
    // Wake fibers parked on the handle; they cancel their I/O and fail with
    // ErrFileClosing.
    if (pd_) runtime::pollUnblock(pd_);
    error err = decref();
    // Wait for the operations still using a pollable handle, so that it's
    // closed when Close returns. A synchronous call can't always be
    // interrupted: the handle is closed when its last operation returns.
    if (wasPollable) runtime::semacquire(&csema_);
    return err;
}

error FD::pollError(int pe) const {
    switch (pe) {
    case runtime::pollErrClosing: return closingError();
    case runtime::pollErrTimeout: return os::ErrDeadlineExceeded;
    default: return os::ErrNoDeadline;
    }
}

error FD::waitIO(operation& o, void* event) {
    if (event) {
        // A handle that isn't on the port signals the operation's event.
        runtime::blockingCall b;
        ::WaitForSingleObject(event, INFINITE);
        return nullptr;
    }
    int pe = runtime::pollWait(pd_, o.op.mode);
    if (pe == runtime::pollNoError) return nullptr;
    if (pe != runtime::pollErrClosing && pe != runtime::pollErrTimeout) {
        runtime::fatal("internal/poll: unexpected runtime.netpoll error");
    }
    // A deadline passed or the handle is being closed: cancel the call and
    // wait for its completion packet, which still refers to o.
    if (!::CancelIoEx(h(sysfd_), ov(o)) && ::GetLastError() != ERROR_NOT_FOUND) {
        runtime::fatal("internal/poll: CancelIoEx failed");
    }
    runtime::pollWaitCanceled(pd_, o.op.mode);
    return pollError(pe);
}

std::pair<uint32, error> FD::execIO(int mode, const std::function<uint32(operation&, uint32*)>& submit) {
    if (pd_) {
        if (int pe = runtime::pollReset(pd_, mode)) return {0, pollError(pe)};
    }
    operation o;
    o.op.pd = pd_;
    o.op.mode = mode;
    o.setOffset(offset_);
    HANDLE event = nullptr;
    if (!blocking_ && !associated_) {
        // Taken off the port (DisassociateIOCP): wait on an event, whose
        // low bit keeps a packet from being queued anyway.
        event = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event) runtime::fatal("internal/poll: CreateEvent failed");
        ov(o)->hEvent = reinterpret_cast<HANDLE>(reinterpret_cast<uintptr_t>(event) | 1);
    }
    uint32 qty = 0;
    DWORD e;
    if (blocking_) {
        runtime::blockingCall b;
        e = submit(o, &qty);
    } else {
        e = submit(o, &qty);
    }
    error waitErr;
    if (!blocking_ && (e == ERROR_IO_PENDING || (e == 0 && waitOnSuccess_))) {
        waitErr = waitIO(o, event);
        DWORD n = 0;
        e = ::GetOverlappedResult(h(sysfd_), ov(o), &n, FALSE) ? 0 : ::GetLastError();
        qty = n;
    }
    if (event) ::CloseHandle(event);
    switch (e) {
    case 0:
        return {qty, nullptr};
    case ERROR_OPERATION_ABORTED:
        if (waitErr) return {qty, waitErr};
        if (kind_ == fileKind::pipe && (state_.load(std::memory_order_relaxed) & closedBit)) return {qty, closingError()};
        break;
    case ERROR_IO_INCOMPLETE:
        if (waitErr) return {qty, waitErr};
        break;
    }
    return {qty, winError(e)};
}

std::pair<isize, error> FD::eofError(isize n, error err) const {
    // Go's eofError with ZeroReadIsEOF, which os's files set.
    if (n == 0 && !err && kind_ != fileKind::net) return {0, io::EOF_};
    return {n, err};
}

std::pair<isize, error> FD::Read(std::span<byte> p) {
    std::unique_lock rl(rmu_, std::defer_lock);
    std::unique_lock wl(wmu_, std::defer_lock);
    rl.lock();
    if (kind_ == fileKind::file) wl.lock();
    if (error err = incref()) return {0, err};
    if (p.size() > maxRw) p = p.first(maxRw);
    isize n = 0;
    error err;
    switch (kind_) {
    case fileKind::console:
        std::tie(n, err) = readConsole(p);
        break;
    case fileKind::file:
    case fileKind::pipe: {
        auto [q, e] = execIO('r', [&](operation& o, uint32* qty) -> uint32 {
            DWORD done = 0;
            BOOL ok = ::ReadFile(h(sysfd_), p.data(), static_cast<DWORD>(p.size()), &done,
                                 static_cast<OVERLAPPED*>(overlapped(o)));
            *qty = done;
            return ok ? 0 : ::GetLastError();
        });
        n = q;
        offset_ += q;
        err = e;
        if (auto* en = dynamic_cast<const syscall::Errno*>(err.get())) {
            if (en->Code == ERROR_HANDLE_EOF) err = io::EOF_;
            // ReadFile documents ERROR_BROKEN_PIPE for pipes only.
            else if (en->Code == ERROR_BROKEN_PIPE && kind_ == fileKind::pipe) err = io::EOF_;
        }
        break;
    }
    case fileKind::net: {
        auto [q, e] = execIO('r', [&](operation& o, uint32* qty) -> uint32 {
            DWORD done = 0;
            BOOL ok = ::ReadFile(h(sysfd_), p.data(), static_cast<DWORD>(p.size()), &done, ov(o));
            *qty = done;
            return ok ? 0 : ::GetLastError();
        });
        n = q;
        err = e;
        break;
    }
    }
    decref();
    if (!p.empty()) std::tie(n, err) = eofError(n, err);
    return {n, err};
}

std::pair<isize, error> FD::Pread(std::span<byte> p, int64 off) {
    if (kind_ == fileKind::pipe) return {0, syscall::ESPIPE_};
    rwLock l(rmu_, wmu_);
    if (error err = incref()) return {0, err};
    if (p.size() > maxRw) p = p.first(maxRw);
    auto [q, err] = execIO('r', [&](operation& o, uint32* qty) -> uint32 {
        // A synchronous handle's offset moves with the call: put it back.
        // (An overlapped one has none.)
        LARGE_INTEGER cur{};
        if (blocking_) {
            LARGE_INTEGER zero{};
            if (!::SetFilePointerEx(h(sysfd_), zero, &cur, FILE_CURRENT)) return ::GetLastError();
        }
        o.setOffset(off);
        DWORD done = 0;
        BOOL ok = ::ReadFile(h(sysfd_), p.data(), static_cast<DWORD>(p.size()), &done, ov(o));
        DWORD e = ok ? 0 : ::GetLastError();
        if (blocking_) ::SetFilePointerEx(h(sysfd_), cur, nullptr, FILE_BEGIN);
        *qty = done;
        return e;
    });
    decref();
    isize n = q;
    error e = err;
    if (auto* en = dynamic_cast<const syscall::Errno*>(e.get()); en && en->Code == ERROR_HANDLE_EOF) e = io::EOF_;
    if (!p.empty()) std::tie(n, e) = eofError(n, e);
    return {n, e};
}

std::pair<isize, error> FD::Write(std::span<const byte> p) {
    std::unique_lock rl(rmu_, std::defer_lock);
    std::unique_lock wl(wmu_, std::defer_lock);
    if (kind_ == fileKind::file) rl.lock();
    wl.lock();
    if (error err = incref()) return {0, err};
    isize ntotal = 0;
    error err;
    for (;;) {
        std::span<const byte> b = p.subspan(static_cast<std::size_t>(ntotal));
        if (b.size() > maxRw) b = b.first(maxRw);
        isize n = 0;
        if (kind_ == fileKind::console) {
            std::tie(n, err) = writeConsole(b);
        } else {
            auto [q, e] = execIO('w', [&](operation& o, uint32* qty) -> uint32 {
                DWORD done = 0;
                BOOL ok = ::WriteFile(h(sysfd_), b.data(), static_cast<DWORD>(b.size()), &done,
                                      static_cast<OVERLAPPED*>(kind_ == fileKind::net ? o.overlapped() : overlapped(o)));
                *qty = done;
                return ok ? 0 : ::GetLastError();
            });
            n = q;
            err = e;
            if (kind_ != fileKind::net) offset_ += q;
        }
        ntotal += n;
        if (static_cast<std::size_t>(ntotal) == p.size() || err) break;
        if (n == 0) {
            err = io::ErrUnexpectedEOF;
            break;
        }
    }
    decref();
    return {ntotal, err};
}

std::pair<isize, error> FD::Pwrite(std::span<const byte> p, int64 off) {
    if (kind_ == fileKind::pipe) return {0, syscall::ESPIPE_};
    rwLock l(rmu_, wmu_);
    if (error err = incref()) return {0, err};
    isize ntotal = 0;
    error err;
    for (;;) {
        std::span<const byte> b = p.subspan(static_cast<std::size_t>(ntotal));
        if (b.size() > maxRw) b = b.first(maxRw);
        auto [q, e] = execIO('w', [&](operation& o, uint32* qty) -> uint32 {
            LARGE_INTEGER cur{};
            if (blocking_) {
                LARGE_INTEGER zero{};
                if (!::SetFilePointerEx(h(sysfd_), zero, &cur, FILE_CURRENT)) return ::GetLastError();
            }
            o.setOffset(off + ntotal);
            DWORD done = 0;
            BOOL ok = ::WriteFile(h(sysfd_), b.data(), static_cast<DWORD>(b.size()), &done, ov(o));
            DWORD werr = ok ? 0 : ::GetLastError();
            if (blocking_) ::SetFilePointerEx(h(sysfd_), cur, nullptr, FILE_BEGIN);
            *qty = done;
            return werr;
        });
        if (q > 0) ntotal += q;
        err = e;
        if (static_cast<std::size_t>(ntotal) == p.size() || err) break;
        if (q == 0) {
            err = io::ErrUnexpectedEOF;
            break;
        }
    }
    decref();
    return {ntotal, err};
}

std::pair<int64, error> FD::Seek(int64 offset, int whence) {
    if (kind_ == fileKind::pipe) return {0, syscall::ESPIPE_};
    rwLock l(rmu_, wmu_);
    if (error err = incref()) return {0, err};
    if (!blocking_) {
        // An overlapped handle has no file pointer: track the offset.
        int64 newOffset;
        switch (whence) {
        case 0:
            newOffset = offset;
            break;
        case 1:
            newOffset = offset_ + offset;
            break;
        case 2: {
            LARGE_INTEGER size;
            if (!::GetFileSizeEx(h(sysfd_), &size)) {
                error err = winError(::GetLastError());
                decref();
                return {0, err};
            }
            newOffset = size.QuadPart + offset;
            break;
        }
        default:
            decref();
            return {0, winError(ERROR_INVALID_PARAMETER)};
        }
        decref();
        if (newOffset < 0) return {0, winError(ERROR_NEGATIVE_SEEK)};
        offset_ = newOffset;
        return {newOffset, nullptr};
    }
    auto [n, err] = syscall::Seek(sysfd_, offset, whence);
    offset_ = n;
    decref();
    return {n, err};
}

error FD::Fchmod(uint32 mode) {
    if (error err = incref()) return err;
    syscall::ByHandleFileInformation d;
    error err = syscall::GetFileInformationByHandle(sysfd_, &d);
    if (!err) {
        uint32 attrs = d.FileAttributes;
        if (mode & syscall::S_IWRITE_) attrs &= ~uint32(FILE_ATTRIBUTE_READONLY);
        else attrs |= FILE_ATTRIBUTE_READONLY;
        if (attrs != d.FileAttributes) {
            // Zero times leave the times as they are.
            FILE_BASIC_INFO du{};
            du.FileAttributes = attrs;
            if (!::SetFileInformationByHandle(h(sysfd_), FileBasicInfo, &du, sizeof(du))) err = winError(::GetLastError());
        }
    }
    decref();
    return err;
}

error FD::Fchown(int, int) {
    if (error err = incref()) return err;
    decref();
    return syscall::EWINDOWS_;
}

error FD::Ftruncate(int64 size) {
    if (error err = incref()) return err;
    error err = syscall::Ftruncate(sysfd_, size);
    decref();
    return err;
}

error FD::Fsync() {
    if (error err = incref()) return err;
    error err = syscall::Fsync(sysfd_);
    decref();
    return err;
}

error FD::Fchdir() {
    if (error err = incref()) return err;
    // Go's syscall.Fchdir: the handle's path, without the \\?\ prefix
    // GetFinalPathNameByHandleW gives, which would leak into Getwd.
    std::vector<wchar_t> buf(MAX_PATH + 1);
    error err;
    for (;;) {
        DWORD n = ::GetFinalPathNameByHandleW(h(sysfd_), buf.data(), static_cast<DWORD>(buf.size()),
                                              FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0) {
            err = winError(::GetLastError());
            break;
        }
        if (n >= buf.size()) {
            buf.resize(n + 1);
            continue;
        }
        const wchar_t* path = buf.data();
        if (n >= 4 && path[0] == L'\\' && path[1] == L'\\' && path[2] == L'?' && path[3] == L'\\') path += 4;
        if (!::SetCurrentDirectoryW(path)) err = winError(::GetLastError());
        break;
    }
    decref();
    return err;
}

std::pair<uint32, error> FD::GetFileType() {
    if (error err = incref()) return {0, err};
    auto r = syscall::GetFileType(sysfd_);
    decref();
    return r;
}

error FD::GetFileInformationByHandle(syscall::ByHandleFileInformation* data) {
    if (error err = incref()) return err;
    error err = syscall::GetFileInformationByHandle(sysfd_, data);
    decref();
    return err;
}

error FD::GetFileInformationByHandleEx(int infoClass, std::span<byte> buf) {
    if (error err = incref()) return err;
    BOOL ok;
    {
        runtime::blockingCall b;
        ok = ::GetFileInformationByHandleEx(h(sysfd_), static_cast<FILE_INFO_BY_HANDLE_CLASS>(infoClass), buf.data(),
                                            static_cast<DWORD>(buf.size()));
    }
    error err = ok ? nullptr : winError(::GetLastError());
    decref();
    return err;
}

error FD::SetDeadline(time::Time t, int mode) {
    if (error err = incref()) return err;
    if (!pollable()) {
        decref();
        return os::ErrNoDeadline;
    }
    int64 d = 0;
    if (!t.IsZero()) {
        int64 dur = time::Until(t).ns;
        d = dur <= 0 ? -1 : runtime::nanotime() + dur;
    }
    runtime::pollSetDeadline(pd_, d, mode);
    decref();
    return nullptr;
}

error FD::RawRead(const std::function<bool(uintptr)>& f) {
    std::lock_guard l(rmu_);
    if (error err = incref()) return err;
    bool done = f(sysfd_);
    decref();
    return done ? nullptr : syscall::EWINDOWS_;
}

error FD::RawWrite(const std::function<bool(uintptr)>& f) {
    std::lock_guard l(wmu_);
    if (error err = incref()) return err;
    bool done = f(sysfd_);
    decref();
    return done ? nullptr : syscall::EWINDOWS_;
}

error FD::RawControl(const std::function<void(uintptr)>& f) {
    if (error err = incref()) return err;
    f(sysfd_);
    decref();
    return nullptr;
}

error FD::DisassociateIOCP() {
    // Exclusive access: no I/O may be in flight.
    if (!rmu_.TryLock()) return errors::New("can't disassociate the handle while there is in-progress I/O");
    if (!wmu_.TryLock()) {
        rmu_.Unlock();
        return errors::New("can't disassociate the handle while there is in-progress I/O");
    }
    error err = incref();
    if (!err) {
        if (associated_) {
            static auto set = ntdllProc<ntSetInformationFileFn>("NtSetInformationFile");
            struct {
                HANDLE port;
                ULONG_PTR key;
            } info{};  // FILE_COMPLETION_INFORMATION
            IO_STATUS_BLOCK iosb{};
            NTSTATUS st = set ? set(h(sysfd_), &iosb, &info, sizeof(info), fileReplaceCompletionInformation)
                              : static_cast<NTSTATUS>(0xC0000002L);  // STATUS_NOT_IMPLEMENTED
            if (st == 0) associated_ = false;
            else err = winError(static_cast<DWORD>(::RtlNtStatusToDosError(st)));
        }
        decref();
    }
    wmu_.Unlock();
    rmu_.Unlock();
    return err;
}

// ---------------------------------------------------------------------------
// The console

std::pair<isize, error> FD::readConsole(std::span<byte> b) {
    if (b.empty()) return {0, nullptr};
    // ReadConsoleW fails for very large buffers: stay well below the limit,
    // which is around 16384.
    constexpr std::size_t maxRead = 10000;
    while (readbyteOffset_ >= readbyte_.size()) {
        std::size_t n = std::min(maxRead - readu16_.size(), b.size());
        std::vector<uint16> buf(readu16_);
        buf.resize(readu16_.size() + n);
        DWORD nw = 0;
        BOOL ok;
        {
            runtime::blockingCall bc;
            ok = ::ReadConsoleW(h(sysfd_), buf.data() + readu16_.size(), static_cast<DWORD>(n), &nw, nullptr);
        }
        if (!ok) return {0, winError(::GetLastError())};
        buf.resize(readu16_.size() + nw);
        readu16_.clear();
        std::string out;
        for (std::size_t i = 0; i < buf.size(); i++) {
            uint32_t r = buf[i];
            if (r >= 0xD800 && r < 0xE000) {
                if (i + 1 == buf.size()) {
                    if (nw > 0) {
                        // Keep half a surrogate pair for next time.
                        readu16_.push_back(static_cast<uint16>(r));
                        break;
                    }
                    r = utf8::RuneError;
                } else if (r < 0xDC00 && buf[i + 1] >= 0xDC00 && buf[i + 1] < 0xE000) {
                    r = 0x10000 + ((r - 0xD800) << 10) + (buf[i + 1] - 0xDC00);
                    i++;
                } else {
                    r = utf8::RuneError;
                }
            }
            char enc[4];
            int m = utf8::EncodeRune(std::span<byte>(reinterpret_cast<byte*>(enc), 4), static_cast<rune>(r));
            out.append(enc, static_cast<std::size_t>(m));
        }
        readbyte_ = std::move(out);
        readbyteOffset_ = 0;
        if (nw == 0) break;
    }
    std::string_view src = std::string_view(readbyte_).substr(std::min(readbyteOffset_, readbyte_.size()));
    std::size_t i = 0;
    for (; i < src.size() && i < b.size(); i++) {
        char x = src[i];
        if (x == 0x1A) {  // Ctrl-Z
            if (i == 0) readbyteOffset_++;
            break;
        }
        b[i] = static_cast<byte>(x);
    }
    readbyteOffset_ += i;
    return {static_cast<isize>(i), nullptr};
}

std::pair<isize, error> FD::writeConsole(std::span<const byte> p) {
    isize n = static_cast<isize>(p.size());
    std::string b = lastbits_;
    lastbits_.clear();
    b.append(reinterpret_cast<const char*>(p.data()), p.size());
    std::vector<wchar_t> u16;
    std::string_view s = b;
    while (!s.empty() && (s.size() >= 4 || utf8::FullRuneInString(s))) {
        auto [r, l] = utf8::DecodeRuneInString(s);
        s.remove_prefix(static_cast<std::size_t>(l));
        uint32_t u = static_cast<uint32_t>(r);
        if (u >= 0x10000) {
            u -= 0x10000;
            u16.push_back(static_cast<wchar_t>(0xD800 + (u >> 10)));
            u16.push_back(static_cast<wchar_t>(0xDC00 + (u & 0x3FF)));
        } else {
            u16.push_back(static_cast<wchar_t>(u));
        }
    }
    lastbits_.assign(s);
    // WriteConsoleW fails with large buffers: at most 16000 characters at
    // a time.
    constexpr std::size_t maxWrite = 16000;
    for (std::size_t off = 0; off < u16.size();) {
        DWORD m = static_cast<DWORD>(std::min(maxWrite, u16.size() - off));
        DWORD written = 0;
        BOOL ok;
        {
            runtime::blockingCall bc;
            ok = ::WriteConsoleW(h(sysfd_), u16.data() + off, m, &written, nullptr);
        }
        if (!ok) return {0, winError(::GetLastError())};
        off += written;
    }
    return {n, nullptr};
}

}  // namespace gopp::poll

#endif  // _WIN32
