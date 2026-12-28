// The runtime's macOS threads, clocks and futexes, after Go's
// os_darwin.go. The Linux counterparts are in os_linux.cpp.
#if defined(__APPLE__)

#include "runtime.hpp"
#include "stack.hpp"

#include <mach/mach.h>
#include <os/os_sync_wait_on_address.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <thread>

// The system call under pthread_kill, which takes a thread's port.
extern "C" int __pthread_kill(mach_port_t thread, int sig);

namespace gopp::runtime {

// Go's Darwin port sleeps on a pthread mutex and condition of each M; go++
// keeps its futex design: os_sync_wait_on_address (macOS 14.4) is macOS'
// futex(2). Both keep errno, as a caller may be about to read it.

void futexsleep(std::atomic<uint32_t>* addr, uint32_t val) noexcept {
    int saved = errno;
    while (addr->load(std::memory_order_acquire) == val) {
        // Fails with EINTR, for a signal, or EFAULT, for a page being paged
        // in: look again.
        ::os_sync_wait_on_address(addr, val, sizeof(uint32_t), OS_SYNC_WAIT_ON_ADDRESS_NONE);
    }
    errno = saved;
}

void futexwakeup(std::atomic<uint32_t>* addr) noexcept {
    int saved = errno;
    // ENOENT: nobody waits.
    while (::os_sync_wake_by_address_any(addr, sizeof(uint32_t), OS_SYNC_WAKE_BY_ADDRESS_NONE) < 0 && errno == EINTR) {
    }
    errno = saved;
}

void note::sleep() noexcept {
    uint32_t v = 0;
    if (!key_.compare_exchange_strong(v, 2, std::memory_order_acquire)) return;  // already woken
    futexsleep(&key_, 2);
}

void note::wakeup() noexcept {
    if (key_.exchange(1, std::memory_order_release) == 2) futexwakeup(&key_);
}

// mach_absolute_time in nanoseconds, as Go's nanotime: it stands still
// while the machine sleeps.
int64_t nanotime() noexcept { return static_cast<int64_t>(::clock_gettime_nsec_np(CLOCK_UPTIME_RAW)); }

void walltime(int64_t& sec, int32_t& nsec) noexcept {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    sec = ts.tv_sec;
    nsec = static_cast<int32_t>(ts.tv_nsec);
}

// The thread's port, which is what __pthread_kill takes. (The number that
// pthread_threadid_np gives has 64 bits.)
pid_t gettid() noexcept { return static_cast<pid_t>(::pthread_mach_thread_np(::pthread_self())); }

int signalThread(pid_t tid, int sig) noexcept { return ::__pthread_kill(static_cast<mach_port_t>(tid), sig); }

void newosproc(void* (*fn)(void*), void* arg, std::size_t size, const char* failure) noexcept {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&attr, size);
    pthread_t tid;
    int err = pthread_create(&tid, &attr, fn, arg);
    pthread_attr_destroy(&attr);
    if (err != 0) fatal(failure);
}

void minit(M*) noexcept {
    // See os_linux.cpp's.
    sigset_t urg;
    sigemptyset(&urg);
    sigaddset(&urg, SIGURG);
    pthread_sigmask(SIG_UNBLOCK, &urg, nullptr);
}

// Go's getCPUCount: macOS has no affinity masks.
int getproccount() noexcept {
    int mib[2] = {CTL_HW, HW_NCPU};
    int n = 0;
    std::size_t len = sizeof n;
    if (::sysctl(mib, 2, &n, &len, nullptr, 0) < 0 || n < 1) return 1;
    return n;
}

std::size_t physPageSize() noexcept {
    static const std::size_t ps = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));  // 16 KiB on arm64
    return ps;
}

void* sysStackAlloc(std::size_t size) noexcept {
    std::size_t guard = physPageSize();
    void* mem = mmap(nullptr, size + guard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED) fatal("out of memory allocating fiber stack");
    mprotect(mem, guard, PROT_NONE);
    return static_cast<char*>(mem) + guard;
}

void sysStackFree(void* lo, std::size_t size) noexcept {
    std::size_t guard = physPageSize();
    munmap(static_cast<char*>(lo) - guard, size + guard);
}

// macOS' MADV_DONTNEED keeps the pages' contents and MADV_FREE takes them
// only when memory runs short: a new mapping in their place is what gives
// the memory back at once and reads as zeros.
void sysStackRelease(void* lo, std::size_t size) noexcept {
    if (mmap(lo, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED)
        fatal("out of memory releasing a fiber's stack");
}

void osyield() noexcept { sched_yield(); }

void usleep(int64_t ns) noexcept { std::this_thread::sleep_for(std::chrono::nanoseconds(ns)); }

void preemptM(M* mp) noexcept { signalThread(mp->tid, SIGURG); }

}  // namespace gopp::runtime

#endif  // __APPLE__
