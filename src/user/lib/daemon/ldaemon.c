/*
 * libdaemon: a daemon's main loop (ldaemon.h, docs/daemons.md).
 *
 * The four signals the daemon manager sends (SIGTERM, SIGINT, SIGTSTP,
 * SIGCONT) stay blocked, so they only ever wait as pending signals: no
 * handler runs, and none can be lost between a check and a wait. The loop
 * takes them with sigtimedwait, which is also how it sleeps until the next
 * timer. With descriptors to watch it polls them instead, at most 100 ms
 * at a time, and then looks for pending signals without waiting.
 *
 * Pausing: on_pause runs, then the process stops itself (SIGSTOP). The
 * SIGCONT that ends the stop is pending when it goes on: on_resume runs.
 */

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ldaemon.h"

#define TIMERS  32
#define WATCHES 16

static struct timer {
    int id;                             /* 0: free */
    uint64_t due, every;                /* ms; every 0: once */
    void (*fn)(void *);
    void *ud;
} timers[TIMERS];
static int next_id = 1;

static struct watch {
    int fd;
    short events;
    void (*fn)(int, short, void *);
    void *ud;
} watches[WATCHES];
static int nwatches;

static int quitting, quit_status, paused;

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static int add_timer(unsigned ms, int repeat, void (*fn)(void *), void *ud)
{
    if (!fn)
        return -1;
    if (ms == 0)
        ms = 1;
    for (int i = 0; i < TIMERS; i++)
        if (!timers[i].id) {
            timers[i] = (struct timer){ next_id++, now_ms() + ms, repeat ? ms : 0, fn, ud };
            if (next_id <= 0)
                next_id = 1;
            return timers[i].id;
        }
    return -1;
}

int ldaemon_every(unsigned ms, void (*fn)(void *ud), void *ud)
{
    return add_timer(ms, 1, fn, ud);
}

int ldaemon_after(unsigned ms, void (*fn)(void *ud), void *ud)
{
    return add_timer(ms, 0, fn, ud);
}

void ldaemon_cancel(int id)
{
    for (int i = 0; i < TIMERS; i++)
        if (id > 0 && timers[i].id == id)
            timers[i].id = 0;
}

int ldaemon_watch(int fd, short events, void (*fn)(int fd, short revents, void *ud), void *ud)
{
    if (fd < 0 || !fn)
        return -1;
    for (int i = 0; i < nwatches; i++)
        if (watches[i].fd == fd) {
            watches[i] = (struct watch){ fd, events, fn, ud };
            return 0;
        }
    if (nwatches == WATCHES)
        return -1;
    watches[nwatches++] = (struct watch){ fd, events, fn, ud };
    return 0;
}

void ldaemon_unwatch(int fd)
{
    for (int i = 0; i < nwatches; i++)
        if (watches[i].fd == fd) {
            watches[i] = watches[--nwatches];
            return;
        }
}

void ldaemon_quit(int status)
{
    quitting = 1;
    quit_status = status;
}

const char *ldaemon_name(void)
{
    const char *n = getenv("LEPT_SERVICE");
    return n ? n : "";
}

void ldaemon_log(const char *fmt, ...)
{
    char line[1024];
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    size_t n = strftime(line, sizeof line, "%Y-%m-%d %H:%M:%S ", &tm);
    va_list ap;
    va_start(ap, fmt);
    int m = vsnprintf(line + n, sizeof line - n - 1, fmt, ap);
    va_end(ap);
    n += m < 0 ? 0 : (size_t)m < sizeof line - n - 1 ? (size_t)m : sizeof line - n - 2;
    line[n++] = '\n';
    fflush(stdout);                     /* one write: the line stays whole */
    fwrite(line, 1, n, stdout);
    fflush(stdout);
}

/* ms until the next timer (-1: none). */
static int64_t until_next(void)
{
    int64_t best = -1;
    uint64_t now = now_ms();
    for (int i = 0; i < TIMERS; i++) {
        if (!timers[i].id)
            continue;
        int64_t left = timers[i].due > now ? (int64_t)(timers[i].due - now) : 0;
        if (best < 0 || left < best)
            best = left;
    }
    return best;
}

static void run_timers(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < TIMERS && !quitting; i++) {
        struct timer *t = &timers[i];
        if (!t->id || t->due > now)
            continue;
        void (*fn)(void *) = t->fn;
        void *ud = t->ud;
        if (t->every)                   /* the next one: from now, no catching up */
            t->due = now + t->every;
        else
            t->id = 0;
        fn(ud);
    }
}

/* A pending event signal (0: none), waiting at most ms (-1: for ever). */
static int take_signal(const sigset_t *set, int64_t ms)
{
    int sig;
    if (ms < 0) {
        sig = sigwaitinfo(set, NULL);
    } else {
        struct timespec ts = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
        sig = sigtimedwait(set, NULL, &ts);
    }
    return sig > 0 ? sig : 0;
}

int ldaemon_run(const struct ldaemon_events *ev, void *ud)
{
    static const struct ldaemon_events none;
    if (!ev)
        ev = &none;
    setvbuf(stdout, NULL, _IOLBF, 0);
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGINT);
    sigaddset(&set, SIGTSTP);
    sigaddset(&set, SIGCONT);
    sigprocmask(SIG_BLOCK, &set, NULL);
    quitting = 0;
    quit_status = 0;
    if (ev->on_start) {
        int r = ev->on_start(ud);
        if (r)
            return r;
    }
    while (!quitting) {
        int64_t wait = until_next();
        int sig = 0;
        if (nwatches == 0) {
            sig = take_signal(&set, wait);
        } else {
            struct pollfd p[WATCHES];
            for (int i = 0; i < nwatches; i++)
                p[i] = (struct pollfd){ .fd = watches[i].fd, .events = watches[i].events };
            int n = poll(p, (nfds_t)nwatches, wait < 0 || wait > 100 ? 100 : (int)wait);
            for (int i = 0; n > 0 && i < nwatches && !quitting; i++)
                if (p[i].revents)
                    watches[i].fn(p[i].fd, p[i].revents, watches[i].ud);
            sig = take_signal(&set, 0);
        }
        /* every event signal that is pending, one after the other */
        while (sig || (sig = take_signal(&set, 0)) != 0) {
            if (sig == SIGTERM || sig == SIGINT) {
                if (ev->on_stop)
                    ev->on_stop(ud);
                return 0;
            }
            if (sig == SIGTSTP) {
                if (ev->on_pause)
                    ev->on_pause(ud);
                paused = 1;
                raise(SIGSTOP);         /* stopped here until SIGCONT */
            } else if (sig == SIGCONT && paused) {
                paused = 0;             /* (a SIGCONT while running means nothing) */
                if (ev->on_resume)
                    ev->on_resume(ud);
            }
            sig = 0;
        }
        if (!quitting)
            run_timers();
    }
    return quit_status;
}
