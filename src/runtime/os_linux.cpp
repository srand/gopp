// The runtime's Linux threads, clocks and futexes, after Go's os_linux.go.
// The Windows counterparts are in os_windows.cpp, macOS' in os_darwin.cpp.
#include "runtime.hpp"
#include "stack.hpp"

#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <thread>

namespace gopp::runtime {

// A futex of its own rather than std::atomic::wait, whose libstdc++ spin
// loop calls sched_yield before sleeping: on the idle path of findRunnable
// that cost 7-9% of the cycles per request of a lightly loaded server.
// Spinning on pause instead before sleeping cost more than it saved: the
// M's thread only parks after findRunnable found nothing to do.
void note::sleep() noexcept {
    uint32_t v = 0;
    if (!key_.compare_exchange_strong(v, 2, std::memory_order_acquire)) return;  // already woken
    while (key_.load(std::memory_order_acquire) == 2)
        ::syscall(SYS_futex, reinterpret_cast<uint32_t*>(&key_), FUTEX_WAIT_PRIVATE, 2u, nullptr, nullptr, 0);
}

void note::wakeup() noexcept {
    if (key_.exchange(1, std::memory_order_release) == 2)
        ::syscall(SYS_futex, reinterpret_cast<uint32_t*>(&key_), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

int64_t nanotime() noexcept {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000000 + ts.tv_nsec;
}

void walltime(int64_t& sec, int32_t& nsec) noexcept {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    sec = ts.tv_sec;
    nsec = static_cast<int32_t>(ts.tv_nsec);
}

pid_t gettid() noexcept { return ::gettid(); }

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
    // The thread inherits its creator's signal mask: a program that blocks
    // signals in main would otherwise block preemption (Go's minit).
    sigset_t urg;
    sigemptyset(&urg);
    sigaddset(&urg, SIGURG);
    pthread_sigmask(SIG_UNBLOCK, &urg, nullptr);
}

int getproccount() noexcept {
    int n = static_cast<int>(std::max(1u, std::thread::hardware_concurrency()));
    cpu_set_t set;
    if (sched_getaffinity(0, sizeof(set), &set) == 0) n = std::max(1, CPU_COUNT(&set));
    return n;
}

std::size_t physPageSize() noexcept {
    static const std::size_t ps = static_cast<std::size_t>(sysconf(_SC_PAGESIZE));
    return ps;
}

void* sysStackAlloc(std::size_t size) noexcept {
    std::size_t guard = physPageSize();
    void* mem = mmap(nullptr, size + guard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK, -1, 0);
    if (mem == MAP_FAILED) fatal("out of memory allocating fiber stack");
    mprotect(mem, guard, PROT_NONE);
    return static_cast<char*>(mem) + guard;
}

void sysStackFree(void* lo, std::size_t size) noexcept {
    std::size_t guard = physPageSize();
    munmap(static_cast<char*>(lo) - guard, size + guard);
}

void sysStackRelease(void* lo, std::size_t size) noexcept { madvise(lo, size, MADV_DONTNEED); }

void osyield() noexcept { sched_yield(); }

void usleep(int64_t ns) noexcept { std::this_thread::sleep_for(std::chrono::nanoseconds(ns)); }

int signalThread(pid_t tid, int sig) noexcept {
    return static_cast<int>(::syscall(SYS_tgkill, ::getpid(), tid, sig));  // musl has no tgkill()
}

void preemptM(M* mp) noexcept { signalThread(mp->tid, SIGURG); }

}  // namespace gopp::runtime
