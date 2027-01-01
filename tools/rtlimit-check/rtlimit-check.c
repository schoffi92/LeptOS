/*
 * rtlimit-check - the time limit of urgent threads
 * (src/kernel/process/rtlimit.c), on the build machine: make rtlimit-check.
 */
#include <stdio.h>
#include "../../src/kernel/process/rtlimit.c"

#define MS 1000000ull
static int n, failed;

static void check(int ok, const char *what, unsigned long long got)
{
    n++;
    failed += !ok;
    printf("rtlimit-check: %s %s (got %llu)\n", ok ? "PASS" : "FAIL", what, got);
}

int main(void)
{
    struct rt_budget b = { 0, 0 };
    check(rt_left(&b, 0, RT_THREAD_NS), "at the start there is time", b.used);
    rt_charge(&b, 10 * MS, 20 * MS);
    check(b.window == 0 && b.used == 10 * MS, "10 ms are 10 ms", b.used);
    rt_charge(&b, 30 * MS, 35 * MS);
    check(b.used == 15 * MS, "the next time is added", b.used);
    rt_charge(&b, 40 * MS, 40 * MS);
    check(b.used == 15 * MS, "no time at all", b.used);
    check(rt_left(&b, 40 * MS, RT_THREAD_NS), "there is time left", b.used);
    rt_charge(&b, 40 * MS, 75 * MS);
    check(b.used == 50 * MS && !rt_left(&b, 75 * MS, RT_THREAD_NS), "50 ms: used up", b.used);
    check(rt_left(&b, 75 * MS, RT_CPU_NS), "... but not a bigger limit", b.used);
    check(!rt_left(&b, 100 * MS - 1, RT_THREAD_NS), "until the end of the window", b.used);
    check(rt_left(&b, 100 * MS, RT_THREAD_NS), "a new window: time again", b.used);
    rt_charge(&b, 110 * MS, 112 * MS);
    check(b.window == 1 && b.used == 2 * MS, "the old window does not count in it", b.used);

    b = (struct rt_budget){ 1, 40 * MS };
    rt_charge(&b, 190 * MS, 207 * MS);
    check(b.window == 2 && b.used == 7 * MS, "across the edge: only the part after it", b.used);
    b = (struct rt_budget){ 0, 40 * MS };
    rt_charge(&b, 90 * MS, 100 * MS);
    check(rt_left(&b, 100 * MS, RT_THREAD_NS) && (b.window == 0 || b.used == 0), "up to the edge exactly", b.used);
    b = (struct rt_budget){ 0, 0 };
    rt_charge(&b, 50 * MS, 420 * MS);
    check(b.window == 4 && b.used == 20 * MS, "across several windows", b.used);
    b = (struct rt_budget){ 3, 50 * MS };
    rt_charge(&b, 90000 * MS + 5 * MS, 90000 * MS + 6 * MS);
    check(b.window == 900 && b.used == 1 * MS, "after a long sleep", b.used);

    /* A thread that never stops, seen every 10 ms and a bit. */
    b = (struct rt_budget){ 0, 0 };
    uint64_t t = 0, urgent = 0;
    while (t < 10000 * MS) {
        int u = rt_left(&b, t, RT_THREAD_NS);
        rt_charge(&b, t, t + 10 * MS + 7);
        urgent += u ? 10 * MS + 7 : 0;
        t += 10 * MS + 7;
    }
    check(urgent > 4000 * MS && urgent < 6200 * MS, "ten seconds without a stop: urgent about half", urgent / MS);
    printf("rtlimit-check: %d checks, %d failed\n", n, failed);
    return failed != 0;
}
