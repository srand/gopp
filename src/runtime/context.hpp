// Fiber context switches, after Go's gogo and mcall (asm_amd64.s,
// asm_arm64.s).
//
// A suspended context is a stack pointer: the switch pushes the callee-
// saved registers onto the stack it leaves, stores that stack's pointer,
// and pops the registers of the stack it switches to. The caller-saved
// registers are the compiler's to save around the call. On x86-64 the
// switch also carries MXCSR and the x87 control word, which the ABI makes
// callee-saved; a fiber that changes the rounding mode keeps it across the
// threads it runs on, and doesn't leak it to them.
#pragma once

extern "C" void gopp_switch_context(void** save, void* to) noexcept;

namespace gopp::runtime {

// Saves the running context in *save and resumes to, which must come from
// makeContext or from an earlier switchContext's save.
inline void switchContext(void** save, void* to) noexcept { gopp_switch_context(save, to); }

// Lays out a context on the stack that ends at hi which, switched to,
// calls fn(arg) on that stack. fn must not return: it ends by switching
// away for good. Frame-pointer and CFI unwinds both stop at fn's frame.
void* makeContext(void* hi, void (*fn)(void*), void* arg) noexcept;

}  // namespace gopp::runtime
