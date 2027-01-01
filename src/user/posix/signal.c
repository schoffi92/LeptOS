/*
 * signal.c - POSIX signals on the kernel's (docs/signals.md).
 *
 * The kernel keeps each process's actions and each thread's blocked set
 * (rat/signal.h). For a handler the program sets, the kernel is given
 * `dispatch` below instead: it turns the kernel's rat_siginfo into a
 * siginfo_t, notes whether the action asked for SA_RESTART, and calls the
 * program's function. The kernel returns from it through
 * __lept_sigrestore, which calls SYS_SIGRETURN.
 *
 * SA_RESTART: a call to a server that a signal took back (it was still
 * queued, so the server never saw it) comes back as RAT_EINTR after the
 * handler ran. lib/fs.c, lib/pty_client.c and socket.c then ask
 * rat_restart_hook (posix_sig_restart here), and send it again if the
 * handler wanted that; so do waitpid and sem_wait. File calls always go on.
 * Sleeps, poll and select never restart, as POSIX has it.
 *
 * Replaces newlib's signal.o, raise.o and abort.o, whose signals lived inside
 * the process: every function those define is defined here.
 */

#include <errno.h>
#include <reent.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include <rat/signal.h>

#include "callbufs.h"
#include "posix.h"
#include "rat.h"

/* What the program set for each signal: the kernel holds `dispatch` for
   a function, and the real SIG_DFL / SIG_IGN for those. */
static struct sigaction actions[NSIG];
static RAT_PER_THREAD volatile int restart_last;    /* the last handler had SA_RESTART */
static RAT_PER_THREAD volatile unsigned handlers_run;

unsigned posix_handlers_run(void)
{
    return handlers_run;
}

/* The restorer: the handler's return address. */
void __lept_sigrestore(void);
__asm__(".text\n"
        ".global __lept_sigrestore\n"
        ".type __lept_sigrestore, @function\n"
        "__lept_sigrestore:\n"
        "    mov $49, %eax\n"           /* SYS_SIGRETURN */
        "    int $0x80\n"
        "    ud2\n");

extern __attribute__((visibility("hidden"))) int (*rat_restart_hook)(void);

static int posix_sig_restart(void)
{
    int r = restart_last;
    restart_last = 0;
    return r;
}

static int valid(int sig)
{
    return sig > 0 && sig < NSIG;
}

static int fail(int e)
{
    errno = e;
    return -1;
}

static int sig_errno(int64_t r)
{
    switch (r) {
    case RAT_ENOPROC: return ESRCH;
    case RAT_EPERM:   return EPERM;
    case RAT_EINVAL:  return EINVAL;
    default:          return posix_errno(r);
    }
}

static void to_siginfo(const struct rat_siginfo *k, siginfo_t *si)
{
    memset(si, 0, sizeof *si);
    si->si_signo = k->signo;
    si->si_pid = (pid_t)k->pid;
    si->si_uid = (uid_t)k->uid;
    si->si_addr = (void *)(uintptr_t)k->addr;
    si->si_trapno = (int)k->trapno;
    si->si_code = k->code == RAT_SI_USER ? SI_USER : k->code == RAT_SI_TIMER ? SI_TIMER : SI_KERNEL;
    if (k->signo == SIGFPE && k->code == RAT_SI_KERNEL && k->trapno == 0)
        si->si_code = FPE_INTDIV;       /* #DE, the divide error */
    if (k->signo == SIGCHLD && k->code == RAT_SI_KERNEL) {
        int st = k->status;
        if (st == 0xffff) {
            si->si_code = CLD_CONTINUED;
            si->si_status = SIGCONT;
        } else if ((st & 0xff) == 0x7f) {
            si->si_code = CLD_STOPPED;
            si->si_status = (st >> 8) & 0xff;
        } else if (st & 0x7f) {
            si->si_code = CLD_KILLED;
            si->si_status = st & 0x7f;
        } else {
            si->si_code = CLD_EXITED;
            si->si_status = (st >> 8) & 0xff;
        }
    }
}

static void dispatch(int sig, struct rat_siginfo *k, void *context)
{
    if (!valid(sig))
        return;
    struct sigaction a = actions[sig];
    if (a.sa_flags & SA_RESETHAND)
        actions[sig].sa_handler = SIG_DFL;  /* the kernel did the same */
    restart_last = (a.sa_flags & SA_RESTART) != 0;
    handlers_run++;
    /* Its calls to servers have buffers of their own (callbufs.h). A handler
       left with siglongjmp stays counted, which only means other buffers. */
    int level = rat_sig_level;
    rat_sig_level = level % RAT_SIG_LEVELS + 1;
    if (a.sa_flags & SA_SIGINFO) {
        if (!a.sa_sigaction) {
            rat_sig_level = level;
            return;
        }
        siginfo_t si;
        to_siginfo(k, &si);
        a.sa_sigaction(sig, &si, context);
    } else if (a.sa_handler != SIG_DFL && a.sa_handler != SIG_IGN) {
        a.sa_handler(sig);
    }
    rat_sig_level = level;
}

int sigaction(int sig, const struct sigaction *act, struct sigaction *old)
{
    if (!valid(sig) || (act && (sig == SIGKILL || sig == SIGSTOP)))
        return fail(EINVAL);
    struct rat_sigaction k, was;
    struct rat_sigaction *kp = NULL;
    if (act) {
        uint64_t h = (uint64_t)(uintptr_t)act->sa_handler;
        int func = h != RAT_SIG_DFL && h != RAT_SIG_IGN;
        k.handler = func ? (uint64_t)(uintptr_t)dispatch : h;
        k.flags = (uint64_t)(act->sa_flags & (SA_NOCLDSTOP | SA_SIGINFO | SA_RESTART | SA_NODEFER |
                                              SA_RESETHAND | SA_NOCLDWAIT | SA_ONSTACK));
        k.mask = (uint64_t)act->sa_mask;
        k.restorer = (uint64_t)(uintptr_t)__lept_sigrestore;
        kp = &k;
        rat_restart_hook = posix_sig_restart;
    }
    struct sigaction before = actions[sig];
    if (act)
        actions[sig] = *act;            /* before the kernel can call dispatch */
    int64_t r = sys_sigaction((uint64_t)sig, kp, &was);
    if (r < 0) {
        actions[sig] = before;
        return fail(sig_errno(r));
    }
    if (old) {
        if (was.handler == RAT_SIG_DFL || was.handler == RAT_SIG_IGN) {
            memset(old, 0, sizeof *old);    /* inherited, or set that way */
            old->sa_handler = (void (*)(int))(uintptr_t)was.handler;
            old->sa_flags = (int)was.flags;
            old->sa_mask = (sigset_t)was.mask;
        } else {
            *old = before;
        }
    }
    return 0;
}

int sigaltstack(const stack_t *__restrict ss, stack_t *__restrict old)
{
#ifdef RAT_SIM
    (void)ss, (void)old;
    return fail(ENOSYS);
#else
    struct rat_sigstack n, o;
    if (ss)
        n = (struct rat_sigstack){ .sp = (uint64_t)(uintptr_t)ss->ss_sp, .size = ss->ss_size,
                                   .flags = (ss->ss_flags & SS_DISABLE) ? RAT_SS_DISABLE : 0 };
    if (ss && (ss->ss_flags & ~(SS_DISABLE | SS_ONSTACK)))
        return fail(EINVAL);
    if (ss && !(ss->ss_flags & SS_DISABLE) && ss->ss_size < MINSIGSTKSZ)
        return fail(ENOMEM);
    int64_t r = syscall2(SYS_SIGALTSTACK, (uint64_t)(uintptr_t)(ss ? &n : NULL),
                         (uint64_t)(uintptr_t)(old ? &o : NULL));
    if (r < 0)
        return fail(sig_errno(r));
    if (old) {
        old->ss_sp = (void *)(uintptr_t)o.sp;
        old->ss_size = o.size;
        old->ss_flags = o.flags & RAT_SS_DISABLE ? SS_DISABLE
                      : o.flags & RAT_SS_ONSTACK ? SS_ONSTACK : 0;
    }
    return 0;
#endif
}

/* BSD's signal(): the handler stays, and calls it cut short go on. */
_sig_func_ptr signal(int sig, _sig_func_ptr handler)
{
    struct sigaction a, old;
    memset(&a, 0, sizeof a);
    a.sa_handler = handler;
    a.sa_flags = SA_RESTART;
    if (sigaction(sig, &a, &old) < 0)
        return SIG_ERR;
    return old.sa_handler;
}

int siginterrupt(int sig, int flag)
{
    struct sigaction a;
    if (sigaction(sig, NULL, &a) < 0)
        return -1;
    if (flag)
        a.sa_flags &= ~SA_RESTART;
    else
        a.sa_flags |= SA_RESTART;
    return sigaction(sig, &a, NULL);
}

/* The program ends by SIGABRT, whatever it set for it: a handler runs
   first, but if it returns, or the signal is ignored, the default action
   follows, so that the parent sees what happened. */
void abort(void)
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGABRT);
    sigprocmask(SIG_UNBLOCK, &set, NULL);
    raise(SIGABRT);
    signal(SIGABRT, SIG_DFL);
    raise(SIGABRT);
    _exit(128 + SIGABRT);
}

/* To the calling thread (as POSIX has it: pthread_kill(pthread_self())),
   so the handler runs before this returns, unless the thread blocks it. */
int raise(int sig)
{
    if (!valid(sig))
        return fail(EINVAL);
    int64_t r = sys_procctl(RAT_PROC_TKILL, (uint64_t)sys_gettid(), (uint64_t)sig);
    return r < 0 ? fail(sig_errno(r)) : 0;
}

/* pid > 0 that process; 0 our process group; -1 every process we may
   signal (not init, drivers or ourselves); -g the group g. */
int kill(pid_t pid, int sig)
{
    if (sig < 0 || sig >= NSIG)
        return fail(EINVAL);
    int64_t r = sys_sigsend((uint64_t)(int64_t)pid, (uint64_t)sig);
    return r < 0 ? fail(sig_errno(r)) : 0;
}

int killpg(pid_t pgrp, int sig)
{
    if (pgrp < 0)
        return fail(EINVAL);
    return kill(-pgrp, sig);
}

/* newlib's SIG_SETMASK 0, SIG_BLOCK 1, SIG_UNBLOCK 2 -> the kernel's. */
static int64_t procmask(int how, const sigset_t *set, sigset_t *old)
{
    uint64_t khow;
    uint64_t s = set ? (uint64_t)*set : 0;
    if (!set) {
        khow = RAT_SIG_BLOCK;           /* nothing more: just ask */
    } else {
        switch (how) {
        case SIG_BLOCK:   khow = RAT_SIG_BLOCK; break;
        case SIG_UNBLOCK: khow = RAT_SIG_UNBLOCK; break;
        case SIG_SETMASK: khow = RAT_SIG_SETMASK; break;
        default:          return RAT_EINVAL;
        }
    }
    int64_t r = sys_sigprocmask(khow, s);
    if (r >= 0 && old)
        *old = (sigset_t)r;
    return r;
}

int sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
    int64_t r = procmask(how, set, old);
    return r < 0 ? fail(EINVAL) : 0;
}

int pthread_sigmask(int how, const sigset_t *set, sigset_t *old)
{
    return procmask(how, set, old) < 0 ? EINVAL : 0;
}

/* SYS_SIGWAIT, with the kernel's answer as errno. */
static int wait_for(const sigset_t *set, siginfo_t *info, uint64_t timeout_ms)
{
    struct rat_siginfo k;
    int64_t r = sys_sigwait((uint64_t)*set, &k, timeout_ms);
    if (r == RAT_EAGAIN)
        return fail(EAGAIN);
    if (r < 0)
        return fail(r == RAT_EINTR ? EINTR : EINVAL);
    if (info)
        to_siginfo(&k, info);
    return (int)r;
}

int sigwaitinfo(const sigset_t *set, siginfo_t *info)
{
    return wait_for(set, info, ~0ull);
}

/* timeout: rounded up to whole milliseconds (0: only look). */
int sigtimedwait(const sigset_t *set, siginfo_t *info, const struct timespec *timeout)
{
    if (!timeout)
        return wait_for(set, info, ~0ull);
    if (timeout->tv_sec < 0 || timeout->tv_nsec < 0 || timeout->tv_nsec >= 1000000000L)
        return fail(EINVAL);
    uint64_t ms = (uint64_t)timeout->tv_sec * 1000 + ((uint64_t)timeout->tv_nsec + 999999) / 1000000;
    return wait_for(set, info, ms);
}

/* sigwait: an error number, not errno; a handler running in between
   does not end it. */
int sigwait(const sigset_t *set, int *sig)
{
    for (;;) {
        int64_t r = sys_sigwait((uint64_t)*set, NULL, ~0ull);
        if (r == RAT_EINTR)
            continue;
        if (r < 0)
            return EINVAL;
        *sig = (int)r;
        return 0;
    }
}

int sigpending(sigset_t *set)
{
    *set = (sigset_t)sys_sigpending();
    return 0;
}

int sigsuspend(const sigset_t *mask)
{
    sys_sigsuspend((uint64_t)*mask);
    return fail(EINTR);                 /* always, once a handler has run */
}

int pause(void)
{
    sigset_t now;
    sigprocmask(SIG_BLOCK, NULL, &now);
    return sigsuspend(&now);
}

/* ---- sets: signal n is bit n - 1 ---------------------------------------- */

int sigemptyset(sigset_t *set)
{
    *set = 0;
    return 0;
}

int sigfillset(sigset_t *set)
{
    *set = (sigset_t)((1ull << (NSIG - 1)) - 1);
    return 0;
}

int sigaddset(sigset_t *set, int sig)
{
    if (!valid(sig))
        return fail(EINVAL);
    *set |= (sigset_t)1 << (sig - 1);
    return 0;
}

int sigdelset(sigset_t *set, int sig)
{
    if (!valid(sig))
        return fail(EINVAL);
    *set &= ~((sigset_t)1 << (sig - 1));
    return 0;
}

int sigismember(const sigset_t *set, int sig)
{
    if (!valid(sig))
        return fail(EINVAL);
    return (*set >> (sig - 1)) & 1;
}

void psiginfo(const siginfo_t *info, const char *message)
{
    if (message && *message)
        fprintf(stderr, "%s: ", message);
    fprintf(stderr, "%s\n", strsignal(info->si_signo));
}

/* ---- timers --------------------------------------------------------------- */

int setitimer(int which, const struct itimerval *value, struct itimerval *old)
{
    if (which != ITIMER_REAL)
        return fail(EINVAL);            /* no CPU-time timers */
    struct rat_itimer n, o;
    if (value) {
        if (value->it_value.tv_sec < 0 || value->it_value.tv_usec < 0 ||
            value->it_value.tv_usec >= 1000000 || value->it_interval.tv_usec < 0 ||
            value->it_interval.tv_usec >= 1000000 || value->it_interval.tv_sec < 0)
            return fail(EINVAL);
        n.value_us = (uint64_t)value->it_value.tv_sec * 1000000 + (uint64_t)value->it_value.tv_usec;
        n.interval_us = (uint64_t)value->it_interval.tv_sec * 1000000 +
                        (uint64_t)value->it_interval.tv_usec;
    }
    int64_t r = syscall3(SYS_ITIMER, value ? (uint64_t)&n : 0, (uint64_t)&o, 0);
    if (r < 0)
        return fail(r == RAT_EFULL ? EAGAIN : EINVAL);
    if (old) {
        old->it_value.tv_sec = (time_t)(o.value_us / 1000000);
        old->it_value.tv_usec = (suseconds_t)(o.value_us % 1000000);
        old->it_interval.tv_sec = (time_t)(o.interval_us / 1000000);
        old->it_interval.tv_usec = (suseconds_t)(o.interval_us % 1000000);
    }
    return 0;
}

int getitimer(int which, struct itimerval *value)
{
    return setitimer(which, NULL, value);
}

unsigned int alarm(unsigned int seconds)
{
    struct itimerval v = { { 0, 0 }, { (time_t)seconds, 0 } }, old;
    if (setitimer(ITIMER_REAL, &v, &old) < 0)
        return 0;
    /* What was left, rounded to the nearest second (at least 1 if any). */
    unsigned int left = (unsigned int)old.it_value.tv_sec + (old.it_value.tv_usec >= 500000);
    return left || !old.it_value.tv_usec ? left : 1;
}

useconds_t ualarm(useconds_t usecs, useconds_t interval)
{
    struct itimerval v = { { (time_t)(interval / 1000000), (suseconds_t)(interval % 1000000) },
                           { (time_t)(usecs / 1000000), (suseconds_t)(usecs % 1000000) } };
    struct itimerval old;
    if (setitimer(ITIMER_REAL, &v, &old) < 0)
        return 0;
    return (useconds_t)(old.it_value.tv_sec * 1000000 + old.it_value.tv_usec);
}

/* ---- newlib's names, so its signal.o and raise.o are never needed ------ */

int _init_signal_r(struct _reent *r) { (void)r; return 0; }
int _init_signal(void) { return 0; }
_sig_func_ptr _signal_r(struct _reent *r, int sig, _sig_func_ptr h) { (void)r; return signal(sig, h); }
int _raise_r(struct _reent *r, int sig) { (void)r; return raise(sig); }
int __sigtramp_r(struct _reent *r, int sig) { (void)r; return raise(sig) == 0 ? 0 : 1; }
int __sigtramp(int sig) { return raise(sig) == 0 ? 0 : 1; }
