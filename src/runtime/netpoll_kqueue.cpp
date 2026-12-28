// The network poller on kqueue (macOS), after Go's
// runtime/netpoll_kqueue.go and netpoll_kqueue_event.go; the pollDesc
// state machine (Go's runtime/netpoll.go) is netpoll_pd.hpp's.
#if defined(__APPLE__)

#include "netpoll.hpp"
#include "netpoll_pd.hpp"
#include "runtime.hpp"

#include <fcntl.h>
#include <sys/event.h>
#include <sys/time.h>
#include <unistd.h>

#include <cerrno>

namespace gopp::runtime {

namespace {

int kq = -1;
std::atomic<uint32_t> wakeSig{0};  // whether a wakeup is on its way (Go's netpollWakeSig)

// The identifier of the EVFILT_USER event that wakes the poller, Go's.
constexpr uintptr_t kqIdent = 0xee1eb9f4;

void userEvent(uint16_t flags, uint32_t fflags, const char* failure) noexcept {
    struct kevent ev;
    EV_SET(&ev, kqIdent, EVFILT_USER, flags, fflags, 0, nullptr);
    while (::kevent(kq, &ev, 1, nullptr, 0, nullptr) < 0) {
        if (errno != EINTR) fatal(failure);
    }
}

void wakeNetpoll() noexcept { userEvent(0, NOTE_TRIGGER, "netpollBreak: kevent failed"); }

}  // namespace

void netpollInit() noexcept {
    kq = ::kqueue();
    if (kq < 0) fatal("netpollInit: kqueue failed");
    ::fcntl(kq, F_SETFD, FD_CLOEXEC);
    userEvent(EV_ADD | EV_CLEAR, 0, "netpollInit: kevent for EVFILT_USER failed");
}

bool netpollAnyWaiters() noexcept { return waiters.load(std::memory_order_relaxed) > 0; }

int32_t netpollWaiters() noexcept { return waiters.load(std::memory_order_relaxed); }

void netpollBreak() noexcept {
    uint32_t z = 0;
    if (!wakeSig.compare_exchange_strong(z, 1)) return;
    int saved = errno;
    wakeNetpoll();
    errno = saved;
}

glist netpoll(int64_t delay) noexcept {
    glist list;
    if (kq < 0) return list;
    struct timespec ts{0, 0};
    struct timespec* tp = nullptr;
    if (delay >= 0) {
        ts.tv_sec = delay / 1000000000;
        ts.tv_nsec = delay % 1000000000;
        // Darwin returns EINVAL if the sleep time is too long.
        if (ts.tv_sec > 1000000) ts.tv_sec = 1000000;
        tp = &ts;
    }

    struct kevent events[64];
    int n;
    for (;;) {
        n = ::kevent(kq, nullptr, 0, events, 64, tp);
        if (n >= 0) break;
        // Go ignores ETIMEDOUT too (https://go.dev/issue/59679).
        if (errno != EINTR && errno != ETIMEDOUT) fatal("netpoll: kevent failed");
        if (delay > 0) return list;  // let the caller recompute the delay
    }
    for (int i = 0; i < n; i++) {
        struct kevent& ev = events[i];
        if (ev.filter == EVFILT_USER) {
            if (ev.ident != kqIdent) fatal("netpoll: an unexpected user event");
            // The event is for the thread that blocks in netpoll: one that
            // only looks passes it on.
            if (delay != 0) wakeSig.store(0);
            else wakeNetpoll();
            continue;
        }
        auto* pd = static_cast<pollDesc*>(ev.udata);
        bool r = ev.filter == EVFILT_READ;
        // When the read end of a pipe is closed the write end may get no
        // EVFILT_WRITE event, but an EVFILT_READ one with EV_EOF.
        bool w = ev.filter == EVFILT_WRITE || (r && (ev.flags & EV_EOF));
        G* rg = r ? netpollunblock(pd, 'r', true) : nullptr;
        G* wg = w ? netpollunblock(pd, 'w', true) : nullptr;
        for (G* gp : {rg, wg}) {
            if (!gp) continue;
            // Threads that aren't Ms wait on a semaphore, not a run queue.
            if (gp->isThread) ready(gp);
            else list.push_back(gp);
        }
    }
    return list;
}

pollDesc* pollOpen(int fd, int* err) noexcept {
    ensureInit();
    pollDesc* pd = allocPd();
    pd->lock.lock();
    pd->fd = fd;
    pd->closing.store(false);
    pd->rdExpired.store(false);
    pd->wdExpired.store(false);
    pd->rg.store(pdNil);
    pd->wg.store(pdNil);
    pd->rd = pd->wd = 0;
    pd->rseq++;
    pd->wseq++;
    pd->lock.unlock();

    // Both filters, edge-triggered (EV_CLEAR), for the descriptor's
    // lifetime.
    struct kevent ev[2];
    EV_SET(&ev[0], static_cast<uintptr_t>(fd), EVFILT_READ, EV_ADD | EV_CLEAR, 0, 0, pd);
    EV_SET(&ev[1], static_cast<uintptr_t>(fd), EVFILT_WRITE, EV_ADD | EV_CLEAR, 0, 0, pd);
    while (::kevent(kq, ev, 2, nullptr, 0, nullptr) < 0) {
        if (errno == EINTR) continue;
        *err = errno;
        // The first may have been added.
        EV_SET(&ev[0], static_cast<uintptr_t>(fd), EVFILT_READ, EV_DELETE, 0, 0, nullptr);
        ::kevent(kq, ev, 1, nullptr, 0, nullptr);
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
    // Go leaves this to the close(2) of the descriptor, which removes its
    // events. One of go++'s callers may keep it open: its events must not
    // reach the pollDesc's next descriptor.
    struct kevent ev[2];
    EV_SET(&ev[0], static_cast<uintptr_t>(pd->fd), EVFILT_READ, EV_DELETE | EV_RECEIPT, 0, 0, nullptr);
    EV_SET(&ev[1], static_cast<uintptr_t>(pd->fd), EVFILT_WRITE, EV_DELETE | EV_RECEIPT, 0, 0, nullptr);
    struct kevent res[2];
    int saved = errno;
    ::kevent(kq, ev, 2, res, 2, nullptr);
    errno = saved;
    freePd(pd);
}

}  // namespace gopp::runtime

#endif  // __APPLE__
