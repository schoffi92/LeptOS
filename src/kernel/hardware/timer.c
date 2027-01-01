/*
 * timer.c: the tick and the clock (timer.h).
 *
 * Clock sources, best first:
 *   HPET           the "high precision event timer" (ACPI table "HPET"): a
 *                  32- or 64-bit counter at 10 MHz or more, memory-mapped;
 *   ACPI PM timer  a 24- or 32-bit counter at 3.579545 MHz, an I/O port the
 *                  FADT names; on every ACPI machine;
 *   ticks          when there is neither.
 * A counter narrower than 64 bits wraps (a 24-bit PM timer every 4.7 s):
 * clock_read is called on every tick, far more often than that, and adds
 * up what passed since the last call, so the clock keeps counting.
 *
 * The tick: the local APIC timer, measured against the clock (or the PIT's
 * channel 2 when there is no counter) and started periodic on one of the
 * MSI interrupt slots, which the local APIC acknowledges like any MSI. The
 * PIT's channel 0 on IRQ 0 when there is no local APIC, or with timer=pit.
 */
#include "timer.h"
#include "acpi.h"
#include "lapic.h"
#include "pit.h"
#include "pic.h"
#include "irq.h"
#include "io.h"
#include "cpu.h"
#include "../kernel.h"
#include "../memory/vmm.h"
#include "../process/sched.h"

enum clock_kind { CLOCK_TICK, CLOCK_PMTIMER, CLOCK_HPET };

static enum clock_kind clock_kind;
static uint64_t clock_hz;               /* the counter's rate */
static uint64_t clock_mask;             /* its width: all ones up to its top bit */
static volatile uint64_t *hpet_counter; /* HPET: the main counter register */
static uint16_t pm_port;                /* PM timer: its I/O port */
static uint64_t last_raw;               /* the counter at the last clock_read */
static uint64_t total_counts;           /* counts since the clock started */

/* Written by the tick handler, read by everyone else: volatile stops the
   compiler from caching it in a register. A 64-bit aligned load or store is
   atomic on x86-64, so readers never see half an update. */
static volatile uint64_t ticks;
static uint32_t tick_hz = TIMER_HZ;
static int tick_lapic;                  /* the local APIC gives the tick (else the PIT) */
static const char *tick_how = "";       /* what the APIC timer was measured on */

/* ---- The command line ------------------------------------------------------ */

static int has_word(const char *line, const char *word)
{
    for (const char *h = line; *h; h++) {
        if (h != line && h[-1] != ' ')
            continue;
        const char *a = h, *w = word;
        while (*w && *a == *w) {
            a++;
            w++;
        }
        if (!*w && (*a == ' ' || *a == '\0'))
            return 1;
    }
    return 0;
}

/* ---- Clock sources --------------------------------------------------------- */

static uint64_t raw_counter(void)
{
    switch (clock_kind) {
    case CLOCK_HPET:
        return *hpet_counter & clock_mask;
    case CLOCK_PMTIMER:
        return inl(pm_port) & clock_mask;
    default:
        return ticks;
    }
}

/* Counts since the clock started, the wrap taken care of. */
static uint64_t clock_read(void)
{
    uint64_t flags = irq_save();
    uint64_t raw = raw_counter();
    total_counts += (raw - last_raw) & clock_mask;
    last_raw = raw;
    uint64_t c = total_counts;
    irq_restore(flags);
    return c;
}

int timer_clock_runs_alone(void)
{
    return clock_kind != CLOCK_TICK;
}

uint64_t timer_ns(void)
{
    if (!clock_hz)
        return 0;                       /* before timer_init (an early panic) */
    uint64_t c = clock_read();
    /* c * 1e9 / hz without overflowing 64 bits: the whole seconds, then
       the rest (below hz, and hz * 1e9 fits). */
    return c / clock_hz * 1000000000ull + c % clock_hz * 1000000000ull / clock_hz;
}

struct acpi_hpet {
    struct acpi_sdt h;
    uint32_t block_id;
    struct acpi_gas base;
    uint8_t number;
    uint16_t min_tick;
    uint8_t page_protection;
} __attribute__((packed));

#define HPET_CAP        0x000           /* bits 63..32: the period in femtoseconds */
#define HPET_CAP_64BIT  (1ull << 13)
#define HPET_CONF       0x010
#define HPET_CONF_ENABLE 1ull
#define HPET_CONF_LEGACY 2ull
#define HPET_COUNTER    0x0F0

/* A counter that does not move is no clock (some firmware leaves one dead). */
static int counter_moves(void)
{
    uint64_t a = raw_counter();
    for (int i = 0; i < 100000; i++) {
        io_wait();
        if (raw_counter() != a)
            return 1;
    }
    return 0;
}

static int try_hpet(void)
{
    const struct acpi_hpet *t = (const struct acpi_hpet *)acpi_find("HPET");
    if (!t || t->h.length < sizeof *t || t->base.space != 0 || !t->base.addr)
        return 0;
    volatile uint64_t *regs = vmm_map_mmio(t->base.addr, 1024);
    if (!regs)
        return 0;
    uint64_t cap = regs[HPET_CAP / 8];
    uint64_t period_fs = cap >> 32;
    if (period_fs == 0 || period_fs > 100000000ull)     /* the spec: at most 100 ns */
        return 0;
    /* On, counting, and the legacy routes (its timers in place of the PIT
       and the RTC) left off: only its counter is used. */
    regs[HPET_CONF / 8] = (regs[HPET_CONF / 8] & ~HPET_CONF_LEGACY) | HPET_CONF_ENABLE;
    hpet_counter = &regs[HPET_COUNTER / 8];
    clock_kind = CLOCK_HPET;
    clock_hz = 1000000000000000ull / period_fs;
    clock_mask = (cap & HPET_CAP_64BIT) ? ~0ull : 0xFFFFFFFFull;
    last_raw = raw_counter();
    if (!counter_moves()) {
        kprintf("Timer: the HPET's counter does not count; not used\n");
        clock_kind = CLOCK_TICK;
        return 0;
    }
    return 1;
}

static int try_pmtimer(void)
{
    const struct acpi_fadt *f = (const struct acpi_fadt *)acpi_find("FACP");
    if (!f || f->h.length < __builtin_offsetof(struct acpi_fadt, gpe0_blk) || !f->pm_tmr_blk ||
        f->pm_tmr_blk > 0xFFFF)
        return 0;
    pm_port = (uint16_t)f->pm_tmr_blk;
    clock_kind = CLOCK_PMTIMER;
    clock_hz = 3579545;
    clock_mask = (f->h.length > 112 && (f->flags & ACPI_FADT_TMR_VAL_EXT)) ? 0xFFFFFFFFull : 0xFFFFFFull;
    last_raw = raw_counter();
    if (!counter_moves()) {
        kprintf("Timer: the ACPI PM timer does not count; not used\n");
        clock_kind = CLOCK_TICK;
        return 0;
    }
    return 1;
}

/* ---- The tick -------------------------------------------------------------- */

static void tick(struct interrupt_frame *frame)
{
    (void)frame;
    ticks++;
    if (clock_kind != CLOCK_TICK)
        clock_read();       /* often enough that a narrow counter cannot wrap twice */
    sched_tick();           /* the time slice is over: switch after the EOI */
}

/* Wait 20 ms on the clock source: for measuring the APIC timer. */
#define MEASURE_US 20000

static void wait_on_clock(void *arg)
{
    (void)arg;
    uint64_t want = clock_hz * MEASURE_US / 1000000;
    uint64_t start = clock_read();
    while (clock_read() - start < want)
        ;
}

static void wait_on_pit(void *arg)
{
    *(int *)arg = pit_wait_us(MEASURE_US);
}

/* The local APIC timer's input clock in Hz, as CPU 0 measured it (0: not
   measured). */
static uint64_t apic_hz;

static int start_lapic_tick(int pit_allowed, const char **how)
{
    uint32_t counts;
    if (clock_kind != CLOCK_TICK) {
        counts = lapic_timer_measure(wait_on_clock, 0);
        *how = clock_kind == CLOCK_HPET ? "measured on the HPET" : "measured on the PM timer";
    } else if (pit_allowed) {
        int ok = 0;
        counts = lapic_timer_measure(wait_on_pit, &ok);
        if (!ok) {
            kprintf("Timer: the PIT does not count (gated off?)\n");
            return 0;
        }
        *how = "measured on the PIT";
    } else {
        return 0;                       /* nothing to measure it on */
    }
    uint64_t per_tick = (uint64_t)counts * 1000000 / MEASURE_US / TIMER_HZ;
    apic_hz = (uint64_t)counts * 1000000 / MEASURE_US * 16;     /* counts at clock / 16 */
    if (per_tick < 100 || per_tick > 0xFFFFFFFFull) {
        kprintf("Timer: the local APIC timer counts %u in 20 ms: not used\n", counts);
        return 0;
    }
    int irq = irq_msi_alloc();
    if (irq < 0)
        return 0;
    irq_register((uint8_t)irq, tick);
    irq_add_name((uint8_t)irq, "timer");
    lapic_timer_periodic((uint8_t)IRQ_VECTOR(irq), (uint32_t)per_tick);
    return 1;
}

void timer_init(const char *cmdline)
{
    int pit_allowed = !has_word(cmdline, "nopit");

    /* The clock. */
    clock_kind = CLOCK_TICK;
    clock_hz = TIMER_HZ;
    clock_mask = ~0ull;
    if (!has_word(cmdline, "clock=tick")) {
        if (has_word(cmdline, "clock=pmtimer") || !try_hpet())
            try_pmtimer();
    }

    /* The tick. */
    tick_lapic = lapic_ok() && !has_word(cmdline, "timer=pit") && start_lapic_tick(pit_allowed, &tick_how);
    if (!tick_lapic) {
        if (!pit_allowed)
            kprintf("Timer: nopit, but nothing else can give the tick: the PIT it is\n");
        tick_hz = pit_start(TIMER_HZ);
        irq_register(0, tick);
        irq_add_name(0, "timer");
    }
    if (clock_kind == CLOCK_TICK) {     /* counted in ticks, at their real rate */
        clock_hz = tick_hz;
        last_raw = 0;
    }
}

/* Wait MEASURE_US on the raw counter, touching nothing shared: another
   core may measure while CPU 0 reads the clock. */
static void wait_on_raw(void *arg)
{
    (void)arg;
    uint64_t want = clock_hz * MEASURE_US / 1000000;
    uint64_t start = raw_counter();
    while (((raw_counter() - start) & clock_mask) < want)
        __builtin_ia32_pause();
}

uint64_t timer_apic_hz(int this_core)
{
    if (!this_core || clock_kind == CLOCK_TICK || !lapic_ok())
        return apic_hz;
    uint32_t counts = lapic_timer_measure(wait_on_raw, 0);
    return (uint64_t)counts * 1000000 / MEASURE_US * 16;
}

void timer_report(void)
{
    if (tick_lapic)
        kprintf("Timer: local APIC timer at %u Hz (%s), ", tick_hz, tick_how);
    else
        kprintf("Timer: PIT at %u Hz, ", tick_hz);
    if (clock_kind == CLOCK_TICK)
        kprintf("clock: counted in ticks\n");
    else
        kprintf("clock: %s (%lu.%03lu MHz)\n", clock_kind == CLOCK_HPET ? "HPET" : "ACPI PM timer",
                clock_hz / 1000000, clock_hz / 1000 % 1000);
}

void timer_sources(const char **clock, uint64_t *clock_rate, const char **tick,
                   const char **measured)
{
    *clock = clock_kind == CLOCK_HPET ? "HPET" : clock_kind == CLOCK_PMTIMER ? "ACPI PM timer"
           : "counted ticks";
    *clock_rate = clock_kind == CLOCK_TICK ? tick_hz : clock_hz;
    *tick = tick_lapic ? "local APIC timer" : "PIT";
    *measured = tick_lapic ? tick_how : "";
}

uint64_t timer_ticks(void)
{
    return ticks;
}

uint32_t timer_hz(void)
{
    return tick_hz;
}

