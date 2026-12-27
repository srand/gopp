// The go++ runtime: fibers scheduled M:N over OS threads.
//
//     gopp::go([] { ... });            // go func() { ... }()
//     gopp::go(f, arg1, arg2);         // go f(arg1, arg2)
//
// Code that blocks on channels, locks, timers or the network parks the
// fiber, never the thread. Threads that the runtime didn't start, such as
// the main thread, can use all of these too; they block the thread instead.
#pragma once

// The module interfaces (modules/) import these instead.
#ifndef GOPP_MODULE
#include <gopp/base.hpp>

#include <functional>
#include <tuple>
#include <utility>
#endif

namespace gopp {

namespace runtime {

// Starts fn on a new fiber.
void newproc(std::move_only_function<void()> fn);

// runtime.Gosched: yields the processor to other fibers.
void Gosched();

// runtime.GOMAXPROCS: the number of threads running fibers at the same
// time. Set it with the GOMAXPROCS environment variable.
int GOMAXPROCS() noexcept;

// runtime.NumCPU
int NumCPU() noexcept;

// runtime.NumGoroutine
int64 NumGoroutine() noexcept;

// Gives the memory of the calling fiber's stack below its current frame
// back to the operating system: what calls that went deeper than the
// fiber is now touched, its own or those of a fiber that had the stack
// before it. The fiber takes the memory again as its calls reach it. Go
// shrinks the stacks of its goroutines by itself; a fiber's stack has a
// fixed size and keeps the pages that were touched, so a fiber that is
// about to wait long, with thousands like it, says so itself. Nothing on
// a thread that runs no fiber, and nothing on Windows.
void ShrinkStack() noexcept;

// The id of the calling fiber, or 0 outside fibers.
uint64 goid() noexcept;

// Monotonic clock in nanoseconds.
int64 nanotime() noexcept;

// Marks a call that blocks its thread, such as a wait for a child process
// or a C library call (Go's entersyscallblock). The thread's processor is
// handed to another thread at once, and exitsyscall gets the thread one
// again, or queues the fiber until one is free.
void entersyscallblock() noexcept;
// Marks a system call that usually returns at once, such as a file system
// call (Go's entersyscall). The thread keeps its processor, marked as in a
// system call, and exitsyscall takes it back with one atomic operation.
// sysmon hands the processor to another thread when the call lasts: after
// one of its rounds (20 µs and more) while fibers wait for a processor,
// after 10 ms otherwise. The fibers queued on the processor meanwhile are
// there for other threads to steal.
void entersyscall() noexcept;
// Ends either.
void exitsyscall() noexcept;

class blockingCall {
public:
    blockingCall() noexcept { entersyscallblock(); }
    ~blockingCall() { exitsyscall(); }
    blockingCall(const blockingCall&) = delete;
    blockingCall& operator=(const blockingCall&) = delete;
};

// A system call that usually returns at once (entersyscall).
class inSyscall {
public:
    inSyscall() noexcept { entersyscall(); }
    ~inSyscall() { exitsyscall(); }
    inSyscall(const inSyscall&) = delete;
    inSyscall& operator=(const inSyscall&) = delete;
};

#if defined(_WIN32)
// go++ (Windows): queues signal sig (Go's numbers: syscall::SIGTERM_ is 15)
// for os/signal from a thread of the OS's, as the console control handler
// does for its events: a Windows service's control handler
// (<gopp/sys/windows/svc.hpp>) sends a stop as SIGTERM. Whether Notify
// asked for it; if not, nothing happens.
bool QueueSignal(uint32 sig) noexcept;
#endif

// Run f as a blocking call.
template <typename F>
decltype(auto) blocking(F&& f) {
    blockingCall b;
    return std::forward<F>(f)();
}

}  // namespace runtime

// The go statement: runs f(args...) on a new fiber. Arguments are moved
// or copied into the fiber, like Go evaluates them before starting it.
// Always inlined, so that tracebacks show the fiber as created by the
// function with the go statement.
template <typename F, typename... Args>
[[gnu::always_inline]] inline void go(F&& f, Args&&... args) {
    runtime::newproc([f = std::forward<F>(f), tup = std::make_tuple(std::forward<Args>(args)...)]() mutable {
        std::apply(std::move(f), std::move(tup));
    });
}

}  // namespace gopp
