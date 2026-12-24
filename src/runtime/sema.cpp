// Semaphores for sync.Mutex and friends, after Go's runtime/sema.Go.
//
// Waiters are kept in a table of buckets hashed by address. A bucket has
// one entry for each address that has waiters, the first of them, which
// holds the others of its address in a list of their own, as Go's does.
// Go keeps the entries of a bucket in a treap; a list is simpler and fine
// while few addresses share a bucket. The waiters of one address may be
// thousands (the fibers that wait for one mutex), which a release for
// another address of their bucket must not walk past: a file's close
// releases a semaphore that nothing waits for, each time.
#include "runtime.hpp"

namespace gopp::runtime {

namespace {

struct semwaiter {
    G* g;
    std::atomic<uint32_t>* addr;
    // Among the bucket's entries, for the first waiter of its address.
    semwaiter* next;
    semwaiter* prev;
    // The next waiter of the same address, and for the first of them the
    // last, if there are others.
    semwaiter* waitlink;
    semwaiter* waittail;
    bool ticket;
};

struct alignas(64) semroot {
    lockT lock;
    std::atomic<uint32_t> nwait{0};
    semwaiter* head = nullptr;
    semwaiter* tail = nullptr;

    // Puts s where t is among the entries, or takes t out if s is null.
    void replace(semwaiter* t, semwaiter* s) noexcept {
        if (s) {
            s->prev = t->prev;
            s->next = t->next;
        }
        semwaiter* before = s ? s : t->prev;
        semwaiter* after = s ? s : t->next;
        if (t->prev) t->prev->next = after;
        else head = after;
        if (t->next) t->next->prev = before;
        else tail = before;
        t->prev = t->next = nullptr;
    }

    void queue(semwaiter* s, bool lifo) noexcept {
        s->waitlink = s->waittail = nullptr;
        for (semwaiter* t = head; t; t = t->next) {
            if (t->addr != s->addr) continue;
            if (lifo) {
                // s is the address's entry now, and t the first after it.
                replace(t, s);
                s->waitlink = t;
                s->waittail = t->waittail ? t->waittail : t;
                t->waittail = nullptr;
            } else {
                if (t->waittail) t->waittail->waitlink = s;
                else t->waitlink = s;
                t->waittail = s;
            }
            return;
        }
        // The first waiter of its address: an entry of its own.
        s->next = nullptr;
        s->prev = tail;
        if (tail) tail->next = s;
        else head = s;
        tail = s;
    }

    // Takes out the first waiter of addr, if it has one.
    semwaiter* dequeue(std::atomic<uint32_t>* addr) noexcept {
        for (semwaiter* s = head; s; s = s->next) {
            if (s->addr != addr) continue;
            semwaiter* t = s->waitlink;
            if (t) {
                // The next of its address is the entry now.
                t->waittail = t->waitlink ? s->waittail : nullptr;
            }
            replace(s, t);
            s->waitlink = s->waittail = nullptr;
            return s;
        }
        return nullptr;
    }
};

constexpr int semtabsize = 251;
semroot semtable[semtabsize];

semroot& rootOf(std::atomic<uint32_t>* addr) noexcept {
    return semtable[(reinterpret_cast<uintptr_t>(addr) >> 3) % semtabsize];
}

bool cansemacquire(std::atomic<uint32_t>* addr) noexcept {
    uint32_t v = addr->load(std::memory_order_relaxed);
    while (v != 0) {
        if (addr->compare_exchange_weak(v, v - 1, std::memory_order_acquire, std::memory_order_relaxed)) return true;
    }
    return false;
}

}  // namespace

void semacquire(std::atomic<uint32_t>* addr, bool lifo, waitreason reason) noexcept {
    if (cansemacquire(addr)) return;
    semroot& root = rootOf(addr);
    semwaiter s{getg(), addr, nullptr, nullptr, nullptr, nullptr, false};
    for (;;) {
        root.lock.lock();
        root.nwait.fetch_add(1);
        if (cansemacquire(addr)) {
            root.nwait.fetch_sub(1);
            root.lock.unlock();
            return;
        }
        s.ticket = false;
        root.queue(&s, lifo);
        parkUnlock(&root.lock, reason);
        if (s.ticket || cansemacquire(addr)) return;
    }
}

void semrelease(std::atomic<uint32_t>* addr, bool handoff) noexcept {
    semroot& root = rootOf(addr);
    addr->fetch_add(1, std::memory_order_release);
    if (root.nwait.load() == 0) return;
    root.lock.lock();
    if (root.nwait.load() == 0) {
        root.lock.unlock();
        return;
    }
    semwaiter* s = root.dequeue(addr);
    if (s) root.nwait.fetch_sub(1);
    root.lock.unlock();
    if (s) {
        const bool direct = handoff && cansemacquire(addr);
        if (direct) s->ticket = true;
        G* gp = s->g;  // s lives on the waiter's stack: don't touch it after ready
        ready(gp);
        // Direct handoff, as Go's semrelease does: the waiter has the
        // semaphore already, and ready put it in this P's runnext, so the
        // scheduler is called to run it now. It would otherwise hold a
        // starving mutex without running until this fiber parks, however
        // long that takes, and every other fiber that needs the mutex
        // would queue behind it. Only with handoff, the starving regime:
        // elsewhere another fiber may take the semaphore meanwhile.
        if (direct) goyield();
    }
}

}  // namespace gopp::runtime
