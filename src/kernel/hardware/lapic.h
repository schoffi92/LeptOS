#pragma once

#include <stdint.h>

/*
 * The local APIC: the interrupt controller inside the CPU. LeptOS still takes
 * the timer and the legacy device lines through the 8259 PIC, which reaches
 * the CPU through the local APIC's LINT0 pin ("virtual wire"). The local APIC
 * is switched on for one more source: message-signalled interrupts (MSI),
 * which a PCI device raises by writing to the APIC's address, with no wire
 * and no routing for the firmware to get wrong.
 */

#define LAPIC_SPURIOUS_VECTOR 0xFF

/* Switch the local APIC on (virtual wire for the PIC kept). Returns 1 if it
   is usable, 0 if not (then MSI is not offered). */
int lapic_init(void);
int lapic_ok(void);

/* Its ID: where an MSI message is addressed. */
uint32_t lapic_id(void);

/* End of an interrupt the local APIC delivered (an MSI). Not for the PIC's
   interrupts: those come through LINT0 as ExtINT, which needs no EOI here. */
void lapic_eoi(void);

/* How many APIC timer counts (at its clock / 16) pass while wait(arg)
   runs; 0 without a usable local APIC. */
uint32_t lapic_timer_measure(void (*wait)(void *), void *arg);

/* Raise `vector` every `count` APIC timer counts, for good. */
void lapic_timer_periodic(uint8_t vector, uint32_t count);

/* Is the APIC in x2APIC mode (32-bit IDs, registers as MSRs)? */
int lapic_x2apic(void);

/* Starting another core (smp.c): an INIT IPI, then a Startup IPI whose
   vector is the page (below 1 MiB) it starts at. Return 0, or -1 when the
   local APIC did not take the message. */
int lapic_send_init(uint32_t apic_id);
int lapic_send_sipi(uint32_t apic_id, uint8_t page);

/* An interrupt on `vector` to another core (smp.c's IPIs), and an NMI (a
   panic stops the others). 0, or -1 when not sent. */
int lapic_send_fixed(uint32_t apic_id, uint8_t vector);
int lapic_send_nmi(uint32_t apic_id);

/* On a core other than the first: switch its own local APIC on, in the
   first core's mode, every entry masked, LINT1 as NMI. LINT0 stays masked:
   the PIC's interrupts go to the first core only. */
void lapic_ap_init(void);
