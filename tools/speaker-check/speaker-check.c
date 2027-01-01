/*
 * speaker-check - the speaker protection (src/user/lib/speaker.c) on the
 * build machine: make speaker-check. The limiter's checks come first.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../src/user/lib/speaker.c"

static int checks, failed;

static void check(int ok, const char *what, double got)
{
    checks++;
    failed += !ok;
    printf("speaker-check: %s %s (got %.5g)\n", ok ? "PASS" : "FAIL", what, got);
}

#define BLOCK 256
static struct speaker sp;
static double at;           /* seconds, for the sines */

struct heard { double peak, rms, last; };

/* `seconds` of a sine on the left (and `right` times it on the right) through
   it; heard: what came out on the left, in the last tenth of that. */
static struct heard play(double hz, double level, double right, double dc, double seconds, double *right_peak)
{
    struct heard h = { 0, 0, 0 };
    uint32_t all = (uint32_t)(seconds * sp.rate), tail = all - all / 10, n = 0;
    double sum = 0, most = 0;
    for (uint32_t done = 0; done < all; done += BLOCK) {
        float l[BLOCK], r[BLOCK];
        uint32_t m = all - done < BLOCK ? all - done : BLOCK;
        for (uint32_t i = 0; i < m; i++, at += 1.0 / sp.rate) {
            double v = level * sin(2 * M_PI * hz * at) + dc;
            l[i] = (float)v;
            r[i] = (float)(v * right);
        }
        speaker_run(&sp, l, r, m);
        for (uint32_t i = 0; i < m; i++) {
            if (fabs(r[i]) > most) most = fabs(r[i]);
            if (done + i < tail) continue;
            if (fabs(l[i]) > h.peak) h.peak = fabs(l[i]);
            sum += (double)l[i] * l[i];
            n++;
            h.last = l[i];
        }
    }
    h.rms = n ? sqrt(sum / n) : 0;
    if (right_peak) *right_peak = most;
    return h;
}

/* The loudest sample of all of it, not of the end only. */
static double loudest(double hz, double level, double seconds)
{
    double p;
    play(hz, level, 1, 0, seconds, &p);
    return p;
}

static void start(uint32_t rate)
{
    speaker_init(&sp, rate);
    at = 0;
    play(1000, 0, 0, 0, 0.2, 0);        /* past the fade-in */
}

static int near(double a, double b, double within) { return fabs(a - b) <= within; }

static void limiter_alone(void)
{
    float g = next_gain(1, 0.5f, 0.001f);
    check(g == 1, "limiter: a quiet frame stays as it is", g);
    g = next_gain(1, 0, 0.001f);
    check(g == 1, "limiter: silence too", g);
    g = next_gain(1, 2 * SPEAKER_CEILING, 0.001f);
    check(near(g, 0.5, 1e-6), "limiter: twice too loud: half, at once", g);
    g = next_gain(0.25f, 2 * SPEAKER_CEILING, 0.001f);
    check(g > 0.25f && g < 0.2508f, "limiter: low enough already: only a step up", g);
    g = next_gain(0.5f, 0.1f, 0.01f);
    check(near(g, 0.505, 1e-6), "limiter: quiet again: one step up", g);
    g = next_gain(0.4999f, 2 * SPEAKER_CEILING, 0.5f);
    check(near(g, 0.5, 1e-6), "limiter: a step up is not too far for the frame", g);

    srand(1);
    double worst = 0, highest = 0, lowest = 1;
    g = 1;
    for (int i = 0; i < 1000000; i++) {
        float level = (float)rand() / (float)RAND_MAX * (i / 1000 % 2 ? 8 : 0.5f);
        g = next_gain(g, level, 0.001f);
        if (g * level > worst) worst = g * level;
        if (g > highest) highest = g;
        if (g < lowest) lowest = g;
    }
    check(worst <= SPEAKER_CEILING + 1e-5, "limiter: a million frames, none above the ceiling", worst);
    check(highest <= 1 && lowest > 0, "limiter: its gain is never above 1, nor 0", lowest);
}

static void whole(uint32_t rate)
{
    printf("speaker-check: at %u Hz\n", rate);
    start(rate);
    struct heard h = play(1000, 0.5, 1, 0, 1, 0);
    check(near(h.peak, 0.5, 0.01), "an ordinary sound comes out as it went in", h.peak);
    h = play(1000, 0, 0, 0.5, 1, 0);
    check(near(h.last, 0, 0.001), "a constant level goes", h.last);
    start(rate);
    h = play(5, 0.5, 1, 0, 2, 0);
    check(h.peak < 0.05, "5 Hz goes", h.peak);
    h = play(40, 0.5, 1, 0, 1, 0);
    check(h.peak > 0.45, "40 Hz stays", h.peak);

    start(rate);
    double p = loudest(1000, 4, 0.5);
    check(p <= SPEAKER_CEILING + 1e-5, "four times too loud: nothing above the ceiling", p);
    check(p > 0.8 * SPEAKER_CEILING, "... nor much below it", p);
    h = play(1000, 0.2, 1, 0, 1.5, 0);
    check(near(h.peak, 0.2, 0.005), "a quiet sound after it is itself again", h.peak);
    start(rate);
    h = play(1000, 2, 0.25, 0, 0.5, &p);
    check(near(p / h.peak, 0.25, 0.03), "left and right are turned down alike", p / h.peak);

    start(rate);
    h = play(1000, 0.85, 1, 0, 15, 0);
    check(h.rms < SPEAKER_LOUD * 1.02 && h.rms > SPEAKER_LOUD * 0.95, "15 s of a loud tone: turned down to the limit", h.rms);
    h = play(1000, 0.3, 1, 0, 5, 0);
    check(near(h.peak, 0.3, 0.005), "... and back", h.peak);
}

int main(void)
{
    limiter_alone();
    whole(48000);
    whole(44100);
    whole(8000);

    speaker_init(&sp, 48000);
    float l[4800], r[4800], big = 0;
    for (int i = 0; i < 4800; i++)
        l[i] = r[i] = (float)(0.5 * sin(i * 0.13));
    speaker_run(&sp, l, r, 4800);
    for (int i = 0; i < 240; i++)
        if (fabsf(l[i]) > big) big = fabsf(l[i]);
    check(big > 0 && big < 0.03f, "a new card starts quietly", big);

    for (int on = 1; on >= 0; on--) {
        start(48000);
        speaker_switch(&sp, on);
        float a[8] = { NAN, INFINITY, -INFINITY, 1e30f, 0.1f, 0.1f, 0, 0 }, b[8] = { 0 };
        speaker_run(&sp, a, b, 8);
        int fine = 1;
        for (int i = 0; i < 8; i++)
            fine &= isfinite(a[i]) && fabsf(a[i]) <= 1 && b[i] == 0;
        check(fine && a[0] == 0 && a[3] == 0 && a[4] != 0, on ? "faults become silence" : "... with the protection off too", a[4]);
    }
    struct heard h = play(1000, 3, 1, 0, 0.5, 0);
    check(near(h.peak, 3, 0.01), "off: the sound is left alone", h.peak);

    printf("speaker-check: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
