/*
 * speaker.c - what keeps a speaker whole (see speaker.h).
 */
#include "speaker.h"

/* ---- Peak limiter ------------------------------------------------------------ */

/*
 * The limiter's gain for the next frame. The frame is multiplied by what
 * this returns, left and right alike.
 *
 *   gain      the gain of the frame before, above 0, at most 1
 *   level     how loud this frame is: the larger of |left| and |right|
 *   release   how much of the way back to 1 one frame may go (0.0001, say)
 *
 * Two rules:
 *
 *   1. Down at once. level * the new gain must never be above
 *      SPEAKER_CEILING. What gain does this frame need? If it needs less
 *      than `gain`, return just that, now: the next frame is too late.
 *   2. Up slowly. Otherwise go a small step back towards 1, which is
 *      (1 - gain) * release, so that nobody hears the volume pump. But not
 *      above what rule 1 allows for this frame, and never above 1.
 *
 * Careful: level may be 0, and nothing may be divided by 0.
 */
static float next_gain(float gain, float level, float release)
{
    float most = level > SPEAKER_CEILING ? SPEAKER_CEILING / level : 1;
    if (most < gain)
        return most;
    gain += (1 - gain) * release;
    return gain < most ? gain : most;
}

/* ---- The other stages ---------------------------------------------------------- */

#define FADE_PART    10         /* the fade-in: 1/10 s */
#define RELEASE_PART 5          /* the limiter recovers in about 1/5 s */
#define LOUD_PART    100        /* loudness is looked at every 1/100 s ... */
#define LOUD_SECONDS 3          /* ... and counts over about 3 s */
#define ABSURD       1000.0f

static float magnitude(float v)
{
    return v < 0 ? -v : v;
}

/* The square root of 0 < v <= 1, by Newton's method (no maths library here). */
static float root(float v)
{
    float x = 1;
    for (int i = 0; i < 12; i++)
        x = 0.5f * (x + v / x);
    return x;
}

static void reset(struct speaker *s)
{
    for (int c = 0; c < 2; c++)
        s->z[c][0] = s->z[c][1] = s->sum[c] = 0;
    s->summed = 0;
    s->power = 0;
    s->peak_gain = s->loud_gain = 1;
}

void speaker_init(struct speaker *s, uint32_t rate)
{
    /* A second-order Butterworth high-pass at 20 Hz. k is tan(pi * 20 / rate),
       which for so small an angle x is x + x^3 / 3. */
    double x = 3.14159265358979 * 20 / rate, k = x + x * x * x / 3;
    double n = 1 / (1 + 1.41421356237310 * k + k * k);
    s->b0 = n;
    s->b1 = -2 * n;
    s->b2 = n;
    s->a1 = 2 * (k * k - 1) * n;
    s->a2 = (1 - 1.41421356237310 * k + k * k) * n;
    s->rate = rate;
    s->release = (float)RELEASE_PART / (float)rate;
    s->fade = 0;
    s->on = 1;
    reset(s);
}

void speaker_switch(struct speaker *s, int on)
{
    if (on && !s->on)
        reset(s);
    s->on = on;
}

static float filter(struct speaker *s, int c, float in)
{
    double *z = s->z[c], out = s->b0 * in + z[0];
    z[0] = s->b1 * in - s->a1 * out + z[1];
    z[1] = s->b2 * in - s->a2 * out;
    return (float)out;
}

/* Every 1/100 s: the mean square of the louder side joins the average of
   the last seconds, and the gain follows from that. */
static void loudness(struct speaker *s, float left, float right)
{
    s->sum[0] += (double)left * left;
    s->sum[1] += (double)right * right;
    if (++s->summed < s->rate / LOUD_PART)
        return;
    double now = (s->sum[0] > s->sum[1] ? s->sum[0] : s->sum[1]) / s->summed;
    s->power += (now - s->power) / (LOUD_PART * LOUD_SECONDS);
    s->sum[0] = s->sum[1] = 0;
    s->summed = 0;
    double most = (double)SPEAKER_LOUD * SPEAKER_LOUD;
    s->loud_gain = s->power > most ? root((float)(most / s->power)) : 1;
}

void speaker_run(struct speaker *s, float *left, float *right, uint32_t frames)
{
    for (uint32_t i = 0; i < frames; i++) {
        /* Written so that a NaN fails it: no comparison is true for one. */
        float l = magnitude(left[i]) < ABSURD ? left[i] : 0;
        float r = magnitude(right[i]) < ABSURD ? right[i] : 0;
        if (s->on) {
            l = filter(s, 0, l);
            r = filter(s, 1, r);
            float level = magnitude(l) > magnitude(r) ? magnitude(l) : magnitude(r);
            s->peak_gain = next_gain(s->peak_gain, level, s->release);
            l *= s->peak_gain;
            r *= s->peak_gain;
            loudness(s, l, r);
            l *= s->loud_gain * s->fade;
            r *= s->loud_gain * s->fade;
        }
        if (s->fade < 1) {
            s->fade += (float)FADE_PART / (float)s->rate;
            if (s->fade > 1)
                s->fade = 1;
        }
        left[i] = l;
        right[i] = r;
    }
    /* In silence the filter's memory shrinks for ever, and numbers next to
       nothing are slow to calculate with: end it. */
    for (int c = 0; c < 2; c++)
        for (int k = 0; k < 2; k++)
            if (s->z[c][k] < 1e-15 && s->z[c][k] > -1e-15)
                s->z[c][k] = 0;
}
