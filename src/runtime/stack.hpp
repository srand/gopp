// Fiber stacks: mmap'd with a guard page below, and cached for reuse.
//
// Go grows stacks; fibers can't, so each gets a fixed virtual size
// (GOPP_STACK_SIZE, default 256 KiB). Only the pages a fiber touches use
// memory, and they stay the stack's own while it is cached: of the stacks
// that fibers have given back, the threads keep a few each and all of
// them another 1024 together, and the others go back to the operating
// system, so that a program that ran thousands of fibers at once doesn't
// keep what each of them touched.
#pragma once

#include <cstddef>

namespace gopp::runtime {

std::size_t stackSize() noexcept;

// The operating system's part (os_linux.cpp, os_windows.cpp,
// os_darwin.cpp): the page
// size, and a new stack of size bytes with a guard below it, whose lowest
// usable address it returns.
std::size_t physPageSize() noexcept;
void* sysStackAlloc(std::size_t size) noexcept;
#if !defined(_WIN32)
// Gives a stack of sysStackAlloc back, with its guard; and the memory of
// the size bytes from lo of a stack in use, which stays mapped and reads
// as zeros when it is touched again.
void sysStackFree(void* lo, std::size_t size) noexcept;
void sysStackRelease(void* lo, std::size_t size) noexcept;
#endif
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
// The stacks that fibers gave back and the threads together keep, for
// tests.
std::size_t stacksKept() noexcept;

}  // namespace gopp::runtime
