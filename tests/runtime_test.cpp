#include <gopp/chan.hpp>
#include <gopp/errors.hpp>
#include <gopp/net.hpp>
#include <gopp/os.hpp>
#include <gopp/runtime.hpp>
#include <gopp/sync.hpp>
#include <gopp/syscall.hpp>
#include <gopp/time.hpp>

#include "runtime/runtime.hpp"
#include "runtime/stack.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

using namespace gopp;
using namespace std::chrono_literals;

TEST(Runtime, GoRunsFiber) {
    auto done = make_chan<int>();
    go([done] { done.send(42); });
    EXPECT_EQ(done.recv(), 42);
}

TEST(Runtime, GoWithArguments) {
    auto done = make_chan<int>();
    go([](chan<int> c, int a, int b) { c.send(a + b); }, done, 40, 2);
    EXPECT_EQ(done.recv(), 42);
}

TEST(Runtime, ManyFibers) {
    constexpr int n = 10000;
    std::atomic<int> count{0};
    sync::WaitGroup wg;
    for (int i = 0; i < n; i++) {
        wg.Go([&] { count.fetch_add(1); });
    }
    wg.Wait();
    EXPECT_EQ(count.load(), n);
}

// The stacks of fibers that have ended are kept for the next fibers, but
// not all of them after thousands ran at once: the others go back to the
// operating system, with the memory their fibers touched.
TEST(Runtime, StacksOfManyFibersThatEndedGoBackToTheSystem) {
    constexpr int n = 5000;
    const int64 before = runtime::NumGoroutine();
    auto hold = make_chan<int>();
    sync::WaitGroup started, wg;
    started.Add(n);
    for (int i = 0; i < n; i++) {
        wg.Go([&] {
            started.Done();
            hold.recv();
        });
    }
    started.Wait();  // all of them have a stack now
    hold.close();
    wg.Wait();
    for (int k = 0; k < 500 && runtime::NumGoroutine() > before; k++) time::Sleep(time::Millisecond * 10);
    EXPECT_LE(runtime::stacksKept(), 1024u);
    // And fibers still get stacks, those kept and new ones.
    std::atomic<int> count{0};
    sync::WaitGroup again;
    for (int i = 0; i < n; i++) {
        again.Go([&] { count.fetch_add(1); });
    }
    again.Wait();
    EXPECT_EQ(count.load(), n);
}

namespace {

// Touches bytes of stack below its caller, and says what it read back.
[[gnu::noinline]] int touchStack(std::size_t bytes) {
    volatile char* p = static_cast<volatile char*>(__builtin_alloca(bytes));
    int sum = 0;
    for (std::size_t k = 0; k < bytes; k += 512) p[k] = static_cast<char>(k / 512 % 100 + 1);
    for (std::size_t k = 0; k < bytes; k += 512) sum += p[k];
    return sum;
}

// The pages in memory of the bytes below at.
[[gnu::noinline]] int residentBelow(void* at, std::size_t bytes) {
    const std::size_t ps = static_cast<std::size_t>(::sysconf(_SC_PAGESIZE));
    const uintptr_t hi = reinterpret_cast<uintptr_t>(at) & ~(ps - 1);
    std::vector<unsigned char> vec(bytes / ps);
    if (::mincore(reinterpret_cast<void*>(hi - bytes), bytes, vec.data()) != 0) return -1;
    int n = 0;
    for (unsigned char v : vec) n += v & 1;
    return n;
}

}  // namespace

// A fiber that went deep and came back gives the memory below it back,
// and goes deep again afterwards.
TEST(Runtime, ShrinkStackGivesBackTheMemoryBelowTheFiber) {
    constexpr std::size_t deep = 128 * 1024;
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
    EXPECT_GE(before, 28) << "of 32 pages";
    EXPECT_GE(after, 0);
    EXPECT_LE(after, 3);
    EXPECT_EQ(second, first);
    // Outside a fiber it does nothing.
    runtime::ShrinkStack();
}

TEST(Runtime, FibersRunOnSeveralThreads) {
    if (runtime::GOMAXPROCS() < 2) GTEST_SKIP() << "needs GOMAXPROCS >= 2";
    std::mutex mu;
    std::set<std::thread::id> threads;
    sync::WaitGroup wg;
    for (int i = 0; i < 64; i++) {
        wg.Go([&] {
            // Busy for a moment so that other Ms steal work.
            auto end = std::chrono::steady_clock::now() + 2ms;
            while (std::chrono::steady_clock::now() < end) {
            }
            std::lock_guard l(mu);
            threads.insert(std::this_thread::get_id());
        });
    }
    wg.Wait();
    EXPECT_GT(threads.size(), 1u);
}

TEST(Runtime, GoschedYields) {
    std::atomic<int> turns{0};
    sync::WaitGroup wg;
    for (int i = 0; i < 4; i++) {
        wg.Go([&] {
            for (int j = 0; j < 100; j++) {
                turns.fetch_add(1);
                runtime::Gosched();
            }
        });
    }
    wg.Wait();
    EXPECT_EQ(turns.load(), 400);
}

TEST(Runtime, FiberIdsAreDistinct) {
    auto ids = make_chan<uint64>(2);
    go([ids] { ids.send(runtime::goid()); });
    go([ids] { ids.send(runtime::goid()); });
    uint64 a = ids.recv(), b = ids.recv();
    EXPECT_NE(a, 0u);
    EXPECT_NE(b, 0u);
    EXPECT_NE(a, b);
    EXPECT_EQ(runtime::goid(), 0u);  // the test's thread isn't a fiber
}

TEST(Runtime, BlockingCallHandsOffProcessor) {
    // With GOMAXPROCS fibers stuck in blocking calls, others still run.
    int procs = runtime::GOMAXPROCS();
    auto release = make_chan<empty>();
    sync::WaitGroup wg;
    for (int i = 0; i < procs; i++) {
        wg.Go([&] {
            runtime::blocking([] { std::this_thread::sleep_for(50ms); });
        });
    }
    auto ran = make_chan<int>(1);
    go([ran] { ran.send(1); });
    EXPECT_EQ(ran.recv(), 1);
    wg.Wait();
}

TEST(Runtime, SyscallThatLastsLosesItsProcessor) {
    // With GOMAXPROCS fibers in system calls that last (runtime::inSyscall,
    // Go's entersyscall), others still run: sysmon hands their processors
    // off.
    int procs = runtime::GOMAXPROCS();
    sync::WaitGroup wg;
    std::atomic<int> entered{0};
    for (int i = 0; i < procs; i++) {
        wg.Go([&] {
            runtime::inSyscall s;
            entered.fetch_add(1);
            std::this_thread::sleep_for(400ms);
        });
    }
    while (entered.load() < procs) std::this_thread::sleep_for(1ms);
    auto start = time::Now();
    auto ran = make_chan<time::Duration>(1);
    go([ran, start] { ran.send(time::Since(start)); });
    EXPECT_LT(ran.recv(), 200 * time::Millisecond);
    wg.Wait();
}

TEST(Runtime, PingPong) {
    auto ping = make_chan<int>();
    auto pong = make_chan<int>();
    go([ping, pong] {
        for (int v : ping) pong.send(v + 1);
        pong.close();
    });
    int v = 0;
    for (int i = 0; i < 10000; i++) {
        ping.send(v);
        v = pong.recv();
    }
    ping.close();
    EXPECT_EQ(v, 10000);
    auto [x, ok] = pong.recv2();
    EXPECT_FALSE(ok);
}

// ---------------------------------------------------------------------------
// Preemption: a P that runs one fiber for 10ms while other work waits is
// handed to another thread.

namespace {

// Busy for d, without a call into the runtime.
void spinFor(std::chrono::milliseconds d) {
    auto end = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < end) {
    }
}

// Receives from c within d; false on timeout.
template <typename T>
bool recvWithin(const chan<T>& c, time::Duration d, T* out = nullptr) {
    bool got = false;
    select(recv(c,
                [&](T v) {
                    got = true;
                    if (out) *out = v;
                }),
           recv(time::After(d), [] {}));
    return got;
}

// Runs this test program's test `name` as a child with the extra
// environment variables (ahead of the inherited ones, so they win) and
// returns its wait status. After run_child in go_os_pipe_test.cpp.
int runChild(const std::string& name, const std::vector<std::string>& env) {
    std::string filter = "--gtest_filter=" + name;
    std::vector<std::string> envs = env;
    // Not the parent's GTEST_ settings: a shard or output file of the
    // parent's would make the child run nothing, or overwrite its report.
    for (char** e = environ; *e; e++) {
        if (!std::string_view(*e).starts_with("GTEST_")) envs.emplace_back(*e);
    }
    std::vector<char*> envp;
    for (auto& e : envs) envp.push_back(e.data());
    envp.push_back(nullptr);
    char self[] = "/proc/self/exe";
    char* argv[] = {self, filter.data(), nullptr};
    pid_t pid = ::fork();
    if (pid == 0) {
        ::execve(self, argv, envp.data());
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return status;
}

}  // namespace

TEST(Runtime, PreemptSpinnersDontStarveSleeper) {
    sync::WaitGroup wg;
    for (int i = 0; i < runtime::GOMAXPROCS(); i++) wg.Go([] { spinFor(500ms); });
    auto start = time::Now();
    auto took = make_chan<time::Duration>(1);
    go([took, start] {
        time::Sleep(10 * time::Millisecond);
        took.send(time::Since(start));
    });
    time::Duration elapsed = took.recv();
    EXPECT_LT(elapsed.ns, (100 * time::Millisecond).ns) << elapsed.String();
    wg.Wait();
}

TEST(Runtime, PreemptSpinnersDontStarveNewFiber) {
    sync::WaitGroup wg;
    for (int i = 0; i < runtime::GOMAXPROCS(); i++) wg.Go([] { spinFor(500ms); });
    std::this_thread::sleep_for(20ms);  // let the spinners take every P
    auto ran = make_chan<int>(1);
    go([ran] {
        auto ping = make_chan<int>();
        auto pong = make_chan<int>();
        go([ping, pong] {
            for (int v : ping) pong.send(v + 1);
            pong.close();
        });
        int v = 0;
        for (int i = 0; i < 100; i++) {
            ping.send(v);
            v = pong.recv();
        }
        ping.close();
        ran.send(v);
    });
    int v = 0;
    EXPECT_TRUE(recvWithin(ran, 100 * time::Millisecond, &v));
    EXPECT_EQ(v, 100);
    wg.Wait();
}

TEST(Runtime, PreemptedFiberParksAndResumes) {
    // Each spinner loses its P while another fiber waits, then parks, is
    // woken and spins again on whatever P it gets back.
    int procs = runtime::GOMAXPROCS();
    std::vector<chan<int>> cs;
    for (int i = 0; i < procs; i++) cs.push_back(make_chan<int>(1));
    auto done = make_chan<int>(procs);
    for (int i = 0; i < procs; i++) {
        go([c = cs[i], done, i] {
            spinFor(300ms);
            int v = c.recv();
            spinFor(50ms);
            done.send(i + v);
        });
    }
    std::this_thread::sleep_for(20ms);
    auto waiter = make_chan<int>(1);
    go([waiter] { waiter.send(1); });
    EXPECT_TRUE(recvWithin(waiter, 100 * time::Millisecond));
    std::this_thread::sleep_for(300ms);
    for (auto& c : cs) c.send(1000);
    std::set<int> got;
    for (int k = 0; k < procs; k++) {
        int v = 0;
        if (recvWithin(done, 2 * time::Second, &v)) got.insert(v);
    }
    EXPECT_EQ(got.size(), static_cast<std::size_t>(procs));
}

TEST(Runtime, PreemptUnderChurn) {
    // Fibers that start fibers for 15ms at a time without parking, so
    // that SIGURG lands while they're in newproc and runqput; then they
    // sleep, get a P back and do it again. Every fiber must still run.
    std::atomic<int64_t> spawned{0}, ran{0};
    sync::WaitGroup children, workers;
    for (int w = 0; w < 2 * runtime::GOMAXPROCS(); w++) {
        workers.Go([&] {
            for (int round = 0; round < 20; round++) {
                auto end = std::chrono::steady_clock::now() + 15ms;
                while (std::chrono::steady_clock::now() < end) {
                    spawned.fetch_add(1);
                    children.Go([&] { ran.fetch_add(1); });
                }
                time::Sleep(time::Millisecond);
            }
        });
    }
    workers.Wait();
    children.Wait();
    EXPECT_GT(spawned.load(), 0);
    EXPECT_EQ(ran.load(), spawned.load());
}

TEST(Runtime, PreemptBoundsThreads) {
    // Many fibers that each compute for 100ms: sysmon takes Ps from at
    // most GOMAXPROCS of them at a time, so no more than about twice
    // GOMAXPROCS run at once, where one thread per fiber would run them all.
    int procs = runtime::GOMAXPROCS();
    std::atomic<int> running{0}, most{0};
    sync::WaitGroup wg;
    for (int i = 0; i < 8 * procs; i++) {
        wg.Go([&] {
            int n = running.fetch_add(1) + 1;
            for (int m = most.load(); n > m && !most.compare_exchange_weak(m, n);) {
            }
            spinFor(100ms);
            running.fetch_sub(1);
        });
    }
    wg.Wait();
    EXPECT_GT(most.load(), procs);           // some were preempted
    EXPECT_LE(most.load(), 2 * procs + 1);  // a request may be in flight
}

TEST(Runtime, PreemptWithSignalsBlocked) {
    if (std::getenv("GOPP_TEST_PREEMPT_CHILD")) {
        // SIGURG blocked before the runtime starts its threads, as a
        // program that waits for signals with sigwait does: the threads
        // unblock it for themselves.
        sigset_t urg;
        sigemptyset(&urg);
        sigaddset(&urg, SIGURG);
        pthread_sigmask(SIG_BLOCK, &urg, nullptr);
        sync::WaitGroup wg;
        wg.Go([] { spinFor(300ms); });
        auto start = time::Now();
        auto took = make_chan<time::Duration>(1);
        go([took, start] {
            time::Sleep(10 * time::Millisecond);
            took.send(time::Since(start));
        });
        time::Duration elapsed = took.recv();
        wg.Wait();
        std::_Exit(elapsed < 150 * time::Millisecond ? 0 : 1);
    }
    int status = runChild("Runtime.PreemptWithSignalsBlocked", {"GOPP_TEST_PREEMPT_CHILD=1", "GOMAXPROCS=1"});
    ASSERT_TRUE(WIFEXITED(status)) << status;
    EXPECT_EQ(WEXITSTATUS(status), 0) << "the spinner wasn't preempted with SIGURG blocked in main";
}

TEST(Runtime, PreemptedFiberParksWithoutHoldingItsLocks) {
    if (std::getenv("GOPP_TEST_PREEMPT_CHILD")) {
        // A deadlock ends the child, which the parent reports.
        std::thread([] {
            std::this_thread::sleep_for(5s);
            std::_Exit(1);
        }).detach();
        // The receiver computes until sysmon takes its P for a sender,
        // then, without a P, blocks in a select: it holds c's lock until
        // it has parked. Getting a P back before it releases the lock (by
        // queuing itself and stopping its thread) would leave the senders,
        // which try c in a loop, blocked on the lock: the one on the only
        // P with the P, then, once sysmon took that, the next one; with
        // that thread counted as preempted, sysmon takes no more, and
        // nobody would run the receiver. With one P, a sender runs while
        // the receiver computes only if sysmon took the receiver's P: the
        // receiver waits for that, so that the test can't pass without it.
        auto c = make_chan<int>();
        auto never = make_chan<int>();
        auto got = make_chan<int>(1);
        std::atomic<bool> spinning{false}, delivered{false};
        std::atomic<int> sendersRan{0};
        go([c, never, got, &spinning, &sendersRan] {
            spinning.store(true);
            auto end = std::chrono::steady_clock::now() + 2s;
            while (sendersRan.load() == 0) {
                if (std::chrono::steady_clock::now() > end) std::_Exit(3);  // its P wasn't taken
            }
            int v = 0;
            select(recv(c, [&](int x) { v = x; }), recv(never, [](int) {}));
            got.send(v);
        });
        while (!spinning.load()) std::this_thread::yield();
        for (int i = 0; i < 3; i++) {
            go([c, &delivered, &sendersRan] {
                sendersRan.fetch_add(1);
                while (!delivered.load()) {
                    if (c.trySend(7)) delivered.store(true);
                }
            });
        }
        std::_Exit(got.recv() == 7 ? 0 : 2);
    }
    // GODEBUG: not an inherited asyncpreemptoff=1, which would leave the
    // receiver its P.
    int status = runChild("Runtime.PreemptedFiberParksWithoutHoldingItsLocks",
                          {"GOPP_TEST_PREEMPT_CHILD=1", "GOMAXPROCS=1", "GODEBUG=asyncpreemptoff=0"});
    ASSERT_TRUE(WIFEXITED(status)) << status;
    EXPECT_NE(WEXITSTATUS(status), 3) << "sysmon didn't take the receiver's P: the test proves nothing";
    EXPECT_NE(WEXITSTATUS(status), 1) << "a fiber preempted before it parked in select deadlocked the scheduler";
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

TEST(Runtime, RawBlockingSyscallLosesP) {
    // Fibers blocked in a system call made without runtime::blocking keep
    // their thread, but not their P.
    sync::WaitGroup wg;
    for (int i = 0; i < runtime::GOMAXPROCS(); i++) {
        wg.Go([] {
            auto end = std::chrono::steady_clock::now() + 300ms;
            for (;;) {
                auto left = std::chrono::duration_cast<std::chrono::milliseconds>(end - std::chrono::steady_clock::now());
                if (left.count() <= 0) break;
                ::poll(nullptr, 0, static_cast<int>(left.count()));  // EINTR from SIGURG: go on
            }
        });
    }
    std::this_thread::sleep_for(20ms);
    auto ran = make_chan<int>(1);
    go([ran] { ran.send(1); });
    EXPECT_TRUE(recvWithin(ran, 100 * time::Millisecond));
    wg.Wait();
}

TEST(Runtime, PreemptOffSwitch) {
    if (std::getenv("GOPP_TEST_PREEMPT_CHILD")) {
        // GOMAXPROCS=1 and GODEBUG=asyncpreemptoff=1: the sleeper waits
        // for the spinner.
        sync::WaitGroup wg;
        wg.Go([] { spinFor(300ms); });
        auto start = time::Now();
        auto took = make_chan<time::Duration>(1);
        go([took, start] {
            time::Sleep(10 * time::Millisecond);
            took.send(time::Since(start));
        });
        time::Duration elapsed = took.recv();
        wg.Wait();
        std::_Exit(elapsed >= 250 * time::Millisecond ? 0 : 1);
    }
    int status = runChild("Runtime.PreemptOffSwitch",
                           {"GOPP_TEST_PREEMPT_CHILD=1", "GODEBUG=asyncpreemptoff=1", "GOMAXPROCS=1"});
    ASSERT_TRUE(WIFEXITED(status)) << status;
    EXPECT_EQ(WEXITSTATUS(status), 0) << "the fiber was preempted with asyncpreemptoff=1";
}

// A system call that returns at once keeps its P (runtime::inSyscall, Go's
// entersyscall): the fiber queued on the P doesn't run meanwhile, as it
// would at once if each call handed the P to another thread. With
// GOMAXPROCS=1 and preemption off, so that only a hand-off could run it.
TEST(Runtime, ShortSyscallKeepsItsProcessor) {
    if (std::getenv("GOPP_TEST_SYSCALL_CHILD")) {
        // 0: in some round the queued fiber waited for the calls to end;
        // 1: it ran during them in every round.
        int kept = 0;
        for (int round = 0; round < 5; round++) {
            auto done = make_chan<bool>(1);
            go([done] {
                std::atomic<bool> ran{false};
                sync::WaitGroup wg;
                wg.Go([&ran] { ran.store(true); });  // queued on this fiber's P
                for (int i = 0; i < 200; i++) {
                    runtime::inSyscall s;
                    (void)::getppid();
                }
                bool during = ran.load();
                wg.Wait();
                done.send(!during);
            });
            if (done.recv()) kept++;
        }
        std::_Exit(kept > 0 ? 0 : 1);
    }
    int status = runChild("Runtime.ShortSyscallKeepsItsProcessor",
                           {"GOPP_TEST_SYSCALL_CHILD=1", "GODEBUG=asyncpreemptoff=1", "GOMAXPROCS=1"});
    ASSERT_TRUE(WIFEXITED(status)) << status;
    EXPECT_EQ(WEXITSTATUS(status), 0) << "each system call handed its P off";
}

namespace {

// errno as the thread that runs the fiber has it now. The C library
// declares errno's place as the same at every call, which it isn't for a
// fiber that another thread has resumed: the compiler would read the
// place it found before the switch.
[[gnu::noinline]] int errnoNow() {
    asm volatile("" ::: "memory");
    return errno;
}

[[gnu::noinline]] void setErrnoNow(int e) {
    asm volatile("" ::: "memory");
    errno = e;
}

}  // namespace

// The waiters of a semaphore are woken in the order they came, one that
// asked to be first (lifo) before the others, whatever else waits in the
// same bucket of the runtime's table: semaphores whose addresses are
// 251 * 8 bytes apart share a bucket, whose entries are the addresses that
// have waiters, each with the waiters of its own.
TEST(Runtime, SemaphoreWaitersAreWokenInOrderAmongOthersOfTheirBucket) {
    static std::atomic<uint32_t> sems[503];
    std::atomic<uint32_t>* a = &sems[0];
    std::atomic<uint32_t>* b = &sems[502];
    sync::Mutex mu;
    std::vector<std::string> order;
    sync::WaitGroup wg;
    auto wait = [&](std::atomic<uint32_t>* sem, bool lifo, std::string name) {
        wg.Go([&mu, &order, sem, lifo, name] {
            runtime::semacquire(sem, lifo);
            std::lock_guard lock(mu);
            order.push_back(name);
        });
        time::Sleep(5ms);  // it waits before the next comes
    };
    wait(a, false, "a1");
    wait(b, false, "b1");
    wait(a, false, "a2");
    wait(b, false, "b2");
    wait(a, true, "a0");
    wait(a, false, "a3");
    wait(b, true, "b0");
    auto woken = [&] {
        std::lock_guard lock(mu);
        return order.size();
    };
    auto release = [&](std::atomic<uint32_t>* sem) {
        const std::size_t before = woken();
        runtime::semrelease(sem);
        for (int i = 0; i < 2000 && woken() == before; i++) time::Sleep(1ms);
    };
    release(b);
    release(a);
    release(a);
    release(b);
    release(a);
    release(a);
    release(b);
    wg.Wait();
    EXPECT_EQ(order, (std::vector<std::string>{"b0", "a0", "a1", "b1", "a2", "a3", "b2"}));
}

// A thread that isn't a fiber parks on a word of its own, where what
// readies it leaves a token and then wakes it. The C++ library's
// notify_one makes no system call when it counts no waiter; the waiter
// counts itself in and then sleeps in the kernel while the word holds what
// it saw. So one of the two has to see the other: the token must be
// visible to the kernel on the waiter's side before the count is read. A
// processor may read the count while a store before it is still in its
// store buffer, unless the store is a locked one (seq_cst): ready stored
// the token with release order, saw no waiter and made no call, and the
// waiter, which had counted itself in after that, saw no token and slept
// with the token there. A build's main thread slept so after its last
// job's finish, for good.
//
// The waiter here goes to sleep 200000 times, and the release comes at a
// point of its way there that differs each time. Three threads keep taking
// the word's cache line meanwhile, with a locked addition of zero, which
// leaves its value: a plain store there waits longer in the store buffer,
// as it does in a process whose threads all ready the same thread.
TEST(Runtime, ThreadThatParksIsWokenByAReadyThatComesAsItGoesToSleep) {
    constexpr uint32_t rounds = 200000;
    std::atomic<uint32_t> sem{0};
    std::atomic<uint32_t> turn{0}, done{0};
    std::atomic<bool> stop{false};
    std::atomic<runtime::G*> waiter{nullptr};
    std::thread t([&] {
        waiter.store(runtime::getg());
        for (uint32_t i = 1; i <= rounds && !stop.load(); i++) {
            turn.store(i);
            runtime::semacquire(&sem);
            done.store(i);
        }
    });
    auto reaches = [&](uint32_t i) {
        const int64_t deadline = runtime::nanotime() + 2'000'000'000;
        while (done.load(std::memory_order_acquire) != i) {
            if (runtime::nanotime() > deadline) return false;
        }
        return true;
    };
    while (!waiter.load()) {
    }
    std::atomic<bool> quiet{false};
    std::vector<std::thread> noise;
    for (int n = 0; n < 3; n++) {
        noise.emplace_back([&] {
            std::atomic<uint32_t>& word = waiter.load()->threadSema;
            while (!quiet.load(std::memory_order_relaxed)) word.fetch_add(0, std::memory_order_relaxed);
        });
    }
    auto hush = [&] {
        quiet.store(true);
        for (auto& th : noise) th.join();
    };
    uint64_t seed = 88172645463325252ull;
    for (uint32_t i = 1; i <= rounds; i++) {
        while (turn.load(std::memory_order_acquire) != i) {
        }
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        const int64_t at = runtime::nanotime() + static_cast<int64_t>(seed % 8000);
        while (runtime::nanotime() < at) {
        }
        runtime::semrelease(&sem);
        if (reaches(i)) continue;
        // It sleeps on. It is made to stop, and woken in the kernel, which
        // is all it needs if the token is there.
        stop.store(true);
        runtime::G* gp = waiter.load();
        const uint32_t token = gp->threadSema.load();
        ::syscall(SYS_futex, reinterpret_cast<uint32_t*>(&gp->threadSema), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
        const bool woke = reaches(i);
        ADD_FAILURE() << "round " << i << ": the thread wasn't woken by the release; its word held " << token
                      << (woke ? ", and a wake in the kernel woke it" : ", and a wake in the kernel didn't wake it");
        if (!woke) {
            hush();
            t.detach();
            return;
        }
        break;
    }
    hush();
    t.join();
}

// A fiber that goes to the end of its P's queue, as the one that unlocks a
// starving mutex does (goyield), may be resumed by another thread. Its
// errno goes with it, to that thread; the thread it left, which runs
// another fiber by then or waits in the scheduler, keeps its own. Putting
// the fiber's errno back where it was before the switch changed the errno
// of the thread it left, under a system call that had just failed there.
TEST(Runtime, GoyieldKeepsErrnoOfTheThreadTheFiberLeaves) {
    constexpr int fibers = 16, rounds = 20000;
    std::atomic<int> wrong{0};
    sync::WaitGroup wg;
    for (int i = 0; i < fibers; i++) {
        wg.Go([&wrong, i] {
            sync::WaitGroup started;
            for (int r = 0; r < rounds; r++) {
                // Work for the other threads, which then look for more
                // and take fibers that wait in this P's queue. Before
                // errno is set: starting a fiber may change it, as any
                // call may (waking a thread that is awake gives EAGAIN).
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

// Calls that last, whose Ps sysmon hands to other threads, mixed with short
// ones and with fibers that park: a thread whose call lasted finds a P in a
// system call when it returns, its own or one another thread has since
// entered a call on, and takes it. The scheduler's state checks (acquirep,
// releasep) abort the child if a P then has two threads, or the wrong one.
TEST(Runtime, SyscallsThatLastAndShortOnesShareProcessors) {
    if (std::getenv("GOPP_TEST_SYSCALL_CHILD")) {
        sync::WaitGroup wg;
        std::atomic<uint64_t> calls{0};
        for (int f = 0; f < 32; f++) {
            wg.Go([f, &calls] {
                auto end = std::chrono::steady_clock::now() + 1500ms;
                unsigned seed = 12345u + static_cast<unsigned>(f) * 7919u;
                while (std::chrono::steady_clock::now() < end) {
                    seed = seed * 1103515245u + 12345u;
                    unsigned r = (seed >> 16) % 16;
                    {
                        runtime::inSyscall s;
                        if (r < 6) {
                            ::usleep(20 + (seed >> 20) % 200);  // lasts a sysmon round or more
                        } else {
                            (void)::getppid();
                        }
                    }
                    calls.fetch_add(1, std::memory_order_relaxed);
                    if (r == 7) runtime::Gosched();
                    if (r == 8) time::Sleep(50 * time::Microsecond);
                }
            });
        }
        wg.Wait();
        std::_Exit(calls.load() > 0 ? 0 : 1);
    }
    int status = runChild("Runtime.SyscallsThatLastAndShortOnesShareProcessors",
                           {"GOPP_TEST_SYSCALL_CHILD=1", "GOMAXPROCS=4", "GOTRACEBACK=single"});
    ASSERT_TRUE(WIFEXITED(status)) << status;
    EXPECT_EQ(WEXITSTATUS(status), 0);
}

// A fiber that makes one short system call after another is preempted as
// one that computes is: its calls don't end its run for sysmon. With
// GOMAXPROCS=1 the sleeper waits for the P.
TEST(Runtime, FiberThatLoopsOnSyscallsIsPreempted) {
    if (std::getenv("GOPP_TEST_SYSCALL_CHILD")) {
        sync::WaitGroup wg;
        wg.Go([] {
            auto end = std::chrono::steady_clock::now() + 300ms;
            while (std::chrono::steady_clock::now() < end) {
                runtime::inSyscall s;
                (void)::getppid();
            }
        });
        auto start = time::Now();
        auto took = make_chan<time::Duration>(1);
        go([took, start] {
            time::Sleep(10 * time::Millisecond);
            took.send(time::Since(start));
        });
        time::Duration elapsed = took.recv();
        wg.Wait();
        std::_Exit(elapsed < 150 * time::Millisecond ? 0 : 1);
    }
    int status = runChild("Runtime.FiberThatLoopsOnSyscallsIsPreempted", {"GOPP_TEST_SYSCALL_CHILD=1", "GOMAXPROCS=1"});
    ASSERT_TRUE(WIFEXITED(status)) << status;
    EXPECT_EQ(WEXITSTATUS(status), 0) << "the sleeper waited for the fiber that loops on system calls";
}

namespace {

// A blocking TCP socket whose close(2) waits about a second: SO_LINGER of
// 1 s, and data in its send queue that its peer, which never reads, has no
// room for. -1 if it can't be made. *peer is the other end, to close
// after.
int lingeringSocket(int* peer) {
    int ln = ::socket(AF_INET, SOCK_STREAM, 0);
    int small = 4096;
    ::setsockopt(ln, SOL_SOCKET, SO_RCVBUF, &small, sizeof small);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof addr;
    if (::bind(ln, reinterpret_cast<sockaddr*>(&addr), len) < 0 || ::listen(ln, 1) < 0 ||
        ::getsockname(ln, reinterpret_cast<sockaddr*>(&addr), &len) < 0) {
        ::close(ln);
        return -1;
    }
    int s = ::socket(AF_INET, SOCK_STREAM, 0);
    ::setsockopt(s, SOL_SOCKET, SO_SNDBUF, &small, sizeof small);
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), len) < 0) {
        ::close(s);
        ::close(ln);
        return -1;
    }
    *peer = ::accept(ln, nullptr, nullptr);
    ::close(ln);
    char buf[4096] = {};
    while (::send(s, buf, sizeof buf, MSG_DONTWAIT) > 0) {
    }
    linger l{.l_onoff = 1, .l_linger = 1};
    ::setsockopt(s, SOL_SOCKET, SO_LINGER, &l, sizeof l);
    return s;
}

}  // namespace

// Closing a descriptor is a blocking call, as Go's Close is a Syscall: a
// close that waits, as one of a file whose writeback ext4 starts on close
// does under write pressure, hands the P off, and the fibers queued on it
// run meanwhile. Here the close waits for a socket's linger, which, unlike
// the disk's waits, is interruptible: the child turns preemption off, so
// that only the hand-off can let the sleeper run, with GOMAXPROCS=1.
TEST(Runtime, CloseHandsOffP) {
    if (std::getenv("GOPP_TEST_CLOSE_CHILD")) {
        // 0: the sleeper woke during each close; 1: it waited for one;
        // 2: a close didn't wait (no linger here).
        for (bool viaFile : {false, true}) {
            int peer = -1;
            int s = lingeringSocket(&peer);
            if (s < 0) std::_Exit(2);
            // A fiber that sleeps, and then one that closes s on the
            // same P; the test's own thread isn't a fiber.
            auto started = make_chan<empty>(1);
            auto slept = make_chan<time::Duration>(1);
            go([started, slept] {
                auto start = time::Now();
                started.send(empty{});
                time::Sleep(20 * time::Millisecond);
                slept.send(time::Since(start));
            });
            started.recv();
            auto closed = make_chan<time::Duration>(1);
            go([s, viaFile, closed] {
                auto t = time::Now();
                if (viaFile) {
                    os::NewFile(static_cast<uintptr>(s), "socket")->Close();  // blocking: not on the poller
                } else {
                    syscall::Close(s);
                }
                closed.send(time::Since(t));
            });
            time::Duration sleeping = slept.recv();
            time::Duration closing = closed.recv();
            ::close(peer);
            if (closing < 500 * time::Millisecond) std::_Exit(2);
            if (sleeping >= 500 * time::Millisecond) std::_Exit(1);
        }
        std::_Exit(0);
    }
    int status = runChild("Runtime.CloseHandsOffP",
                           {"GOPP_TEST_CLOSE_CHILD=1", "GODEBUG=asyncpreemptoff=1", "GOMAXPROCS=1"});
    ASSERT_TRUE(WIFEXITED(status)) << status;
    if (WEXITSTATUS(status) == 2) GTEST_SKIP() << "close(2) of a lingering socket didn't wait";
    EXPECT_EQ(WEXITSTATUS(status), 0) << "a fiber in close(2) kept its P";
}

namespace {

// Set by ExitWhileFibersUsePackageErrors: the process's last destructors
// take 200 ms, as mimalloc's may when it gives its memory back, after the
// destructors of static objects. A fiber that crashes under the exit then
// reports it, and the process exits with 2, before the main thread ends it
// with exit's code, which would hide the crash.
std::atomic<bool> slowExit{false};

[[gnu::destructor]] void exitSlowly() {
    if (!slowExit.load()) return;
    auto end = runtime::nanotime() + 200'000'000;
    while (runtime::nanotime() < end) {
    }
}

// Exits while two fibers get net::ErrClosed from a closed listener and
// check it and its message: Error() calls into ErrClosed's object, a pure
// virtual call once the object is destroyed.
[[noreturn]] void exitWhileFibersUseErrClosed() {
    slowExit = true;
    auto [ln, err] = net::Listen("tcp", "127.0.0.1:0");
    if (err) std::_Exit(3);
    ln->Close();
    auto started = make_chan<bool>(2);
    for (int i = 0; i < 2; ++i) {
        go([ln, started] {
            for (bool first = true;; first = false) {
                auto [c, aerr] = ln->Accept();
                if (!errors::Is(aerr, net::ErrClosed) ||
                    !aerr.Error().view().ends_with("use of closed network connection"))
                    std::_Exit(4);
                if (first) started.send(true);
            }
        });
    }
    for (int i = 0; i < 2; ++i) started.recv();
    std::exit(0);
}

// A static object whose destructor marks it destroyed.
struct exitState {
    std::atomic<bool> alive{true};
    ~exitState() { alive = false; }
};
exitState exitStateObject;

// Ends with os::Exit(5) while two fibers use exitStateObject, and throw if
// they find it destroyed, after a buffered write to standard error and with
// an atexit handler that would say it ran.
[[noreturn]] void osExitWhileFibersRun() {
    slowExit = true;
    static char buf[256];
    std::setvbuf(stderr, buf, _IOFBF, sizeof buf);
    std::atexit([] { std::fputs("atexit ran\n", stderr); });
    auto started = make_chan<bool>(2);
    for (int i = 0; i < 2; ++i) {
        go([started] {
            started.send(true);
            for (;;) {
                if (!exitStateObject.alive.load()) throw std::logic_error("a static object was destroyed under a running fiber");
                runtime::Gosched();
            }
        });
    }
    for (int i = 0; i < 2; ++i) started.recv();
    std::fputs("flushed\n", stderr);
    os::Exit(5);
}

}  // namespace

// A program that exits while fibers still run: exit runs the destructors of
// static objects under them, as Ms keep running while the process exits.
// Package-level errors outlive it: fibers that get net::ErrClosed then wrap
// it, compare with it, print it and free their copies (a use after free of
// its object, in a closed connection's destructor, at the exit of Jolt's
// test program; there, the same check crashed every run without
// errors::detail::forever).
TEST(Runtime, ExitWhileFibersUsePackageErrors) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    for (int k = 0; k < 10; ++k) {
        EXPECT_EXIT(exitWhileFibersUseErrClosed(), testing::ExitedWithCode(0), "");
    }
}

// os::Exit ends the program as Go's os.Exit, and a Go program's return from
// main, do, while fibers still run: with its code, after flushing C stdio,
// and without running atexit handlers or destroying static objects under
// the fibers. Returning from C++'s main (or std::exit) destroys them while
// the fibers run on other threads, so a fiber that touches them may crash:
// programs whose fibers may still run end main with os::Exit.
TEST(Runtime, OsExitWhileFibersRunDestroysNothing) {
    GTEST_FLAG_SET(death_test_style, "threadsafe");
    for (int k = 0; k < 5; ++k) {
        EXPECT_EXIT(osExitWhileFibersRun(), testing::ExitedWithCode(5), "^flushed\n$");
    }
}
