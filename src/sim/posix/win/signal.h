/*
 * <signal.h>: MinGW's, with the rest of the POSIX signals (Linux's
 * numbers), sigset_t's functions and sigaction, as LeptOS has them.
 *
 * Signals on LeptOS are newlib's, inside one process; signal() and
 * raise() here are lxsignal.c's (built and renamed with the layer), a
 * table as newlib's, not the C runtime's, which knows only six signals.
 */
#ifndef LX_WIN_SIGNAL_H
#define LX_WIN_SIGNAL_H

#include_next <signal.h>
#include <sys/types.h>

#undef NSIG
#define NSIG 65

#define SIGHUP     1
#define SIGQUIT    3
#define SIGTRAP    5
#define SIGBUS     7
#define SIGKILL    9
#define SIGUSR1   10
#define SIGUSR2   12
#define SIGPIPE   13
#define SIGALRM   14
#define SIGCHLD   17
#define SIGCONT   18
#define SIGSTOP   19
#define SIGTSTP   20
#define SIGURG    23
#define SIGTTIN   26                    /* (21 and 22 are the C runtime's) */
#define SIGTTOU   27
#define SIGWINCH  28
#define SIGXCPU   24
#define SIGXFSZ   25
#define SIGVTALRM 16                    /* (Linux's 26 and 27 are TTIN and TTOU here) */
#define SIGIO     29
#define SIGPROF   30
#define SIGSYS    31

typedef void (*sighandler_t)(int);

struct sigaction {
    sighandler_t sa_handler;
    sigset_t sa_mask;
    int sa_flags;
};

#define SA_NOCLDSTOP 1
#define SA_RESTART   0x10000000
#define SA_NODEFER   0x40000000
#define SA_RESETHAND ((int)0x80000000)

#define SIG_BLOCK   0
#define SIG_UNBLOCK 1
#define SIG_SETMASK 2

int kill(pid_t pid, int sig);
int sigaction(int sig, const struct sigaction *act, struct sigaction *old);

static inline int sigemptyset(sigset_t *s) { *s = 0; return 0; }
static inline int sigfillset(sigset_t *s) { *s = ~(sigset_t)0; return 0; }
static inline int sigaddset(sigset_t *s, int n) { *s |= (sigset_t)1 << (n - 1); return 0; }
static inline int sigdelset(sigset_t *s, int n) { *s &= ~((sigset_t)1 << (n - 1)); return 0; }
static inline int sigismember(const sigset_t *s, int n) { return (*s >> (n - 1)) & 1; }
/* Nothing arrives from outside, so there is nothing to hold back. */
static inline int sigprocmask(int how, const sigset_t *set, sigset_t *old)
{
    (void)how;
    (void)set;
    if (old)
        *old = 0;
    return 0;
}
#ifndef pthread_sigmask
#define pthread_sigmask(h, s, o) sigprocmask(h, s, o)
#endif

#endif
