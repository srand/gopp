// The network poller on an I/O completion port, after Go's
// runtime/netpoll_windows.go. netpoll waits in GetQueuedCompletionStatusEx;
// netpollBreak posts a packet. Sub-millisecond waits use a high-resolution
// waitable timer per M, associated with the port through a wait completion
// packet (NtAssociateWaitCompletionPacket), as Go 1.23+ does; where ntdll
// lacks those calls (wine, Windows before 10), waits are in milliseconds
// with a 1 ms timer resolution (timeBeginPeriod), as in Go's fallback.
//
// A handle opened for overlapped I/O (a file, pipe or socket) is
// associated with the port, keyed by its pollDesc: an operation that
// doesn't complete at once parks its fiber on the pollDesc
// (netpoll_pd.hpp) until the operation's completion packet comes in, as in
// Go; internal/poll's FD (fd_windows.cpp) starts them.
#if defined(_WIN32)

#include "netpoll.hpp"
#include "netpoll_pd.hpp"
#include "runtime.hpp"
#include "windows.hpp"

#include <timeapi.h>

namespace gopp::runtime {

namespace {

// The completion key's source, in its low bits, as in Go's
// packNetpollKey; a sourceReady key carries the pollDesc too.
enum : ULONG_PTR {
    sourceReady = 1,
    sourceBreak = 2,
    sourceTimer = 3,
    sourceEvent = 4,  // pollReady: the key carries the pollDesc
    sourceMask = 7,
};

static_assert(sizeof(OVERLAPPED) == sizeof(pollOperation::overlapped));
static_assert(alignof(pollDesc) > sourceMask);

HANDLE iocp = INVALID_HANDLE_VALUE;
std::atomic<uint32_t> wakeSig{0};

using NTSTATUS_ = LONG;
using ntCreateWaitCompletionPacketFn = NTSTATUS_(NTAPI*)(PHANDLE, ACCESS_MASK, void*);
using ntAssociateWaitCompletionPacketFn = NTSTATUS_(NTAPI*)(HANDLE, HANDLE, HANDLE, PVOID, PVOID, NTSTATUS_,
                                                             ULONG_PTR, PBOOLEAN);
using ntCancelWaitCompletionPacketFn = NTSTATUS_(NTAPI*)(HANDLE, BOOLEAN);

ntCreateWaitCompletionPacketFn ntCreateWaitCompletionPacket = nullptr;
ntAssociateWaitCompletionPacketFn ntAssociateWaitCompletionPacket = nullptr;
ntCancelWaitCompletionPacketFn ntCancelWaitCompletionPacket = nullptr;

constexpr NTSTATUS_ statusSuccess = 0;
constexpr NTSTATUS_ statusPending = 0x103;
constexpr NTSTATUS_ statusCancelled = static_cast<NTSTATUS_>(0xC0000120);

// An M's high-resolution timer and its wait completion packet, created on
// its first wait (Go's m.waitIocpTimer and m.waitIocpHandle).
struct waitTimer {
    HANDLE timer = nullptr;
    HANDLE packet = nullptr;
    bool tried = false;
};

thread_local waitTimer tlsWait;

waitTimer* timerOfThread() noexcept {
    waitTimer& w = tlsWait;
    if (!w.tried) {
        w.tried = true;
        if (ntCreateWaitCompletionPacket) {
            w.timer = ::CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
            if (w.timer && ntCreateWaitCompletionPacket(&w.packet, GENERIC_ALL, nullptr) != statusSuccess) {
                ::CloseHandle(w.timer);
                w.timer = nullptr;
                w.packet = nullptr;
            }
        }
    }
    return w.packet ? &w : nullptr;
}

enum class queued { armed, fired, unavailable };

// Arms the timer to post a packet to the port after delay ns (Go's
// netpollQueueTimer).
queued queueTimer(waitTimer* w, int64_t delay) noexcept {
    NTSTATUS_ st = ntCancelWaitCompletionPacket(w->packet, TRUE);
    // STATUS_PENDING: the earlier wait's packet can't be cancelled yet (its
    // timer fired while this thread woke for something else); this wait
    // goes without the timer, as in Go.
    if (st == statusPending) return queued::unavailable;
    if (st != statusSuccess && st != statusCancelled) fatal("netpoll: NtCancelWaitCompletionPacket failed");
    LARGE_INTEGER due;
    due.QuadPart = -(delay / 100);  // relative, in 100 ns units
    if (due.QuadPart == 0) due.QuadPart = -1;
    if (!::SetWaitableTimer(w->timer, &due, 0, nullptr, nullptr, FALSE)) fatal("netpoll: SetWaitableTimer failed");
    BOOLEAN signaled = FALSE;
    if (ntAssociateWaitCompletionPacket(w->packet, iocp, w->timer, reinterpret_cast<PVOID>(sourceTimer), nullptr, 0, 0,
                                        &signaled) != statusSuccess)
        fatal("netpoll: NtAssociateWaitCompletionPacket failed");
    return signaled ? queued::fired : queued::armed;
}

}  // namespace

void netpollInit() noexcept {
    iocp = ::CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0xffffffff);
    if (!iocp) fatal("netpollInit: CreateIoCompletionPort failed");
    if (HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll")) {
        ntCreateWaitCompletionPacket = reinterpret_cast<ntCreateWaitCompletionPacketFn>(
            reinterpret_cast<void*>(::GetProcAddress(ntdll, "NtCreateWaitCompletionPacket")));
        ntAssociateWaitCompletionPacket = reinterpret_cast<ntAssociateWaitCompletionPacketFn>(
            reinterpret_cast<void*>(::GetProcAddress(ntdll, "NtAssociateWaitCompletionPacket")));
        ntCancelWaitCompletionPacket = reinterpret_cast<ntCancelWaitCompletionPacketFn>(
            reinterpret_cast<void*>(::GetProcAddress(ntdll, "NtCancelWaitCompletionPacket")));
    }
    if (!ntCreateWaitCompletionPacket || !ntAssociateWaitCompletionPacket || !ntCancelWaitCompletionPacket) {
        ntCreateWaitCompletionPacket = nullptr;
        ::timeBeginPeriod(1);
    }
}

bool netpollAnyWaiters() noexcept { return waiters.load(std::memory_order_relaxed) > 0; }

int32_t netpollWaiters() noexcept { return waiters.load(std::memory_order_relaxed); }

void netpollWaiterAdd(int32_t delta) noexcept { waiters.fetch_add(delta, std::memory_order_relaxed); }

void netpollBreak() noexcept {
    uint32_t z = 0;
    if (!wakeSig.compare_exchange_strong(z, 1)) return;
    if (!::PostQueuedCompletionStatus(iocp, 0, sourceBreak, nullptr)) fatal("netpollBreak: PostQueuedCompletionStatus failed");
}

glist netpoll(int64_t delay) noexcept {
    glist list;
    if (iocp == INVALID_HANDLE_VALUE) return list;
    if (delay >= 1'000'000'000'000'000LL) delay = 1'000'000'000'000'000LL;
    DWORD wait;
    if (delay < 0) wait = INFINITE;
    else if (delay == 0) wait = 0;
    else if (delay < 1'000'000) wait = 1;
    else wait = static_cast<DWORD>(delay / 1'000'000);
    if (delay > 0) {
        // The timer's packet ends the wait in time, to the microsecond.
        if (waitTimer* w = timerOfThread()) {
            switch (queueTimer(w, delay)) {
            case queued::fired:
                return list;
            case queued::armed:
                wait = INFINITE;
                break;
            case queued::unavailable:
                break;
            }
        }
    }

    OVERLAPPED_ENTRY entries[64];
    ULONG n = 0;
    if (!::GetQueuedCompletionStatusEx(iocp, entries, 64, &n, wait, FALSE)) {
        if (::GetLastError() == WAIT_TIMEOUT) return list;
        fatal("netpoll: GetQueuedCompletionStatusEx failed");
    }
    for (ULONG i = 0; i < n; i++) {
        OVERLAPPED_ENTRY& e = entries[i];
        switch (e.lpCompletionKey & sourceMask) {
        case sourceReady: {
            // An I/O operation of internal/poll: the key must be its
            // pollDesc (Go's pollOperationFromOverlappedEntry).
            auto* op = reinterpret_cast<pollOperation*>(e.lpOverlapped);
            auto* pd = reinterpret_cast<pollDesc*>(e.lpCompletionKey & ~ULONG_PTR(sourceMask));
            if (!op || op->pd != pd) break;
            if (op->mode != 'r' && op->mode != 'w') fatal("netpoll: completion packet with an invalid mode");
            if (G* gp = netpollunblock(pd, op->mode, true)) {
                // Threads that aren't Ms wait on a semaphore, not a run queue.
                if (gp->isThread) ready(gp);
                else list.push_back(gp);
            }
            break;
        }
        case sourceEvent: {
            auto* pd = reinterpret_cast<pollDesc*>(e.lpCompletionKey & ~ULONG_PTR(sourceMask));
            if (G* gp = netpollunblock(pd, 'r', true)) {
                if (gp->isThread) ready(gp);
                else list.push_back(gp);
            }
            break;
        }
        case sourceBreak:
            wakeSig.store(0);
            if (delay == 0) netpollBreak();  // not consumed by a blocking poll: keep it for one
            break;
        case sourceTimer:
            break;
        default:
            fatal("netpoll: completion packet with an invalid key");
        }
    }
    return list;
}

namespace {

// A pollDesc from the cache, in its initial state.
pollDesc* newPd() noexcept {
    ensureInit();
    pollDesc* pd = allocPd();
    pd->lock.lock();
    pd->closing.store(false);
    pd->rdExpired.store(false);
    pd->wdExpired.store(false);
    pd->rg.store(pdNil);
    pd->wg.store(pdNil);
    pd->rd = pd->wd = 0;
    pd->rseq++;
    pd->wseq++;
    pd->lock.unlock();
    return pd;
}

VOID CALLBACK handleSignaled(PVOID arg, BOOLEAN) { pollReady(static_cast<pollDesc*>(arg)); }

}  // namespace

pollDesc* pollOpenEvent() noexcept { return newPd(); }

void pollReady(pollDesc* pd) noexcept {
    ULONG_PTR key = reinterpret_cast<ULONG_PTR>(pd) | sourceEvent;
    if (!::PostQueuedCompletionStatus(iocp, 0, key, nullptr)) fatal("pollReady: PostQueuedCompletionStatus failed");
}

int pollWaitHandle(uintptr_t handle) noexcept {
    pollDesc* pd = newPd();
    HANDLE wait = nullptr;
    if (!::RegisterWaitForSingleObject(&wait, reinterpret_cast<HANDLE>(handle), handleSignaled, pd, INFINITE,
                                       WT_EXECUTEONLYONCE | WT_EXECUTEINWAITTHREAD)) {
        int err = static_cast<int>(::GetLastError());
        freePd(pd);
        return err;
    }
    // The callback's packet is the only way out: no deadline, no close.
    while (!netpollblock(pd, 'r', true)) {
    }
    // The callback has posted the packet; wait for it to return before the
    // wait's resources go (only an instant).
    ::UnregisterWaitEx(wait, INVALID_HANDLE_VALUE);
    pd->closing.store(true);
    pollClose(pd);
    return 0;
}

pollDesc* pollOpen(uintptr_t handle, int* err) noexcept {
    pollDesc* pd = newPd();
    ULONG_PTR key = reinterpret_cast<ULONG_PTR>(pd) | sourceReady;
    if (!::CreateIoCompletionPort(reinterpret_cast<HANDLE>(handle), iocp, key, 0)) {
        *err = static_cast<int>(::GetLastError());
        freePd(pd);
        return nullptr;
    }
    *err = 0;
    return pd;
}

void pollClose(pollDesc* pd) noexcept {
    if (!pd->closing.load()) fatal("poll_close: close without unblock");
    uintptr_t wg = pd->wg.load(), rg = pd->rg.load();
    if ((wg != pdNil && wg != pdReady) || (rg != pdNil && rg != pdReady)) fatal("poll_close: blocked read or write");
    // The handle stays associated with the port until it's closed, as in
    // Go; its FD has no operation in flight.
    freePd(pd);
}

void pollWaitCanceled(pollDesc* pd, int mode) noexcept {
    // Wait for the completion, ignoring closing and deadlines.
    while (!netpollblock(pd, mode, true)) {
    }
}

}  // namespace gopp::runtime

#endif  // _WIN32
