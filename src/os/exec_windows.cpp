// os.Process and os.ProcessState on Windows, after Go 1.27.3's
// os/exec.go, exec_posix.go and exec_windows.go.
//
// A Process always holds its process handle (Go's processHandle, reference
// counted, closed with the last reference). Wait parks only its fiber: a
// wait of the thread pool on the handle (RegisterWaitForSingleObject)
// wakes it through the runtime's completion port (runtime::
// pollWaitHandle); Go's blocks a thread in WaitForSingleObject instead.
// Signal supports only Kill (TerminateProcess), as Go does.
#if defined(_WIN32)

#include "internal.hpp"

#include "../runtime/netpoll.hpp"

#include <gopp/errors.hpp>
#include <gopp/os.hpp>
#include <gopp/runtime.hpp>
#include <gopp/syscall.hpp>

#include "../runtime/windows.hpp"

#include <atomic>
#include <string>

namespace gopp::os {

namespace {

enum processStatus : uint32 { statusOk, statusDone, statusReleased };

}  // namespace

namespace detail {

// Go's processHandle: the process handle, closed when the last reference
// goes.
struct processHandle {
    explicit processHandle(syscall::Handle h) : handle(h) {}

    syscall::Handle handle;
    std::atomic<int32> refs{1};

    bool acquire() noexcept {
        int32 r = refs.load(std::memory_order_acquire);
        for (;;) {
            if (r < 0) panic("internal error: negative process handle reference count");
            if (r == 0) return false;
            if (refs.compare_exchange_weak(r, r + 1, std::memory_order_acq_rel)) return true;
        }
    }

    void release() noexcept {
        int32 r = refs.fetch_sub(1, std::memory_order_acq_rel);
        if (r <= 0) panic("internal error: too many releases of process handle");
        if (r == 1) {
            syscall::Close(handle);
            delete this;
        }
    }
};

struct processImpl {
    std::atomic<uint32> state{statusOk};
    processHandle* handle = nullptr;  // never nullptr on Windows

    // Go's doRelease.
    uint32 doRelease(uint32 newStatus) noexcept {
        uint32 s = state.load(std::memory_order_acquire);
        for (;;) {
            if (s != statusOk) return s;
            if (state.compare_exchange_weak(s, newStatus, std::memory_order_acq_rel)) break;
        }
        handle->release();
        return statusOk;
    }

    // Go's handleTransientAcquire.
    std::pair<processHandle*, uint32> transientAcquire() noexcept {
        uint32 s = state.load(std::memory_order_acquire);
        if (s != statusOk) return {nullptr, s};
        if (handle->acquire()) return {handle, statusOk};
        s = state.load(std::memory_order_acquire);
        if (s == statusOk) panic("inconsistent process status");
        return {nullptr, s};
    }

    static ptr<Process> newHandleProcess(int pid, syscall::Handle h) {
        auto impl = std::make_unique<processImpl>();
        impl->handle = new processHandle(h);
        return make_ptr<Process>(pid, std::move(impl));
    }
};

}  // namespace detail

Process::Process(int pid, std::unique_ptr<detail::processImpl> impl) noexcept : Pid(pid), p_(std::move(impl)) {}

Process::~Process() {
    // Go's cleanup: the handle's reference goes with the Process.
    if (p_) p_->doRelease(statusReleased);
}

error Process::Release() {
    // Unlike on Unix, Pid stays; a second Release is EINVAL, as in Go.
    if (p_->doRelease(statusReleased) == statusReleased) return syscall::EINVAL_;
    return nullptr;
}

error Process::Kill() { return Signal(os::Kill); }

std::pair<ptr<ProcessState>, error> Process::Wait() {
    auto [h, status] = p_->transientAcquire();
    if (status == statusDone) return {nullptr, ErrProcessDone};
    if (status == statusReleased) return {nullptr, syscall::EINVAL_};
    struct releaser {
        detail::processHandle* h;
        ~releaser() { h->release(); }
    } rel{h};

    if (int e = runtime::pollWaitHandle(h->handle)) {
        // No wait of the thread pool: block a thread, as Go does.
        auto [s, err] = syscall::WaitForSingleObject(h->handle, syscall::INFINITE_);
        if (s == syscall::WAIT_FAILED_) return {nullptr, NewSyscallError("WaitForSingleObject", err)};
        if (s != syscall::WAIT_OBJECT_0_) return {nullptr, errors::New("os: unexpected result from WaitForSingleObject")};
        (void)e;
    }
    uint32 ec = 0;
    if (error e = syscall::GetExitCodeProcess(h->handle, &ec)) return {nullptr, NewSyscallError("GetExitCodeProcess", e)};
    syscall::Rusage u;
    if (error e = syscall::GetProcessTimes(h->handle, &u.CreationTime, &u.ExitTime, &u.KernelTime, &u.UserTime)) {
        return {nullptr, NewSyscallError("GetProcessTimes", e)};
    }
    // statusReleased rather than statusDone, for compatibility, as in Go.
    p_->doRelease(statusReleased);
    return {make_ptr<ProcessState>(Pid, syscall::WaitStatus{ec}, u), nullptr};
}

error Process::Signal(const gopp::os::Signal& sig) {
    auto [h, status] = p_->transientAcquire();
    if (status == statusDone) return ErrProcessDone;
    if (status == statusReleased) return syscall::EINVAL_;
    struct releaser {
        detail::processHandle* h;
        ~releaser() { h->release(); }
    } rel{h};

    if (sig == os::Kill) {
        syscall::Handle terminationHandle = 0;
        syscall::Handle self = syscall::GetCurrentProcess();
        if (error e = syscall::DuplicateHandle(self, h->handle, self, &terminationHandle, syscall::PROCESS_TERMINATE_,
                                               false, 0)) {
            return NewSyscallError("DuplicateHandle", e);
        }
        error e = syscall::TerminateProcess(terminationHandle, 1);
        syscall::Close(terminationHandle);
        return NewSyscallError("TerminateProcess", e);
    }
    // Windows has no other signal to send (Go's TODO: Interrupt).
    return syscall::EWINDOWS_;
}

error Process::WithHandle(const std::function<void(uintptr)>& f) {
    auto [h, status] = p_->transientAcquire();
    if (status == statusDone) return ErrProcessDone;
    if (status == statusReleased) return syscall::EINVAL_;
    f(h->handle);
    h->release();
    return nullptr;
}

string ProcessState::String() const {
    // Windows' exit codes are often large hexadecimal numbers (NTSTATUS
    // values).
    uint32 code = status_.ExitCode;
    if (code >= 1u << 16) return string(std::format("exit status 0x{:x}", code));
    return string("exit status " + std::to_string(code));
}

std::pair<ptr<Process>, error> StartProcess(std::string_view name, std::span<const string> argv, const ProcAttr& attr) {
    // Without SysProcAttr, check that the directory exists, for a clearer
    // error.
    if (!attr.Sys && !attr.Dir.empty()) {
        if (auto [_, err] = Stat(attr.Dir); err) {
            if (auto* pe = dynamic_cast<const PathError*>(err.get())) {
                return {nullptr, detail::pathError("chdir", pe->Path.view(), pe->Err)};
            }
            return {nullptr, err};
        }
    }

    syscall::ProcAttr sysattr;
    sysattr.Dir = attr.Dir;
    // Go's execenv.Default: the environment of this process (with a
    // Token, Go takes the user's, through CreateEnvironmentBlock; go++
    // doesn't).
    sysattr.Env = attr.Env.isNil() ? Environ() : attr.Env;
    sysattr.Sys = attr.Sys ? &*attr.Sys : nullptr;
    sysattr.Files.reserve(attr.Files.size());
    for (const ptr<File>& f : attr.Files) sysattr.Files.push_back(f ? f->Fd() : syscall::InvalidHandle);

    auto [pid, h, err] = syscall::StartProcess(name, argv, &sysattr);
    if (err) return {nullptr, detail::pathError("fork/exec", name, err)};
    return {detail::processImpl::newHandleProcess(pid, h), nullptr};
}

std::pair<ptr<Process>, error> FindProcess(int pid) {
    constexpr uint32 da = syscall::STANDARD_RIGHTS_READ_ | syscall::PROCESS_QUERY_INFORMATION_ | syscall::SYNCHRONIZE_;
    auto [h, e] = syscall::OpenProcess(da, false, static_cast<uint32>(pid));
    if (e) return {nullptr, NewSyscallError("OpenProcess", e)};
    return {detail::processImpl::newHandleProcess(pid, h), nullptr};
}

}  // namespace gopp::os

#endif  // _WIN32
