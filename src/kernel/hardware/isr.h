#pragma once

#include <stdint.h>

/*
 * CPU state saved on the stack by asm/isr.asm, in memory order: lowest
 * address (the last thing pushed, r15) first. isr_common passes its
 * address to isr_handler().
 */
struct interrupt_frame {
    /* pushed by isr_common (reverse push order) */
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rbp, rdi, rsi, rdx, rcx, rbx, rax;

    /* pushed by the stub */
    uint64_t vector;
    uint64_t error_code;    /* real error code, or 0 pushed by the stub */

    /* pushed by the CPU */
    uint64_t rip, cs, rflags, rsp, ss;
};

/* The vector isr_unexpected reports for any of 64..254 that nothing uses. */
#define ISR_UNEXPECTED_VECTOR 64

void isr_handler(struct interrupt_frame *frame);

/* Leave the kernel through the end of the interrupt path, with the
   registers in *frame (a forked child's first return to user mode: the
   parent's state at fork). frame must be on the current kernel stack; what
   lies below it is abandoned. Does not return. */
void isr_return_to_user(struct interrupt_frame *frame) __attribute__((noreturn));
