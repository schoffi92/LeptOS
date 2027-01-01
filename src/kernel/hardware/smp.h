#pragma once

#include <stdint.h>
#include "../process/rtlimit.h"

/*
 * The processors (docs/smp.md).
 *
 * The firmware lists them in ACPI's MADT ("APIC" table): each core's local
 * APIC ID, and whether it is enabled. The core GRUB started us on is CPU 0;
 * smp_init starts the others ("application processors"): each gets its own
 * kernel stack, GDT and TSS (gdt.c), loads the shared IDT, sets up its FPU,
 * protections and local APIC, and measures its APIC timer. Once the
 * scheduler is ready (smp_start_scheduling) each takes the big kernel lock,
 * makes its own idle task and run queue, starts its own tick and runs user
 * threads (sched.c).
 *
 * The big kernel lock: one core at a time runs kernel code. A core takes it
 * when it enters the kernel (an interrupt or a system call from user mode,
 * an interrupt in the idle loop) and lets it go when it returns to user
 * mode or halts in the idle loop. A task switch keeps it: it belongs to the
 * core, not to the task. So the kernel's old rule still holds: with
 * interrupts off, nothing else changes what we look at.
 *
 * Kernel command line:
 *   ncpus=N   start at most N processors in all (ncpus=1: only CPU 0).
 *             Without it all, in VirtualBox all but the last (smp_init)
 */

#define SMP_MAX_CPUS 32

/* Interrupt vectors between the cores (and each core's own tick). */
#define IPI_RESCHED_VECTOR  0xF0    /* look at the run queue (a task woke, or was killed) */
#define IPI_FLUSH_VECTOR    0xF1    /* drop a stale page translation (smp_flush) */
#define AP_TICK_VECTOR      0xF2    /* an application processor's own timer tick */

struct task;

/* One per processor, found through the GS base (this_cpu): offset 0 points
   at the block itself, so `mov %gs:0` gives its address. */
struct cpu {
    struct cpu *self;
    int index;                  /* 0 = the boot processor */
    uint32_t apic_id;
    int online;                 /* started and done setting itself up */
    int joined;                 /* runs tasks (under the big kernel lock) */
    int bkl;                    /* holds the big kernel lock */
    struct task *current;       /* the task it runs */
    struct task *idle;          /* its idle task */
    int need_resched;           /* switch tasks at the next chance */
    int slice_over;             /* ... as a tick has passed, or its task yields */
    int undisturbed;            /* its task waited long: woken ones wait for the tick */
    uint64_t next_turn;         /* no other gets such a turn before this tick */
    struct task *rq_head, *rq_tail;     /* its run queue: ready tasks (sched.c) */
    int rq_len;
    struct rt_budget rt_budget; /* what its urgent threads have used */
    uint64_t ticks;             /* its own ticks (CPU 0's and each one's timer) */
    uint64_t irqs, resched_ipis, flush_ipis;    /* interrupts it took */
    int64_t tsc_offset_ns;      /* its TSC ahead of CPU 0's (smp.c) */
    uint64_t tsc_error_ns;      /* ... give or take */
    uint64_t idle_ticks;        /* of those, the ones that found it idle */
    uint64_t pml4;              /* the address space CR3 holds */
    volatile int flush_pending; /* smp_flush asked it to drop a translation */
    uint64_t apic_timer_hz;     /* its local APIC timer's input clock (0: none) */
    uint32_t family, model, stepping;
    char vendor[16];
    char brand[48];             /* CPUID's processor brand string */
};

extern struct cpu cpus[SMP_MAX_CPUS];

static inline struct cpu *this_cpu(void)
{
    struct cpu *c;
    __asm__ volatile("mov %%gs:0, %0" : "=r"(c));
    return c;
}

/* First thing at boot: CPU 0's GS base, and the big kernel lock taken (the
   boot task holds it, as every kernel task does). */
void smp_early_init(void);

/* Find the processors, start the others (after timer_init, fpu_init and
   cpu_protect_init: they copy CPU 0's settings; interrupts on). */
void smp_init(const char *cmdline);

/* After sched_init: the other cores may join the scheduler. */
void smp_start_scheduling(void);

/* How many the firmware lists (enabled; at most SMP_MAX_CPUS), how many are
   running, and how many run tasks. */
int smp_cpu_count(void);
int smp_online_count(void);
int smp_joined_count(void);
/* The processors that run tasks, a bit per index. */
uint32_t smp_joined_mask(void);
/* The TSC: its rate (0: unknown), and whether it is invariant. */
uint64_t smp_tsc_hz(void);
int smp_tsc_invariant(void);

/* The big kernel lock. kernel_lock/unlock: on entry and exit (isr.c, the
   idle loop, the way into user mode). kernel_relax: let the others have
   it for a moment, for a wait on something only they can do. */
void kernel_lock(void);
void kernel_unlock(void);
void kernel_relax(void);

/* Ask processor `cpu` to look at its run queue (a resched IPI). */
void smp_resched(int cpu);

/* After changing a page table entry and flushing this core's TLB: make the
   other cores drop it too, and wait until they have. addr ~0: everything of
   that address space. A kernel address (upper half) is in every address
   space; a user one only where CR3 holds pml4. Big kernel lock held. */
#define SMP_FLUSH_ALL (~(uint64_t)0)
void smp_flush(uint64_t pml4, uint64_t addr);
/* A flush request for this core, if there is one (the IPI's handler, and
   the lock's spin loop: a core waiting for the lock with interrupts off
   must still answer, or the holder waits for it forever). */
void smp_flush_service(void);

/* A panic: the other cores stop (an NMI each). 0 if another core is
   already panicking: then this one just stops. */
int smp_stop_others(void);
/* An NMI: part of a panic stop? Then halt for good. */
void smp_nmi_check(void);
