/*
 * luaeq.c - audio.eq (audio 1.3): a 10-band graphic equalizer for 16-bit
 * sound, as d:read and radio:read give it and s:write takes it.
 *
 *   local e = audio.eq(rate, channels)   -- 8000..192000 Hz, 1 or 2 channels
 *   e:set(gains, preamp)  -- gains: 10 numbers in dB (-12..12), low to high;
 *                            preamp in dB (-12..12)
 *   e:process(pcm) -> pcm -- a string of 16-bit samples, filtered; with
 *                            everything at 0 dB the same string, untouched
 *   e:reset()             -- forget the past samples (a seek, a new track)
 *   e:response(freqs) -> { dB, ... }  what the settings do at each frequency
 *   e:bands() -> { 31, 62, ... 16000 }  the bands' frequencies in Hz
 *
 * Each band is a biquad filter -- two poles, two zeros -- one after the
 * other: band 1 a low shelf (everything below it), bands 2 to 9 peaks
 * (around their frequency, an octave wide), band 10 a high shelf. The
 * coefficients are Robert Bristow-Johnson's ("Audio EQ Cookbook"). A band
 * at or above 45% of the rate (16 kHz at 22050 Hz) cannot be heard there
 * and is left out. The sums are in double; the results are saturated to
 * 16 bits (a boost too loud holds at full scale instead of wrapping round).
 */

#include <math.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

#define EQ_MT    "audio.eq"
#define EQ_BANDS 10
#define EQ_MAX_DB 12.0

static const double band_freq[EQ_BANDS] = {
    31, 62, 125, 250, 500, 1000, 2000, 4000, 8000, 16000,
};

enum band_kind { BAND_LOW_SHELF, BAND_PEAK, BAND_HIGH_SHELF };

/* One biquad, normalised so that a0 = 1:
     y[n] = b0 x[n] + b1 x[n-1] + b2 x[n-2] - a1 y[n-1] - a2 y[n-2] */
struct biquad {
    double b0, b1, b2, a1, a2;
};

struct eq {
    int rate, channels;
    int flat;                           /* every gain and the preamp 0 dB */
    double pre;                         /* the preamp, as a factor */
    struct biquad band[EQ_BANDS];
    double s[EQ_BANDS][2][2];           /* per band and channel: the state
                                           (transposed direct form II) */
};

/* A filter that changes nothing. */
static void pass_through(struct biquad *bq)
{
    *bq = (struct biquad){ .b0 = 1 };
}

/*
 * TODO (your piece): fill *bq for one band, from the Audio EQ Cookbook.
 *
 *   kind     BAND_PEAK, BAND_LOW_SHELF or BAND_HIGH_SHELF
 *   f0       the band's frequency in Hz (below rate / 2: the caller sees to it)
 *   gain_db  the boost (> 0) or cut (< 0) in dB
 *   q        the width: about 1.41 for an octave-wide peak; 0.707 for
 *            the shelves (the cookbook's S = 1, no bump at the corner)
 *   rate     the sample rate in Hz
 *
 * The cookbook's intermediate values:
 *   A     = 10^(gain_db / 40)          (the square root of the gain)
 *   w0    = 2 pi f0 / rate
 *   alpha = sin(w0) / (2 q)
 * then for each kind its six coefficients b0, b1, b2, a0, a1, a2 (the
 * cookbook lists "peakingEQ", "lowShelf" and "highShelf"; the shelves also
 * use 2 sqrt(A) alpha). Store them divided by a0, so a0 becomes 1: the
 * struct has no a0.
 *
 * Done when the soundtest checks pass: +12 dB on the 1 kHz band makes a
 * 1 kHz tone about 4 times louder and leaves 100 Hz alone, -12 dB makes it
 * 4 times quieter, and e:response() says 12 dB at 1000 Hz.
 */
static void design_band(struct biquad *bq, enum band_kind kind, double f0, double gain_db,
                        double q, double rate)
{
    // a really small chance that gain_db is exactly zero
    if (gain_db < 0.0001 && gain_db > -0.0001) {
        return;
    }

    const double PI = 3.14159265359;

    double a0 = 1.0;
    double A  = pow(10, (gain_db / 40.0));
    double w0 = PI * 2.0 * f0 / rate;
    double alpha = sin(w0) / (2.0 * q);
    double shelves = 2.0 * sqrt(A) * alpha;
    double cos_w0 = cos(w0);

    switch (kind) {
        case BAND_PEAK:
            a0 = 1.0 + (alpha / A);
            bq->b0 = (1.0 + alpha * A)/a0;
            bq->b1 = (-2.0 * cos_w0)/a0;
            bq->b2 = (1.0 - alpha * A)/a0;
            bq->a1 = (-2.0 * cos_w0)/a0;
            bq->a2 = (1.0 - (alpha / A))/a0;
            break;

        case BAND_LOW_SHELF:
            a0     =         ((A + 1.0) + (A - 1.0) * cos_w0 + shelves);
            bq->b0 =       A * ((A + 1.0) - (A - 1.0) * cos_w0 + shelves) / a0;
            bq->b1 = 2.0 * A * ((A - 1.0) - (A + 1.0) * cos_w0) / a0;
            bq->b2 =       A * ((A + 1.0) - (A - 1.0) * cos_w0 - shelves) / a0;
            bq->a1 = (-2.0 * ((A - 1.0) + (A + 1.0) * cos_w0 ))/a0;
            bq->a2 =         ((A + 1.0) + (A - 1.0) * cos_w0 - shelves)/a0;
            break;

        case BAND_HIGH_SHELF:
            a0 = (A + 1.0) - (A - 1.0) * cos_w0 + shelves;
            bq->b0 =        A * ((A + 1.0) + (A - 1.0) * cos_w0 + shelves) / a0;
            bq->b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cos_w0) / a0;
            bq->b2 =        A * ((A + 1.0) + (A - 1.0) * cos_w0 - shelves) / a0;
            bq->a1 = (2.0 * ((A - 1.0) - (A + 1.0) * cos_w0 ))/a0;
            bq->a2 = ((A + 1.0) - (A - 1.0) * cos_w0 - shelves)/a0;
            break;

        default:
            //bq->a1 = -2.0 * cos_w0;
            //bq->a2 = 1.0 - alpha;
            break;
    }
}

static struct eq *check_eq(lua_State *L)
{
    return luaL_checkudata(L, 1, EQ_MT);
}

/* audio.eq(rate, channels) -> eq */
static int l_eq_new(lua_State *L)
{
    lua_Integer rate = luaL_checkinteger(L, 1);
    lua_Integer ch = luaL_checkinteger(L, 2);
    luaL_argcheck(L, rate >= 8000 && rate <= 192000, 1, "rate 8000..192000");
    luaL_argcheck(L, ch == 1 || ch == 2, 2, "1 or 2 channels");
    struct eq *e = lua_newuserdatauv(L, sizeof *e, 0);
    memset(e, 0, sizeof *e);
    e->rate = (int)rate;
    e->channels = (int)ch;
    e->flat = 1;
    e->pre = 1;
    for (int b = 0; b < EQ_BANDS; b++)
        pass_through(&e->band[b]);
    luaL_setmetatable(L, EQ_MT);
    return 1;
}

static double clamp_db(double v)
{
    return v < -EQ_MAX_DB ? -EQ_MAX_DB : v > EQ_MAX_DB ? EQ_MAX_DB : v;
}

/* e:set(gains, preamp) */
static int l_eq_set(lua_State *L)
{
    struct eq *e = check_eq(L);
    luaL_checktype(L, 2, LUA_TTABLE);
    double preamp = clamp_db(luaL_optnumber(L, 3, 0));
    int flat = preamp == 0;
    for (int b = 0; b < EQ_BANDS; b++) {
        lua_rawgeti(L, 2, b + 1);
        double g = clamp_db(lua_isnumber(L, -1) ? lua_tonumber(L, -1) : 0);
        lua_pop(L, 1);
        if (g == 0 || band_freq[b] >= 0.45 * e->rate) {
            pass_through(&e->band[b]);
            continue;
        }
        flat = 0;
        enum band_kind kind = b == 0 ? BAND_LOW_SHELF : b == EQ_BANDS - 1 ? BAND_HIGH_SHELF
                                                                           : BAND_PEAK;
        design_band(&e->band[b], kind, band_freq[b], g, kind == BAND_PEAK ? 1.41 : 0.707,
                    e->rate);
    }
    e->pre = pow(10, preamp / 20);
    if (flat && !e->flat)
        memset(e->s, 0, sizeof e->s);   /* nothing left of the old settings */
    e->flat = flat;
    return 0;
}

static int16_t saturate(double v)
{
    if (v >= 32767)
        return 32767;
    if (v <= -32768)
        return -32768;
    return (int16_t)lrint(v);
}

/* e:process(pcm) -> pcm */
static int l_eq_process(lua_State *L)
{
    struct eq *e = check_eq(L);
    size_t len;
    const char *in = luaL_checklstring(L, 2, &len);
    luaL_argcheck(L, len % (2 * (size_t)e->channels) == 0, 2, "whole frames of 16-bit samples");
    if (e->flat) {
        lua_settop(L, 2);               /* the same string back */
        return 1;
    }
    luaL_Buffer buf;
    char *out = luaL_buffinitsize(L, &buf, len);
    size_t n = len / 2;
    for (size_t i = 0; i < n; i++) {
        int c = (int)(i % (size_t)e->channels);
        int16_t x16;
        memcpy(&x16, in + 2 * i, 2);
        double x = x16 * e->pre;
        for (int b = 0; b < EQ_BANDS; b++) {
            const struct biquad *q = &e->band[b];
            double *s = e->s[b][c];
            double y = q->b0 * x + s[0];
            s[0] = q->b1 * x - q->a1 * y + s[1];
            s[1] = q->b2 * x - q->a2 * y;
            x = y;
        }
        int16_t y16 = saturate(x);
        memcpy(out + 2 * i, &y16, 2);
    }
    luaL_pushresultsize(&buf, len);
    return 1;
}

/* e:reset() */
static int l_eq_reset(lua_State *L)
{
    struct eq *e = check_eq(L);
    memset(e->s, 0, sizeof e->s);
    return 0;
}

/* The gain of one biquad at angular frequency w, as a factor:
   |H(e^jw)| = |b0 + b1 e^-jw + b2 e^-2jw| / |1 + a1 e^-jw + a2 e^-2jw| */
static double magnitude(const struct biquad *q, double w)
{
    double c1 = cos(w), s1 = sin(w), c2 = cos(2 * w), s2 = sin(2 * w);
    double nr = q->b0 + q->b1 * c1 + q->b2 * c2, ni = -(q->b1 * s1 + q->b2 * s2);
    double dr = 1 + q->a1 * c1 + q->a2 * c2, di = -(q->a1 * s1 + q->a2 * s2);
    return sqrt((nr * nr + ni * ni) / (dr * dr + di * di));
}

/* e:response({ f, ... }) -> { dB, ... } */
static int l_eq_response(lua_State *L)
{
    struct eq *e = check_eq(L);
    luaL_checktype(L, 2, LUA_TTABLE);
    lua_Integer n = luaL_len(L, 2);
    lua_createtable(L, (int)n, 0);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        double f = lua_tonumber(L, -1);
        lua_pop(L, 1);
        double w = 2 * M_PI * f / e->rate, g = e->pre;
        for (int b = 0; b < EQ_BANDS; b++)
            g *= magnitude(&e->band[b], w);
        lua_pushnumber(L, g > 0 ? 20 * log10(g) : -120);
        lua_rawseti(L, -2, i);
    }
    return 1;
}

/* e:bands() -> { Hz, ... } */
static int l_eq_bands(lua_State *L)
{
    check_eq(L);
    lua_createtable(L, EQ_BANDS, 0);
    for (int b = 0; b < EQ_BANDS; b++) {
        lua_pushinteger(L, (lua_Integer)band_freq[b]);
        lua_rawseti(L, -2, b + 1);
    }
    return 1;
}

/* Called by luaopen_audio with the module table on top: adds audio.eq. */
void luaeq_open(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "set", l_eq_set }, { "process", l_eq_process }, { "reset", l_eq_reset },
        { "response", l_eq_response }, { "bands", l_eq_bands }, { NULL, NULL },
    };
    luaL_newmetatable(L, EQ_MT);
    luaL_newlib(L, methods);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
    lua_pushcfunction(L, l_eq_new);
    lua_setfield(L, -2, "eq");
}
