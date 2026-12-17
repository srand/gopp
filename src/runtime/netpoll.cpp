// The network poller on epoll, after Go's runtime/netpoll_epoll.go; the
// pollDesc state machine (Go's runtime/netpoll.go) is netpoll_pd.hpp's.
#include "netpoll.hpp"
#include "netpoll_pd.hpp"
#include "runtime.hpp"

#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace gopp::runtime {

namespace {

int epfd = -1;
int wakefd = -1;
std::atomic<uint32_t> wakeSig{0};

}  // namespace

void netpollInit() noexcept {
    epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) fatal("netpollInit: epoll_create1 failed");
    wakefd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (wakefd < 0) fatal("netpollInit: eventfd failed");
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.ptr = &wakefd;
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, wakefd, &ev) < 0) fatal("netpollInit: epoll_ctl failed");
}

bool netpollAnyWaiters() noexcept { return waiters.load(std::memory_order_relaxed) > 0; }

int32_t netpollWaiters() noexcept { return waiters.load(std::memory_order_relaxed); }

bool netpollAddUring(int fd, void* ring) noexcept {
    // Tagged with the low bit, to tell rings from poll_descs. Edge
    // triggered: uring_reap drains the ring.
    epoll_event ev{};
    ev.events = EPOLLIN | EPOLLET;
    ev.data.ptr = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(ring) | 1);
    return epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) == 0;
}

void netpollWaiterAdd(int32_t delta) noexcept { waiters.fetch_add(delta, std::memory_order_relaxed); }

void netpollBreak() noexcept {
    uint32_t z = 0;
    if (!wakeSig.compare_exchange_strong(z, 1)) return;
    uint64_t one = 1;
    for (;;) {
        ssize_t n = write(wakefd, &one, sizeof(one));
        if (n == sizeof(one) || errno == EAGAIN) return;
        if (errno != EINTR) fatal("netpollBreak: write failed");
    }
}

glist netpoll(int64_t delay) noexcept {
    glist list;
    if (epfd < 0) return list;
    int waitms;
    if (delay < 0) waitms = -1;
    else if (delay == 0) waitms = 0;
    else if (delay < 1000000) waitms = 1;
    else if (delay < 1000000000000LL) waitms = static_cast<int>(delay / 1000000);
    else waitms = 1000000000;

    epoll_event events[128];
    int n;
    for (;;) {
        n = epoll_wait(epfd, events, 128, waitms);
        if (n >= 0) break;
        if (errno != EINTR) fatal("netpoll: epoll_wait failed");
        if (waitms > 0) return list;  // let the caller recompute the delay
    }
    for (int i = 0; i < n; i++) {
        epoll_event& ev = events[i];
        if (ev.events == 0) continue;
        if (ev.data.ptr == &wakefd) {
            if (ev.events != EPOLLIN) fatal("netpoll: eventfd error");
            if (delay != 0) {
                uint64_t buf;
                ssize_t r = read(wakefd, &buf, sizeof(buf));
                (void)r;
                wakeSig.store(0);
            }
            continue;
        }
        if (auto tag = reinterpret_cast<uintptr_t>(ev.data.ptr); tag & 1) {
            uringReap(reinterpret_cast<void*>(tag & ~uintptr_t(1)), list);
            continue;
        }
        auto* pd = static_cast<pollDesc*>(ev.data.ptr);
        bool r = ev.events & (EPOLLIN | EPOLLRDHUP | EPOLLHUP | EPOLLERR);
        bool w = ev.events & (EPOLLOUT | EPOLLHUP | EPOLLERR);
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

    epoll_event ev{};
    ev.events = EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLET;
    ev.data.ptr = pd;
    if (epoll_ctl(epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
        *err = errno;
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
    epoll_event ev{};
    epoll_ctl(epfd, EPOLL_CTL_DEL, pd->fd, &ev);
    freePd(pd);
}

}  // namespace gopp::runtime
