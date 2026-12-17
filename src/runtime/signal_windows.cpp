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
// os/signal's Windows side (the console control handler) is a later
// milestone; see docs/windows-port.md.
#if defined(_WIN32)

#include "runtime.hpp"
#include "windows.hpp"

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
        // An exception that escapes a thread is reported as a panic.
        std::set_terminate(terminateHandler);
        ensureSigaltstack();
    });
}

// Writes to a closed pipe fail with ERROR_BROKEN_PIPE or ERROR_NO_DATA,
// reported as EPIPE; Windows has no SIGPIPE to die of.
void sigpipe() noexcept {}

}  // namespace gopp::runtime

#endif  // _WIN32
