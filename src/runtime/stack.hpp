// Fiber stacks: mmap'd with a guard page below, and cached for reuse.
//
// Go grows stacks; fibers can't, so each gets a fixed virtual size
// (GOPP_STACK_SIZE, default 256 KiB). Only the pages a fiber touches use
// memory.
#pragma once

#include <cstddef>

namespace gopp::runtime {

std::size_t stackSize() noexcept;

// The operating system's part (os_linux.cpp, os_windows.cpp): the page
// size, and a new stack of size bytes with a guard below it, whose lowest
// usable address it returns.
std::size_t physPageSize() noexcept;
void* sysStackAlloc(std::size_t size) noexcept;
#if defined(_WIN32)
// The start of the reservation of the stack whose lowest usable address
// is lo: the TIB's DeallocationStack while the stack runs.
void* stackReservation(void* lo) noexcept;
#endif

struct G;

// Go's stackalloc and stackfree: gives gp a stack of stackSize() bytes,
// [gp->stackLo, gp->stackHi), and takes it back once the fiber has exited.
void stackalloc(G* gp);
void stackfree(G* gp) noexcept;

}  // namespace gopp::runtime
