// The runtime on macOS (docs/macos-port.md): the kqueue poller, stacks,
// preemption, signals and crash reports, on the runtime's own interfaces.
// tests/runtime_test.cpp, which needs net, takes over once that is ported.
#if defined(__APPLE__)

#include <gopp/chan.hpp>
#include <gopp/os/signal.hpp>
#include <gopp/runtime.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include "runtime/netpoll.hpp"
#include "runtime/runtime.hpp"
#include "runtime/stack.hpp"

#include <gtest/gtest.h>

#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cfenv>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace gopp;
using namespace std::chrono_literals;
using testing::ExitedWithCode;

namespace {

// Computes for d without a call the scheduler sees.
void spinFor(std::chrono::nanoseconds d) {
    auto end = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < end) {
    }
}

// A non-blocking pipe on the poller.
struct polledPipe {
    int r = -1, w = -1;
    runtime::pollDesc* rpd = nullptr;
    runtime::pollDesc* wpd = nullptr;

    polledPipe() {
        int p[2];
        if (::pipe(p) != 0) std::abort();
        r = p[0];
        w = p[1];
        int err = 0;
        for (int fd : p) ::fcntl(fd, F_SETFL, O_NONBLOCK);
        rpd = runtime::pollOpen(r, &err);
        EXPECT_EQ(err, 0);
        wpd = runtime::pollOpen(w, &err);
        EXPECT_EQ(err, 0);
    }
    ~polledPipe() {
        closeEnd(r, rpd);
        closeEnd(w, wpd);
    }
    static void closeEnd(int& fd, runtime::pollDesc*& pd) {
        if (fd < 0) return;
        runtime::pollUnblock(pd);
        runtime::pollClose(pd);
        ::close(fd);
        fd = -1;
        pd = nullptr;
    }
    // read(2), parking until there is something: its result, or minus the
    // poll error.
    long read(char* buf, std::size_t n) {
        if (int e = runtime::pollReset(rpd, 'r')) return -e;
        for (;;) {
            ssize_t k = ::read(r, buf, n);
            if (k >= 0) return k;
            if (errno == EINTR) continue;
            if (errno != EAGAIN) return -100;
            if (int e = runtime::pollWait(rpd, 'r')) return -e;
        }
    }
    // write(2) of all of n bytes; 0, minus the poll error, or the errno.
    long write(const char* buf, std::size_t n) {
        if (int e = runtime::pollReset(wpd, 'w')) return -e;
        while (n > 0) {
            ssize_t k = ::write(w, buf, n);
            if (k >= 0) {
                buf += k;
                n -= static_cast<std::size_t>(k);
                continue;
            }
            if (errno == EINTR) continue;
            if (errno != EAGAIN) return errno;
            if (int e = runtime::pollWait(wpd, 'w')) return -e;
        }
        return 0;
    }
};

}  // namespace

// ---------------------------------------------------------------------------
// The poller

TEST(RuntimeDarwin, PollerWakesReaderAndWriter) {
    polledPipe p;
    constexpr std::size_t total = 8 << 20;  // many times what a pipe holds
    std::string data(total, '\0');
    for (std::size_t i = 0; i < total; i++) data[i] = static_cast<char>(i * 7 + i / 4096);
    std::string got;
    long wrote = -1;
    sync::WaitGroup wg;
    wg.Go([&] {
        char buf[10000];
        for (;;) {
            long n = p.read(buf, sizeof buf);
            ASSERT_GE(n, 0);
            if (n == 0) return;
            got.append(buf, static_cast<std::size_t>(n));
        }
    });
    wg.Go([&] {
        wrote = p.write(data.data(), data.size());
        polledPipe::closeEnd(p.w, p.wpd);  // the reader's end of file
    });
    wg.Wait();
    EXPECT_EQ(wrote, 0);
    EXPECT_TRUE(got == data);
}

// Fibers parked on many descriptors wait on no thread.
TEST(RuntimeDarwin, PollerManyPipes) {
    constexpr int n = 100;
    std::vector<std::unique_ptr<polledPipe>> pipes;
    for (int i = 0; i < n; i++) pipes.push_back(std::make_unique<polledPipe>());
    std::atomic<int> ok{0};
    sync::WaitGroup wg;
    for (int i = 0; i < n; i++) {
        wg.Go([&, i] {  // each passes a byte on to the next, 20 times around
            char c = 0;
            for (int k = 0; k < 20; k++) {
                if (pipes[static_cast<std::size_t>(i)]->read(&c, 1) != 1) return;
                if (i + 1 < n || k + 1 < 20) pipes[static_cast<std::size_t>((i + 1) % n)]->write(&c, 1);
            }
            ok.fetch_add(1);
        });
    }
    char c = 'x';
    pipes[0]->write(&c, 1);
    wg.Wait();
    EXPECT_EQ(ok.load(), n);
}

TEST(RuntimeDarwin, PollerDeadlineAndClose) {
    polledPipe p;
    auto res = make_chan<long>(1);
    char c;
    runtime::pollSetDeadline(p.rpd, runtime::nanotime() + 30'000'000, 'r');
    auto start = time::Now();
    go([&, res] { res.send(p.read(&c, 1)); });
    EXPECT_EQ(res.recv(), -runtime::pollErrTimeout);
    EXPECT_GE(time::Since(start), 25 * time::Millisecond);
    runtime::pollSetDeadline(p.rpd, 0, 'r');

    go([&, res] { res.send(p.read(&c, 1)); });
    time::Sleep(20 * time::Millisecond);
    runtime::pollUnblock(p.rpd);
    EXPECT_EQ(res.recv(), -runtime::pollErrClosing);
    runtime::pollClose(p.rpd);
    ::close(p.r);
    p.r = -1;
}

// The read end closes while a writer waits for room: the writer must hear
// of it (Go's EV_EOF case), and SIGPIPE doesn't end the program.
TEST(RuntimeDarwin, PollerWriterSeesReaderClose) {
    polledPipe p;
    auto res = make_chan<long>(1);
    go([&, res] {
        std::string big(4 << 20, 'x');
        res.send(p.write(big.data(), big.size()));
    });
    time::Sleep(30 * time::Millisecond);
    polledPipe::closeEnd(p.r, p.rpd);
    EXPECT_EQ(res.recv(), EPIPE);
}

// A thread the runtime didn't start waits for the poller too.
TEST(RuntimeDarwin, PollerWakesForeignThread) {
    polledPipe p;
    long n = 0;
    char c = 0;
    std::thread t([&] { n = p.read(&c, 1); });
    std::this_thread::sleep_for(20ms);
    ASSERT_EQ(::write(p.w, "y", 1), 1);
    t.join();
    EXPECT_EQ(n, 1);
    EXPECT_EQ(c, 'y');
}

TEST(RuntimeDarwin, PollOpenRefusesABadDescriptor) {
    int err = 0;
    EXPECT_EQ(runtime::pollOpen(9999, &err), nullptr);
    EXPECT_EQ(err, EBADF);
}

// ---------------------------------------------------------------------------
// Fibers, stacks and threads

TEST(RuntimeDarwin, StacksOfManyFibersGoBackToTheSystem) {
    constexpr int n = 5000;
    const int64 before = runtime::NumGoroutine();
    for (int round = 0; round < 2; round++) {
        auto hold = make_chan<int>();
        sync::WaitGroup started, wg;
        started.Add(n);
        for (int i = 0; i < n; i++) {
            wg.Go([&] {
                started.Done();
                hold.recv();
            });
        }
        started.Wait();
        hold.close();
        wg.Wait();
    }
    for (int k = 0; k < 500 && runtime::NumGoroutine() > before; k++) time::Sleep(time::Millisecond * 10);
    EXPECT_LE(runtime::stacksKept(), 1024u);
}

namespace {

[[gnu::noinline]] int touchStack(std::size_t bytes) {
    volatile char* p = static_cast<volatile char*>(__builtin_alloca(bytes));
    int sum = 0;
    for (std::size_t k = 0; k < bytes; k += 512) p[k] = static_cast<char>(k / 512 % 100 + 1);
    for (std::size_t k = 0; k < bytes; k += 512) sum += p[k];
    return sum;
}

[[gnu::noinline]] int residentBelow(void* at, std::size_t bytes) {
    const std::size_t ps = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    const uintptr_t hi = reinterpret_cast<uintptr_t>(at) & ~(ps - 1);
    std::vector<char> vec(bytes / ps);
    if (::mincore(reinterpret_cast<void*>(hi - bytes), bytes, vec.data()) != 0) return -1;
    int n = 0;
    for (char v : vec) n += v & 1;
    return n;
}

}  // namespace

TEST(RuntimeDarwin, ShrinkStackGivesBackTheMemoryBelowTheFiber) {
    constexpr std::size_t deep = 128 * 1024;  // 8 pages of 16 KiB
    int before = 0, after = 0, first = 0, second = 0;
    sync::WaitGroup wg;
    wg.Go([&] {
        char here = 0;
        first = touchStack(deep);
        before = residentBelow(&here, deep);
        runtime::ShrinkStack();
        after = residentBelow(&here, deep);
        second = touchStack(deep);
    });
    wg.Wait();
    EXPECT_GE(before, 7);
    EXPECT_GE(after, 0);
    EXPECT_LE(after, 2);
    EXPECT_EQ(second, first);
}

// The callee-saved registers, the floating-point ones among them, survive
// switches between fibers and threads.
TEST(RuntimeDarwin, SwitchKeepsRegisters) {
    std::atomic<int> wrong{0};
    sync::WaitGroup wg;
    for (int i = 0; i < 32; i++) {
        wg.Go([&wrong, i] {
            double a = i + 0.5, b = i * 3.25, c = i - 7.125, d = i * i;
            uint64 x = uint64(i) * 0x9e3779b97f4a7c15ull, y = ~x;
            for (int k = 0; k < 20000; k++) {
                runtime::Gosched();
                a += 1;
                b += 1;
                x += 3;
                y ^= x;
                y ^= x;
            }
            if (a != i + 20000.5 || b != i * 3.25 + 20000 || c != i - 7.125 || d != i * i ||
                x != uint64(i) * 0x9e3779b97f4a7c15ull + 60000 || y != ~(uint64(i) * 0x9e3779b97f4a7c15ull))
                wrong.fetch_add(1);
        });
    }
    wg.Wait();
    EXPECT_EQ(wrong.load(), 0);
}

// Exceptions are thrown and caught on fibers, with switches between.
TEST(RuntimeDarwin, ExceptionsOnFibers) {
    std::atomic<int> caught{0};
    sync::WaitGroup wg;
    for (int i = 0; i < 200; i++) {
        wg.Go([&, i] {
            for (int k = 0; k < 20; k++) {
                try {
                    std::string s = "error " + std::to_string(i);
                    runtime::Gosched();
                    throw std::runtime_error(s);
                } catch (const std::exception& e) {
                    if (e.what() == "error " + std::to_string(i)) caught.fetch_add(1);
                }
                runtime::Gosched();
            }
        });
    }
    wg.Wait();
    EXPECT_EQ(caught.load(), 200 * 20);
}

// A thread parks on its futex, 100000 times, and is woken each time.
TEST(RuntimeDarwin, ForeignThreadParksAndWakes) {
    constexpr int rounds = 100000;
    std::atomic<uint32_t> ping{0}, pong{0};
    std::thread t([&] {
        for (int i = 0; i < rounds; i++) {
            runtime::semacquire(&ping);
            runtime::semrelease(&pong);
        }
    });
    for (int i = 0; i < rounds; i++) {
        runtime::semrelease(&ping);
        runtime::semacquire(&pong);
    }
    t.join();
}

TEST(RuntimeDarwin, PreemptSpinnersDontStarveSleeper) {
    sync::WaitGroup wg;
    for (int i = 0; i < runtime::GOMAXPROCS(); i++) wg.Go([] { spinFor(500ms); });
    auto start = time::Now();
    auto took = make_chan<time::Duration>(1);
    go([took, start] {
        time::Sleep(10 * time::Millisecond);
        took.send(time::Since(start));
    });
    EXPECT_LT(took.recv(), 300 * time::Millisecond);
    wg.Wait();
}

TEST(RuntimeDarwin, BlockingAndLongSyscallsHandOffProcessors) {
    for (bool blocking : {true, false}) {
        int procs = runtime::GOMAXPROCS();
        sync::WaitGroup wg;
        std::atomic<int> entered{0};
        for (int i = 0; i < procs; i++) {
            wg.Go([&] {
                if (blocking) {
                    runtime::blockingCall s;
                    entered.fetch_add(1);
                    std::this_thread::sleep_for(400ms);
                } else {
                    runtime::inSyscall s;
                    entered.fetch_add(1);
                    std::this_thread::sleep_for(400ms);
                }
            });
        }
        while (entered.load() < procs) std::this_thread::sleep_for(1ms);
        auto start = time::Now();
        auto ran = make_chan<time::Duration>(1);
        go([ran, start] { ran.send(time::Since(start)); });
        EXPECT_LT(ran.recv(), 200 * time::Millisecond) << blocking;
        wg.Wait();
    }
}

namespace {

[[gnu::noinline]] int errnoNow() {
    asm volatile("" ::: "memory");
    return errno;
}
[[gnu::noinline]] void setErrnoNow(int e) {
    asm volatile("" ::: "memory");
    errno = e;
}

}  // namespace

TEST(RuntimeDarwin, GoyieldKeepsErrno) {
    std::atomic<int> wrong{0};
    sync::WaitGroup wg;
    for (int i = 0; i < 16; i++) {
        wg.Go([&wrong, i] {
            sync::WaitGroup started;
            for (int r = 0; r < 20000; r++) {
                if (r % 16 == 0) started.Go([] {});
                setErrnoNow(1000 + i);
                runtime::goyield();
                if (errnoNow() != 1000 + i) wrong.fetch_add(1);
            }
            started.Wait();
        });
    }
    wg.Wait();
    EXPECT_EQ(wrong.load(), 0);
}

// ---------------------------------------------------------------------------
// Signals and errors

// Through os/signal: the runtime's signalRecv has one receiver, which is
// os/signal's fiber once anything has called Notify.
TEST(RuntimeDarwin, SignalsReachTheReceiver) {
    auto got = make_chan<os::Signal>(4);
    os::signal::Notify(got, syscall::SIGUSR1_);
    for (int i = 0; i < 3; i++) {
        ASSERT_EQ(::kill(::getpid(), SIGUSR1), 0);
        EXPECT_TRUE(got.recv() == syscall::SIGUSR1_);
    }
    os::signal::Stop(got);
}

TEST(RuntimeDarwin, ErrnoAndSignalTexts) {
    EXPECT_EQ(syscall::errnoError(EAGAIN).Error(), "resource temporarily unavailable");
    EXPECT_EQ(syscall::errnoError(ETIMEDOUT).Error(), "operation timed out");
    EXPECT_EQ(syscall::errnoError(4321).Error(), "errno 4321");
    EXPECT_TRUE(syscall::errnoError(EINVAL) == syscall::EINVAL_);
    EXPECT_EQ(syscall::SIGUSR1_.String(), "user defined signal 1");
    EXPECT_EQ(syscall::SIGCHLD_.String(), "child exited");
    EXPECT_EQ(syscall::Signal(99).String(), "signal 99");
}

// ---------------------------------------------------------------------------
// Crash reports. Death tests, which run in a program of their own.

namespace {

#define HERE "\n\t[^\n]*tests/runtime_darwin_test\\.cpp:[0-9]+( \\+0x[0-9a-f]+)?\n"

[[gnu::noinline]] void panicInFiber() {
    gopp::panic("boom");
    asm volatile("");
}

[[gnu::noinline]] void throwError() { throw std::runtime_error("boom"); }

struct exitIfDestroyed {
    ~exitIfDestroyed() { ::_exit(3); }
};

[[gnu::noinline]] void throwUnderDestructor() {
    exitIfDestroyed e;
    throwError();
}

[[gnu::noinline]] void nilDeref() {
    int* volatile p = nullptr;
    *p = 1;
}

[[gnu::noinline]] int recurse(int n) {
    volatile char buf[256];
    buf[0] = static_cast<char>(n);
    if (n == -1) return 0;
    return recurse(n + 1) + buf[0];
}

[[gnu::noinline]] void recvForever(chan<int> c) {
    c.recv();
    asm volatile("");
}

[[gnu::noinline]] void spinForever() {
    for (;;) asm volatile("" ::: "memory");
}

[[gnu::noinline]] void sleepInThread() {
    for (;;) std::this_thread::sleep_for(10s);
}

[[gnu::noinline]] void killSelf() {
    ::pthread_kill(::pthread_self(), SIGQUIT);
    asm volatile("");
}

void inFiber(void (*f)()) {
    go([f] { f(); });
    sleepInThread();
}

class RuntimeDarwinDeathTest : public testing::Test {
protected:
    RuntimeDarwinDeathTest() { GTEST_FLAG_SET(death_test_style, "threadsafe"); }
};

}  // namespace

TEST_F(RuntimeDarwinDeathTest, Panic) {
    EXPECT_EXIT(inFiber(panicInFiber), ExitedWithCode(2),
                "panic: boom\n\nfiber [0-9]+ \\[running\\]:\n(.*\n)*.*panicInFiber\\(\\)" HERE);
}

// Reported from the throw, before any destructor runs.
TEST_F(RuntimeDarwinDeathTest, UncaughtExceptionInFiber) {
    EXPECT_EXIT(inFiber(throwUnderDestructor), ExitedWithCode(2),
                "panic: std::runtime_error: boom\n\nfiber [0-9]+ \\[running\\]:\n"
                ".*throwError\\(\\)" HERE ".*throwUnderDestructor\\(\\)" HERE);
}

TEST_F(RuntimeDarwinDeathTest, UncaughtExceptionInThread) {
    EXPECT_EXIT(
        {
            std::thread t([] { throwError(); });
            t.join();
        },
        ExitedWithCode(2), "panic: std::runtime_error: boom\n\nthread [0-9]+ \\[running\\]:\n.*throwError\\(\\)" HERE);
}

TEST_F(RuntimeDarwinDeathTest, NilDereference) {
    EXPECT_EXIT(inFiber(nilDeref), ExitedWithCode(2),
                "panic: runtime error: invalid memory address or nil pointer dereference\n"
                "\\[signal SIG(SEGV|BUS): [^\n]*addr=0x0 pc=0x[0-9a-f]+\\]\n\nfiber [0-9]+ \\[running\\]:\n"
                ".*nilDeref\\(\\)" HERE);
}

TEST_F(RuntimeDarwinDeathTest, StackOverflow) {
    EXPECT_EXIT(inFiber([] { recurse(1); }), ExitedWithCode(2),
                "runtime: fiber stack exceeds [0-9]+-byte limit\n(.*\n)*fatal error: stack overflow\n(.*\n)*"
                ".*recurse\\(\\.\\.\\.\\)" HERE);
}

// A thread that a signal finds in a system call: the call's stub has no
// frame, and its caller is listed all the same.
TEST_F(RuntimeDarwinDeathTest, SignalInSystemCall) {
    EXPECT_EXIT(killSelf(), ExitedWithCode(2),
                "SIGQUIT: quit\n(.*\n)*thread [0-9]+ \\(main\\) \\[running\\]:\n(.*\n)*.*killSelf\\(\\)" HERE);
}

// SIGQUIT lists every fiber: one that is parked, one that runs on another
// thread, and the main thread.
TEST_F(RuntimeDarwinDeathTest, AllFibers) {
    auto crash = [] {
        auto c = make_chan<int>();
        go([c] { recvForever(c); });
        go(spinForever);
        std::thread([] {
            std::this_thread::sleep_for(100ms);
            ::kill(::getpid(), SIGQUIT);
        }).detach();
        sleepInThread();
    };
    EXPECT_EXIT(crash(), ExitedWithCode(2), "SIGQUIT: quit\nPC=0x[0-9a-f]+");
    EXPECT_EXIT(crash(), ExitedWithCode(2), "fiber [0-9]+ \\[chan receive\\]:\n.*recvForever\\(\\.\\.\\.\\)" HERE);
    EXPECT_EXIT(crash(), ExitedWithCode(2), "fiber [0-9]+ \\[running\\]:\n.*spinForever\\(\\)" HERE);
    EXPECT_EXIT(crash(), ExitedWithCode(2), "thread [0-9]+ \\(main\\) \\[running\\]:\n(.*\n)*.*sleepInThread\\(\\)" HERE);
}

#endif  // __APPLE__
