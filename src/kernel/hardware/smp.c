/*
 * smp.c - the other cores (smp.h, docs/smp.md).
 *
 * Starting a core ("application processor", AP) is the same dance on every
 * x86 PC since the 1990s (Intel's MultiProcessor Specification, B.4):
 *   1. an INIT IPI: the core resets and waits;
 *   2. 10 ms later, a Startup IPI (SIPI) with vector V: the core starts in
 *      real mode at physical address V * 4096;
 *   3. if it has not said it started 1 ms later, one more SIPI (older
 *      cores could miss the first).
 * The page at V * 4096 holds asm/trampoline.asm's code: it takes the core
 * to long mode on a small set of page tables made here (the kernel half of
 * the kernel's PML4, plus the first 1 GiB at its own address so the page
 * keeps running when paging goes on), then to ap_main below on its own
 * stack. ap_main loads the kernel's own page tables, its GDT and TSS, the
 * IDT, the FPU and protection settings, and its local APIC, measures its
 * APIC timer and says it is online. One core at a time: they share the
 * page and its slots. Each then waits for smp_start_scheduling and joins
 * the scheduler (sched_cpu_join) under the big kernel lock.
 *
 * Also here: the big kernel lock, and the interrupts the cores send each
 * other (IPIs): reschedule, TLB shootdown, and the NMI that stops them all
 * when one panics.
 */

#include "smp.h"
#include "virt.h"
#include "../process/sched.h"
#include "acpi.h"
#include "cpu.h"
#include "cpuprot.h"
#include "fpu.h"
#include "gdt.h"
#include "idt.h"
#include "lapic.h"
#include "timer.h"
#include "irq.h"
#include "../kernel.h"
#include "../memory/kstack.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

#define MSR_GS_BASE         0xC0000101
#define MSR_KERNEL_GS_BASE  0xC0000102  /* swapgs trades GS base with this */
#define KERNEL_HALF         0xFFFF800000000000ull

struct cpu cpus[SMP_MAX_CPUS];
static int ncpus = 1;           /* listed (enabled) by the firmware; CPU 0 at least */
static volatile int online = 1;
static volatile int joined = 1; /* run tasks: CPU 0, and those that joined */
static volatile int go;         /* smp_start_scheduling */
static int settled;             /* cores past joining: joined, or halted */

/* ---- The time stamp counter --------------------------------------------- */

/*
 * Each core has its own TSC, counting at the same rate on a modern
 * processor ("invariant": CPUID 0x80000007, EDX bit 8), but each started
 * when its core did, so they need not agree. As a core starts it and CPU
 * 0 bounce a flag 16 times. Each round the core reads its TSC (t0), asks,
 * CPU 0 answers with its own TSC (b), the core reads again (t1). CPU 0
 * read b somewhere between t0 and t1, so the core's TSC was ahead by
 * (t0 + t1) / 2 - b, give or take half the round trip. The fastest
 * round wins.
 *
 * The clock itself stays one counter all cores read (the HPET or the PM
 * timer, under the big kernel lock), so it is the same on every core
 * whatever the TSCs say; this measures whether a TSC could serve instead.
 */
#define TSC_ROUNDS 16

static uint64_t tsc_hz;
static int tsc_invariant;
static volatile uint64_t sync_ask, sync_answer, sync_tsc;

uint64_t smp_tsc_hz(void)
{
    return tsc_hz;
}

int smp_tsc_invariant(void)
{
    return tsc_invariant;
}

/* On CPU 0, once: is it invariant, and its rate against the clock (10 ms). */
static void tsc_measure(void)
{
    uint32_t a, b, c, d;
    cpuid(0x80000000u, &a, &b, &c, &d);
    if (a >= 0x80000007u) {
        cpuid(0x80000007u, &a, &b, &c, &d);
        tsc_invariant = (d >> 8) & 1;
    }
    if (!timer_clock_runs_alone())
        return;                         /* nothing to measure it on */
    uint64_t n0 = timer_ns(), t0 = rdtsc(), n1;
    do {
        n1 = timer_ns();
    } while (n1 - n0 < 10000000ull);
    uint64_t t1 = rdtsc();
    tsc_hz = (t1 - t0) * 1000000000ull / (n1 - n0);
}

static int64_t cycles_to_ns(int64_t cycles)
{
    if (!tsc_hz)
        return 0;
    int64_t sign = cycles < 0 ? -1 : 1;
    uint64_t c = (uint64_t)(cycles * sign);
    return sign * (int64_t)(c / tsc_hz * 1000000000ull + c % tsc_hz * 1000000000ull / tsc_hz);
}

/* The new core's side. */
static void tsc_sync_core(struct cpu *c)
{
    uint64_t best = ~0ull;
    int64_t offset = 0;
    for (uint64_t r = 1; r <= TSC_ROUNDS; r++) {
        uint64_t t0 = rdtsc();
        __atomic_store_n(&sync_ask, r, __ATOMIC_RELEASE);
        while (__atomic_load_n(&sync_answer, __ATOMIC_ACQUIRE) != r)
            __builtin_ia32_pause();
        uint64_t t1 = rdtsc(), b = sync_tsc;
        if (t1 - t0 < best) {
            best = t1 - t0;
            offset = (int64_t)(t0 + (t1 - t0) / 2 - b);
        }
    }
    c->tsc_offset_ns = cycles_to_ns(offset);
    c->tsc_error_ns = (uint64_t)cycles_to_ns((int64_t)(best / 2));
    __atomic_store_n(&sync_ask, 0, __ATOMIC_RELEASE);  /* done */
}

/* CPU 0's side: answer each round, give up after 100 ms of silence. */
static void tsc_sync_answer(void)
{
    for (uint64_t r = 1; r <= TSC_ROUNDS; r++) {
        uint64_t t = timer_ns();
        while (__atomic_load_n(&sync_ask, __ATOMIC_ACQUIRE) != r) {
            if (timer_ns() - t > 100000000ull)
                return;
            __builtin_ia32_pause();
        }
        sync_tsc = rdtsc();
        __atomic_store_n(&sync_answer, r, __ATOMIC_RELEASE);
    }
    uint64_t t = timer_ns();
    while (__atomic_load_n(&sync_ask, __ATOMIC_ACQUIRE) != 0 && timer_ns() - t < 100000000ull)
        __builtin_ia32_pause();
}

/* One line: the rate, and how far the farthest core is from CPU 0. */
static void report_tsc(void)
{
    int64_t worst = 0;
    uint64_t err = 0;
    for (int i = 1; i < ncpus; i++) {
        if (!cpus[i].online)
            continue;
        int64_t o = cpus[i].tsc_offset_ns < 0 ? -cpus[i].tsc_offset_ns : cpus[i].tsc_offset_ns;
        if (o >= worst) {
            worst = o;
            err = cpus[i].tsc_error_ns;
        }
    }
    if (!tsc_hz) {
        kprintf("SMP: TSC rate unknown (no clock to measure it on)%s\n",
                tsc_invariant ? ", invariant" : "");
        return;
    }
    kprintf("SMP: TSC %lu MHz%s; the cores within %ld ns of CPU 0 (give or take %lu)\n",
            tsc_hz / 1000000, tsc_invariant ? ", invariant" : ", not invariant", worst, err);
}

/* Every core that started is past joining: deal the MSIs out. */
static void settle(void)
{
    if (++settled == online - 1 && joined > 1)
        irq_spread();
}

int smp_cpu_count(void)
{
    return ncpus;
}

int smp_online_count(void)
{
    return online;
}

int smp_joined_count(void)
{
    return joined;
}

uint32_t smp_joined_mask(void)
{
    uint32_t m = 0;
    for (int i = 0; i < ncpus; i++)
        if (cpus[i].joined)
            m |= 1u << i;
    return m;
}

/* A core's GS base: its struct cpu. The kernel runs with it in GS; user
   code with its own (0) there, the kernel's put away in KERNEL_GS_BASE
   until swapgs on the way in (asm/isr.asm). */
static void set_gs(struct cpu *c)
{
    wrmsr(MSR_GS_BASE, (uint64_t)c);
    wrmsr(MSR_KERNEL_GS_BASE, 0);
}

void smp_early_init(void)
{
    for (int i = 0; i < SMP_MAX_CPUS; i++) {
        cpus[i].self = &cpus[i];
        cpus[i].index = i;
    }
    set_gs(&cpus[0]);
    cpus[0].joined = 1;
    kernel_lock();
}

/* ---- the big kernel lock ------------------------------------------------ */

/* A ticket lock: each comer takes the next number and waits until it is
   served, so the cores get it in the order they asked. The spin goes on
   with interrupts off (a handler wanting the lock on top of a waiter would
   wait behind itself), so it answers TLB shootdowns by hand. */
static volatile uint32_t lock_next, lock_owner;

void kernel_lock(void)
{
    uint64_t flags = irq_save();
    struct cpu *c = this_cpu();
    if (c->bkl)
        panic("kernel_lock: this processor holds it already");
    uint32_t ticket = __atomic_fetch_add(&lock_next, 1, __ATOMIC_RELAXED);
    while (__atomic_load_n(&lock_owner, __ATOMIC_ACQUIRE) != ticket) {
        smp_flush_service();
        __builtin_ia32_pause();
    }
    c->bkl = 1;
    irq_restore(flags);
}

void kernel_unlock(void)
{
    this_cpu()->bkl = 0;
    __atomic_store_n(&lock_owner, lock_owner + 1, __ATOMIC_RELEASE);
}

void kernel_relax(void)
{
    uint64_t flags = irq_save();
    kernel_unlock();
    __builtin_ia32_pause();
    kernel_lock();              /* behind anyone who was waiting */
    irq_restore(flags);
}

/* ---- interrupts between the cores --------------------------------------- */

void smp_resched(int cpu)
{
    struct cpu *c = &cpus[cpu];
    if (c == this_cpu())
        c->need_resched = 1;
    else if (c->joined)
        lapic_send_fixed(c->apic_id, IPI_RESCHED_VECTOR);
}

/* One shootdown at a time (the sender holds the big kernel lock). */
static volatile uint64_t flush_addr;

void smp_flush_service(void)
{
    struct cpu *c = this_cpu();
    if (!__atomic_load_n(&c->flush_pending, __ATOMIC_ACQUIRE))
        return;
    uint64_t addr = flush_addr;
    if (addr == SMP_FLUSH_ALL)
        write_cr3(read_cr3());
    else
        invlpg(addr);
    __atomic_store_n(&c->flush_pending, 0, __ATOMIC_RELEASE);
}

void smp_flush(uint64_t pml4, uint64_t addr)
{
    if (joined <= 1)
        return;
    struct cpu *me = this_cpu();
    if (!me->bkl)
        panic("smp_flush without the big kernel lock");
    int everywhere = addr != SMP_FLUSH_ALL && addr >= KERNEL_HALF;
    uint32_t sent = 0;
    flush_addr = addr;
    for (int i = 0; i < ncpus; i++) {
        struct cpu *c = &cpus[i];
        if (c == me || !c->joined || (!everywhere && c->pml4 != pml4))
            continue;
        __atomic_store_n(&c->flush_pending, 1, __ATOMIC_RELEASE);
        lapic_send_fixed(c->apic_id, IPI_FLUSH_VECTOR);
        sent |= 1u << i;
    }
    /* Each answers at once: from user mode or the idle halt it takes the
       IPI, and waiting for the lock it looks by itself. */
    for (int i = 0; i < ncpus; i++)
        if (sent & (1u << i))
            while (__atomic_load_n(&cpus[i].flush_pending, __ATOMIC_ACQUIRE))
                __builtin_ia32_pause();
}

static volatile int stopping;
static volatile int stopper;

int smp_stop_others(void)
{
    int me = this_cpu()->index;
    if (__atomic_exchange_n(&stopping, 1, __ATOMIC_ACQ_REL))
        return stopper == me;   /* a panic in the panic goes on; another core's: stop */
    stopper = me;
    for (int i = 0; i < ncpus; i++)
        if (i != me && cpus[i].online)
            lapic_send_nmi(cpus[i].apic_id);
    return 1;
}

void smp_nmi_check(void)
{
    if (stopping && stopper != this_cpu()->index)
        for (;;)
            __asm__ volatile("cli; hlt");
}

/* ---- this core's description ------------------------------------------- */

static void describe_core(struct cpu *c)
{
    uint32_t a, b, d, x;
    cpuid(0, &a, &b, &x, &d);
    uint32_t v[3] = { b, d, x };            /* "GenuineIntel": ebx, edx, ecx */
    memcpy(c->vendor, v, 12);
    c->vendor[12] = '\0';

    cpuid(1, &a, &b, &x, &d);
    uint32_t family = (a >> 8) & 0xF, model = (a >> 4) & 0xF;
    if (family == 0xF)
        family += (a >> 20) & 0xFF;
    if (family == 0x6 || family >= 0xF)
        model |= ((a >> 16) & 0xF) << 4;
    c->family = family;
    c->model = model;
    c->stepping = a & 0xF;

    c->brand[0] = '\0';
    cpuid(0x80000000, &a, &b, &x, &d);
    if (a >= 0x80000004) {
        uint32_t *w = (uint32_t *)c->brand;
        for (uint32_t leaf = 0; leaf < 3; leaf++)
            cpuid(0x80000002 + leaf, &w[leaf * 4], &w[leaf * 4 + 1], &w[leaf * 4 + 2], &w[leaf * 4 + 3]);
        c->brand[47] = '\0';
        /* Some CPUs pad the front with spaces. */
        int s = 0;
        while (c->brand[s] == ' ')
            s++;
        if (s)
            memmove(c->brand, c->brand + s, 48 - (size_t)s);
    }
}

/* ---- the MADT: which cores there are ----------------------------------- */

struct madt {
    struct acpi_sdt h;
    uint32_t lapic_addr;
    uint32_t flags;
    uint8_t entries[];
} __attribute__((packed));

#define MADT_LAPIC   0          /* processor local APIC: acpi id, apic id (8 bits), flags */
#define MADT_X2APIC  9          /* processor local x2APIC: apic id (32 bits), flags */
#define MADT_ENABLED 1u

static void add_cpu(uint32_t apic_id)
{
    for (int i = 0; i < ncpus; i++)
        if (cpus[i].apic_id == apic_id)
            return;             /* listed twice (as LAPIC and x2APIC) */
    if (ncpus >= SMP_MAX_CPUS) {
        kprintf("SMP: more than %d processors; the rest are left alone\n", SMP_MAX_CPUS);
        return;
    }
    if (apic_id > 0xFF && !lapic_x2apic())
        return;                 /* xAPIC cannot address it */
    cpus[ncpus++].apic_id = apic_id;
}

static void read_madt(void)
{
    const struct madt *m = (const struct madt *)acpi_find("APIC");
    if (!m)
        return;
    const uint8_t *p = m->entries, *end = (const uint8_t *)m + m->h.length;
    while (p + 2 <= end && p[1] >= 2 && p + p[1] <= end) {
        uint32_t flags;
        if (p[0] == MADT_LAPIC && p[1] >= 8) {
            memcpy(&flags, p + 4, 4);
            if (flags & MADT_ENABLED)
                add_cpu(p[3]);
        } else if (p[0] == MADT_X2APIC && p[1] >= 16) {
            uint32_t id;
            memcpy(&id, p + 4, 4);
            memcpy(&flags, p + 8, 4);
            if (flags & MADT_ENABLED)
                add_cpu(id);
        }
        p += p[1];
    }
}

/* ---- a core's own start ------------------------------------------------ */

#define AP_STACK_SIZE (16 * 1024)

static uint64_t ap_df_stacks[SMP_MAX_CPUS];     /* double-fault stack tops */

__attribute__((noreturn)) void ap_main(uint64_t cpu);

/* After smp_start_scheduling: run tasks, if this core has a tick of its
   own (a measured APIC timer, and a real clock: kernel code waiting on the
   clock must not depend on CPU 0's tick, which needs the lock). */
__attribute__((noreturn)) static void join(struct cpu *c)
{
    while (!__atomic_load_n(&go, __ATOMIC_ACQUIRE))
        __builtin_ia32_pause();
    uint64_t per_tick = c->apic_timer_hz / 16 / TIMER_HZ;
    kernel_lock();
    if (!timer_clock_runs_alone() || per_tick < 100 || per_tick > 0xFFFFFFFFull) {
        kprintf("SMP: CPU %d has no tick of its own: it stays halted\n", c->index);
        settle();
        kernel_unlock();
        for (;;)
            __asm__ volatile("cli; hlt");
    }
    write_cr3(vmm_kernel_address_space());      /* nothing stale from before */
    c->pml4 = vmm_kernel_address_space();
    virt_init_cpu();
    sched_cpu_join();
    lapic_timer_periodic(AP_TICK_VECTOR, (uint32_t)per_tick);
    c->joined = 1;
    joined++;
    kprintf("SMP: CPU %d runs tasks\n", c->index);
    settle();
    sched_idle();
}

void smp_start_scheduling(void)
{
    __atomic_store_n(&go, 1, __ATOMIC_RELEASE);
}

void ap_main(uint64_t cpu)
{
    set_gs(&cpus[cpu]);                         /* first: exceptions use it */
    write_cr3(vmm_kernel_address_space());      /* off the trampoline tables */
    gdt_init_cpu((int)cpu, ap_df_stacks[cpu]);
    idt_load_cpu();
    vmm_cpu_init();
    fpu_init_cpu();
    cpu_protect_init_cpu();
    lapic_ap_init();

    struct cpu *c = &cpus[cpu];
    describe_core(c);
    c->apic_timer_hz = timer_apic_hz(1);

    /* Done: CPU 0 waits for this before the next core, and prints for us
       (the console is not ours to share yet). */
    __atomic_store_n(&c->online, 1, __ATOMIC_RELEASE);
    tsc_sync_core(c);                   /* CPU 0 answers */
    join(c);
}

/* ---- starting them ----------------------------------------------------- */

extern const uint8_t trampoline_start[], trampoline_end[];
extern const uint8_t tr_gdtr[], tr_far32[], tr_far64[], tr_cr3[], tr_efer[];
extern const uint8_t tr_stack[], tr_cpu[], tr_entry[], tr_gdt[], tr_32[], tr_64[];

#define TR_OFF(sym) ((uint32_t)((sym) - trampoline_start))

/* A free page below 1 MiB for the trampoline: in usable RAM by the
   firmware's map, above the real-mode interrupt table and BIOS data,
   below the EBDA. The PMM never hands out the first MiB, so it is ours. */
static uint64_t trampoline_page(void)
{
    uint64_t start, end;
    for (uint64_t page = 0x8000; page < 0x9F000; page += PAGE_SIZE)
        for (int i = 0; pmm_range(i, &start, &end); i++)
            if (page >= start && page + PAGE_SIZE <= end)
                return page;
    return 0;
}

/* The trampoline's page tables (below 4 GiB: the 32-bit code loads CR3):
   the kernel's PML4 for the kernel half, the first 1 GiB identity-mapped
   with 2 MiB pages. Returns the PML4's physical address, 0 on no memory. */
static uint64_t tr_tables[3];

static uint64_t make_tables(void)
{
    for (int i = 0; i < 3; i++)
        if (!(tr_tables[i] = pmm_alloc_dma(1)))
            return 0;
    uint64_t *pml4 = phys_to_virt(tr_tables[0]);
    uint64_t *pdpt = phys_to_virt(tr_tables[1]);
    uint64_t *pd = phys_to_virt(tr_tables[2]);
    const uint64_t *kernel = phys_to_virt(vmm_kernel_address_space());
    memset(pml4, 0, PAGE_SIZE);
    memset(pdpt, 0, PAGE_SIZE);
    for (int i = 256; i < 512; i++)
        pml4[i] = kernel[i];
    pml4[0] = tr_tables[1] | PTE_PRESENT | PTE_WRITABLE;
    pdpt[0] = tr_tables[2] | PTE_PRESENT | PTE_WRITABLE;
    for (uint64_t i = 0; i < 512; i++)
        pd[i] = (i << 21) | PTE_PRESENT | PTE_WRITABLE | PTE_HUGE;
    return tr_tables[0];
}

static void free_tables(void)
{
    for (int i = 0; i < 3; i++)
        if (tr_tables[i])
            pmm_free_page(tr_tables[i]);
}

static void delay_us(uint64_t us)
{
    uint64_t t = timer_ns();
    while (timer_ns() - t < us * 1000)
        __builtin_ia32_pause();
}

/* ncpus=N on the command line, or 0. */
static int ncpus_option(const char *cmdline)
{
    for (const char *h = cmdline; *h; h++) {
        if (h != cmdline && h[-1] != ' ')
            continue;
        const char *k = "ncpus=", *a = h;
        while (*k && *a == *k) {
            a++;
            k++;
        }
        if (*k)
            continue;
        int n = 0;
        while (*a >= '0' && *a <= '9' && n < 1000)
            n = n * 10 + (*a++ - '0');
        return n;
    }
    return 0;
}

/* Start core i from the trampoline at physical `page`, mapped at tr; 1
   when it came online. */
static int start_core(int i, uint64_t page, uint8_t *tr)
{
    struct cpu *c = &cpus[i];
    uint8_t *stack = kstack_alloc(AP_STACK_SIZE);
    uint8_t *df = kstack_alloc(AP_STACK_SIZE);
    if (!stack || !df) {
        kprintf("SMP: no memory for CPU %d's stacks\n", i);
        return 0;
    }
    ap_df_stacks[i] = (uint64_t)df + AP_STACK_SIZE;
    /* At ap_main's first instruction the stack is as after a call. */
    uint64_t top = (uint64_t)stack + AP_STACK_SIZE - 8;
    uint64_t cpu = (uint64_t)i;
    memcpy(tr + TR_OFF(tr_stack), &top, 8);
    memcpy(tr + TR_OFF(tr_cpu), &cpu, 8);

    lapic_send_init(c->apic_id);
    delay_us(10000);
    for (int sipi = 0; sipi < 2 && !c->online; sipi++) {
        lapic_send_sipi(c->apic_id, (uint8_t)(page >> 12));
        /* Up to 1 ms for the first; the core needs a while to set itself
           up (its APIC timer measure takes 20 ms), so wait up to 1 s in
           all after the second. */
        uint64_t t = timer_ns(), limit = sipi ? 1000000000ull : 1000000ull;
        while (!__atomic_load_n(&c->online, __ATOMIC_ACQUIRE) && timer_ns() - t < limit)
            __builtin_ia32_pause();
    }
    if (!c->online) {
        /* It may still be on its way: leave its stacks, never reuse its
           slot. */
        kprintf("SMP: CPU %d (APIC id %u) did not start\n", i, c->apic_id);
        return 0;
    }
    return 1;
}

/* VirtualBox runs all its timers, every processor's tick too, on the last
   processor it has. Where Windows' hypervisor is under it (Hyper-V in use),
   it fails to interrupt a program that computes there without a break: no
   tick anywhere until that processor leaves the program by itself, seconds
   later (the desktop froze; lagtest shows it). Halted, the last processor
   keeps the timers going. A guest cannot see what is under VirtualBox, so
   the last one stays off in all of them; ncpus=<all> starts it. */
static int timers_need_last(void)
{
    char oem[6];
    return acpi_rsdp_info(oem) >= 0 && !memcmp(oem, "VBOX", 4);
}

void smp_init(const char *cmdline)
{
    cpus[0].apic_id = lapic_ok() ? lapic_id() : 0;
    cpus[0].online = 1;
    describe_core(&cpus[0]);
    cpus[0].apic_timer_hz = timer_apic_hz(0);
    tsc_measure();
    if (lapic_ok())
        read_madt();

    int limit = ncpus_option(cmdline);
    int want = limit > 0 && limit < ncpus ? limit : ncpus;
    const char *why = want < ncpus ? " (ncpus=)" : "";
    if (!limit && ncpus > 1 && timers_need_last()) {
        want = ncpus - 1;
        why = " (the last one is left to VirtualBox's timers)";
    }
    if (ncpus == 1 || want == 1) {
        kprintf("SMP: %d processor%s listed, 1 running%s\n", ncpus, ncpus == 1 ? "" : "s", why);
        return;
    }

    uint64_t page = trampoline_page();
    uint64_t pml4 = page ? make_tables() : 0;
    if (!pml4) {
        kprintf("SMP: %s; only CPU 0 runs\n", page ? "no memory for the trampoline's tables"
                                                   : "no free page below 1 MiB");
        free_tables();
        return;
    }
    uint8_t *tr = phys_to_virt(page);
    memcpy(tr, trampoline_start, (size_t)(trampoline_end - trampoline_start));
    uint32_t gdt = (uint32_t)page + TR_OFF(tr_gdt);
    uint32_t far32 = (uint32_t)page + TR_OFF(tr_32);
    uint32_t far64 = (uint32_t)page + TR_OFF(tr_64);
    uint32_t cr3 = (uint32_t)pml4;
    uint32_t efer = (1u << 8) | (vmm_nx_enabled() ? (uint32_t)EFER_NXE : 0);   /* LME, NXE */
    uint64_t entry = (uint64_t)ap_main;
    memcpy(tr + TR_OFF(tr_gdtr) + 2, &gdt, 4);
    memcpy(tr + TR_OFF(tr_far32), &far32, 4);
    memcpy(tr + TR_OFF(tr_far64), &far64, 4);
    memcpy(tr + TR_OFF(tr_cr3), &cr3, 4);
    memcpy(tr + TR_OFF(tr_efer), &efer, 4);
    memcpy(tr + TR_OFF(tr_entry), &entry, 8);

    /* The cores are numbered as the firmware lists them, CPU 0 first
       (add_cpu left CPU 0's own entry out). */
    int failed = 0;
    for (int i = 1; i < want && i < ncpus; i++) {
        sync_answer = 0;
        if (!start_core(i, page, tr)) {
            /* It may come late, and would take the next core's stack and
               number: no further one is started. */
            failed = 1;
            break;
        }
        tsc_sync_answer();
        online++;
        struct cpu *c = &cpus[i];
        kprintf("SMP: CPU %d (APIC id %u) online, APIC timer %lu MHz\n", i, c->apic_id,
                c->apic_timer_hz / 1000000);
    }
    /* A core that did not answer may still get to the trampoline: then its
       tables stay. */
    if (!failed)
        free_tables();
    kprintf("SMP: %d processor%s listed, %d running%s\n", ncpus, ncpus == 1 ? "" : "s",
            online, why);
    report_tsc();
}
