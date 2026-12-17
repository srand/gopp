// The runtime's Windows threads, clocks and futexes, after Go's
// os_windows.go. The Linux counterparts are in os_linux.cpp.
#if defined(_WIN32)

#include "runtime.hpp"
#include "stack.hpp"
#include "windows.hpp"

#include <algorithm>
#include <bit>

namespace gopp::runtime {

// ---------------------------------------------------------------------------
// Futexes: WaitOnAddress, the Windows futex (Windows 8 and later).

void futexsleep(std::atomic<uint32_t>* addr, uint32_t val) noexcept {
    ::WaitOnAddress(reinterpret_cast<volatile void*>(addr), &val, sizeof(val), INFINITE);
}

void futexwakeup(std::atomic<uint32_t>* addr) noexcept { ::WakeByAddressSingle(reinterpret_cast<void*>(addr)); }

void note::sleep() noexcept {
    uint32_t v = 0;
    if (!key_.compare_exchange_strong(v, 2, std::memory_order_acquire)) return;  // already woken
    while (key_.load(std::memory_order_acquire) == 2) futexsleep(&key_, 2);
}

void note::wakeup() noexcept {
    if (key_.exchange(1, std::memory_order_release) == 2) futexwakeup(&key_);
}

// ---------------------------------------------------------------------------
// Clocks

namespace {

int64_t qpcFrequency() noexcept {
    static const int64_t f = [] {
        LARGE_INTEGER li;
        ::QueryPerformanceFrequency(&li);
        return static_cast<int64_t>(li.QuadPart);
    }();
    return f;
}

}  // namespace

// QueryPerformanceCounter, whose resolution is under a microsecond. Go
// reads the interrupt time of KUSER_SHARED_DATA instead, which advances
// once per timer tick.
int64_t nanotime() noexcept {
    LARGE_INTEGER li;
    ::QueryPerformanceCounter(&li);
    int64_t c = li.QuadPart, f = qpcFrequency();
    return c / f * 1'000'000'000 + c % f * 1'000'000'000 / f;
}

void walltime(int64_t& sec, int32_t& nsec) noexcept {
    // 100 ns intervals since 1601-01-01.
    FILETIME ft;
    ::GetSystemTimePreciseAsFileTime(&ft);
    uint64_t t = uint64_t{ft.dwHighDateTime} << 32 | ft.dwLowDateTime;
    constexpr uint64_t epochDelta = 116444736000000000ULL;  // 1601 to 1970
    t -= epochDelta;
    sec = static_cast<int64_t>(t / 10'000'000);
    nsec = static_cast<int32_t>(t % 10'000'000 * 100);
}

// ---------------------------------------------------------------------------
// Threads

pid_t gettid() noexcept { return static_cast<pid_t>(::GetCurrentThreadId()); }

namespace {

struct threadStart {
    void* (*fn)(void*);
    void* arg;
};

DWORD WINAPI threadEntry(LPVOID p) {
    threadStart s = *static_cast<threadStart*>(p);
    delete static_cast<threadStart*>(p);
    s.fn(s.arg);
    return 0;
}

}  // namespace

void newosproc(void* (*fn)(void*), void* arg, std::size_t size, const char* failure) noexcept {
    auto* s = new threadStart{fn, arg};
    HANDLE h = ::CreateThread(nullptr, size, threadEntry, s, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!h) {
        delete s;
        fatal(failure);
    }
    ::CloseHandle(h);
}

void minit(M* m) noexcept {
    // A handle of its own to the thread, for preemptM (Go's minit).
    HANDLE h = nullptr;
    if (!::DuplicateHandle(::GetCurrentProcess(), ::GetCurrentThread(), ::GetCurrentProcess(), &h, 0, FALSE,
                           DUPLICATE_SAME_ACCESS))
        fatal("minit: DuplicateHandle failed");
    __atomic_store_n(&m->thread, h, __ATOMIC_RELEASE);
}

int getproccount() noexcept {
    DWORD_PTR proc = 0, sys = 0;
    if (::GetProcessAffinityMask(::GetCurrentProcess(), &proc, &sys) && proc != 0)
        return std::popcount(static_cast<uint64_t>(proc));
    SYSTEM_INFO si;
    ::GetSystemInfo(&si);
    return std::max<int>(1, static_cast<int>(si.dwNumberOfProcessors));
}

void osyield() noexcept { ::SwitchToThread(); }

// A high-resolution waitable timer per thread (Windows 10 1803 and later),
// as Go's usleep has, where Sleep would round up to the timer tick.
void usleep(int64_t ns) noexcept {
    thread_local HANDLE timer = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                         TIMER_ALL_ACCESS);
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -std::max<int64_t>(1, ns / 100);  // relative, in 100 ns units
        if (::SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            ::WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    ::Sleep(static_cast<DWORD>(std::max<int64_t>(1, ns / 1'000'000)));
}

namespace {

// Serializes suspensions: SuspendThread is asynchronous, and two threads
// suspending each other would deadlock (Go's suspendLock).
lockT suspendLock;

}  // namespace

// Windows has no signals: mp's thread is suspended, and its preemption
// handler runs here on its behalf, as Go's preemptM runs its injection.
void preemptM(M* mp) noexcept {
    HANDLE th = __atomic_load_n(&mp->thread, __ATOMIC_ACQUIRE);
    if (!th) return;
    suspendLock.lock();
    if (::SuspendThread(th) == static_cast<DWORD>(-1)) {
        suspendLock.unlock();
        return;
    }
    // GetThreadContext returns once the thread is suspended for real.
    alignas(16) CONTEXT c{};
    c.ContextFlags = CONTEXT_CONTROL;
    ::GetThreadContext(th, &c);
    preemptHandoff(mp);
    ::ResumeThread(th);
    suspendLock.unlock();
}

// ---------------------------------------------------------------------------
// Stacks

std::size_t physPageSize() noexcept {
    static const std::size_t ps = [] {
        SYSTEM_INFO si;
        ::GetSystemInfo(&si);
        return static_cast<std::size_t>(si.dwPageSize);
    }();
    return ps;
}

namespace {

// Below a fiber's stack: reserved address space into which the kernel
// grows the stack past its guard page, as it does a thread's, until it
// raises STATUS_STACK_OVERFLOW, and which the overflow's handler runs on.
constexpr std::size_t stackHeadroom = 64 * 1024;

}  // namespace

// Reserves size bytes and the headroom, commits the stack and puts a
// guard page (PAGE_GUARD) at its bottom. The TIB's DeallocationStack is
// the reservation's start, its StackLimit the stack's bottom (context.cpp),
// so that the kernel treats the guard page as a thread stack's.
void* sysStackAlloc(std::size_t size) noexcept {
    std::size_t ps = physPageSize();
    auto* mem = static_cast<char*>(::VirtualAlloc(nullptr, stackHeadroom + size, MEM_RESERVE, PAGE_NOACCESS));
    if (!mem) fatal("out of memory allocating fiber stack");
    char* lo = mem + stackHeadroom;
    if (!::VirtualAlloc(lo, size, MEM_COMMIT, PAGE_READWRITE) ||
        !::VirtualAlloc(lo - ps, ps, MEM_COMMIT, PAGE_READWRITE | PAGE_GUARD))
        fatal("out of memory allocating fiber stack");
    return lo;
}

void* stackReservation(void* lo) noexcept { return static_cast<char*>(lo) - stackHeadroom; }

}  // namespace gopp::runtime

#endif  // _WIN32
