#pragma once

#include <stdint.h>
#include "isr.h"

/*
 * Interrupt numbers, as drivers see them:
 *   0..15   the 8259 PIC's lines (vectors 32..47), level-triggered and shared;
 *   16..31  MSI interrupts (vectors 48..63), one device each, edge-triggered,
 *           delivered by the local APIC.
 * IRQ n always arrives on vector 32 + n.
 */
#define IRQ_COUNT     32
#define IRQ_MSI_FIRST 16
#define IRQ_VECTOR(irq) (32 + (irq))

typedef void (*irq_handler_t)(struct interrupt_frame *frame);

/* Install a handler for IRQ 0..31; a PIC line is also unmasked. */
void irq_register(uint8_t irq, irq_handler_t handler);

/* A free MSI interrupt number (16..31), or -1 when all are taken. */
int irq_msi_alloc(void);
int irq_is_msi(uint8_t irq);        /* allocated by irq_msi_alloc */

/* Called by isr_handler for vectors 32..63. */
void irq_dispatch(struct interrupt_frame *frame);

/* Who it is for, as /proc/interrupts shows it: a driver's name (added to
   those already there, for a shared line), "timer". */
void irq_add_name(uint8_t irq, const char *name);

/* Which processor takes an MSI (docs/interrupts.md). A PIC line always
   comes to CPU 0; an MSI goes where its message is addressed, and the
   code that set it up says how to address it again: retarget(ctx, APIC
   ID). irq_spread() deals the MSIs out over the processors that run
   tasks, CPU 1 first (CPU 0 has the tick and the PIC lines); one set up
   after that gets the next in the deal at once. */
typedef void (*irq_retarget_t)(void *ctx, uint32_t apic_id);
void irq_set_retarget(uint8_t irq, irq_retarget_t retarget, void *ctx);
void irq_spread(void);

/* SYS_IRQINFO (rat/cpuinfo.h): the index-th interrupt in use. */
struct rat_irq;
int irq_info(uint64_t index, struct rat_irq *out);
