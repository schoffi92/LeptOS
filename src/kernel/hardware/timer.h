#pragma once
#include <stdint.h>

/*
 * Time: a tick, and a clock.
 *
 * The tick is an interrupt TIMER_HZ times a second that drives the
 * scheduler and every timeout (sleeps, IPC and futex deadlines count
 * ticks). It comes from the local APIC's timer, or the PIT when there is
 * no local APIC.
 *
 * The clock is the time since boot in nanoseconds (SYS_CLOCK): read from
 * the HPET's counter or the ACPI PM timer when there is one, so finer than
 * a tick; otherwise counted in ticks.
 *
 * Kernel command line, for machines that need it (and for tests):
 *   timer=pit      the PIT gives the tick even with a local APIC
 *   clock=pmtimer  the ACPI PM timer, not the HPET
 *   clock=tick     count ticks, no counter
 *   nopit          never touch the PIT (as on a chipset that gates it off)
 */
#define TIMER_HZ 100

/* Choose and start both (after acpi_init, lapic_init, pic_init; before
   interrupts are let in). */
void timer_init(const char *cmdline);

/* Ticks since boot, and their rate. */
uint64_t timer_ticks(void);
uint32_t timer_hz(void);

/* Nanoseconds since boot. */
uint64_t timer_ns(void);

/* Say in the boot log what was chosen: "Timer: local APIC timer at 100 Hz
   (measured on the HPET), clock: HPET (14.318 MHz)". */
void timer_report(void);

/* The local APIC timer's input clock (the bus or crystal clock) in Hz: as
   CPU 0 measured it, or (this_core) measured now on the calling core,
   without touching anything another core uses (smp.c). 0: not known. */
uint64_t timer_apic_hz(int this_core);

/* 1 if timer_ns() moves with interrupts off (the HPET or the PM timer, not
   counted ticks): for waiting inside a panic. */
int timer_clock_runs_alone(void);

/* What gives the time, for hwreport (SYS_HWINFO): the clock's name and
   rate, the tick's source, and what the tick was measured on (or ""). */
void timer_sources(const char **clock, uint64_t *clock_rate, const char **tick,
                   const char **measured);
