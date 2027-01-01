#pragma once

#include <stdint.h>

#define IDT_ENTRIES   256
#define IDT_KERNEL_CS 0x08  /* kernel code selector from the GDT in start.asm */
#define ISR_STUB_COUNT 64   /* stubs in asm/isr.asm: 32 exceptions, 16 IRQs, 16 MSIs */

/*
 * type_attr byte: P (bit 7) | DPL (bits 5-6) | 0 (bit 4) | gate type (bits 0-3)
 *   present, ring 0, interrupt gate (0xE): 1 00 0 1110b = 0x8E
 *   present, ring 0, trap gate      (0xF): 1 00 0 1111b = 0x8F
 */
#define IDT_INTERRUPT_GATE 0x8E
#define IDT_TRAP_GATE      0x8F
/*   present, ring 3, interrupt gate: 1 11 0 1110b = 0xEE
 *   DPL 3 lets user code trigger the vector with "int n"; with DPL 0 the
 *   same instruction from ring 3 raises a General Protection Fault. */
#define IDT_USER_INTERRUPT_GATE 0xEE

#define SYSCALL_VECTOR 0x80

/* 64-bit IDT gate descriptor (Intel SDM Vol. 3A, 6.14.1). */
struct idt_entry {
    uint16_t offset_low;   /* handler address bits 0..15  */
    uint16_t selector;     /* code segment selector       */
    uint8_t  ist;          /* bits 0..2: IST index, rest 0 */
    uint8_t  type_attr;    /* P, DPL, gate type           */
    uint16_t offset_mid;   /* handler address bits 16..31 */
    uint32_t offset_high;  /* handler address bits 32..63 */
    uint32_t reserved;     /* must be 0                   */
} __attribute__((packed));

/* Operand of the lidt instruction. */
struct idt_ptr {
    uint16_t limit;        /* size of the table in bytes - 1 */
    uint64_t base;         /* linear address of the table    */
} __attribute__((packed));

void idt_init(void);
/* Another core loads the same IDT (smp.c). */
void idt_load_cpu(void);
void idt_set_gate(uint8_t vector, void (*handler)(void), uint8_t type_attr);

/* Make a vector always switch to TSS stack IST<ist> (1..7, 0 = off). */
void idt_set_ist(uint8_t vector, uint8_t ist);
