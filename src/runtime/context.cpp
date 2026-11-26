#include "context.hpp"

#include <cstdint>

// gopp_switch_context(void** save, void* to) and gopp_context_start, the
// first code a new context runs. The frame that makeContext lays out is the
// one the switch pops, with fn and arg in callee-saved registers, a zero
// frame pointer, and gopp_context_start as the return address.

#if defined(__x86_64__)

#if defined(__CET__) && (__CET__ & 2)
#error "the fiber switch doesn't keep a shadow stack (-fcf-protection=return)"
#endif

// Frame, from the saved stack pointer up: MXCSR and the x87 control word
// (8 bytes), r15, r14, r13, r12, rbx, rbp, the return address.
asm(R"(
    .text
    .globl  gopp_switch_context
    .hidden gopp_switch_context
    .type   gopp_switch_context, @function
    .p2align 4
gopp_switch_context:
    .cfi_startproc
    endbr64
    pushq   %rbp
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbp, 0
    pushq   %rbx
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %rbx, 0
    pushq   %r12
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r12, 0
    pushq   %r13
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r13, 0
    pushq   %r14
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r14, 0
    pushq   %r15
    .cfi_adjust_cfa_offset 8
    .cfi_rel_offset %r15, 0
    subq    $8, %rsp
    .cfi_adjust_cfa_offset 8
    stmxcsr (%rsp)
    fnstcw  4(%rsp)

    movq    %rsp, (%rdi)
    movq    %rsi, %rsp

    ldmxcsr (%rsp)
    fldcw   4(%rsp)
    addq    $8, %rsp
    .cfi_adjust_cfa_offset -8
    popq    %r15
    .cfi_adjust_cfa_offset -8
    popq    %r14
    .cfi_adjust_cfa_offset -8
    popq    %r13
    .cfi_adjust_cfa_offset -8
    popq    %r12
    .cfi_adjust_cfa_offset -8
    popq    %rbx
    .cfi_adjust_cfa_offset -8
    popq    %rbp
    .cfi_adjust_cfa_offset -8
    ret
    .cfi_endproc
    .size   gopp_switch_context, .-gopp_switch_context

    .globl  gopp_context_start
    .hidden gopp_context_start
    .type   gopp_context_start, @function
    .p2align 4
gopp_context_start:
    .cfi_startproc
    .cfi_undefined %rip
    endbr64
    movq    %r13, %rdi
    callq   *%r12
    ud2
    .cfi_endproc
    .size   gopp_context_start, .-gopp_context_start
)");

#elif defined(__aarch64__)

// Frame, 160 bytes from the saved stack pointer up: d8-d15, x19-x28, then
// x29 (the frame pointer) and x30 (the return address). hint #34 is
// "bti c", a no-op without branch protection.
asm(R"(
    .text
    .globl  gopp_switch_context
    .hidden gopp_switch_context
    .type   gopp_switch_context, %function
    .p2align 4
gopp_switch_context:
    .cfi_startproc
    hint    #34
    sub     sp, sp, #0xa0
    .cfi_adjust_cfa_offset 0xa0
    stp     d8,  d9,  [sp, #0x00]
    stp     d10, d11, [sp, #0x10]
    stp     d12, d13, [sp, #0x20]
    stp     d14, d15, [sp, #0x30]
    stp     x19, x20, [sp, #0x40]
    stp     x21, x22, [sp, #0x50]
    stp     x23, x24, [sp, #0x60]
    stp     x25, x26, [sp, #0x70]
    stp     x27, x28, [sp, #0x80]
    stp     x29, x30, [sp, #0x90]
    .cfi_rel_offset x29, 0x90
    .cfi_rel_offset x30, 0x98

    mov     x9, sp
    str     x9, [x0]
    mov     sp, x1

    ldp     d8,  d9,  [sp, #0x00]
    ldp     d10, d11, [sp, #0x10]
    ldp     d12, d13, [sp, #0x20]
    ldp     d14, d15, [sp, #0x30]
    ldp     x19, x20, [sp, #0x40]
    ldp     x21, x22, [sp, #0x50]
    ldp     x23, x24, [sp, #0x60]
    ldp     x25, x26, [sp, #0x70]
    ldp     x27, x28, [sp, #0x80]
    ldp     x29, x30, [sp, #0x90]
    add     sp, sp, #0xa0
    .cfi_adjust_cfa_offset -0xa0
    ret
    .cfi_endproc
    .size   gopp_switch_context, .-gopp_switch_context

    .globl  gopp_context_start
    .hidden gopp_context_start
    .type   gopp_context_start, %function
    .p2align 4
gopp_context_start:
    .cfi_startproc
    .cfi_undefined x30
    hint    #34
    mov     x0, x20
    blr     x19
    brk     #0
    .cfi_endproc
    .size   gopp_context_start, .-gopp_context_start
)");

#else
#error "no fiber context switch for this architecture"
#endif

extern "C" void gopp_context_start() noexcept;

namespace gopp::runtime {

void* makeContext(void* hi, void (*fn)(void*), void* arg) noexcept {
    auto top = reinterpret_cast<uintptr_t>(hi) & ~uintptr_t{15};
    auto* sp = reinterpret_cast<uint64_t*>(top);
    auto start = reinterpret_cast<uint64_t>(&gopp_context_start);
#if defined(__x86_64__)
    // The return address sits just below the 16-byte aligned top, so that
    // gopp_context_start's call enters fn as any call does.
    uint32_t mxcsr = __builtin_ia32_stmxcsr();
    uint16_t fpucw;
    asm volatile("fnstcw %0" : "=m"(fpucw));
    sp -= 8;
    sp[7] = start;                                // return address
    sp[6] = 0;                                    // rbp
    sp[5] = 0;                                    // rbx
    sp[4] = reinterpret_cast<uint64_t>(fn);       // r12
    sp[3] = reinterpret_cast<uint64_t>(arg);      // r13
    sp[2] = 0;                                    // r14
    sp[1] = 0;                                    // r15
    sp[0] = mxcsr | uint64_t{fpucw} << 32;
#else
    sp -= 20;
    for (int i = 0; i < 20; i++) sp[i] = 0;
    sp[8] = reinterpret_cast<uint64_t>(fn);   // x19
    sp[9] = reinterpret_cast<uint64_t>(arg);  // x20
    sp[18] = 0;                               // x29
    sp[19] = start;                           // x30
#endif
    return sp;
}

}  // namespace gopp::runtime
