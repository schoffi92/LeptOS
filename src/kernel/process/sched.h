#pragma once

#include <stdint.h>
#include "ipc.h"
#include "rtlimit.h"
#include "waitq.h"

/* Preemptive round-robin scheduler for kernel tasks (threads). A user
   process has one task per thread: they share its address space.

   Several processors (hardware/smp.h), under the big kernel lock: each
   has its own run queue of ready tasks and its own idle task. A task that
   becomes ready goes to the processor it ran on last if that one idles,
   else to an idle one, else to the least loaded; an idle processor takes
   work from the busiest, and a processor two tasks behind takes one. A
   thread's affinity limits where it may run. The processors other than
   CPU 0 run only user threads (not kernel tasks, not a driver with I/O
   ports).

   An urgent thread (task.rt, RAT_PROC_SETRT) goes before all others, and a
   processor lets go of a less urgent one for it at once; but only within
   the limits of rtlimit.h. */

enum task_state {
    TASK_READY,         /* can run, waiting for its turn */
    TASK_RUNNING,       /* the current task */
    TASK_SLEEPING,      /* waiting until wake_tick */
    TASK_BLOCKED,       /* waiting for an event; task_wake makes it ready */
    TASK_DEAD,          /* finished; freed by the next schedule() */
};

struct task {
    uint64_t rsp;               /* saved stack pointer while not running */
    uint64_t id;
    char name[16];
    enum task_state state;
    uint64_t wake_tick;         /* TASK_SLEEPING: when to wake; TASK_BLOCKED:
                                   a deadline (0 = none), see task_block_until */
    uint8_t *stack;             /* kernel stack (NULL for the boot task) */
    uint64_t stack_size;
    int no_preempt;             /* set: interrupts run, but never switch away */
    int cpu;                    /* the processor running it (TASK_RUNNING), or
                                   that ran it last */
    uint32_t affinity;          /* the processors it may run on, a bit each */
    struct task *rq_next;       /* in a run queue (TASK_READY) */
    int on_rq;                  /* which one: processor index + 1, 0 none */
    int rt;                     /* urgent: 1 to RAT_RT_MAX; 0: like most */
    int fresh;                  /* woken, and no tick has found it running
                                   since: before those that compute */
    uint64_t ready_since;       /* the tick it began to wait for a processor */
    uint64_t turn_ends;         /* having waited long: the tick that ends the
                                   turn it got, 0 none */
    int ran_urgent;             /* it was picked as such, ... */
    uint64_t ran_from;          /* ... at this time (kept while it is urgent) */
    struct rt_budget budget;
    uint64_t zeroed;            /* pages mmap has ready for it, not mapped yet:
                                   the first's physical address, 0 none
                                   (usermem.c; freed with the task) */
    int idle;                   /* a processor's idle task: only that one runs it */
    volatile int kill;          /* ended while running on another processor:
                                   its next way into the kernel ends it */
    struct process *process;    /* user process this task runs, or NULL */
    struct task *next;          /* circular list of all tasks */

    /* A user thread. */
    uint64_t tid;               /* thread id: the main thread's is the pid;
                                   others come from the same numbers, so a
                                   tid is never some process's pid */
    uint64_t fs_base;           /* the FS segment base (thread-local storage):
                                   loaded into the MSR whenever it runs */
    struct task *next_in_process;   /* the process's threads */
    struct ipc_call call;       /* the call this thread is blocked in */

    /* The wait queue it is on (waitq.h), if any. */
    struct waitq *wq;
    struct task *wq_next;
    uint64_t wq_key;            /* what it waits for there (a futex address) */
    int wq_woken;               /* waitq_wake took it off (not a timeout) */

    /* FPU/SSE/AVX registers while the task is not running (fpu.h): an
       area of fpu_state_size bytes, 64-byte aligned, inside fpu_raw. */
    uint8_t *fpu_state;
    void *fpu_raw;

    /* Signals (signal.c). Each thread has its own blocked set; a signal
       sent to the thread itself (a fault, pthread_kill) waits here, one
       sent to the process in the process. */
    uint64_t sig_blocked;
    uint64_t sig_alt_sp, sig_alt_size;  /* sigaltstack (size 0: none) */
    uint64_t sig_pending;
    uint64_t sig_restore_mask;  /* sigsuspend: the set to put back ... */
    int sig_restore;            /* ... once a handler has been entered */
    int interruptible;          /* blocked where a signal may cut it short */
    int sig_woken;              /* a signal did (task_interrupt) */
    uint64_t sig_waiting;       /* sigwait: the signals it waits for */
};

struct process;

/* Turn the code that is running now (kernel_main) into the first task and
   create the idle task. */
void sched_init(void);

struct task *task_create(const char *name, void (*fn)(void *), void *arg);

/* Like task_create, for the task that runs a user process: while it runs,
   the scheduler keeps the process's address space loaded and TSS.RSP0
   pointing at the task's kernel stack. */
struct task *task_create_for_process(const char *name, void (*fn)(void *),
                                     void *arg, struct process *process);
/* The same, for a thread: linked into the process's threads with this tid. */
struct task *task_create_thread(const char *name, void (*fn)(void *), void *arg,
                                struct process *process, uint64_t tid);

/* Wait queues (waitq.h), with interrupts off. waitq_add puts the current
   task at the end of q, waiting for `key`; block after it, then
   waitq_remove(task_current()) (harmless if a waker already took it off).
   waitq_wake wakes up to n tasks (n < 0: all) waiting for `key` (key 0:
   whatever they wait for) and, if p is given, of process p; returns how
   many. task_terminate takes a task off its queue. */
void waitq_add(struct waitq *q, uint64_t key);
void waitq_remove(struct task *t);
int waitq_wake(struct waitq *q, uint64_t key, struct process *p, int64_t n);

/* Waiting that a signal may cut short (signal.c): the same as
   task_block_until and task_sleep_ms, but task_interrupt wakes them early.
   1 if it did (then the caller returns RAT_EINTR), 0 otherwise. Interrupts
   off for the block. */
int task_block_interruptible(uint64_t deadline);
int task_sleep_interruptible(uint64_t ms);
/* t waits interruptibly: wake it, marked "a signal". Interrupts off. */
void task_interrupt(struct task *t);

/* SYS_SET_FS_BASE: the calling thread's FS base. */
int64_t task_set_fs_base(uint64_t base);

void task_yield(void);                      /* give up the rest of the time slice */
void task_sleep_ms(uint64_t ms);

/* Like task_block, but woken at tick `deadline` at the latest (0 = never).
   The caller finds out which it was by looking at what it waited for. */
void task_block_until(uint64_t deadline);
uint64_t task_ticks_from_ms(uint64_t ms);
__attribute__((noreturn)) void task_exit(void);

/* Block the current task until someone calls task_wake on it. Call with
   interrupts off, right after checking the condition being waited for
   (otherwise the wake-up can be lost); returns with interrupts still off. */
void task_block(void);
void task_wake(struct task *t);

/* End another task (not the current one); the scheduler frees it. */
void task_terminate(struct task *t);

/* End every thread of p but the caller's (p may be another process): one
   running on another processor right now is told to stop, and waited for
   with the big kernel lock let go. Set p->hold_reap first: the dead stay
   (not freed) until the caller is done with them. Interrupts off. */
void task_end_others(struct process *p);

/* The current task ends at once: as task_exit, and off its wait queue.
   For a thread told to stop (task->kill), and one that lost a race to end
   its process. */
__attribute__((noreturn)) void task_die(void);

/* Another processor joins (smp.c, big kernel lock held): its idle task
   (the code running now, on its boot stack), then into the idle loop. */
void sched_cpu_join(void);
__attribute__((noreturn)) void sched_idle(void);

/* RAT_PROC_GETAFFINITY, RAT_PROC_SETAFFINITY, RAT_PROC_GETCPU (rat/abi.h):
   a thread's processors (tid 0: the caller's thread; another process's
   thread needs the same user, or root). */
int64_t sched_affinity(struct process *self, uint64_t op, uint64_t tid, uint64_t mask);

/* RAT_PROC_SETRT, _GETRT. */
int64_t sched_urgent(struct process *self, uint64_t op, uint64_t tid, uint64_t level);

struct task *task_current(void);
uint64_t sched_task_count(void);

/* Timer interrupt: request a task switch (each tick is one time slice). */
void sched_tick(void);
/* Ticks that found the CPU idle (see sched_tick). */
uint64_t sched_idle_ticks(void);
/* End of interrupt handling, after the EOI: switch tasks if requested. */
void sched_preempt_check(void);

/* In the middle of a long system call: interrupts come in, other processors
   get the kernel lock, and whoever is due runs. Anything may have changed
   afterwards, and the caller may not come back (its program was ended): it
   must hold nothing that is not freed with its task. */
void sched_pause(void);
