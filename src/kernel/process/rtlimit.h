#pragma once

#include <stdint.h>

/*
 * How long urgent threads (RAT_PROC_SETRT) may compute. Time is cut into
 * windows of RT_WINDOW_NS, the same for everybody: window n is from
 * n * RT_WINDOW_NS up to the next. In each window an urgent thread has
 * RT_THREAD_NS, and all urgent threads of a processor together have RT_CPU_NS.
 * Whoever has used it up waits its turn like any other thread until the next
 * window, so a faulty effect does not freeze the computer.
 *
 * This file knows nothing about the scheduler: tools/rtlimit-check tests it
 * on the build machine (make rtlimit-check).
 */

#define RT_WINDOW_NS 100000000ull
#define RT_THREAD_NS  50000000ull
#define RT_CPU_NS     80000000ull

struct rt_budget {
    uint64_t window;            /* the number of the window `used` is about */
    uint64_t used;              /* nanoseconds computed in it */
};

/* It has computed from `from` to `to` (sys_clock's time, from <= to). */
void rt_charge(struct rt_budget *b, uint64_t from, uint64_t to);

/* Is there time left at `now`, of `limit` in a window? */
int rt_left(const struct rt_budget *b, uint64_t now, uint64_t limit);
