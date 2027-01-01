/*
 * Futexes ("fast user-space mutexes"): the one thing a lock in user space
 * needs from the kernel. The lock is a 32-bit word in the program's memory,
 * taken and given back with atomic instructions -- no system call at all
 * while nobody else wants it. Only a thread that finds it taken asks the
 * kernel to sleep (futex_wait), and only an unlock that saw a sleeper asks
 * the kernel to wake one (futex_wake).
 *
 * futex_wait sleeps only if the word still holds the value the thread saw:
 * system calls run with interrupts off, so the check and going to sleep are
 * one step, and an unlock in between (which changes the word first) cannot
 * be missed.
 *
 * Sleepers wait in a small hash of wait queues, by address; a word is
 * private to its process (the same address in another process is another
 * futex).
 */

#include "process.h"
#include "sched.h"
#include "signal.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../hardware/timer.h"
#include "../memory/vmm.h"

#define FUTEX_BUCKETS 64

static struct waitq buckets[FUTEX_BUCKETS];

static struct waitq *bucket(uint64_t addr)
{
    return &buckets[(addr >> 2) % FUTEX_BUCKETS];
}

/* Sleep while *addr == expected, until futex_wake or timeout_ms (0: no
   limit). 0 when woken; RAT_EAGAIN if the word had changed already;
   RAT_ETIMEOUT. */
int64_t futex_wait(struct process *self, uint64_t addr, uint64_t expected, uint64_t timeout_ms)
{
    (void)self;
    if (addr & 3)
        return RAT_EINVAL;
    if (!vmm_user_range_ok(addr, 4, 0))
        return RAT_EFAULT;
    uint64_t deadline = timeout_ms ? timer_ticks() + task_ticks_from_ms(timeout_ms) : 0;

    uint64_t flags = irq_save();
    if (*(volatile uint32_t *)addr != (uint32_t)expected) {
        irq_restore(flags);
        return RAT_EAGAIN;
    }
    struct task *me = task_current();
    waitq_add(bucket(addr), addr);
    int interrupted = 0;
    while (!me->wq_woken && (!deadline || timer_ticks() < deadline)) {
        if (signal_deliverable(me)) {
            interrupted = 1;            /* its handler runs on the way out */
            break;
        }
        task_block_interruptible(deadline);
    }
    int woken = me->wq_woken;
    waitq_remove(me);
    irq_restore(flags);
    return woken ? 0 : interrupted ? RAT_EINTR : RAT_ETIMEOUT;
}

/* Wake up to `count` threads of ours sleeping on addr; returns how many. */
int64_t futex_wake(struct process *self, uint64_t addr, uint64_t count)
{
    if (addr == 0 || (addr & 3))        /* key 0 would mean "any word" */
        return RAT_EINVAL;
    int64_t n = count > 0x7FFFFFFF ? -1 : (int64_t)count;
    uint64_t flags = irq_save();
    int woken = n == 0 ? 0 : waitq_wake(bucket(addr), addr, self, n);
    irq_restore(flags);
    return woken;
}
