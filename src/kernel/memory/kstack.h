#pragma once

#include <stdint.h>

/*
 * Kernel stacks for tasks, each with an unmapped guard page below it: a
 * task that overflows its stack faults at once (a double fault, reported
 * as a stack overflow) instead of quietly overwriting whatever heap block
 * lay below its stack.
 */
#define KSTACK_BASE ((uint64_t)0xFFFFA10000000000)  /* a kernel-half PML4 slot of its own */
#define KSTACK_SLOT ((uint64_t)64 << 10)            /* per stack: guard + stack, rest unmapped */
#define KSTACK_SLOTS 16384                          /* 1 GiB of address space */

/* `size` bytes of stack (a multiple of 4 KiB, below KSTACK_SLOT): the
   lowest address, or NULL when out of memory or slots. */
uint8_t *kstack_alloc(uint64_t size);
void kstack_free(uint8_t *stack, uint64_t size);

/* Is `addr` in the guard page of some task's stack? */
int kstack_is_guard(uint64_t addr);
