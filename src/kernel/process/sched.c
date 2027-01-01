#include "sched.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../hardware/timer.h"
#include "../memory/heap.h"
#include "../memory/vmm.h"
#include "../hardware/gdt.h"
#include "../hardware/fpu.h"
#include "process.h"
#include "signal.h"

#include "../memory/kstack.h"
#include "../hardware/smp.h"

#define TASK_STACK_SIZE (16 * 1024)
#define MSR_FS_BASE     0xC0000100
#define USER_LIMIT      ((uint64_t)1 << 47)     /* the lower half ends here */

/* asm/switch.asm */
extern void switch_context(uint64_t *save_rsp, uint64_t load_rsp);
extern void task_start(void);

static struct task boot_task;           /* kernel_main, on the boot stack */
static uint64_t next_id;
static uint64_t task_count;

/* The task this processor runs (each has its own: struct cpu, smp.h). A
   task may go on on another processor after a switch: never keep this
   processor's struct cpu in a variable across schedule(). */
static inline struct task **current_slot(void)
{
    return &this_cpu()->current;
}

/* Processor i runs its idle task. (Before the macro below: it would read
   the field name as the macro.) */
static int cpu_idles(int i)
{
    return cpus[i].current == cpus[i].idle;
}

/* The task processor i runs. (Here for the same reason.) */
static struct task *running_on(int i)
{
    return cpus[i].current;
}
#define current (*current_slot())

#define AFFINITY_ALL 0xFFFFFFFFu

/* Which tasks processor `cpu` can run at all: CPU 0 all; the others user
   threads only, not those of a process with I/O ports (each processor has
   its own TSS and port bitmap: one granted to a thread on another
   processor would be missing here). Kernel tasks stay on CPU 0: some wait
   for the tick, which CPU 0 counts under the lock. */
static int can_run(const struct task *t, int cpu)
{
    if (!cpus[cpu].joined)
        return 0;
    return cpu == 0 || (t->process && !t->process->io_range_count);
}

/* ... and may: within its affinity too. */
static int allowed(const struct task *t, int cpu)
{
    return can_run(t, cpu) && (t->affinity & (1u << cpu));
}

/* ---- Urgent threads -------------------------------------------------------- */

/* While there is none, nobody reads the clock for them. A hint: threads that
   end are not taken off. */
static int urgent_seen;

static uint64_t urgent_clock(void)
{
    return urgent_seen ? timer_ns() : 0;
}

/* How urgent t is on processor c at `now`: 0 when it, or all of them there,
   have used up their time. */
static int urgency(const struct task *t, const struct cpu *c, uint64_t now)
{
    if (!t->rt || !rt_left(&t->budget, now, RT_THREAD_NS) || !rt_left(&c->rt_budget, now, RT_CPU_NS))
        return 0;
    return t->rt;
}

/* The task processor c runs is looked at, or left: its time counts. */
static void charge(struct cpu *c, struct task *t, uint64_t now)
{
    if (!t->rt || now <= t->ran_from)
        return;
    rt_charge(&t->budget, t->ran_from, now);
    if (t->ran_urgent)
        rt_charge(&c->rt_budget, t->ran_from, now);
    t->ran_from = now;
}

/* ---- Run queues ----------------------------------------------------------- */

/* Each processor's ready tasks: the most urgent first, then the fresh ones
   (woken, and not yet computing for as long as to meet a tick), then the
   others; among equals first come first run (round robin: the task a tick
   switches away from goes to the back). A ready task is on exactly one
   queue; a running, sleeping, blocked or dead one on none.

   Why fresh ones come first: one read from a disk wakes half a dozen
   services in turn, each for microseconds. If each waited behind a program
   that computes, a tick at a time, the read would take 100 ms.

   A task that has waited BEHIND_TICKS behind them all the same runs next,
   and until the tick no fresh one comes in between: programs that wake each
   other all the time leave at least about a third to those that compute.
   Only one such turn in BEHIND_TICKS + 1: with many that compute, one of
   them has always waited long.
   Its turn ends by the clock (turn_ends), not when a tick finds it running:
   a device that interrupts just before each tick has the tick find its
   driver instead, and the turn would go on for ever. */
#define BEHIND_TICKS 2

static void rq_push(struct cpu *c, struct task *t, int front)
{
    if (front) {
        t->rq_next = c->rq_head;
        c->rq_head = t;
        if (!c->rq_tail)
            c->rq_tail = t;
    } else {
        t->rq_next = NULL;
        if (c->rq_tail)
            c->rq_tail->rq_next = t;
        else
            c->rq_head = t;
        c->rq_tail = t;
    }
    c->rq_len++;
    t->on_rq = c->index + 1;
}

static void rq_remove(struct task *t)
{
    if (!t->on_rq)
        return;
    struct cpu *c = &cpus[t->on_rq - 1];
    struct task *prev = NULL;
    for (struct task *x = c->rq_head; x; prev = x, x = x->rq_next) {
        if (x != t)
            continue;
        if (prev)
            prev->rq_next = x->rq_next;
        else
            c->rq_head = x->rq_next;
        if (c->rq_tail == x)
            c->rq_tail = prev;
        c->rq_len--;
        break;
    }
    t->rq_next = NULL;
    t->on_rq = 0;
}

static struct task *rq_pop(struct cpu *c, uint64_t now)
{
    struct task *best = NULL, *first = NULL, *longest = NULL;
    uint64_t tick = timer_ticks();
    for (struct task *t = c->rq_head; t; t = t->rq_next) {
        if (t->turn_ends && tick >= t->turn_ends) {
            t->turn_ends = 0;               /* it had its turn: waits anew */
            t->ready_since = tick;
        }
        if (t->fresh && !best)
            best = t;
        if (!t->fresh && !first)
            first = t;                      /* one interrupted goes on */
        if (!t->fresh && (!longest || t->ready_since < longest->ready_since))
            longest = t;
    }
    int late = longest && tick - longest->ready_since >= BEHIND_TICKS &&
               (longest->turn_ends || tick >= c->next_turn);
    if (late && !longest->turn_ends) {
        longest->turn_ends = tick + 1;
        c->next_turn = tick + 1 + BEHIND_TICKS;
    }
    if (late)
        best = longest;
    else if (!best)
        best = first;
    c->undisturbed = late;
    if (urgent_seen && best) {
        int most = urgency(best, c, now);
        for (struct task *t = c->rq_head; t; t = t->rq_next)
            if (urgency(t, c, now) > most) {
                best = t;
                most = urgency(t, c, now);
            }
    }
    if (best)
        rq_remove(best);
    return best;
}

/* How busy processor i is: its queue, and the task it runs. */
static int load(int i)
{
    return cpus[i].rq_len + (cpu_idles(i) ? 0 : 1);
}

/* Where a task that has become ready goes: the processor it ran on last,
   if that one idles (its caches may still hold its memory); else an idle
   one; else the least loaded. If its affinity allows none of those that
   can run it (a driver pinned away from CPU 0), its affinity is ignored. */
static int select_cpu(const struct task *t)
{
    for (int strict = 1; strict >= 0; strict--) {
        int last = t->cpu, best = -1, best_load = 1 << 30;
        int ok_last = strict ? allowed(t, last) : can_run(t, last);
        if (ok_last && load(last) == 0)
            return last;
        for (int k = 0; k < SMP_MAX_CPUS; k++) {
            int i = (last + k) % SMP_MAX_CPUS;      /* ties go to the last one */
            if (!(strict ? allowed(t, i) : can_run(t, i)))
                continue;
            if (load(i) < best_load) {
                best = i;
                best_load = load(i);
            }
        }
        if (best >= 0)
            return best;
    }
    return 0;
}

/* Where an urgent task goes: an idle processor, the last one first; else the
   one with the least urgent task. */
static int select_cpu_urgent(const struct task *t, uint64_t now)
{
    int best = -1, least = 0;
    for (int k = 0; k < SMP_MAX_CPUS; k++) {
        int i = (t->cpu + k) % SMP_MAX_CPUS;
        if (!allowed(t, i))
            continue;
        int u = cpu_idles(i) ? -1 : urgency(running_on(i), &cpus[i], now);
        if (best < 0 || u < least) {
            best = i;
            least = u;
        }
    }
    return best >= 0 ? best : select_cpu(t);
}

/* May t, just woken, take processor i from the task it runs? */
static int comes_before(const struct task *t, int i, uint64_t now)
{
    const struct task *r = running_on(i);
    if (cpu_idles(i))
        return 1;
    if (t->rt && urgency(t, &cpus[i], now) > urgency(r, &cpus[i], now))
        return 1;
    return !r->rt && !r->fresh && !cpus[i].undisturbed;
}

/* t has become ready: onto a run queue; a processor it lands on looks at
   once if it is idle, or runs something less urgent, or one that computes. */
static void make_ready(struct task *t)
{
    t->state = TASK_READY;
    if (t->idle)
        return;                         /* only its own processor runs it */
    t->fresh = 1;
    t->ready_since = timer_ticks();
    t->turn_ends = 0;
    uint64_t now = t->rt ? timer_ns() : 0;
    int cpu = t->rt ? select_cpu_urgent(t, now) : select_cpu(t);
    rq_push(&cpus[cpu], t, 0);
    if (comes_before(t, cpu, now))
        smp_resched(cpu);
}

/* Even out the queues a little, at each switch on processor c: an empty
   queue takes a task from the busiest, a queue two tasks behind takes one
   too. Only a task allowed here, and to the front: it runs now. */
static void balance(struct cpu *c)
{
    int busiest = -1, most = 0;
    for (int i = 0; i < SMP_MAX_CPUS; i++)
        if (i != c->index && cpus[i].joined && cpus[i].rq_len > most) {
            busiest = i;
            most = cpus[i].rq_len;
        }
    if (busiest < 0 || (c->rq_len > 0 && most < c->rq_len + 2))
        return;
    for (struct task *t = cpus[busiest].rq_head; t; t = t->rq_next)
        if (allowed(t, c->index)) {
            rq_remove(t);
            rq_push(c, t, 1);
            return;
        }
}

static void copy_name(struct task *t, const char *name)
{
    uint64_t i = 0;
    for (; name[i] && i < sizeof(t->name) - 1; i++)
        t->name[i] = name[i];
    t->name[i] = '\0';
}

/* Insert into the circular list, right after the current task. */
static void list_add(struct task *t)
{
    t->next = current->next;
    current->next = t;
    task_count++;
}

/* Free finished tasks. Never the current one: we are running on its stack.
   (Nor one still running on another processor: a task's switch away from
   itself happens under the big kernel lock, which we hold.) */
static void reap_dead_tasks(void)
{
    struct task *prev = current;
    for (struct task *t = current->next; t != current; ) {
        struct task *after = t->next;
        if (t->state == TASK_DEAD && !(t->process && t->process->hold_reap)) {
            prev->next = after;
            task_count--;
            if (t->process)
                process_thread_reaped(t->process, t);   /* the last one frees
                                                           the address space */
            usermem_free_zeroed(t);
            if (t->stack)
                kstack_free(t->stack, t->stack_size);
            fpu_state_free(t->fpu_raw);
            kfree(t);
        } else {
            prev = t;
        }
        t = after;
    }
}

/*
 * Pick the next task and switch to it. Runs with interrupts off: the task
 * list must not change underneath us, and a timer tick in the middle of a
 * half-done switch would be fatal.
 */
static void schedule(void)
{
    uint64_t flags = irq_save();
    struct cpu *c = this_cpu();         /* (stale once we switch away) */

    /* Wake up sleepers whose time has come. */
    uint64_t now = timer_ticks();
    struct task *t = current;
    do {
        if (t->state == TASK_SLEEPING && now >= t->wake_tick)
            make_ready(t);
        else if (t->state == TASK_BLOCKED && t->wake_tick && now >= t->wake_tick)
            make_ready(t);                  /* its deadline has passed */
        t = t->next;
    } while (t != current);

    uint64_t clock = urgent_clock();
    charge(c, current, clock);

    /* The task we leave goes to the back of our queue (or, if it may no
       longer run here, wherever it may). One that a woken task only
       interrupts has the rest of its tick coming: to the front, and in the
       middle of its turn it still counts as having waited. A fresh one that
       is still not done after so long computes, too. */
    if (current->state == TASK_RUNNING) {
        current->state = TASK_READY;
        if (current->fresh && now - current->ready_since >= BEHIND_TICKS)
            current->fresh = 0;
        if (c->slice_over || (!current->fresh && !current->turn_ends)) {
            current->ready_since = now;
            current->turn_ends = 0;
        }
        if (current->idle)
            ;
        else if (allowed(current, c->index))
            rq_push(c, current, !c->slice_over);
        else
            make_ready(current);
    }

    balance(c);
    struct task *next = rq_pop(c, clock);
    c->need_resched = c->slice_over = 0;    /* (waking the sleepers sets it) */
    if (!next)
        next = c->idle;                 /* only when nobody else can run */

    next->state = TASK_RUNNING;
    next->cpu = c->index;
    next->ran_from = clock;
    next->ran_urgent = urgency(next, c, clock) > 0;
    if (next != current) {
        struct task *prev = current;
        current = next;

        /* A process's task runs in the process's address space; kernel
           tasks use the kernel's (any address space would do for them, as
           the kernel half is shared, but the one they leave behind might be
           freed while they run). Interrupts from ring 3 must land on the
           kernel stack of the task that was running. */
        /* The TSS's I/O bitmap must match the process that runs next. */
        driver_switch_io(prev->process, next->process);

        /* The FPU/SSE registers hold the old task's values: put them
           away, and bring back the next task's. */
        fpu_save(prev->fpu_state);
        fpu_restore(next->fpu_state);

        if (next->process) {
            /* Threads of one process share the address space: reloading
               CR3 would only throw the TLB away. */
            if (!prev->process || prev->process->pml4 != next->process->pml4)
                vmm_switch_address_space(next->process->pml4);
            tss_set_kernel_stack((uint64_t)(next->stack + next->stack_size));
            wrmsr(MSR_FS_BASE, next->fs_base);  /* its thread-local storage */
        } else {
            vmm_switch_address_space(vmm_kernel_address_space());
        }

        switch_context(&prev->rsp, next->rsp);
        /* ...execution continues here once `prev` is picked again. */
    }

    reap_dead_tasks();
    irq_restore(flags);
}

/* A processor with nothing to run. It halts without the big kernel lock:
   the interrupt that wakes it takes the lock for its handler and gives it
   back (isr.c), and only then does this loop take it again and look. */
static void idle_loop(void *arg)
{
    (void)arg;
    for (;;) {
        __asm__ volatile("cli");
        if (this_cpu()->need_resched) {
            schedule();
            continue;
        }
        kernel_unlock();
        __asm__ volatile("sti; hlt; cli");      /* sleep until the next interrupt */
        kernel_lock();
    }
}

void sched_idle(void)
{
    idle_loop(NULL);
    __builtin_unreachable();
}

void sched_cpu_join(void)
{
    struct cpu *c = this_cpu();
    struct task *t = kzalloc(sizeof(*t));
    if (t)
        t->fpu_state = fpu_state_alloc(&t->fpu_raw);
    if (!t || !t->fpu_state)
        panic("sched_cpu_join: out of memory");
    t->id = next_id++;
    char name[8] = { 'i', 'd', 'l', 'e', (char)('0' + c->index / 10),
                     (char)('0' + c->index % 10), 0, 0 };
    copy_name(t, name);
    t->state = TASK_RUNNING;
    t->idle = 1;
    t->cpu = c->index;
    t->affinity = 1u << c->index;
    /* Into the list after CPU 0's idle task, which never goes away. */
    t->next = cpus[0].idle->next;
    cpus[0].idle->next = t;
    task_count++;
    current = t;
    c->idle = t;
}

void sched_init(void)
{
    boot_task.id = next_id++;
    copy_name(&boot_task, "main");
    boot_task.state = TASK_RUNNING;
    boot_task.affinity = AFFINITY_ALL;
    boot_task.fpu_state = fpu_state_alloc(&boot_task.fpu_raw);
    if (!boot_task.fpu_state)
        panic("sched_init: out of memory");
    boot_task.next = &boot_task;
    current = &boot_task;
    task_count = 1;

    struct task *idle = task_create("idle", idle_loop, NULL);
    if (!idle)
        panic("sched_init: out of memory");
    idle->idle = 1;
    this_cpu()->idle = idle;
}

struct task *task_create(const char *name, void (*fn)(void *), void *arg)
{
    return task_create_for_process(name, fn, arg, NULL);
}

struct task *task_create_for_process(const char *name, void (*fn)(void *),
                                     void *arg, struct process *process)
{
    return task_create_thread(name, fn, arg, process, 0);
}

struct task *task_create_thread(const char *name, void (*fn)(void *), void *arg,
                                struct process *process, uint64_t tid)
{
    /* Out of memory: NULL (the caller says RAT_ENOSPC). */
    struct task *t = kzalloc(sizeof(*t));
    uint8_t *stack = kstack_alloc(TASK_STACK_SIZE);     /* with a guard page below */
    if (t && stack)
        t->fpu_state = fpu_state_alloc(&t->fpu_raw);    /* a clean FPU */
    if (!t || !stack || !t->fpu_state) {
        if (stack)
            kstack_free(stack, TASK_STACK_SIZE);
        kfree(t);
        return NULL;
    }

    t->id = next_id++;
    copy_name(t, name);
    t->stack = stack;
    t->stack_size = TASK_STACK_SIZE;

    /*
     * Build the stack so that the first switch_context into this task
     * "returns" into task_start, as if the task had called switch_context
     * itself. From the top of the stack down:
     *
     *   0, 0            padding: task_start then has a 16-byte aligned stack
     *   task_start      return address for switch_context's ret
     *   rbx rbp         0
     *   r12 r13         fn, arg   (task_start calls r12 with r13 in rdi)
     *   r14 r15         0         <- saved rsp
     */
    uint64_t *sp = (uint64_t *)(stack + TASK_STACK_SIZE);
    *--sp = 0;
    *--sp = 0;
    *--sp = (uint64_t)task_start;
    *--sp = 0;                  /* rbx */
    *--sp = 0;                  /* rbp */
    *--sp = (uint64_t)fn;       /* r12 */
    *--sp = (uint64_t)arg;      /* r13 */
    *--sp = 0;                  /* r14 */
    *--sp = 0;                  /* r15 */
    t->rsp = (uint64_t)sp;

    /* Set before the task becomes visible to the scheduler: the very first
       switch to it must already load the right address space. */
    t->process = process;
    t->tid = tid;

    uint64_t flags = irq_save();
    if (process) {                      /* one of the process's threads */
        t->next_in_process = process->threads;
        process->threads = t;
        process->live_threads++;
    }
    t->affinity = current->affinity;    /* a thread or child inherits it */
    t->cpu = this_cpu()->index;
    list_add(t);
    if (this_cpu()->idle) {
        make_ready(t);
    } else {
        t->state = TASK_READY;          /* the idle task itself, at boot */
    }
    irq_restore(flags);
    return t;
}

void task_yield(void)
{
    uint64_t flags = irq_save();
    current->fresh = 0;                 /* behind whoever else is ready */
    this_cpu()->slice_over = 1;
    schedule();
    irq_restore(flags);
}

void task_sleep_ms(uint64_t ms)
{
    /* A sleep is never shorter than asked: one tick more, because the
       tick now under way has partly gone by (the clock, finer than a tick,
       would show a sleep of 5 ticks ending after 4 and a bit). */
    uint64_t ticks = task_ticks_from_ms(ms) + 1;
    uint64_t flags = irq_save();
    current->wake_tick = timer_ticks() + ticks;
    current->state = TASK_SLEEPING;
    schedule();
    irq_restore(flags);
}

void task_block(void)
{
    task_block_until(0);
}

void task_block_until(uint64_t deadline)
{
    current->wake_tick = deadline;
    current->state = TASK_BLOCKED;
    schedule();
    current->wake_tick = 0;
}

/* The interruptible forms: a signal for this thread (task_interrupt) ends
   the wait early. Called with interrupts off, after the caller checked
   that no signal is waiting already (signal_deliverable): with interrupts
   off from that check to the block, a signal sent in between is not
   missed. */
int task_block_interruptible(uint64_t deadline)
{
    current->sig_woken = 0;
    current->interruptible = 1;
    task_block_until(deadline);
    current->interruptible = 0;
    return current->sig_woken;
}

int task_sleep_interruptible(uint64_t ms)
{
    uint64_t ticks = task_ticks_from_ms(ms) + 1;
    uint64_t flags = irq_save();
    current->sig_woken = 0;
    current->interruptible = 1;
    current->wake_tick = timer_ticks() + ticks;
    current->state = TASK_SLEEPING;
    schedule();
    current->interruptible = 0;
    irq_restore(flags);
    return current->sig_woken;
}

void task_interrupt(struct task *t)
{
    if (!t->interruptible || (t->state != TASK_BLOCKED && t->state != TASK_SLEEPING))
        return;
    t->sig_woken = 1;
    make_ready(t);
}

/* At least one tick. At most TASK_MS_MAX: ms * frequency must not wrap
   round (a huge timeout became a tiny one), nor the deadline it is added
   to -- 2^40 ms is 34 years: "forever" for any program. */
#define TASK_MS_MAX ((uint64_t)1 << 40)

/* The ticks rounded up: a timeout of 10 ms ends at the next tick or the
   one after (a driver polling every 10 ms looks once a tick). */
uint64_t task_ticks_from_ms(uint64_t ms)
{
    if (ms > TASK_MS_MAX)
        ms = TASK_MS_MAX;
    uint64_t ticks = (ms * timer_hz() + 999) / 1000;
    return ticks ? ticks : 1;
}

void task_wake(struct task *t)
{
    uint64_t flags = irq_save();
    if (t->state == TASK_BLOCKED)
        make_ready(t);
    irq_restore(flags);
}

void task_exit(void)
{
    irq_save();
    current->state = TASK_DEAD;
    schedule();                 /* never comes back: dead tasks are not picked */
    panic("task_exit: a dead task was scheduled");
}

/* Mark another task dead so the scheduler reaps and frees it. Must not be the
   current task (use task_exit for that): a dead task is never scheduled, and
   whatever it was blocked on is simply abandoned. */
void task_terminate(struct task *t)
{
    uint64_t flags = irq_save();
    if (t != current && t->state != TASK_RUNNING) {
        waitq_remove(t);                /* a queue must not point at it */
        rq_remove(t);
        t->state = TASK_DEAD;
    }
    irq_restore(flags);
}

void task_die(void)
{
    irq_save();
    waitq_remove(current);
    current->state = TASK_DEAD;
    schedule();
    panic("task_die: a dead task was scheduled");
}

void task_end_others(struct process *p)
{
    struct task *me = current;
    /* First every one at once, so no new thread starts meanwhile: those
       not running now are dead; those running on another processor (in
       user mode, or waiting for the lock) are told to stop. */
    for (struct task *t = p->threads; t; t = t->next_in_process) {
        if (t == me)
            continue;
        if (t->state == TASK_RUNNING) {
            t->kill = 1;
            smp_resched(t->cpu);
        } else if (t->state != TASK_DEAD) {
            waitq_remove(t);
            rq_remove(t);
            t->state = TASK_DEAD;
        }
    }
    /* Then wait for those: each ends itself (task_die) once it has the
       lock, which it gets while we let it go. One that went to sleep or was
       switched out instead, somewhere in the kernel, is dead where it is:
       it must not go on there after we return, when what it worked on (the
       address space, a guest) is gone. */
    for (;;) {
        int running = 0;
        for (struct task *t = p->threads; t; t = t->next_in_process) {
            if (t == me)
                continue;
            if (t->state == TASK_RUNNING)
                running = 1;
            else
                task_terminate(t);
        }
        if (!running)
            break;
        kernel_relax();
    }
}

/* ------------------------------------------------------------------------ */
/* Wait queues                                                              */
/* ------------------------------------------------------------------------ */

void waitq_add(struct waitq *q, uint64_t key)
{
    current->wq = q;
    current->wq_key = key;
    current->wq_woken = 0;
    current->wq_next = NULL;
    struct task **link = &q->head;      /* at the end: first come, first woken */
    while (*link)
        link = &(*link)->wq_next;
    *link = current;
}

void waitq_remove(struct task *t)
{
    if (!t->wq)
        return;
    for (struct task **link = &t->wq->head; *link; link = &(*link)->wq_next) {
        if (*link == t) {
            *link = t->wq_next;
            break;
        }
    }
    t->wq = NULL;
    t->wq_next = NULL;
}

int waitq_wake(struct waitq *q, uint64_t key, struct process *p, int64_t n)
{
    int woken = 0;
    struct task **link = &q->head;
    while (*link && (n < 0 || woken < n)) {
        struct task *t = *link;
        if ((key && t->wq_key != key) || (p && t->process != p)) {
            link = &t->wq_next;
            continue;
        }
        *link = t->wq_next;             /* off the queue: woken only once */
        t->wq = NULL;
        t->wq_next = NULL;
        t->wq_woken = 1;
        task_wake(t);
        woken++;
    }
    return woken;
}

int64_t task_set_fs_base(uint64_t base)
{
    if (base >= USER_LIMIT)
        return RAT_EINVAL;              /* only the program's own half */
    current->fs_base = base;
    wrmsr(MSR_FS_BASE, base);
    return 0;
}

struct task *task_current(void)
{
    return current;
}

uint64_t sched_task_count(void)
{
    return task_count;
}

int64_t sched_affinity(struct process *self, uint64_t op, uint64_t tid, uint64_t mask)
{
    if (op == RAT_PROC_GETCPU)
        return this_cpu()->index;
    uint64_t flags = irq_save();
    struct task *t = tid ? process_find_thread(tid) : current;
    int64_t result = 0;
    if (!t || !t->process) {
        result = RAT_ENOPROC;
    } else if (t->process != self && self->uid != RAT_ROOT_UID &&
               t->process->uid != self->uid) {
        result = RAT_EPERM;
    } else if (op == RAT_PROC_GETAFFINITY) {
        result = (int64_t)(t->affinity & smp_joined_mask());
    } else if (!(mask & smp_joined_mask())) {
        result = RAT_EINVAL;
    } else {
        t->affinity = (uint32_t)mask;
        if (t->on_rq && !allowed(t, t->on_rq - 1)) {
            rq_remove(t);               /* waiting where it may no longer run */
            make_ready(t);
        } else if (t == current && !allowed(t, this_cpu()->index)) {
            schedule();                 /* off this processor now */
        } else if (t->state == TASK_RUNNING && !allowed(t, t->cpu)) {
            smp_resched(t->cpu);        /* its processor lets it go */
        }
    }
    irq_restore(flags);
    return result;
}

int64_t sched_urgent(struct process *self, uint64_t op, uint64_t tid, uint64_t level)
{
    uint64_t flags = irq_save();
    struct task *t = tid ? process_find_thread(tid) : current;
    int64_t result = 0;
    if (!t || !t->process) {
        result = RAT_ENOPROC;
    } else if (op == RAT_PROC_GETRT) {
        result = t->rt;
    } else if (self->uid != RAT_ROOT_UID) {
        result = RAT_EPERM;
    } else if (level > RAT_RT_MAX) {
        result = RAT_EINVAL;
    } else {
        urgent_seen |= level > 0;
        if (!t->rt && level)
            t->ran_from = timer_ns();       /* counts from here if it runs now */
        t->rt = (int)level;
        /* Its processor picks anew: this may change who comes first. */
        if (t->state == TASK_RUNNING)
            smp_resched(t->cpu);
        else if (t->on_rq)
            smp_resched(t->on_rq - 1);
    }
    irq_restore(flags);
    return result;
}

/* Called from the timer interrupt, so `current` is whoever the tick
   interrupted. Charging the whole tick to it is sampling, as old Unix did:
   a task that always runs briefly between two ticks is never seen, one that
   is always running at the tick gets all of them. Over a second (100 ticks)
   it evens out for ordinary programs. */
void sched_tick(void)
{
    struct cpu *c = this_cpu();
    c->ticks++;
    if (current == c->idle)
        c->idle_ticks++;
    else if (current && current->process)
        current->process->cpu_ticks++;
    if (c->index == 0)
        signal_tick();      /* alarm and setitimer: SIGALRM when due */
    if (current)
        current->fresh = 0; /* it computes, for all we know */
    c->need_resched = c->slice_over = 1;
}

/* The processors' idle ticks, on average: each ticks TIMER_HZ times a
   second, so this grows like one processor's would. */
uint64_t sched_idle_ticks(void)
{
    uint64_t sum = 0;
    int n = 0;
    for (int i = 0; i < SMP_MAX_CPUS; i++)
        if (cpus[i].joined) {
            sum += cpus[i].idle_ticks;
            n++;
        }
    return n ? sum / (uint64_t)n : 0;
}

void sched_preempt_check(void)
{
    if (this_cpu()->need_resched && current && !current->no_preempt)
        schedule();
}

void sched_pause(void)
{
    __asm__ volatile("sti; nop; cli" ::: "memory");     /* waiting interrupts run */
    kernel_relax();
    sched_preempt_check();
}
