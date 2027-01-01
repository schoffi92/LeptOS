/*
 * ticker - the example daemon (docs/daemons.md): a C daemon on libdaemon.
 *
 *   ticker [--every SECONDS]
 *
 * It writes a line to its log every SECONDS (10), and one for each of the
 * daemon manager's events, so `daemon log ticker` shows what happened:
 *
 *   pkg install /ticker.lapp     installs it; svcd starts it (on_start)
 *   daemon pause ticker         on_pause, then frozen: no ticks
 *   daemon resume ticker        on_resume, the ticks go on
 *   daemon stop ticker          on_stop, and it ends
 *
 * It keeps how many ticks it has made in its own state, as a real daemon
 * would keep a cache or a connection, and says so when it is paused and
 * stopped. Run by hand (/apps/ticker/bin/ticker --every 1) it works the
 * same, with Ctrl+Z, fg and Ctrl+C.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <ldaemon.h>

struct state {
    unsigned every;                     /* seconds */
    unsigned long ticks;
    time_t started;
};

static void tick(void *ud)
{
    struct state *s = ud;
    s->ticks++;
    ldaemon_log("tick %lu (up %lds)", s->ticks, (long)(time(NULL) - s->started));
}

static int on_start(void *ud)
{
    struct state *s = ud;
    s->started = time(NULL);
    ldaemon_log("on_start: daemon '%s', uid %d, a tick every %us", ldaemon_name(), (int)getuid(), s->every);
    if (ldaemon_every(s->every * 1000, tick, s) < 0) {
        ldaemon_log("cannot make the timer");
        return 1;
    }
    return 0;
}

static void on_pause(void *ud)
{
    struct state *s = ud;
    ldaemon_log("on_pause: %lu tick(s) so far; frozen until resumed", s->ticks);
}

static void on_resume(void *ud)
{
    struct state *s = ud;
    ldaemon_log("on_resume: going on from tick %lu", s->ticks);
}

static void on_stop(void *ud)
{
    struct state *s = ud;
    ldaemon_log("on_stop: %lu tick(s) in all, goodbye", s->ticks);
}

int main(int argc, char **argv)
{
    struct state s = { .every = 10 };
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--every") && i + 1 < argc) {
            int n = atoi(argv[++i]);
            s.every = n > 0 ? (unsigned)n : 1;
        } else {
            fprintf(stderr, "usage: ticker [--every SECONDS]\n");
            return 2;
        }
    }
    struct ldaemon_events ev = {
        .on_start = on_start, .on_stop = on_stop, .on_pause = on_pause, .on_resume = on_resume,
    };
    return ldaemon_run(&ev, &s);
}
