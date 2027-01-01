#pragma once

#include <stdint.h>

/*
 * Virtual machines of user programs (SYS_HVM, rat/hvm.h,
 * docs/virtual-machines.md). hvm.c.
 */

struct process;

int64_t hvm_sys(struct process *self, uint64_t op, uint64_t a, uint64_t b);

/* The program touched addr: 1 if it is its guest's memory, and the page is
   there now. Interrupts off. */
int hvm_fault(struct process *p, uint64_t addr);
/* Is any of [start, end) in p the guest's memory? The end of the first such
   piece, else 0. */
uint64_t hvm_overlap_end(struct process *p, uint64_t start, uint64_t end);

/* fork: the child's copy of the page tables loses the guest's pages (a
   guest is not inherited). */
void hvm_fork(struct process *parent, uint64_t child_pml4);
/* The process ends, or becomes another program: its guest goes. The page
   tables that map the memory go too, right after this. */
void hvm_process_exit(struct process *p);
