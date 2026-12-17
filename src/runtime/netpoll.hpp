// Network poller interface for internal/poll, after Go's runtime/netpoll.Go.
//
// Each pollable file descriptor gets a pollDesc, registered with epoll
// once, edge-triggered (on Windows, a handle associated with the I/O
// completion port, whose operations' completion packets make it ready). A fiber whose read would block parks on the
// pollDesc until the poller reports readiness, a deadline expires or the
// descriptor is closed.
#pragma once

#include <cstdint>

namespace gopp::runtime {

struct pollDesc;

enum pollError : int {
    pollNoError = 0,
    pollErrClosing = 1,
    pollErrTimeout = 2,
    pollErrNotPollable = 3,
};

#if defined(_WIN32)
// Associates the handle, opened for overlapped I/O, with the completion
// port (Go's netpollopen); returns nullptr and sets err (a Windows error
// code) on failure. Its I/O operations' completion packets wake the
// fibers parked on pd: each operation starts with a pollOperation.
pollDesc* pollOpen(uintptr_t handle, int* err) noexcept;
// Go's runtime_pollWaitCanceled: after pollWait failed (a deadline, or a
// close) and the operation was canceled (CancelIoEx), waits for its
// completion packet, which must come before its OVERLAPPED goes away.
void pollWaitCanceled(pollDesc* pd, int mode) noexcept;

// A pollDesc of no handle, for events of other threads (Windows): pollReady
// makes it ready for reading, from any thread, by posting a completion
// packet keyed by it. A fiber waits for it with pollWait(pd, 'r'), and
// pollReset clears a readiness it already took. Close it with pollUnblock
// and pollClose once no packet for it is in flight. os/signal's receiver
// waits on one.
pollDesc* pollOpenEvent() noexcept;
void pollReady(pollDesc* pd) noexcept;
// Parks the calling fiber until the handle (a process, an event, ...) is
// signaled, without holding a thread: a wait of the thread pool
// (RegisterWaitForSingleObject) readies a pollDesc of pollOpenEvent.
// Returns 0, or the Windows error code of a wait that can't be registered.
int pollWaitHandle(uintptr_t handle) noexcept;

// The start of internal/poll's operations (Go's pollOperation): the
// OVERLAPPED the I/O call is given (32 bytes on Windows x64), then the
// pollDesc and the mode ('r' or 'w') its completion packet wakes.
struct pollOperation {
    alignas(8) unsigned char overlapped[32];
    pollDesc* pd;
    int32_t mode;
};
#else
// Registers fd; returns nullptr and sets err (an errno) on failure.
pollDesc* pollOpen(int fd, int* err) noexcept;
#endif
// Unregisters and frees pd. poll_unblock must have been called.
void pollClose(pollDesc* pd) noexcept;
// Prepares for a read ('r') or write ('w'); returns a poll_error.
int pollReset(pollDesc* pd, int mode) noexcept;
// Waits until pd is ready for mode; returns a poll_error.
int pollWait(pollDesc* pd, int mode) noexcept;
// Sets the deadline of mode ('r', 'w' or 'r'+'w'): an absolute nanotime,
// 0 for none, or negative for one that has passed.
void pollSetDeadline(pollDesc* pd, int64_t deadline, int mode) noexcept;
// Marks pd as closing and wakes its waiters.
void pollUnblock(pollDesc* pd) noexcept;

}  // namespace gopp::runtime
