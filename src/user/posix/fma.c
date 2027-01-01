/*
 * fma.c - x * y + z, rounded once (C99 7.12.13.1).
 *
 * newlib's fma and fmal multiply, round, add and round again, and its fmaf
 * rounds twice as well: the last digit is then often wrong, and what programs
 * use fma for, the exact error of a product (fma(x, y, -x * y)), comes out as
 * 0. These replace them (tools/shlib-archives.sh takes ours).
 *
 * Done in whole numbers, for the ordinary rounding mode (to nearest, ties to
 * even): the product of two 64-bit mantissas has 128 bits, and the sum is made
 * in 256, where a last bit that is set stands for everything shifted out.
 */
#include <math.h>
#include <stdint.h>

typedef unsigned __int128 u128;
struct wide { u128 hi, lo; };

union ld80 {
    long double value;
    struct {
        uint64_t mantissa;
        uint16_t sign_exponent;
    } bits;
};

static int top_bit(u128 v)              /* v is not 0 */
{
    uint64_t high = (uint64_t)(v >> 64);
    return high ? 127 - __builtin_clzll(high) : 63 - __builtin_clzll((uint64_t)v);
}

static struct wide shift_right(struct wide a, int n)
{
    struct wide r;
    int lost;
    if (n <= 0)
        return a;
    if (n >= 256) {
        r.hi = 0;
        r.lo = (a.hi | a.lo) != 0;
        return r;
    }
    if (n >= 128) {
        n -= 128;
        lost = a.lo != 0 || (n && a.hi << (128 - n) != 0);
        r.hi = 0;
        r.lo = a.hi >> n;
    } else {
        lost = a.lo << (128 - n) != 0;
        r.hi = a.hi >> n;
        r.lo = a.lo >> n | a.hi << (128 - n);
    }
    r.lo |= (u128)lost;
    return r;
}

/* m * 2^e, which a long double holds exactly (or is too large for: infinity) */
static long double make(int negative, u128 m, int e)
{
    union ld80 r;
    int biased = e + 16383 + 63;
    if (m >> 64) {                      /* rounded up to 2^64 */
        m >>= 1;
        biased++;
    }
    while (m && !((uint64_t)m >> 63) && biased > 1) {
        m <<= 1;
        biased--;
    }
    if (!((uint64_t)m >> 63))
        biased = 0;                     /* subnormal, or 0 */
    if (biased >= 0x7fff) {
        biased = 0x7fff;
        m = (u128)1 << 63;
    }
    r.bits.mantissa = (uint64_t)m;
    r.bits.sign_exponent = (uint16_t)(biased | (negative ? 0x8000 : 0));
    return r.value;
}

/* The result has `digits` bits, and none worth less than 2^lowest. */
static long double fused(long double x, long double y, long double z, int digits, int lowest)
{
    union ld80 a = { x }, b = { y }, c = { z };
    int ea = a.bits.sign_exponent & 0x7fff, eb = b.bits.sign_exponent & 0x7fff;
    int ec = c.bits.sign_exponent & 0x7fff;
    if (ea == 0x7fff || eb == 0x7fff)
        return x * y + z;
    if (ec == 0x7fff)
        return z + z;
    if (!a.bits.mantissa || !b.bits.mantissa)
        return x * y + z;

    /* Both as a fraction whose first bit is the second from the top (room for
       a carry), times 2^(e - 128). */
    int minus = (a.bits.sign_exponent ^ b.bits.sign_exponent) >> 15;
    int zminus = c.bits.sign_exponent >> 15;
    struct wide p = { (u128)a.bits.mantissa * b.bits.mantissa, 0 };
    int e = (ea ? ea : 1) + (eb ? eb : 1) - 2 * (16383 + 63);
    int up = 127 - top_bit(p.hi);
    p.hi <<= up;
    e += 1 - up;
    p = shift_right(p, 1);
    if (c.bits.mantissa) {
        struct wide q = { (u128)c.bits.mantissa << 64, 0 };
        int f = (ec ? ec : 1) - (16383 + 63) - 64;
        up = 127 - top_bit(q.hi);
        q.hi <<= up;
        f += 1 - up;
        q = shift_right(q, 1);
        if (e >= f) {
            q = shift_right(q, e - f);
        } else {
            p = shift_right(p, f - e);
            e = f;
        }
        if (minus == zminus) {
            p.lo += q.lo;
            p.hi += q.hi + (p.lo < q.lo);
        } else {
            u128 borrow = p.lo < q.lo;
            p.lo -= q.lo;
            p.hi -= q.hi + borrow;
            if (p.hi >> 127) {          /* z was the larger one */
                p.lo = -p.lo;
                p.hi = ~p.hi + (p.lo == 0);
                minus = zminus;
            }
            if (!p.hi && !p.lo)
                return 0.0L;
        }
    }

    /* Drop what does not fit, to the nearest, a tie to the even one. */
    e -= 128;
    int top = p.hi ? 128 + top_bit(p.hi) : top_bit(p.lo);
    int last = e + top - digits + 1;
    if (last < lowest)
        last = lowest;
    int drop = last - e;
    if (drop <= 0)                      /* all of it fits: at most 64 bits */
        return make(minus, p.lo, e);
    /* two bits more, the second for all the rest */
    struct wide m = drop >= 2 ? shift_right(p, drop - 2) : p;
    if (drop == 1) {
        m.hi = m.hi << 1 | m.lo >> 127;
        m.lo <<= 1;
    }
    u128 kept = m.lo >> 2;              /* (m.hi is 0: at most 66 bits are left) */
    int rest = (int)(m.lo & 3);
    if (rest == 3 || (rest == 2 && (kept & 1)))
        kept++;
    return make(minus, kept, last);
}

long double fmal(long double x, long double y, long double z)
{
    return fused(x, y, z, 64, -16445);
}

double fma(double x, double y, double z)
{
    return (double)fused(x, y, z, 53, -1074);
}

/* A double holds the product exactly. The sum is rounded to odd: a last bit
   that is set says that something was lost, so rounding it again to a float
   gives what rounding once would. */
float fmaf(float x, float y, float z)
{
    union { double value; uint64_t bits; } s;
    double p = (double)x * y, back, lost;
    s.value = p + z;
    if (!isfinite(s.value))
        return (float)s.value;
    back = s.value - p;
    lost = (p - (s.value - back)) + (z - back);
    if (lost != 0 && !(s.bits & 1))
        s.bits += (lost > 0) == (s.value > 0) ? 1 : (uint64_t)-1;
    return (float)s.value;
}
