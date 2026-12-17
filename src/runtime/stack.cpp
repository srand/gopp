#include "stack.hpp"
#include "runtime.hpp"

#include <cstdlib>
#include <mutex>

namespace gopp::runtime {

namespace {

struct freeStack {
    freeStack* next;
};

// A small per-thread cache in front of a global list.
constexpr int cacheMax = 16;

struct stackCache {
    void* stacks[cacheMax];
    int n = 0;
};

thread_local stackCache tlsCache;

lockT globalLock;
freeStack* globalFree = nullptr;

}  // namespace

std::size_t stackSize() noexcept {
    static const std::size_t size = [] {
        std::size_t s = 256 * 1024;
        if (const char* e = std::getenv("GOPP_STACK_SIZE")) {
            long v = std::atol(e);
            if (v >= 16 * 1024) s = static_cast<std::size_t>(v);
        }
        std::size_t ps = physPageSize();
        return (s + ps - 1) / ps * ps;
    }();
    return size;
}

void stackalloc(G* gp) {
    std::size_t size = stackSize();
    void* base = nullptr;  // lowest usable address

    stackCache& c = tlsCache;
    if (c.n > 0) {
        base = c.stacks[--c.n];
    } else {
        globalLock.lock();
        if (globalFree) {
            base = globalFree;
            globalFree = globalFree->next;
        }
        globalLock.unlock();
    }

    if (!base) base = sysStackAlloc(size);

    gp->stackLo = reinterpret_cast<uintptr_t>(base);
    gp->stackHi = gp->stackLo + size;
}

void stackfree(G* gp) noexcept {
    void* base = reinterpret_cast<void*>(gp->stackLo);
    gp->stackLo = gp->stackHi = 0;
    stackCache& c = tlsCache;
    if (c.n < cacheMax) {
        c.stacks[c.n++] = base;
        return;
    }
    auto* fs = static_cast<freeStack*>(base);
    globalLock.lock();
    fs->next = globalFree;
    globalFree = fs;
    globalLock.unlock();
}

}  // namespace gopp::runtime
