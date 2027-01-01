/*
 * signal.c - signals between processes (docs/signals.md).
 *
 * A signal is a number sent to a process (or one of its threads). What
 * happens is the process's action for it (SYS_SIGACTION): the default, to
 * ignore it, or to run a handler.
 *
 * The defaults are acted on as the signal is sent, in the sender's
 * context: ending the process goes the way SYS_KILL always went (its
 * teardown runs here and its threads are dropped wherever they are
 * blocked), stopping marks the process stopped, continuing wakes it. Only
 * a signal that runs a handler, or one the target blocks, waits: as a bit
 * in the thread's or the process's pending set.
 *
 * Pending signals are taken on the way back to user mode (isr.c calls
 * signal_return_to_user after every interrupt and system call that came
 * from ring 3). A handler is run by changing the saved registers: the
 * kernel writes a frame below the user stack pointer (rat/signal.h: the
 * registers as they were, the blocked set, the FPU state) and returns to
 * the handler instead, with the frame's return address pointing at the
 * restorer. The restorer calls SYS_SIGRETURN, which puts the registers
 * back from the frame.
 *
 * A thread blocked in an interruptible wait (receive, accept, a call not
 * yet accepted, futex, sleep, wait) is woken and its system call returns
 * RAT_EINTR, so the handler runs soon. A call the server has already
 * accepted is not cut off: the server gets RAT_MSG_CANCEL and decides.
 */

#include "signal.h"
#include "process.h"
#include "sched.h"
#include "ipc.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../hardware/isr.h"
#include "../hardware/fpu.h"
#include "../hardware/timer.h"
#include "../hardware/smp.h"
#include "../memory/vmm.h"
#include "../memory/heap.h"
#include <rat/abi.h>

#define USER_TOP ((uint64_t)1 << 47)    /* the lower half ends here */

#define BIT(s) RAT_SIGBIT(s)
#define UNBLOCKABLE (BIT(RAT_SIGKILL) | BIT(RAT_SIGSTOP))
#define STOP_SIGS (BIT(RAT_SIGSTOP) | BIT(RAT_SIGTSTP) | BIT(RAT_SIGTTIN) | BIT(RAT_SIGTTOU))
#define ALL_SIGS ((1ull << (RAT_NSIG - 1)) - 1)

/* rflags bits a handler may change in the saved state: the arithmetic
   flags and the direction flag. Not IF, IOPL, TF and the rest. */
#define USER_RFLAGS 0x0CD5ull

enum action { ACT_TERM, ACT_CORE, ACT_IGN, ACT_STOP, ACT_CONT };

static enum action default_action(int sig)
{
    switch (sig) {
    case RAT_SIGCHLD: case RAT_SIGURG: case RAT_SIGWINCH: case RAT_SIGIO:
    case RAT_SIGLOST:
        return ACT_IGN;
    case RAT_SIGSTOP: case RAT_SIGTSTP: case RAT_SIGTTIN: case RAT_SIGTTOU:
        return ACT_STOP;
    case RAT_SIGCONT:
        return ACT_CONT;
    case RAT_SIGQUIT: case RAT_SIGILL: case RAT_SIGTRAP: case RAT_SIGABRT:
    case RAT_SIGEMT: case RAT_SIGFPE: case RAT_SIGBUS: case RAT_SIGSEGV:
    case RAT_SIGSYS: case RAT_SIGXCPU: case RAT_SIGXFSZ:
        return ACT_CORE;            /* "and a core dump": LeptOS writes none */
    default:
        return ACT_TERM;
    }
}

static int valid(uint64_t sig)
{
    return sig >= 1 && sig < RAT_NSIG;
}

/* What p does with sig: its handler, or the default (ACT_*), as one
   value. -1 for a handler. */
static int effective(const struct process *p, int sig)
{
    uint64_t h = p->sig_act[sig].handler;
    if (h == RAT_SIG_IGN)
        return sig == RAT_SIGCONT ? ACT_CONT : ACT_IGN;   /* SIGCONT still continues */
    if (h == RAT_SIG_DFL)
        return default_action(sig);
    return -1;
}

int signal_deliverable(struct task *t)
{
    struct process *p = t->process;
    if (!p)
        return 0;
    return ((t->sig_pending | p->sig_pending) & ~t->sig_blocked) != 0;
}

static int live(const struct task *t)
{
    return t->state != TASK_DEAD;
}

/* Can t take a signal soon: running, ready, or waiting where a signal
   cuts the wait short? (Not one waiting for a server's reply after the
   cancel went: that one takes it only when the reply comes.) */
static int prompt(const struct task *t)
{
    return t->state == TASK_READY || t->state == TASK_RUNNING ||
           ((t->state == TASK_BLOCKED || t->state == TASK_SLEEPING) && t->interruptible);
}

/* The thread to act on a signal sent to process p, other than `except`:
   the running one first, if it is p's and does not block it; then one
   that does not block it and can take it soon; then any that does not
   block it; or NULL. */
static struct task *pick_thread_except(struct process *p, int sig, struct task *except)
{
    struct task *me = task_current();
    if (me->process == p && me != except && !(me->sig_blocked & BIT(sig)))
        return me;
    struct task *any = NULL;
    for (struct task *t = p->threads; t; t = t->next_in_process) {
        if (t == except || !live(t) || (t->sig_blocked & BIT(sig)))
            continue;
        if (prompt(t))
            return t;
        if (!any)
            any = t;
    }
    return any;
}

static struct task *pick_thread(struct process *p, int sig)
{
    return pick_thread_except(p, sig, NULL);
}

/* A thread with a signal to take: if it waits interruptibly, wake it; if
   it waits for a server that holds its call, tell the server. */
/* A thread running on another processor right now: interrupt it there,
   so it looks at its signals now (on its way back to user mode), not at
   its next tick. */
static void nudge(struct task *t)
{
    if (t->state == TASK_RUNNING && t->cpu != this_cpu()->index)
        smp_resched(t->cpu);
}

static void kick(struct task *t)
{
    nudge(t);
    task_interrupt(t);
    if (t->call.state == CALL_ACCEPTED && t->call.server && !t->call.cancel_sent) {
        uint64_t data[2] = { t->tid, t->process ? t->process->pid : 0 };
        /* Sent only if the server's mailbox had room; if not, the caller
           tries again from ipc_call until it has. */
        if (ipc_send_from_kernel(t->call.server, RAT_MSG_CANCEL, data, sizeof(data)) >= 0)
            t->call.cancel_sent = 1;
    }
}

/* Signals sent to p that wait for a thread: `except` (a thread ending,
   or one that has just blocked some) will not take them, so hand each
   to another -- one that does not block it, else one in sigwait for it.
   Interrupts off. */
void signal_repost(struct process *p, struct task *except)
{
    uint64_t pend = p->sig_pending & ALL_SIGS;
    while (pend) {
        int sig = __builtin_ctzll(pend) + 1;
        pend &= ~BIT(sig);
        struct task *t = pick_thread_except(p, sig, except);
        if (t) {
            if (t != task_current())
                kick(t);
            continue;
        }
        for (struct task *w = p->threads; w; w = w->next_in_process)
            if (w != except && live(w) && (w->sig_waiting & BIT(sig))) {
                task_interrupt(w);
                break;
            }
    }
}

/* ---- Stopping and continuing -------------------------------------------- */

static void stop_process(struct process *p, int sig)
{
    if (p->stopped)
        return;
    p->stopped = 1;
    p->stop_sig = sig;
    p->wait_report = 1;
    for (struct task *t = p->threads; t; t = t->next_in_process)
        nudge(t);                       /* each stops on its way to user mode */
    signal_child_event(p, 1);
}

static void continue_process(struct process *p)
{
    p->sig_pending &= ~STOP_SIGS;
    for (struct task *t = p->threads; t; t = t->next_in_process)
        t->sig_pending &= ~STOP_SIGS;
    if (!p->stopped)
        return;
    p->stopped = 0;
    p->wait_report = 2;
    waitq_wake(&p->stop_wq, 0, NULL, -1);
    signal_child_event(p, 1);
}

/* A thread of a stopped process, on its way to user mode: wait here until
   SIGCONT (or SIGKILL, which drops the thread from the queue for good). */
static void wait_while_stopped(struct process *p)
{
    uint64_t flags = irq_save();
    while (p->stopped) {
        waitq_add(&p->stop_wq, 0);
        task_block();
        waitq_remove(task_current());
    }
    irq_restore(flags);
}

/* ---- Ending a process --------------------------------------------------- */

static __attribute__((noreturn)) void end_self(int sig)
{
    struct process *p = process_current();
    p->term_sig = (uint32_t)sig;
    process_exit(128 + (uint64_t)sig);
}

static int64_t end_process(struct process *p, int sig)
{
    if (p == process_current())
        end_self(sig);
    p->term_sig = (uint32_t)sig;
    return process_end(p, 128 + (uint64_t)sig);
}

/* ---- Sending ------------------------------------------------------------ */

int64_t signal_send(struct process *from, struct process *p, int sig, struct task *thread,
                    const struct rat_siginfo *info)
{
    if (!valid((uint64_t)sig))
        return RAT_EINVAL;
    if (p->state != PROCESS_RUNNING)
        return 0;                       /* already ending */
    if (sig == RAT_SIGKILL)
        return end_process(p, sig);

    uint64_t flags = irq_save();
    if (sig == RAT_SIGCONT)
        continue_process(p);
    if (BIT(sig) & STOP_SIGS) {
        p->sig_pending &= ~BIT(RAT_SIGCONT);
        for (struct task *t = p->threads; t; t = t->next_in_process)
            t->sig_pending &= ~BIT(RAT_SIGCONT);
    }
    if (sig == RAT_SIGSTOP) {
        stop_process(p, sig);
        irq_restore(flags);
        return 0;
    }

    int act = effective(p, sig);
    struct task *t = thread ? thread : pick_thread(p, sig);
    int blocked = !t || (t->sig_blocked & BIT(sig));
    /* Ignored: dropped, unless it is blocked and ignored only by default
       (SIGCONT, SIGCHLD, SIGWINCH ...): then it waits, for sigwait
       (POSIX); taken later with the default action, it is dropped then. */
    if ((act == ACT_IGN || act == ACT_CONT) &&
        (!blocked || p->sig_act[sig].handler == RAT_SIG_IGN)) {
        irq_restore(flags);
        return 0;
    }
    if (!blocked && (act == ACT_TERM || act == ACT_CORE)) {
        irq_restore(flags);
        return end_process(p, sig);
    }
    if (!blocked && act == ACT_STOP) {
        stop_process(p, sig);
        irq_restore(flags);
        return 0;
    }

    /* A handler to run, or a signal blocked for now: it waits. */
    struct rat_siginfo i;
    if (info) {
        i = *info;
    } else {
        i = (struct rat_siginfo){ .code = from ? RAT_SI_USER : RAT_SI_KERNEL,
                                  .pid = from ? from->pid : 0, .uid = from ? from->uid : 0 };
    }
    i.signo = sig;
    p->sig_info[sig] = i;
    if (thread)
        thread->sig_pending |= BIT(sig);
    else
        p->sig_pending |= BIT(sig);
    if (t && !blocked) {
        kick(t);
    } else {
        /* blocked: a thread in sigwait for it takes it */
        for (struct task *w = p->threads; w; w = w->next_in_process)
            if (live(w) && (w->sig_waiting & BIT(sig)) && (!thread || w == thread)) {
                task_interrupt(w);
                break;
            }
    }
    irq_restore(flags);
    return 0;
}

void signal_child_event(struct process *child, int stopped_or_continued)
{
    struct process *parent = child->parent;
    if (!parent || parent->state != PROCESS_RUNNING)
        return;
    if (stopped_or_continued && (parent->sig_act[RAT_SIGCHLD].flags & RAT_SA_NOCLDSTOP))
        return;
    struct rat_siginfo info = {
        .code = RAT_SI_KERNEL, .pid = child->pid, .uid = child->uid,
        .status = (int32_t)(stopped_or_continued
                  ? (child->stopped ? (uint32_t)(0x7f | child->stop_sig << 8) : 0xffffu)
                  : signal_wait_status(child)),
    };
    signal_send(NULL, parent, RAT_SIGCHLD, NULL, &info);
}

int signal_children_unwanted(const struct process *p)
{
    const struct rat_sigaction *a = &p->sig_act[RAT_SIGCHLD];
    return a->handler == RAT_SIG_IGN || (a->flags & RAT_SA_NOCLDWAIT);
}

uint32_t signal_wait_status(const struct process *p)
{
    if (p->term_sig)
        return p->term_sig & 0x7f;
    return (uint32_t)(p->exit_code & 0xFF) << 8;
}

void signal_inherit(struct process *child, struct process *parent)
{
    for (int s = 1; s < RAT_NSIG; s++)
        if (parent->sig_act[s].handler == RAT_SIG_IGN)
            child->sig_act[s].handler = RAT_SIG_IGN;
    struct task *me = task_current();
    child->sig_initial_mask = me->process == parent ? me->sig_blocked : 0;
}

void signal_exec(struct process *p, struct task *t)
{
    /* The handlers were the old program's code: gone with it. */
    for (int s = 1; s < RAT_NSIG; s++)
        if (p->sig_act[s].handler != RAT_SIG_IGN)
            p->sig_act[s] = (struct rat_sigaction){ .handler = RAT_SIG_DFL };
        else
            p->sig_act[s] = (struct rat_sigaction){ .handler = RAT_SIG_IGN };
    t->sig_restore = 0;                 /* no sigsuspend to come back to */
    t->sig_waiting = 0;
    t->sig_alt_size = 0;                /* the old program's memory */
}

/* ---- Running a handler -------------------------------------------------- */

static int on_alt_stack(const struct task *t, uint64_t rsp)
{
    return t->sig_alt_size && rsp > t->sig_alt_sp && rsp <= t->sig_alt_sp + t->sig_alt_size;
}

int64_t signal_sys_altstack(const struct interrupt_frame *f, uint64_t user_new, uint64_t user_old)
{
    struct task *t = task_current();
    struct rat_sigstack s, old = {
        .sp = t->sig_alt_sp, .size = t->sig_alt_size,
        .flags = !t->sig_alt_size ? RAT_SS_DISABLE : on_alt_stack(t, f->rsp) ? RAT_SS_ONSTACK : 0,
    };
    if ((user_new && !vmm_user_range_ok(user_new, sizeof(s), 0)) ||
        (user_old && !vmm_user_range_ok(user_old, sizeof(old), 1)))
        return RAT_EFAULT;
    if (user_new) {
        memcpy(&s, (const void *)user_new, sizeof(s));
        if (old.flags & RAT_SS_ONSTACK)
            return RAT_EPERM;
        if (s.flags & ~(uint64_t)RAT_SS_DISABLE)
            return RAT_EINVAL;
        if (s.flags & RAT_SS_DISABLE) {
            t->sig_alt_sp = t->sig_alt_size = 0;
        } else {
            if (s.size < RAT_SIGSTACK_MIN || s.sp >= USER_TOP || s.size > USER_TOP - s.sp)
                return RAT_EINVAL;
            t->sig_alt_sp = s.sp;
            t->sig_alt_size = s.size;
        }
    }
    if (user_old)
        memcpy((void *)user_old, &old, sizeof(old));
    return 0;
}

/* Set up f to enter the handler for sig; 0, or -1 if the frame does not
   fit on the user stack (then the process is ended). */
static int enter_handler(struct interrupt_frame *f, struct task *t, int sig,
                         const struct rat_sigaction *act, const struct rat_siginfo *info)
{
    uint64_t top = f->rsp - 128;        /* below the red zone */
    uint64_t lowest = 4096;
    if ((act->flags & RAT_SA_ONSTACK) && t->sig_alt_size && !on_alt_stack(t, f->rsp)) {
        top = t->sig_alt_sp + t->sig_alt_size;
        lowest = t->sig_alt_sp;
    }
    uint64_t fpu_at = (top - fpu_state_size) & ~63ull;
    uint64_t frame = ((fpu_at - sizeof(struct rat_sigframe)) & ~15ull) - 8;
    if (top > USER_TOP || frame < lowest || frame > top ||
        !vmm_user_range_ok(frame, top - frame, 1))
        return -1;

    fpu_save(t->fpu_state);             /* the registers are the program's */
    memcpy((void *)fpu_at, t->fpu_state, fpu_state_size);

    struct rat_sigframe *sf = (struct rat_sigframe *)frame;
    memset(sf, 0, sizeof(*sf));
    sf->ret = act->restorer;
    sf->info = *info;
    sf->info.signo = sig;
    sf->context.magic = RAT_SIGFRAME_MAGIC;
    sf->context.mask = t->sig_restore ? t->sig_restore_mask : t->sig_blocked;
    t->sig_restore = 0;
    struct rat_sigregs *r = &sf->context.regs;
    r->r15 = f->r15; r->r14 = f->r14; r->r13 = f->r13; r->r12 = f->r12;
    r->r11 = f->r11; r->r10 = f->r10; r->r9 = f->r9; r->r8 = f->r8;
    r->rbp = f->rbp; r->rdi = f->rdi; r->rsi = f->rsi; r->rdx = f->rdx;
    r->rcx = f->rcx; r->rbx = f->rbx; r->rax = f->rax;
    r->rip = f->rip; r->rflags = f->rflags; r->rsp = f->rsp;
    sf->context.fpu = fpu_at;
    sf->context.fpu_size = fpu_state_size;

    f->rip = act->handler;
    f->rsp = frame;
    f->rdi = (uint64_t)sig;
    f->rsi = (uint64_t)&sf->info;
    f->rdx = (uint64_t)&sf->context;
    f->rax = 0;
    f->rflags &= ~(0x400ull | 0x100ull);    /* DF and TF clear, as the ABI wants */

    t->sig_blocked |= act->mask | (act->flags & RAT_SA_NODEFER ? 0 : BIT(sig));
    t->sig_blocked &= ~UNBLOCKABLE;
    return 0;
}

/* Take one signal t may act on: the lowest numbered, its own before its
   process's. 0 if none. */
static int take(struct task *t, struct rat_siginfo *info)
{
    struct process *p = t->process;
    uint64_t mine = t->sig_pending & ~t->sig_blocked;
    uint64_t proc = p->sig_pending & ~t->sig_blocked;
    uint64_t from = mine ? mine : proc;
    if (!from)
        return 0;
    int sig = __builtin_ctzll(from) + 1;
    if (mine)
        t->sig_pending &= ~BIT(sig);
    else
        p->sig_pending &= ~BIT(sig);
    *info = p->sig_info[sig];
    return sig;
}

void signal_return_to_user(struct interrupt_frame *f)
{
    struct task *t = task_current();
    struct process *p = t->process;
    if (!p)
        return;
    if (!p->stopped && !t->sig_restore && !signal_deliverable(t))
        return;                         /* the usual case: nothing to do */

    uint64_t flags = irq_save();
    for (;;) {
        if (p->stopped) {
            wait_while_stopped(p);
            continue;
        }
        struct rat_siginfo info;
        int sig = take(t, &info);
        if (!sig)
            break;
        int act = effective(p, sig);
        if (act == ACT_IGN || act == ACT_CONT)
            continue;
        if (act == ACT_STOP) {
            stop_process(p, sig);
            continue;
        }
        if (act == ACT_TERM || act == ACT_CORE) {
            irq_restore(flags);
            end_self(sig);
        }
        struct rat_sigaction a = p->sig_act[sig];
        if (enter_handler(f, t, sig, &a, &info) < 0) {
            kprintf("signal %d for '%s' (pid %lu): no room for the handler's frame on "
                    "its stack: ended\n", sig, p->name, p->pid);
            irq_restore(flags);
            end_self(RAT_SIGSEGV);
        }
        if (a.flags & RAT_SA_RESETHAND)
            p->sig_act[sig] = (struct rat_sigaction){ 0 };
        break;                          /* one handler at a time */
    }
    if (t->sig_restore) {               /* sigsuspend, and no handler ran */
        t->sig_blocked = t->sig_restore_mask;
        t->sig_restore = 0;
    }
    irq_restore(flags);
}

/* ---- CPU faults --------------------------------------------------------- */

int signal_fault_sig(uint64_t vector)
{
    switch (vector) {
    case 0: case 16: case 19: return RAT_SIGFPE;    /* divide, x87, SIMD */
    case 1: case 3:          return RAT_SIGTRAP;
    case 6:                  return RAT_SIGILL;
    case 17:                 return RAT_SIGBUS;     /* alignment check */
    default:                 return RAT_SIGSEGV;    /* #GP, #PF, #SS, ... */
    }
}

int signal_fault(struct interrupt_frame *f, uint64_t vector, uint64_t addr)
{
    struct task *t = task_current();
    struct process *p = t->process;
    if (!p)
        return 0;
    int sig = signal_fault_sig(vector);
    /* Blocked or ignored, a fault cannot be passed over: the instruction
       would only fault again. Then the process ends. */
    if (effective(p, sig) != -1 || (t->sig_blocked & BIT(sig)))
        return 0;
    struct rat_siginfo info = { .signo = sig, .code = RAT_SI_KERNEL, .pid = p->pid,
                                .uid = p->uid, .addr = addr, .trapno = vector };
    struct rat_sigaction a = p->sig_act[sig];
    uint64_t flags = irq_save();
    int ok = enter_handler(f, t, sig, &a, &info) == 0;
    if (ok && (a.flags & RAT_SA_RESETHAND))
        p->sig_act[sig] = (struct rat_sigaction){ 0 };
    irq_restore(flags);
    return ok;
}

/* ---- System calls ------------------------------------------------------- */

int64_t signal_sys_action(struct process *self, uint64_t sig, uint64_t user_new, uint64_t user_old)
{
    if (!valid(sig))
        return RAT_EINVAL;
    struct rat_sigaction n;
    if (user_new) {
        if (sig == RAT_SIGKILL || sig == RAT_SIGSTOP)
            return RAT_EINVAL;
        if (!vmm_user_range_ok(user_new, sizeof(n), 0))
            return RAT_EFAULT;
        memcpy(&n, (const void *)user_new, sizeof(n));
        if (n.handler > RAT_SIG_IGN && (n.handler >= USER_TOP || !n.restorer ||
                                        n.restorer >= USER_TOP))
            return RAT_EINVAL;
        n.mask &= ALL_SIGS & ~UNBLOCKABLE;
    }
    if (user_old) {
        if (!vmm_user_range_ok(user_old, sizeof(n), 1))
            return RAT_EFAULT;
        memcpy((void *)user_old, &self->sig_act[sig], sizeof(n));
    }
    if (user_new) {
        uint64_t flags = irq_save();
        self->sig_act[sig] = n;
        /* Ignored from now on: what waits is dropped (POSIX). */
        if (effective(self, (int)sig) == ACT_IGN) {
            self->sig_pending &= ~BIT(sig);
            for (struct task *t = self->threads; t; t = t->next_in_process)
                t->sig_pending &= ~BIT(sig);
        }
        irq_restore(flags);
    }
    return 0;
}

int64_t signal_sys_procmask(uint64_t how, uint64_t set)
{
    struct task *t = task_current();
    uint64_t old = t->sig_blocked;
    set &= ALL_SIGS;
    switch (how) {
    case RAT_SIG_BLOCK:   t->sig_blocked |= set; break;
    case RAT_SIG_UNBLOCK: t->sig_blocked &= ~set; break;
    case RAT_SIG_SETMASK: t->sig_blocked = set; break;
    default:              return RAT_EINVAL;
    }
    t->sig_blocked &= ~UNBLOCKABLE;
    /* Newly blocked signals waiting for the process: another thread may
       take them now. (What was unblocked is taken on the way out.) */
    if (t->process && (t->sig_blocked & ~old & t->process->sig_pending)) {
        uint64_t flags = irq_save();
        signal_repost(t->process, t);
        irq_restore(flags);
    }
    return (int64_t)old;
}

int64_t signal_sys_pending(void)
{
    struct task *t = task_current();
    return (int64_t)((t->sig_pending | t->process->sig_pending) & ALL_SIGS);
}

int64_t signal_sys_suspend(uint64_t set)
{
    struct task *t = task_current();
    uint64_t old = t->sig_blocked;
    uint64_t flags = irq_save();
    t->sig_blocked = set & ALL_SIGS & ~UNBLOCKABLE;
    for (;;) {
        /* a waiting signal ignored by default does not end the wait: drop it */
        uint64_t open = ~t->sig_blocked;
        for (int s = 1; s < RAT_NSIG; s++) {
            int act = effective(t->process, s);
            if ((open & BIT(s)) && (act == ACT_IGN || act == ACT_CONT)) {
                t->sig_pending &= ~BIT(s);
                t->process->sig_pending &= ~BIT(s);
            }
        }
        if (signal_deliverable(t))
            break;
        task_block_interruptible(0);
    }
    t->sig_restore_mask = old;          /* back once the handler is entered */
    t->sig_restore = 1;
    irq_restore(flags);
    return RAT_EINTR;
}

/* The FPU area from a frame, made safe for fxrstor/xrstor: reserved bits
   a program set there would fault in the kernel. */
static void sanitize_fpu(uint8_t *area, uint32_t mxcsr_mask)
{
    uint32_t *mxcsr = (uint32_t *)(area + 24);
    *mxcsr &= mxcsr_mask ? mxcsr_mask : 0xFFBF;
    *(uint32_t *)(area + 28) = mxcsr_mask;
    if (fpu_xsave) {
        uint64_t *hdr = (uint64_t *)(area + 512);
        hdr[0] &= fpu_xcr0;             /* XSTATE_BV: only what we turned on */
        for (int i = 1; i < 8; i++)
            hdr[i] = 0;                 /* XCOMP_BV (standard form) and reserved */
    }
}

int64_t signal_sys_return(struct interrupt_frame *f)
{
    struct task *t = task_current();
    uint64_t at = f->rsp - 8;           /* the handler's ret took the word at `ret` */
    struct rat_sigframe sf;
    if (!vmm_user_range_ok(at, sizeof(sf), 0))
        end_self(RAT_SIGSEGV);
    memcpy(&sf, (const void *)at, sizeof(sf));
    const struct rat_sigregs *r = &sf.context.regs;
    if (sf.context.magic != RAT_SIGFRAME_MAGIC || sf.context.fpu_size != fpu_state_size ||
        (sf.context.fpu & 63) || !vmm_user_range_ok(sf.context.fpu, fpu_state_size, 0) ||
        r->rip >= USER_TOP || r->rsp >= USER_TOP) {
        kprintf("sigreturn: a damaged signal frame in '%s' (pid %lu): ended\n",
                t->process->name, t->process->pid);
        end_self(RAT_SIGSEGV);
    }

    uint32_t mxcsr_mask = *(uint32_t *)(t->fpu_state + 28);
    memcpy(t->fpu_state, (const void *)sf.context.fpu, fpu_state_size);
    sanitize_fpu(t->fpu_state, mxcsr_mask);
    fpu_restore(t->fpu_state);

    f->r15 = r->r15; f->r14 = r->r14; f->r13 = r->r13; f->r12 = r->r12;
    f->r11 = r->r11; f->r10 = r->r10; f->r9 = r->r9; f->r8 = r->r8;
    f->rbp = r->rbp; f->rdi = r->rdi; f->rsi = r->rsi; f->rdx = r->rdx;
    f->rcx = r->rcx; f->rbx = r->rbx;
    f->rip = r->rip;
    f->rsp = r->rsp;
    f->rflags = (f->rflags & ~USER_RFLAGS) | (r->rflags & USER_RFLAGS);
    t->sig_blocked = sf.context.mask & ALL_SIGS & ~UNBLOCKABLE;
    return (int64_t)r->rax;             /* the dispatcher puts it in rax */
}

/* May self send p this signal? SIGCONT may go to any process of the same
   session, whoever runs it (POSIX): a shell continues its job even when
   that is a root program (sudo). */
static int may_send(const struct process *self, const struct process *p, int sig)
{
    return process_may_signal(self, p) || (sig == RAT_SIGCONT && p->sid == self->sid);
}

/* kill(-pgid), kill(0), kill(-1): every match we may signal, ourselves
   last (an ending signal does not come back). RAT_ENOPROC if none
   matched, RAT_EPERM if we may signal none of them. */
#define GROUP_SEND_MAX 256

struct group_scan {
    struct process *self;
    int64_t target;             /* 0: our group; -1: all; else -pgid */
    uint64_t *pids;
    int count, matched;
    int sig;
};

static void group_match(struct process *p, void *ctx)
{
    struct group_scan *g = ctx;
    if (p->state != PROCESS_RUNNING)
        return;
    if (g->target == -1) {
        if (p->pid == 1 || p == g->self || p->is_driver || !p->parent)
            return;
    } else {
        uint64_t pgid = g->target == 0 ? g->self->pgid : (uint64_t)-g->target;
        if (p->pgid != pgid)
            return;
    }
    g->matched++;
    if (!may_send(g->self, p, g->sig))
        return;
    if (g->count < GROUP_SEND_MAX)
        g->pids[g->count++] = p->pid;
}

static int64_t send_group(struct process *self, int64_t target, int sig)
{
    uint64_t *pids = kmalloc(GROUP_SEND_MAX * sizeof(uint64_t));
    if (!pids)
        return RAT_EAGAIN;              /* no memory for the list */
    struct group_scan g = { self, target, pids, 0, 0, sig };
    uint64_t flags = irq_save();
    process_for_each(group_match, &g);
    irq_restore(flags);
    int64_t result = !g.matched ? RAT_ENOPROC : !g.count ? RAT_EPERM : 0;
    int me = 0;
    for (int i = 0; result == 0 && sig != RAT_SIG_TEST && i < g.count; i++) {
        if (pids[i] == self->pid) {
            me = 1;
            continue;
        }
        flags = irq_save();
        struct process *p = process_find(pids[i]);
        int live = p && p->state == PROCESS_RUNNING;
        irq_restore(flags);
        if (live)
            signal_send(self, p, sig, NULL, NULL);
    }
    kfree(pids);
    if (me && result == 0)
        return signal_send(self, self, sig, NULL, NULL);
    return result;
}

int64_t signal_sys_send(struct process *self, uint64_t pid, uint64_t sig)
{
    if (sig != RAT_SIG_TEST && !valid(sig))
        return RAT_EINVAL;
    if ((int64_t)pid <= 0)
        return send_group(self, (int64_t)pid, (int)sig);
    uint64_t flags = irq_save();
    struct process *p = process_find(pid);
    if (!p || p->state != PROCESS_RUNNING) {
        irq_restore(flags);
        return RAT_ENOPROC;
    }
    if (!may_send(self, p, (int)sig)) {
        irq_restore(flags);
        return RAT_EPERM;
    }
    irq_restore(flags);
    if (sig == RAT_SIG_TEST)
        return 0;
    return signal_send(self, p, (int)sig, NULL, NULL);
}

/* pthread_kill: to one thread of our own process. Interrupts stay off
   while it is found and sent to, so it cannot end in between. */
int64_t signal_sys_tkill(struct process *self, uint64_t tid, uint64_t sig)
{
    if (sig != RAT_SIG_TEST && !valid(sig))
        return RAT_EINVAL;
    uint64_t flags = irq_save();
    struct task *t = NULL;
    for (struct task *x = self->threads; x && !t; x = x->next_in_process)
        if (x->tid == tid && live(x))
            t = x;
    int64_t r = !t ? RAT_ENOPROC : sig == RAT_SIG_TEST ? 0 : signal_send(self, self, (int)sig, t, NULL);
    irq_restore(flags);
    return r;
}

/* sigwait, sigwaitinfo, sigtimedwait: a signal of set taken without a
   handler. The thread's own pending signals come first, as in take(). */
int64_t signal_sys_wait(uint64_t set, uint64_t user_info, uint64_t timeout_ms)
{
    struct task *t = task_current();
    struct process *p = t->process;
    set &= ALL_SIGS & ~UNBLOCKABLE;
    if (!set || !p)
        return RAT_EINVAL;
    if (user_info && !vmm_user_range_ok(user_info, sizeof(struct rat_siginfo), 1))
        return RAT_EFAULT;
    uint64_t deadline = 0;
    if (timeout_ms != ~0ull && timeout_ms)
        deadline = timer_ticks() + task_ticks_from_ms(timeout_ms) + 1;
    struct rat_siginfo info;
    int sig = 0, own = 0;
    uint64_t flags = irq_save();
    for (;;) {
        uint64_t mine = t->sig_pending & set, proc = p->sig_pending & set;
        if (mine | proc) {
            own = mine != 0;
            sig = __builtin_ctzll(mine ? mine : proc) + 1;
            if (mine)
                t->sig_pending &= ~BIT(sig);
            else
                p->sig_pending &= ~BIT(sig);
            info = p->sig_info[sig];
            break;
        }
        if (signal_deliverable(t)) {    /* a handler first: the caller may retry */
            irq_restore(flags);
            return RAT_EINTR;
        }
        if (timeout_ms == 0 || (deadline && timer_ticks() >= deadline)) {
            irq_restore(flags);
            return RAT_EAGAIN;
        }
        t->sig_waiting = set;
        task_block_interruptible(deadline);
        t->sig_waiting = 0;
    }
    /* Checked again, still with interrupts off: while we slept another
       thread may have unmapped the buffer or made it read-only. Then the
       signal stays pending, for the next wait. */
    if (user_info && !vmm_user_range_ok(user_info, sizeof info, 1)) {
        if (own)
            t->sig_pending |= BIT(sig);
        else
            p->sig_pending |= BIT(sig);
        irq_restore(flags);
        return RAT_EFAULT;
    }
    if (user_info)
        memcpy((void *)user_info, &info, sizeof info);
    irq_restore(flags);
    return sig;
}

/* ---- Interval timers (alarm, setitimer) --------------------------------- */

/* One real-time timer per process, sending SIGALRM. Kept here, not in the
   process, so the tick looks at a short table: armed ones only. A pid is
   never used twice, so an entry whose process is gone is simply dropped.
   Some are left to root when users have taken theirs. */
#define ITIMERS 256
#define ITIMERS_USERS 224

static struct itimer {
    uint64_t pid;               /* 0: free */
    uint64_t next;              /* the tick it fires at */
    uint64_t interval;          /* ticks; 0: once */
} itimers[ITIMERS];

static uint64_t ticks_from_us(uint64_t us)
{
    if (us > ((uint64_t)1 << 40))
        us = (uint64_t)1 << 40;
    uint64_t t = (us * timer_hz() + 999999) / 1000000;
    return t ? t : 1;
}

static uint64_t us_from_ticks(uint64_t t)
{
    return t * 1000000 / timer_hz();
}

/* From the timer interrupt: the default (ending the process) cannot run
   here, so SIGALRM is made pending whatever its action, and the process
   acts on it at its next return to user mode (a thread waiting
   interruptibly is woken for that). */
static void alarm_fired(struct process *p)
{
    if (p->state != PROCESS_RUNNING || effective(p, RAT_SIGALRM) == ACT_IGN)
        return;
    p->sig_info[RAT_SIGALRM] = (struct rat_siginfo){ .signo = RAT_SIGALRM,
                                                     .code = RAT_SI_TIMER, .pid = p->pid };
    p->sig_pending |= BIT(RAT_SIGALRM);
    struct task *t = pick_thread(p, RAT_SIGALRM);
    if (t)
        kick(t);
}

void signal_process_exit(struct process *p)
{
    uint64_t flags = irq_save();
    for (int i = 0; i < ITIMERS; i++)
        if (itimers[i].pid == p->pid)
            itimers[i].pid = 0;
    irq_restore(flags);
}

void signal_tick(void)
{
    uint64_t now = timer_ticks();
    for (int i = 0; i < ITIMERS; i++) {
        struct itimer *it = &itimers[i];
        if (!it->pid || now < it->next)
            continue;
        struct process *p = process_find(it->pid);
        if (!p) {
            it->pid = 0;
            continue;
        }
        alarm_fired(p);
        if (it->interval)
            it->next = now + it->interval;
        else
            it->pid = 0;
    }
}

int64_t signal_sys_itimer(struct process *self, uint64_t user_new, uint64_t user_old)
{
    struct rat_itimer n = { 0, 0 };
    if (user_new) {
        if (!vmm_user_range_ok(user_new, sizeof(n), 0))
            return RAT_EFAULT;
        memcpy(&n, (const void *)user_new, sizeof(n));
    }
    if (user_old && !vmm_user_range_ok(user_old, sizeof(n), 1))
        return RAT_EFAULT;

    uint64_t flags = irq_save();
    struct itimer *mine = NULL, *free_slot = NULL;
    int slots = self->uid == RAT_ROOT_UID ? ITIMERS : ITIMERS_USERS;
    for (int i = 0; i < ITIMERS; i++) {
        if (itimers[i].pid == self->pid)
            mine = &itimers[i];
        else if (i < slots && !itimers[i].pid && !free_slot)
            free_slot = &itimers[i];
    }
    struct rat_itimer o = { 0, 0 };
    uint64_t now = timer_ticks();
    if (mine) {
        o.value_us = us_from_ticks(mine->next > now ? mine->next - now : 1);
        o.interval_us = us_from_ticks(mine->interval);
    }
    int64_t result = 0;
    if (user_new) {
        if (!n.value_us) {
            if (mine)
                mine->pid = 0;          /* disarmed */
        } else if (mine || free_slot) {
            struct itimer *it = mine ? mine : free_slot;
            it->pid = self->pid;
            it->next = now + ticks_from_us(n.value_us);
            it->interval = n.interval_us ? ticks_from_us(n.interval_us) : 0;
        } else {
            result = RAT_EFULL;         /* every slot armed */
        }
    }
    irq_restore(flags);
    if (user_old && result == 0)
        memcpy((void *)user_old, &o, sizeof(o));
    return result;
}
