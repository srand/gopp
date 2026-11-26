// Fiber stacks: mmap'd with a guard page below, and cached for reuse.
//
// Go grows stacks; fibers can't, so each gets a fixed virtual size
// (GOPP_STACK_SIZE, default 256 KiB). Only the pages a fiber touches use
// memory.
#pragma once

#include <cstddef>

namespace gopp::runtime {

std::size_t stackSize() noexcept;

struct G;

// Go's stackalloc and stackfree: gives gp a stack of stackSize() bytes,
// [gp->stackLo, gp->stackHi), and takes it back once the fiber has exited.
void stackalloc(G* gp);
void stackfree(G* gp) noexcept;

}  // namespace gopp::runtime
