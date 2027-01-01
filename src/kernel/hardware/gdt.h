#pragma once

#include <stdint.h>

/*
 * Segment selectors. A selector is (GDT index * 8) | requested privilege
 * level, so ring 3 code uses the user selectors with the low bits set to 3.
 *
 * User data comes before user code on purpose: the syscall/sysret
 * instructions (used later) require user SS = base + 8 and CS = base + 16.
 */
#define GDT_KERNEL_CODE 0x08
#define GDT_KERNEL_DATA 0x10
#define GDT_USER_DATA   0x18    /* use as 0x1B (| 3) */
#define GDT_USER_CODE   0x20    /* use as 0x23 (| 3) */
#define GDT_TSS         0x28    /* 16-byte descriptor: occupies 0x28 and 0x30 */

/* IST slot used for the double fault handler (1..7, 0 = no stack switch). */
#define IST_DOUBLE_FAULT 1

/* 64-bit Task State Segment (Intel SDM Vol. 3A, 8.7). Only stack pointers
   are used in long mode; there is no hardware task switching any more. */
struct tss {
    uint32_t reserved0;
    uint64_t rsp[3];            /* stack for interrupts arriving in ring 0..2 code */
    uint64_t reserved1;
    uint64_t ist[7];            /* IST1..IST7 */
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;        /* offset of the I/O permission bitmap */
} __attribute__((packed));

void gdt_init(void);

/* Another core's own GDT and TSS (smp.c): loaded on that core, with its
   own double-fault stack. */
void gdt_init_cpu(int cpu, uint64_t double_fault_stack_top);

/* Stack the CPU switches to when an interrupt arrives in user mode.
   (CPU 0's, the only one that runs tasks before the SMP scheduler.) */
void tss_set_kernel_stack(uint64_t rsp0);

/* Allow or deny ring 3 the I/O ports [first, first + count). */
void tss_set_io_ports(uint16_t first, uint16_t count, int allowed);
