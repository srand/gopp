#include "stack.hpp"
#include "runtime.hpp"

#include <cstdlib>
#include <mutex>

namespace gopp::runtime {

namespace {

// A stack that no fiber has, in the list of them: at its highest address,
// in the page that every fiber touches first, so that listing a stack
// touches no page of it that its fibers didn't.
struct freeStack {
    freeStack* next;
};

freeStack* linkOf(void* base) noexcept {
    return reinterpret_cast<freeStack*>(static_cast<char*>(base) + stackSize() - sizeof(freeStack));
}
void* baseOf(freeStack* fs) noexcept { return reinterpret_cast<char*>(fs) + sizeof(freeStack) - stackSize(); }

// A small per-thread cache in front of a global list, which holds
// globalMax stacks at most: the ones beyond go back to the operating
// system, with the memory their fibers touched.
constexpr int cacheMax = 16;
[[maybe_unused]] constexpr std::size_t globalMax = 1024;

struct stackCache {
    void* stacks[cacheMax];
    int n = 0;
};

thread_local stackCache tlsCache;

lockT globalLock;
freeStack* globalFree = nullptr;
std::size_t globalCount = 0;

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
            freeStack* fs = globalFree;
            globalFree = fs->next;
            --globalCount;
            base = baseOf(fs);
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
    globalLock.lock();
#if !defined(_WIN32)
    if (globalCount >= globalMax) {
        globalLock.unlock();
        sysStackFree(base, stackSize());
        return;
    }
#endif
    freeStack* fs = linkOf(base);
    fs->next = globalFree;
    globalFree = fs;
    ++globalCount;
    globalLock.unlock();
}

std::size_t stacksKept() noexcept {
    globalLock.lock();
    std::size_t n = globalCount;
    globalLock.unlock();
    return n;
}

}  // namespace gopp::runtime
