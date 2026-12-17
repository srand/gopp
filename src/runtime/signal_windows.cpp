// Exceptions on Windows, which stand for Linux's crash signals, after Go's
// runtime/signal_windows.go. Linux's signal handling is in signal.cpp.
//
// A vectored handler reports the fatal exceptions (access violations,
// divisions by zero, illegal instructions, stack overflows, ...) of the
// program's own code, as Go's exceptionhandler does for Go code: it runs
// before any frame's handler, which fibers need, since a dispatch that
// walks a fiber's stack ends at its first frame without reaching the
// thread's top-level filter. Exceptions in other modules go on to their
// own handlers, and those unhandled at the top of a thread reach the
// unhandled-exception filter, which reports them too. Uncaught C++
// exceptions there are reported as panics, from where they were thrown.
//
// os/signal's Windows side, after Go's ctrlHandler (os_windows.go) and
// sigqueue.go: a console control handler, installed at startup, turns
// CTRL_C_EVENT and CTRL_BREAK_EVENT into SIGINT and CTRL_CLOSE_EVENT,
// CTRL_LOGOFF_EVENT and CTRL_SHUTDOWN_EVENT into SIGTERM. If Notify asked
// for the signal, the handler queues it (sigsend) and returns TRUE; for
// SIGTERM it then blocks its thread for good, as Go's does, since Windows
// ends the process when the handler returns: the program has until it
// exits, or Windows' own timeout, to clean up. Otherwise the handler
// returns FALSE, and the next handler (Windows' default: ExitProcess)
// runs. As in Go, Ignore only stops the notification: a console event
// nobody is notified of still ends the process. The queued signals wake
// os/signal's loop fiber through a completion packet for a pollDesc of
// the poller (pollReady), which a foreign thread may post.
#if defined(_WIN32)

#include "netpoll.hpp"
#include "runtime.hpp"
#include "windows.hpp"

#include <atomic>

#include <exception>
#include <mutex>

namespace gopp::runtime {

namespace {

std::once_flag initOnce;

// The program's image: [base, base + size).
uintptr_t imageBase = 0;
uintptr_t imageSize = 0;

bool isFatal(DWORD code) noexcept {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_FLT_DENORMAL_OPERAND:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_INEXACT_RESULT:
    case EXCEPTION_FLT_OVERFLOW:
    case EXCEPTION_FLT_UNDERFLOW:
    case EXCEPTION_FLT_INVALID_OPERATION:
    case EXCEPTION_FLT_STACK_CHECK:
    case EXCEPTION_DATATYPE_MISALIGNMENT:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_STACK_OVERFLOW:
        return true;
    default:
        return false;
    }
}

LONG WINAPI exceptionHandler(EXCEPTION_POINTERS* ep) {
    auto pc = static_cast<uintptr_t>(ep->ContextRecord->Rip);
    if (!isFatal(ep->ExceptionRecord->ExceptionCode) || pc - imageBase >= imageSize) return EXCEPTION_CONTINUE_SEARCH;
    crashException(ep);
}

LPTOP_LEVEL_EXCEPTION_FILTER previousFilter = nullptr;

// os/signal's state (Go's sig of sigqueue.go). The signal numbers are
// Go's invented ones (syscall::SIGINT_ is 2, SIGTERM_ 15); os/signal
// knows up to 65 of them, as on Linux.
constexpr uint32_t nsig = 65;
constexpr int nwords = (nsig + 31) / 32;
constexpr uint32_t sigint = 2;
constexpr uint32_t sigterm = 15;

struct sigState {
    std::atomic<uint32_t> wanted[nwords];   // signals Notify asked for
    std::atomic<uint32_t> ignored[nwords];  // signals Ignore ignored
    std::atomic<uint32_t> mask[nwords];     // signals queued for signalRecv
    std::atomic<int32_t> delivering{0};     // handlers in sigsend
    std::atomic<bool> receiving{false};     // signalRecv waits with nothing queued
    std::atomic<bool> posted{false};        // a wake-up packet is on its way
    std::atomic<pollDesc*> pd{nullptr};     // signalRecv's, made by the first signalEnable
    uint32_t recv[nwords] = {};             // signalRecv's local copy of mask
    lockT lock;                             // serializes enable, disable and ignore
};

constinit sigState sig;

bool test(const std::atomic<uint32_t>* words, uint32_t s) noexcept {
    return (words[s / 32].load(std::memory_order_acquire) >> (s % 32)) & 1;
}

void set(std::atomic<uint32_t>* words, uint32_t s, bool on) noexcept {
    if (on) words[s / 32].fetch_or(uint32_t(1) << (s % 32), std::memory_order_acq_rel);
    else words[s / 32].fetch_and(~(uint32_t(1) << (s % 32)), std::memory_order_acq_rel);
}

// Go's sigsend: queues s for signalRecv if Notify wants it.
bool sigsend(uint32_t s) noexcept {
    if (s >= nsig) return false;
    sig.delivering.fetch_add(1, std::memory_order_seq_cst);
    if (!test(sig.wanted, s)) {
        sig.delivering.fetch_sub(1, std::memory_order_seq_cst);
        return false;
    }
    set(sig.mask, s, true);
    // One packet at a time: signalRecv reads the mask after it clears
    // posted, so a signal queued meanwhile isn't missed.
    if (!sig.posted.exchange(true, std::memory_order_seq_cst)) pollReady(sig.pd.load(std::memory_order_acquire));
    sig.delivering.fetch_sub(1, std::memory_order_seq_cst);
    return true;
}

// Go's ctrlHandler, which runs on a thread Windows makes for the event.
BOOL WINAPI ctrlHandler(DWORD type) {
    uint32_t s;
    switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT: s = sigint; break;
    case CTRL_CLOSE_EVENT:
    case CTRL_LOGOFF_EVENT:
    case CTRL_SHUTDOWN_EVENT: s = sigterm; break;
    default: return FALSE;
    }
    if (!sigsend(s)) return FALSE;
    if (s == sigterm) {
        // Windows ends the process once this returns: give the program
        // the time to handle the signal and exit, as Go's block() does.
        for (;;) ::Sleep(INFINITE);
    }
    return TRUE;
}

LONG WINAPI unhandledFilter(EXCEPTION_POINTERS* ep) {
    const EXCEPTION_RECORD* r = ep->ExceptionRecord;
    constexpr DWORD statusGccThrow = 0x20474343;  // libgcc's C++ throw
    if (r->ExceptionCode == statusGccThrow && r->NumberParameters >= 1)
        crashCxxException(reinterpret_cast<void*>(r->ExceptionInformation[0]));
    if (isFatal(r->ExceptionCode)) crashException(ep);
    return previousFilter ? previousFilter(ep) : EXCEPTION_CONTINUE_SEARCH;
}

}  // namespace

void initsig() noexcept {
    std::call_once(initOnce, [] {
        HMODULE self = ::GetModuleHandleW(nullptr);
        imageBase = reinterpret_cast<uintptr_t>(self);
        auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(imageBase);
        imageSize = reinterpret_cast<const IMAGE_NT_HEADERS64*>(imageBase + dos->e_lfanew)->OptionalHeader.SizeOfImage;
        ::AddVectoredExceptionHandler(1, exceptionHandler);
        previousFilter = ::SetUnhandledExceptionFilter(unhandledFilter);
        // No message boxes for errors: a crash prints and exits, as Go's
        // programs do (SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX).
        ::SetErrorMode(::GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
        // The console's control events, for os/signal.
        ::SetConsoleCtrlHandler(ctrlHandler, TRUE);
        // An exception that escapes a thread is reported as a panic.
        std::set_terminate(terminateHandler);
        ensureSigaltstack();
    });
}

// Writes to a closed pipe fail with ERROR_BROKEN_PIPE or ERROR_NO_DATA,
// reported as EPIPE; Windows has no SIGPIPE to die of.
void sigpipe() noexcept {}

void signalEnable(uint32_t s) noexcept {
    initsig();
    if (s >= nsig) return;
    sig.lock.lock();
    if (!sig.pd.load(std::memory_order_relaxed)) sig.pd.store(pollOpenEvent(), std::memory_order_release);
    set(sig.wanted, s, true);
    set(sig.ignored, s, false);
    sig.lock.unlock();
}

void signalDisable(uint32_t s) noexcept {
    if (s >= nsig) return;
    sig.lock.lock();
    set(sig.wanted, s, false);
    sig.lock.unlock();
}

void signalIgnore(uint32_t s) noexcept {
    if (s >= nsig) return;
    sig.lock.lock();
    set(sig.wanted, s, false);
    set(sig.ignored, s, true);
    sig.lock.unlock();
}

bool QueueSignal(uint32 s) noexcept {
    initsig();
    return sigsend(s);
}

bool signalIgnored(uint32_t s) noexcept { return s < nsig && test(sig.ignored, s); }

uint32_t signalRecv() noexcept {
    pollDesc* pd = sig.pd.load(std::memory_order_acquire);
    for (;;) {
        // Serve the signals of the local copy.
        for (uint32_t i = 0; i < nsig; i++) {
            if (sig.recv[i / 32] & (uint32_t(1) << (i % 32))) {
                sig.recv[i / 32] &= ~(uint32_t(1) << (i % 32));
                return i;
            }
        }
        // Take the queued signals; a packet posted after posted is
        // cleared wakes the wait below.
        pollReset(pd, 'r');
        sig.receiving.store(false, std::memory_order_seq_cst);
        sig.posted.store(false, std::memory_order_seq_cst);
        bool any = false;
        for (int i = 0; i < nwords; i++) {
            sig.recv[i] = sig.mask[i].exchange(0, std::memory_order_seq_cst);
            any |= sig.recv[i] != 0;
        }
        if (any) continue;
        sig.receiving.store(true, std::memory_order_seq_cst);
        pollWait(pd, 'r');
    }
}

void signalWaitUntilIdle() noexcept {
    for (;;) {
        bool idle = sig.delivering.load(std::memory_order_seq_cst) == 0;
        for (int i = 0; idle && i < nwords; i++) idle = sig.mask[i].load(std::memory_order_seq_cst) == 0;
        if (idle && sig.receiving.load(std::memory_order_seq_cst)) return;
        Gosched();
    }
}

}  // namespace gopp::runtime

#endif  // _WIN32
