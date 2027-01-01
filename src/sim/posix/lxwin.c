/*
 * lxwin.c: what LeptOS's programs take from newlib and MinGW's C library
 * has not, for the Windows build; built and renamed with the layer.
 *
 *   - signal() and raise(), as newlib's (what LeptOS has): a table of
 *     handlers, one process, nothing arriving from outside (the C
 *     runtime's own know only six signals, and stay its own)
 *   - setenv() and unsetenv(), on the C runtime's environment (which
 *     has no empty variables: one set to "" is removed)
 *   - newlib's string functions MinGW has not (stpcpy, strndup, strsep,
 *     strlcpy, strlcat, memrchr, mempcpy, strcasestr, reallocf)
 *   - what posix.c's start (posix_start, never called here: simlx.c is
 *     the start) names and a PE program has not: ELF's constructor table,
 *     LeptOS's big main stack, the dynamic loader's hook
 */
#include <ctype.h>
#include <errno.h>
#include <stddef.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* ---- signals ---------------------------------------------------------- */

static void (*handlers[NSIG])(int);

void (*signal(int sig, void (*handler)(int)))(int)
{
    if (sig <= 0 || sig >= NSIG) {
        errno = EINVAL;
        return SIG_ERR;
    }
    void (*old)(int) = handlers[sig];
    handlers[sig] = handler;
    return old;
}

/* The same table: a handler, without the mask and flags (nothing arrives
   from outside the process here, so there is nothing to hold back). */
int sigaction(int sig, const struct sigaction *act, struct sigaction *old)
{
    if (sig <= 0 || sig >= NSIG || sig == SIGKILL || (act && sig == SIGSTOP)) {
        errno = EINVAL;
        return -1;
    }
    if (old) {
        memset(old, 0, sizeof *old);
        old->sa_handler = handlers[sig];
    }
    if (act)
        handlers[sig] = act->sa_handler;
    return 0;
}

char *strsignal(int sig)
{
    static const char *const names[NSIG] = {
        [SIGHUP] = "Hangup", [SIGINT] = "Interrupt", [SIGQUIT] = "Quit", [SIGILL] = "Illegal instruction",
        [SIGABRT] = "Aborted", [SIGFPE] = "Floating point exception", [SIGKILL] = "Killed",
        [SIGSEGV] = "Segmentation fault", [SIGPIPE] = "Broken pipe", [SIGALRM] = "Alarm clock",
        [SIGTERM] = "Terminated", [SIGUSR1] = "User defined signal 1", [SIGUSR2] = "User defined signal 2",
        [SIGCHLD] = "Child exited", [SIGCONT] = "Continued", [SIGSTOP] = "Stopped (signal)",
        [SIGTSTP] = "Stopped", [SIGTTIN] = "Stopped (tty input)", [SIGTTOU] = "Stopped (tty output)",
        [SIGWINCH] = "Window changed",
    };
    static char unknown[32];
    if (sig > 0 && sig < NSIG && names[sig])
        return (char *)names[sig];
    snprintf(unknown, sizeof unknown, "Unknown signal %d", sig);
    return unknown;
}

/* newlib's: the handler goes back to SIG_DFL before it runs; SIG_DFL is
   kill() of oneself (the layer's: the program ends, 128 + sig). */
int raise(int sig)
{
    if (sig <= 0 || sig >= NSIG) {
        errno = EINVAL;
        return -1;
    }
    void (*h)(int) = handlers[sig];
    if (h == SIG_IGN)
        return 0;
    if (h == SIG_DFL)
        return kill(getpid(), sig);
    handlers[sig] = SIG_DFL;
    h(sig);
    return 0;
}

/* ---- the environment ------------------------------------------------- */

static int bad_name(const char *name)
{
    if (!name || !*name || strchr(name, '=')) {
        errno = EINVAL;
        return 1;
    }
    return 0;
}

int setenv(const char *name, const char *value, int overwrite)
{
    if (bad_name(name))
        return -1;
    if (!overwrite && getenv(name))
        return 0;
    /* The C runtime cannot hold an empty variable: set to "", one is
       removed. */
    if (_putenv_s(name, value)) {
        errno = ENOMEM;
        return -1;
    }
    return 0;
}

int unsetenv(const char *name)
{
    if (bad_name(name))
        return -1;
    _putenv_s(name, "");
    return 0;
}

/* ---- strings ----------------------------------------------------------- */

char *stpcpy(char *to, const char *from)
{
    size_t n = strlen(from);
    memcpy(to, from, n + 1);
    return to + n;
}

char *strndup(const char *s, size_t n)
{
    size_t len = strnlen(s, n);
    char *d = malloc(len + 1);
    if (d) {
        memcpy(d, s, len);
        d[len] = 0;
    }
    return d;
}

char *strsep(char **s, const char *delim)
{
    char *start = *s;
    if (!start)
        return NULL;
    char *end = start + strcspn(start, delim);
    if (*end) {
        *end = 0;
        *s = end + 1;
    } else {
        *s = NULL;
    }
    return start;
}

size_t strlcpy(char *to, const char *from, size_t size)
{
    size_t n = strlen(from);
    if (size) {
        size_t c = n < size - 1 ? n : size - 1;
        memcpy(to, from, c);
        to[c] = 0;
    }
    return n;
}

size_t strlcat(char *to, const char *from, size_t size)
{
    size_t have = strnlen(to, size);
    if (have == size)
        return size + strlen(from);
    return have + strlcpy(to + have, from, size - have);
}

void *memrchr(const void *s, int c, size_t n)
{
    const unsigned char *p = (const unsigned char *)s + n;
    while (n--)
        if (*--p == (unsigned char)c)
            return (void *)p;
    return NULL;
}

void *mempcpy(void *to, const void *from, size_t n)
{
    return (char *)memcpy(to, from, n) + n;
}

char *strcasestr(const char *s, const char *find)
{
    size_t n = strlen(find);
    for (; *s; s++)
        if (!strncasecmp(s, find, n))
            return (char *)s;
    return n ? NULL : (char *)s;
}

void *reallocf(void *p, size_t size)
{
    void *q = realloc(p, size);
    if (!q && size)
        free(p);
    return q;
}

/* newlib's locale folder, for its collate.c: none, the C locale. */
char *_PathLocale;

/* ---- posix.c's start, never called --------------------------------- */

typedef void (*posix_ctor)(void);
posix_ctor __init_array_start[1], __init_array_end[1];
posix_ctor __fini_array_start[1], __fini_array_end[1];
/* posix.c's weak posix_stack_size (sh, rm and lua define one): a PE
   program has no undefined weak names, so posix.c is built with it
   called posix_stack_default (mk/sim.mk), which is this. */
const size_t posix_stack_default = 0;

long posix_call_on_stack(void *top, long (*fn)(void *), void *arg)
{
    (void)top;
    return fn(arg);
}

void posix_set_ldso(const void *api)    /* dlfcn.c's, not built here */
{
    (void)api;
}
