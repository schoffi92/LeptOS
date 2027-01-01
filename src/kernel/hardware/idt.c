#include "idt.h"
#include "gdt.h"
#include "lapic.h"
#include "isr.h"
#include "smp.h"

_Static_assert(sizeof(struct idt_entry) == 16, "IDT entry must be 16 bytes");
_Static_assert(sizeof(struct idt_ptr) == 10, "IDT pointer must be 10 bytes");

/* Defined in asm/idt.asm */
extern void idt_load(const struct idt_ptr *ptr);
extern void isr_unexpected(void);

/* Defined in asm/isr.asm */
extern void (*const isr_stub_table[ISR_STUB_COUNT])(void);
extern void isr_128(void);
extern void isr_spurious(void);
extern void isr_240(void), isr_241(void), isr_242(void);

static struct idt_entry idt[IDT_ENTRIES] __attribute__((aligned(16)));
static struct idt_ptr idtr;

void idt_set_gate(uint8_t vector, void (*handler)(void), uint8_t type_attr)
{
    uint64_t addr = (uint64_t)handler;
    struct idt_entry *e = &idt[vector];

    e->offset_low  = (uint16_t)(addr & 0xFFFF);
    e->selector    = IDT_KERNEL_CS;
    e->ist         = 0;
    e->type_attr   = type_attr;
    e->offset_mid  = (uint16_t)((addr >> 16) & 0xFFFF);
    e->offset_high = (uint32_t)(addr >> 32);
    e->reserved    = 0;
}

void idt_set_ist(uint8_t vector, uint8_t ist)
{
    idt[vector].ist = ist & 7;
}

void idt_init(void)
{
    /* CPU exceptions 0..31, PIC IRQs 32..47 and MSIs 48..63 go through
       asm/isr.asm. */
    for (int v = 0; v < ISR_STUB_COUNT; v++)
        idt_set_gate((uint8_t)v, isr_stub_table[v], IDT_INTERRUPT_GATE);

    /* Vectors 64..255 (but the syscall) have no handlers: a stray
       interrupt there is noted and ignored (hardware/isr.c). */
    for (int v = ISR_STUB_COUNT; v < IDT_ENTRIES; v++)
        idt_set_gate((uint8_t)v, isr_unexpected, IDT_INTERRUPT_GATE);

    /* The local APIC's spurious interrupt: ignored (hardware/lapic.h). */
    idt_set_gate(LAPIC_SPURIOUS_VECTOR, isr_spurious, IDT_INTERRUPT_GATE);

    /* Between the processors (hardware/smp.h). */
    idt_set_gate(IPI_RESCHED_VECTOR, isr_240, IDT_INTERRUPT_GATE);
    idt_set_gate(IPI_FLUSH_VECTOR, isr_241, IDT_INTERRUPT_GATE);
    idt_set_gate(AP_TICK_VECTOR, isr_242, IDT_INTERRUPT_GATE);

    /* System calls: the only vector user code may raise on purpose. */
    idt_set_gate(SYSCALL_VECTOR, isr_128, IDT_USER_INTERRUPT_GATE);

    /* A double fault often means the current stack is unusable: always run
       its handler on the separate IST stack set up in gdt.c. */
    idt_set_ist(8, IST_DOUBLE_FAULT);

    idtr.limit = sizeof(idt) - 1;
    idtr.base  = (uint64_t)idt;
    idt_load(&idtr);
}

void idt_load_cpu(void)
{
    idt_load(&idtr);
}