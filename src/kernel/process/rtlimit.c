/*
 * rtlimit.c - the time limit of urgent threads (see rtlimit.h).
 */
#include "rtlimit.h"

/*
 * `to` may be in a later window than b->window: then a new one has begun, and
 * what was used before does not count any more. And the time may have begun in
 * an earlier window than it ended: only the part in the window of `to` counts.
 */
void rt_charge(struct rt_budget *b, uint64_t from, uint64_t to)
{
    uint64_t window = to / RT_WINDOW_NS, start = window * RT_WINDOW_NS;
    if (window != b->window) {
        b->window = window;
        b->used = 0;
    }
    b->used += to - (from > start ? from : start);
}

int rt_left(const struct rt_budget *b, uint64_t now, uint64_t limit)
{
    return now / RT_WINDOW_NS != b->window || b->used < limit;
}
