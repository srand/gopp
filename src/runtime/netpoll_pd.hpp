// The pollDesc state machine, after Go's runtime/netpoll.go: what the
// platform's poller shares, netpoll.cpp's epoll and netpoll_windows.cpp's
// completion port. Each of them includes it once; it defines the
// functions of netpoll.hpp that don't depend on the poller (pollReset,
// pollWait, pollSetDeadline, pollUnblock).
#pragma once

#include "netpoll.hpp"
#include "runtime.hpp"

#include <atomic>

namespace gopp::runtime {

namespace {

// States of pollDesc::rg and ::wg, besides a parked G*.
constexpr uintptr_t pdNil = 0;
constexpr uintptr_t pdReady = 1;
constexpr uintptr_t pdWait = 2;

}  // namespace

struct pollDesc {
    pollDesc* link = nullptr;  // in the free list
    lockT lock;                // protects the fields below the atomics
#if !defined(_WIN32)
    int fd = -1;
#endif

    std::atomic<uintptr_t> rg{pdNil};
    std::atomic<uintptr_t> wg{pdNil};

    // Read without the lock by poll_wait.
    std::atomic<bool> closing{false};
    std::atomic<bool> rdExpired{false};
    std::atomic<bool> wdExpired{false};

    int64_t rd = 0;  // read deadline, -1 if expired
    int64_t wd = 0;
    uint64_t rseq = 0;  // guards against stale deadline timers
    uint64_t wseq = 0;
    timer rt;
    timer wt;
};

namespace {

std::atomic<int32_t> waiters{0};

// pollDescs are never freed: epoll may still report a closed one.
// (On Windows, a pollDesc has no I/O in flight once it is closed.)
lockT cacheLock;
pollDesc* cacheFirst = nullptr;

pollDesc* allocPd() noexcept {
    cacheLock.lock();
    pollDesc* pd = cacheFirst;
    if (pd) cacheFirst = pd->link;
    cacheLock.unlock();
    if (!pd) pd = new pollDesc();
    return pd;
}

void freePd(pollDesc* pd) noexcept {
    cacheLock.lock();
    pd->link = cacheFirst;
    cacheFirst = pd;
    cacheLock.unlock();
}

int checkerr(pollDesc* pd, int mode) noexcept {
    if (pd->closing.load(std::memory_order_acquire)) return pollErrClosing;
    if ((mode == 'r' && pd->rdExpired.load(std::memory_order_acquire)) ||
        (mode == 'w' && pd->wdExpired.load(std::memory_order_acquire)))
        return pollErrTimeout;
    return pollNoError;
}

bool blockcommit(G* gp, void* arg) noexcept {
    auto* gpp = static_cast<std::atomic<uintptr_t>*>(arg);
    uintptr_t expected = pdWait;
    bool ok = gpp->compare_exchange_strong(expected, reinterpret_cast<uintptr_t>(gp), std::memory_order_acq_rel);
    if (ok) {
        waiters.fetch_add(1, std::memory_order_relaxed);
        // A fiber's M goes on to poll when idle; a thread has no M.
        if (gp->isThread) ensurePoller();
    }
    return ok;
}

// Returns true if I/O is ready, false on timeout or close.
bool netpollblock(pollDesc* pd, int mode, bool waitio) noexcept {
    std::atomic<uintptr_t>* gpp = mode == 'w' ? &pd->wg : &pd->rg;
    for (;;) {
        uintptr_t v = pdReady;
        if (gpp->compare_exchange_strong(v, pdNil, std::memory_order_acq_rel)) return true;
        v = pdNil;
        if (gpp->compare_exchange_strong(v, pdWait, std::memory_order_acq_rel)) break;
        if (v != pdReady && v != pdNil) fatal("netpollblock: double wait");
    }
    // Recheck errors after setting pdWait: a deadline or close may have
    // come in between and must not be missed.
    if (waitio || checkerr(pd, mode) == pollNoError) park(blockcommit, gpp, waitreason::ioWait);
    uintptr_t old = gpp->exchange(pdNil, std::memory_order_acq_rel);
    if (old > pdWait) fatal("netpollblock: corrupted state");
    return old == pdReady;
}

// Returns the G parked on pd for mode, if any, and records readiness when
// ioready is set.
G* netpollunblock(pollDesc* pd, int mode, bool ioready) noexcept {
    std::atomic<uintptr_t>* gpp = mode == 'w' ? &pd->wg : &pd->rg;
    for (;;) {
        uintptr_t old = gpp->load(std::memory_order_acquire);
        if (old == pdReady) return nullptr;
        if (old == pdNil && !ioready) return nullptr;
        uintptr_t nv = ioready ? pdReady : pdNil;
        if (gpp->compare_exchange_weak(old, nv, std::memory_order_acq_rel)) {
            if (old == pdWait || old == pdNil) return nullptr;
            waiters.fetch_sub(1, std::memory_order_relaxed);
            return reinterpret_cast<G*>(old);
        }
    }
}

void deadlineFired(pollDesc* pd, uint64_t seq, bool read) noexcept {
    pd->lock.lock();
    if (read) {
        if (seq != pd->rseq || pd->rd <= 0) {
            pd->lock.unlock();
            return;
        }
        pd->rd = -1;
        pd->rdExpired.store(true, std::memory_order_release);
    } else {
        if (seq != pd->wseq || pd->wd <= 0) {
            pd->lock.unlock();
            return;
        }
        pd->wd = -1;
        pd->wdExpired.store(true, std::memory_order_release);
    }
    G* gp = netpollunblock(pd, read ? 'r' : 'w', false);
    pd->lock.unlock();
    if (gp) ready(gp);
}

}  // namespace

int pollReset(pollDesc* pd, int mode) noexcept {
    int err = checkerr(pd, mode);
    if (err != pollNoError) return err;
    if (mode == 'r') pd->rg.store(pdNil);
    else if (mode == 'w') pd->wg.store(pdNil);
    return pollNoError;
}

int pollWait(pollDesc* pd, int mode) noexcept {
    int err = checkerr(pd, mode);
    if (err != pollNoError) return err;
    while (!netpollblock(pd, mode, false)) {
        err = checkerr(pd, mode);
        if (err != pollNoError) return err;
        // A timeout that was reset, or a spurious wakeup: wait again.
    }
    return pollNoError;
}

void pollSetDeadline(pollDesc* pd, int64_t d, int mode) noexcept {
    pd->lock.lock();
    if (pd->closing.load()) {
        pd->lock.unlock();
        return;
    }
    auto arm = [pd](timer& t, uint64_t seq, int64_t when, bool read) {
        delTimer(&t);
        if (when > 0) {
            t.when = when;
            t.period = 0;
            t.arg = pd;
            t.seq = seq;
            t.f = read ? +[](void* arg, uint64_t s) { deadlineFired(static_cast<pollDesc*>(arg), s, true); }
                       : +[](void* arg, uint64_t s) { deadlineFired(static_cast<pollDesc*>(arg), s, false); };
            addTimer(&t);
        }
    };
    if (mode == 'r' || mode == 'r' + 'w') {
        pd->rd = d;
        pd->rseq++;
        pd->rdExpired.store(d < 0, std::memory_order_release);
        arm(pd->rt, pd->rseq, d, true);
    }
    if (mode == 'w' || mode == 'r' + 'w') {
        pd->wd = d;
        pd->wseq++;
        pd->wdExpired.store(d < 0, std::memory_order_release);
        arm(pd->wt, pd->wseq, d, false);
    }
    G* rg = pd->rd < 0 ? netpollunblock(pd, 'r', false) : nullptr;
    G* wg = pd->wd < 0 ? netpollunblock(pd, 'w', false) : nullptr;
    pd->lock.unlock();
    if (rg) ready(rg);
    if (wg) ready(wg);
}

void pollUnblock(pollDesc* pd) noexcept {
    pd->lock.lock();
    if (pd->closing.load()) fatal("poll_unblock: already closing");
    pd->closing.store(true, std::memory_order_release);
    pd->rseq++;
    pd->wseq++;
    G* rg = netpollunblock(pd, 'r', false);
    G* wg = netpollunblock(pd, 'w', false);
    delTimer(&pd->rt);
    delTimer(&pd->wt);
    pd->lock.unlock();
    if (rg) ready(rg);
    if (wg) ready(wg);
}

}  // namespace gopp::runtime
