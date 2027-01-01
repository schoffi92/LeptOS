/*
 * funcs.c - functions: logic, mathematics, statistics, information, money.
 * (funcs2.c: text, dates, looking up.)
 *
 * A function gets its arguments evaluated: one value where its spec says
 * 's', whatever it is (a range, an array) where it says 'a'. Of a range,
 * text and TRUE do not count as numbers; given directly they do.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sheet_in.h"

#define F(name) static struct val name(struct calc *k, struct val *a, int n)
#define L(name) static struct val name(struct calc *k, struct node **a, int n, int any)
#define UNUSED (void)k; (void)a; (void)n
#define PI 3.14159265358979323846

/* ---- Logic ------------------------------------------------------------------------- */

static int is_many(struct calc *k, const struct val *v)
{
    int r, c;
    if (v->t != V_ARR && v->t != V_REF)
        return 0;
    dims(k, v, &r, &c);
    return r > 1 || c > 1;
}

L(f_if)
{
    struct val c = eval(k, a[0], any), x, y;
    int err = 0;
    if (any && is_many(k, &c)) {        /* IF over an array: both sides, one by one */
        int rows, cols;
        x = n > 1 ? eval(k, a[1], 1) : v_bool(1);
        y = n > 2 ? eval(k, a[2], 1) : v_bool(0);
        dims(k, &c, &rows, &cols);
        struct val out = v_arr(k, rows, cols);
        for (int i = 0; out.t == V_ARR && i < rows * cols; i++) {
            int e = 0, b = to_bool(k, item(k, &c, i / cols, i % cols), &e);
            out.a->v[i] = e ? v_err(e) : item(k, b ? &x : &y, i / cols, i % cols);
        }
        return out;
    }
    int b = to_bool(k, c, &err);
    if (err)
        return v_err(err);
    if (b)
        x = n > 1 ? eval(k, a[1], any) : v_bool(1);
    else
        x = n > 2 ? eval(k, a[2], any) : v_bool(0);
    return x.t == V_MISSING ? v_num(0) : x;
}

L(f_ifs)
{
    for (int i = 0; i + 1 < n; i += 2) {
        int err = 0, b = to_bool(k, eval(k, a[i], 0), &err);
        if (err)
            return v_err(err);
        if (b)
            return eval(k, a[i + 1], any);
    }
    return v_err(SH_ERR_NA);
}

static struct val or_else(struct calc *k, struct node **a, int any, int only_na)
{
    struct val v = eval(k, a[0], any);
    if (any && is_many(k, &v)) {
        int rows, cols;
        struct val y = eval(k, a[1], 1);
        dims(k, &v, &rows, &cols);
        struct val out = v_arr(k, rows, cols);
        for (int i = 0; out.t == V_ARR && i < rows * cols; i++) {
            struct val x = item(k, &v, i / cols, i % cols);
            out.a->v[i] = x.t == V_ERR && (!only_na || x.e == SH_ERR_NA) ? item(k, &y, i / cols, i % cols) : x;
        }
        return out;
    }
    struct val x = scalar(k, v);
    if (k->want || x.t != V_ERR || (only_na && x.e != SH_ERR_NA))
        return v;
    return eval(k, a[1], any);
}
L(f_iferror) { (void)n; return or_else(k, a, any, 0); }
L(f_ifna) { (void)n; return or_else(k, a, any, 1); }

L(f_choose)
{
    int err = 0;
    double i = floor(to_num(k, eval(k, a[0], 0), &err));
    if (err)
        return v_err(err);
    return i >= 1 && i < n ? eval(k, a[(int)i], any) : v_err(SH_ERR_VALUE);
}

L(f_switch)
{
    struct val v = eval(k, a[0], 0);
    if (v.t == V_ERR)
        return v;
    int i = 1;
    for (; i + 1 < n; i += 2) {
        struct val x = eval(k, a[i], 0);
        if (x.t != V_ERR && compare(k, v, x) == 0)
            return eval(k, a[i + 1], any);
    }
    return i < n ? eval(k, a[i], any) : v_err(SH_ERR_NA);
}

struct logic { int all, some, odd, count, err; struct calc *k; int direct; };
static int logic_one(void *data, struct val v, int r, int c)
{
    struct logic *x = data;
    (void)r;
    (void)c;
    if (v.t == V_STR && !x->direct)
        return 0;
    int b = to_bool(x->k, v, &x->err);
    x->all &= b;
    x->some |= b;
    x->odd ^= b;
    x->count++;
    return x->err;
}
static struct logic logic(struct calc *k, struct val *a, int n)
{
    struct logic x = { 1, 0, 0, 0, 0, k, 0 };
    for (int i = 0; i < n && !x.err; i++) {
        x.direct = a[i].t != V_REF && a[i].t != V_ARR;
        each(k, &a[i], logic_one, &x);
    }
    if (!x.count && !x.err)
        x.err = SH_ERR_VALUE;
    return x;
}
F(f_and) { struct logic x = logic(k, a, n); return x.err ? v_err(x.err) : v_bool(x.all); }
F(f_or) { struct logic x = logic(k, a, n); return x.err ? v_err(x.err) : v_bool(x.some); }
F(f_xor) { struct logic x = logic(k, a, n); return x.err ? v_err(x.err) : v_bool(x.odd); }
F(f_not) { int e = 0, b = to_bool(k, a[0], &e); (void)n; return e ? v_err(e) : v_bool(!b); }
F(f_true) { UNUSED; return v_bool(1); }
F(f_false) { UNUSED; return v_bool(0); }

/* ---- Mathematics --------------------------------------------------------------------------- */

#define ONE(name, expression)                                   \
    F(name)                                                     \
    {                                                           \
        int e = 0;                                              \
        double x = to_num(k, a[0], &e);                         \
        (void)n;                                                \
        return e ? v_err(e) : v_num(expression);                \
    }
#define TWO(name, second, expression)                           \
    F(name)                                                     \
    {                                                           \
        int e = 0;                                              \
        double x = to_num(k, a[0], &e), y = n > 1 && a[1].t != V_MISSING ? to_num(k, a[1], &e) : (second); \
        return e ? v_err(e) : (expression);                     \
    }

/* x in steps of 10^-places, 15 digits counting: 2.675 to two places is 2.68,
   though it is a little less in binary. */
static double step(double x, double places, int how)
{
    if (places > 15)
        return x;
    if (places < -300)
        return 0;
    double u = pow(10, fabs(places)), y = fabs(places >= 0 ? x * u : x / u), f;
    char s[40];
    snprintf(s, sizeof s, "%.15g", y);
    y = strtod(s, NULL);
    f = how == 0 ? floor(y + 0.5) : how < 0 ? floor(y) : ceil(y);
    f = places >= 0 ? f / u : f * u;
    return x < 0 ? -f : f;
}

static double to_multiple(double x, double y, int up)
{
    double q = x / y, r = floor(q + 0.5);
    if (fabs(q - r) < fabs(q) * 1e-15)
        return r * y;
    return (up ? ceil(q) : floor(q)) * y;
}

static double gcd2(double x, double y)
{
    while (y > 0) {
        double t = fmod(x, y);
        x = y;
        y = t;
    }
    return x;
}

static double fact(double x)
{
    double r = 1;
    for (double i = 2; i <= x; i++)
        r *= i;
    return r;
}

static double combin(double x, double y)
{
    double r = 1;
    if (y > x - y)
        y = x - y;
    for (double i = 1; i <= y; i++)
        r = floor(r * (x - y + i) / i + 0.5);
    return r;
}

ONE(f_abs, fabs(x))
ONE(f_int, to_multiple(x, 1, 0))
ONE(f_sign, (x > 0) - (x < 0))
ONE(f_exp, exp(x))
F(f_sqrt) { int e = 0; double x = to_num(k, a[0], &e); (void)n; return e ? v_err(e) : x < 0 ? v_err(SH_ERR_NUM) : v_num(sqrt(x)); }
F(f_ln) { int e = 0; double x = to_num(k, a[0], &e); (void)n; return e ? v_err(e) : x <= 0 ? v_err(SH_ERR_NUM) : v_num(log(x)); }
F(f_log10) { int e = 0; double x = to_num(k, a[0], &e); (void)n; return e ? v_err(e) : x <= 0 ? v_err(SH_ERR_NUM) : v_num(log10(x)); }
TWO(f_log, 10, x <= 0 || y <= 0 ? v_err(SH_ERR_NUM) : y == 1 ? v_err(SH_ERR_DIV0) : v_num(y == 10 ? log10(x) : log(x) / log(y)))
ONE(f_sin, sin(x))
ONE(f_cos, cos(x))
ONE(f_tan, tan(x))
ONE(f_asin, asin(x))
ONE(f_acos, acos(x))
ONE(f_atan, atan(x))
ONE(f_sinh, sinh(x))
ONE(f_cosh, cosh(x))
ONE(f_tanh, tanh(x))
ONE(f_asinh, asinh(x))
ONE(f_acosh, acosh(x))
ONE(f_atanh, atanh(x))
ONE(f_degrees, x * 180 / PI)
ONE(f_radians, x * PI / 180)
ONE(f_even, x < 0 ? -2 * ceil(-x / 2) : 2 * ceil(x / 2))
ONE(f_odd, x < 0 ? -(2 * ceil((-x + 1) / 2) - 1) : x < 1 ? 1 : 2 * ceil((x + 1) / 2) - 1)
TWO(f_atan2, 0, x == 0 && y == 0 ? v_err(SH_ERR_DIV0) : v_num(atan2(y, x)))
TWO(f_power, 0, x == 0 && y == 0 ? v_err(SH_ERR_NUM) : x == 0 && y < 0 ? v_err(SH_ERR_DIV0) : v_num(pow(x, y)))
TWO(f_mod, 1, y == 0 ? v_err(SH_ERR_DIV0) : v_num(x - y * floor(x / y)))
TWO(f_quotient, 1, y == 0 ? v_err(SH_ERR_DIV0) : v_num(trunc(x / y)))
TWO(f_round, 0, v_num(step(x, trunc(y), 0)))
TWO(f_rounddown, 0, v_num(step(x, trunc(y), -1)))
TWO(f_roundup, 0, v_num(step(x, trunc(y), 1)))
TWO(f_mround, 1, y == 0 ? v_num(0) : x * y < 0 ? v_err(SH_ERR_NUM) : v_num(step(x / y, 0, 0) * y))
TWO(f_ceiling, x < 0 ? -1 : 1, y == 0 ? v_num(0) : x > 0 && y < 0 ? v_err(SH_ERR_NUM) : v_num(to_multiple(x, y, 1)))
TWO(f_floor, x < 0 ? -1 : 1, y == 0 ? v_err(SH_ERR_DIV0) : x > 0 && y < 0 ? v_err(SH_ERR_NUM) : v_num(to_multiple(x, y, 0)))
F(f_ceilingm)
{
    int e = 0;
    double x = to_num(k, a[0], &e), y = n > 1 ? fabs(to_num(k, a[1], &e)) : 1, m = n > 2 ? to_num(k, a[2], &e) : 0;
    return e ? v_err(e) : y == 0 ? v_num(0) : v_num(x < 0 && m != 0 ? to_multiple(x, y, 0) : to_multiple(x, y, 1));
}
F(f_floorm)
{
    int e = 0;
    double x = to_num(k, a[0], &e), y = n > 1 ? fabs(to_num(k, a[1], &e)) : 1, m = n > 2 ? to_num(k, a[2], &e) : 0;
    return e ? v_err(e) : y == 0 ? v_num(0) : v_num(x < 0 && m != 0 ? to_multiple(x, y, 1) : to_multiple(x, y, 0));
}
F(f_fact) { int e = 0; double x = to_num(k, a[0], &e); (void)n; return e ? v_err(e) : x < 0 || x > 170 ? v_err(SH_ERR_NUM) : v_num(fact(floor(x))); }
TWO(f_combin, 0, (x = floor(x), y = floor(y), x < 0 || y < 0 || y > x || x > 1e6 ? v_err(SH_ERR_NUM) : v_num(combin(x, y))))
TWO(f_permut, 0, (x = floor(x), y = floor(y), x < 0 || y < 0 || y > x || x > 170 ? v_err(SH_ERR_NUM) : v_num(floor(fact(x) / fact(x - y) + 0.5))))
F(f_pi) { UNUSED; return v_num(PI); }

static double random01(void)
{
    static uint64_t s;
    if (!s) {
        s = (uint64_t)(uintptr_t)&s;
        for (int i = 0; i < 4; i++)
            s = s * 6364136223846793005u + arc4random();
    }
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return (double)(s >> 11) / 9007199254740992.0;
}
F(f_rand) { UNUSED; return v_num(random01()); }
TWO(f_randbetween, 0, (x = ceil(x), y = floor(y), y < x ? v_err(SH_ERR_NUM) : v_num(x + floor(random01() * (y - x + 1)))))

/* ---- Numbers of many cells ---------------------------------------------------------------------- */

struct sum {
    struct calc *k;
    int direct, all, err;               /* all: text is 0 and TRUE 1, as the ...A functions have it */
    double n, sum, squares, product, min, max, carry;
    double *list;
    size_t cap;
};

static int sum_one(void *data, struct val v, int r, int c)
{
    struct sum *x = data;
    double d;
    (void)r;
    (void)c;
    if (v.t == V_ERR) {
        x->err = v.e;
        return 1;
    }
    if (v.t == V_NUM) {
        d = v.n;
    } else if (x->direct) {
        d = to_num(x->k, v, &x->err);
        if (x->err)
            return 1;
    } else if (x->all) {
        d = v.t == V_BOOL ? v.n : 0;
    } else {
        return 0;
    }
    /* With what adding loses kept apart (Kahan): 0.1 ten times is 1. */
    double y = d - x->carry, t = x->sum + y;
    x->carry = (t - x->sum) - y;
    x->sum = t;
    x->squares += d * d;
    x->product *= d;
    if (x->n == 0 || d < x->min) x->min = d;
    if (x->n == 0 || d > x->max) x->max = d;
    if (x->cap) {
        if ((size_t)x->n == x->cap) {
            double *p = pool_get(x->k->pool, x->cap * 2 * sizeof *p);
            memcpy(p, x->list, x->cap * sizeof *p);
            x->list = p;
            x->cap *= 2;
        }
        x->list[(size_t)x->n] = d;
    }
    x->n++;
    return 0;
}

static struct sum sum(struct calc *k, struct val *a, int n, int all, int list)
{
    struct sum x = { .k = k, .all = all, .product = 1 };
    if (list) {
        x.cap = 64;
        x.list = pool_get(k->pool, x.cap * sizeof *x.list);
    }
    for (int i = 0; i < n && !x.err; i++) {
        x.direct = a[i].t != V_REF && a[i].t != V_ARR;
        each(k, &a[i], sum_one, &x);
    }
    return x;
}

static struct val summed(struct sum x) { return x.err ? v_err(x.err) : v_num(x.sum); }
F(f_sum) { return summed(sum(k, a, n, 0, 0)); }
F(f_sumsq) { struct sum x = sum(k, a, n, 0, 0); return x.err ? v_err(x.err) : v_num(x.squares); }
F(f_product) { struct sum x = sum(k, a, n, 0, 0); return x.err ? v_err(x.err) : v_num(x.n ? x.product : 0); }
static struct val mean(struct sum x) { return x.err ? v_err(x.err) : x.n == 0 ? v_err(SH_ERR_DIV0) : v_num(x.sum / x.n); }
F(f_average) { return mean(sum(k, a, n, 0, 0)); }
F(f_averagea) { return mean(sum(k, a, n, 1, 0)); }
F(f_max) { struct sum x = sum(k, a, n, 0, 0); return x.err ? v_err(x.err) : v_num(x.n ? x.max : 0); }
F(f_min) { struct sum x = sum(k, a, n, 0, 0); return x.err ? v_err(x.err) : v_num(x.n ? x.min : 0); }
F(f_maxa) { struct sum x = sum(k, a, n, 1, 0); return x.err ? v_err(x.err) : v_num(x.n ? x.max : 0); }
F(f_mina) { struct sum x = sum(k, a, n, 1, 0); return x.err ? v_err(x.err) : v_num(x.n ? x.min : 0); }

struct count { struct calc *k; int direct; double numbers, all, empty_text; };
static int count_one(void *data, struct val v, int r, int c)
{
    struct count *x = data;
    double d;
    char f[96];
    (void)r;
    (void)c;
    x->all++;
    if (v.t == V_NUM || (x->direct && (v.t == V_BOOL || (v.t == V_STR && parse_number(x->k->b->lang, x->k->b->epoch, v.s, &d, f)))))
        x->numbers++;
    if (v.t == V_STR && !*v.s)
        x->empty_text++;
    return 0;
}
static struct count count(struct calc *k, struct val *a, int n)
{
    struct count x = { .k = k };
    for (int i = 0; i < n; i++) {
        x.direct = a[i].t != V_REF && a[i].t != V_ARR;
        each(k, &a[i], count_one, &x);
    }
    return x;
}
F(f_count) { return v_num(count(k, a, n).numbers); }
F(f_counta) { return v_num(count(k, a, n).all); }
F(f_countblank)
{
    int rows = 1, cols = 1;
    if (a[0].t == V_REF) {              /* all of it, not only as far as something is */
        rows = a[0].r->r1 - a[0].r->r0 + 1;
        cols = a[0].r->c1 - a[0].r->c0 + 1;
    } else {
        dims(k, &a[0], &rows, &cols);
    }
    struct count x = count(k, a, n);
    return v_num((double)rows * cols - x.all + x.empty_text);
}

/* The spread: the sum of squares around the mean, exact enough by two
   passes. */
static double spread(const struct sum *x)
{
    double m = x->sum / x->n, s = 0;
    for (size_t i = 0; i < (size_t)x->n; i++)
        s += (x->list[i] - m) * (x->list[i] - m);
    return s;
}
static struct val variance(struct sum x, int whole, int root)
{
    double n = whole ? x.n : x.n - 1;
    if (x.err)
        return v_err(x.err);
    if (n <= 0)
        return v_err(SH_ERR_DIV0);
    double v = spread(&x) / n;
    return v_num(root ? sqrt(v) : v);
}
F(f_var) { return variance(sum(k, a, n, 0, 1), 0, 0); }
F(f_varp) { return variance(sum(k, a, n, 0, 1), 1, 0); }
F(f_stdev) { return variance(sum(k, a, n, 0, 1), 0, 1); }
F(f_stdevp) { return variance(sum(k, a, n, 0, 1), 1, 1); }
F(f_devsq) { struct sum x = sum(k, a, n, 0, 1); return x.err ? v_err(x.err) : !x.n ? v_err(SH_ERR_NUM) : v_num(spread(&x)); }
F(f_avedev)
{
    struct sum x = sum(k, a, n, 0, 1);
    double s = 0;
    if (x.err || !x.n)
        return v_err(x.err ? x.err : SH_ERR_NUM);
    for (size_t i = 0; i < (size_t)x.n; i++)
        s += fabs(x.list[i] - x.sum / x.n);
    return v_num(s / x.n);
}
F(f_geomean)
{
    struct sum x = sum(k, a, n, 0, 1);
    double s = 0;
    if (x.err || !x.n || x.min <= 0)
        return v_err(x.err ? x.err : SH_ERR_NUM);
    for (size_t i = 0; i < (size_t)x.n; i++)
        s += log(x.list[i]);
    return v_num(exp(s / x.n));
}
F(f_harmean)
{
    struct sum x = sum(k, a, n, 0, 1);
    double s = 0;
    if (x.err || !x.n || x.min <= 0)
        return v_err(x.err ? x.err : SH_ERR_NUM);
    for (size_t i = 0; i < (size_t)x.n; i++)
        s += 1 / x.list[i];
    return v_num(x.n / s);
}

static int up(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}
static struct sum sorted(struct calc *k, struct val *a, int n)
{
    struct sum x = sum(k, a, n, 0, 1);
    if (!x.err)
        qsort(x.list, (size_t)x.n, sizeof *x.list, up);
    return x;
}
F(f_median)
{
    struct sum x = sorted(k, a, n);
    size_t m = (size_t)x.n;
    return x.err ? v_err(x.err) : !m ? v_err(SH_ERR_NUM) : v_num(m % 2 ? x.list[m / 2] : (x.list[m / 2 - 1] + x.list[m / 2]) / 2);
}
F(f_mode)
{
    struct sum x = sum(k, a, n, 0, 1);  /* the first of the most frequent */
    if (x.err)
        return v_err(x.err);
    struct sum y = sorted(k, a, n);
    size_t m = (size_t)x.n, most = 1;
    double best = 0;
    for (size_t i = 0, j; i < m; i = j) {
        for (j = i; j < m && y.list[j] == y.list[i]; j++)
            ;
        if (j - i > most) {
            most = j - i;
            best = y.list[i];
        } else if (j - i == most && most > 1) {
            for (size_t p = 0; p < m; p++)
                if (x.list[p] == best || x.list[p] == y.list[i]) {
                    best = x.list[p];
                    break;
                }
        }
    }
    return most < 2 ? v_err(SH_ERR_NA) : v_num(best);
}
static struct val kth(struct calc *k, struct val *a, int largest)
{
    int e = 0;
    double p = ceil(to_num(k, a[1], &e));
    struct sum x = sorted(k, a, 1);
    if (x.err || e)
        return v_err(x.err ? x.err : e);
    return p < 1 || p > x.n ? v_err(SH_ERR_NUM) : v_num(x.list[(size_t)(largest ? x.n - p : p - 1)]);
}
F(f_large) { (void)n; return kth(k, a, 1); }
F(f_small) { (void)n; return kth(k, a, 0); }

static struct val quantile(struct calc *k, struct val *a, double p, int e, int outside)
{
    struct sum x = sorted(k, a, 1);
    if (x.err || e)
        return v_err(x.err ? x.err : e);
    double at = outside ? p * (x.n + 1) - 1 : p * (x.n - 1);
    if (!x.n || p < 0 || p > 1 || at < 0 || at > x.n - 1)
        return v_err(SH_ERR_NUM);
    size_t i = (size_t)at;
    return v_num(i + 1 < (size_t)x.n ? x.list[i] + (at - (double)i) * (x.list[i + 1] - x.list[i]) : x.list[i]);
}
F(f_percentile) { int e = 0; double p = to_num(k, a[1], &e); (void)n; return quantile(k, a, p, e, 0); }
F(f_percentilex) { int e = 0; double p = to_num(k, a[1], &e); (void)n; return quantile(k, a, p, e, 1); }
F(f_quartile) { int e = 0; double p = floor(to_num(k, a[1], &e)); (void)n; return quantile(k, a, p / 4, e, 0); }
F(f_quartilex) { int e = 0; double p = floor(to_num(k, a[1], &e)); (void)n; return quantile(k, a, p / 4, e, 1); }

static struct val rank(struct calc *k, struct val *a, int n, int mean_place)
{
    int e = 0;
    double v = to_num(k, a[0], &e);
    int rising = n > 2 && to_num(k, a[2], &e) != 0;
    struct sum x = sum(k, a + 1, 1, 0, 1);
    double before = 0, same = 0;
    if (x.err || e)
        return v_err(x.err ? x.err : e);
    for (size_t i = 0; i < (size_t)x.n; i++) {
        before += rising ? x.list[i] < v : x.list[i] > v;
        same += x.list[i] == v;
    }
    return !same ? v_err(SH_ERR_NA) : v_num(before + 1 + (mean_place ? (same - 1) / 2 : 0));
}
F(f_rank) { return rank(k, a, n, 0); }
F(f_rankavg) { return rank(k, a, n, 1); }

/* Pairs of numbers from two ranges: where one has none, neither counts. */
struct pairs { double n, x, y, xx, yy, xy; int err; };
static struct pairs pairs(struct calc *k, struct val *a)
{
    struct pairs p = { 0 };
    int r0, c0, r1, c1;
    dims(k, &a[0], &r0, &c0);
    dims(k, &a[1], &r1, &c1);
    if (r0 * c0 != r1 * c1) {
        p.err = SH_ERR_NA;
        return p;
    }
    for (int pass = 0; pass < 2; pass++) {
        double mx = p.x, my = p.y;
        if (pass && p.n > 0) {
            mx /= p.n;
            my /= p.n;
        }
        for (int i = 0; i < r0 * c0; i++) {
            struct val x = item(k, &a[0], i / c0, i % c0), y = item(k, &a[1], i / c1, i % c1);
            if (x.t == V_ERR || y.t == V_ERR) {
                p.err = x.t == V_ERR ? x.e : y.e;
                return p;
            }
            if (x.t != V_NUM || y.t != V_NUM)
                continue;
            if (!pass) {
                p.n++;
                p.x += x.n;
                p.y += y.n;
            } else {
                p.xx += (x.n - mx) * (x.n - mx);
                p.yy += (y.n - my) * (y.n - my);
                p.xy += (x.n - mx) * (y.n - my);
            }
        }
    }
    if (!p.n)
        p.err = SH_ERR_DIV0;
    return p;
}
F(f_correl)
{
    struct pairs p = pairs(k, a);
    (void)n;
    return p.err ? v_err(p.err) : p.xx * p.yy == 0 ? v_err(SH_ERR_DIV0) : v_num(p.xy / sqrt(p.xx * p.yy));
}
F(f_rsq)
{
    struct pairs p = pairs(k, a);
    (void)n;
    return p.err ? v_err(p.err) : p.xx * p.yy == 0 ? v_err(SH_ERR_DIV0) : v_num(p.xy * p.xy / (p.xx * p.yy));
}
F(f_covarp) { struct pairs p = pairs(k, a); (void)n; return p.err ? v_err(p.err) : v_num(p.xy / p.n); }
F(f_covars) { struct pairs p = pairs(k, a); (void)n; return p.err ? v_err(p.err) : p.n < 2 ? v_err(SH_ERR_DIV0) : v_num(p.xy / (p.n - 1)); }
F(f_slope)                              /* known y first, then x */
{
    struct pairs p = pairs(k, a);
    (void)n;
    return p.err ? v_err(p.err) : p.yy == 0 ? v_err(SH_ERR_DIV0) : v_num(p.xy / p.yy);
}
F(f_intercept)
{
    struct pairs p = pairs(k, a);
    (void)n;
    return p.err ? v_err(p.err) : p.yy == 0 ? v_err(SH_ERR_DIV0) : v_num(p.x / p.n - p.xy / p.yy * p.y / p.n);
}
F(f_forecast)
{
    int e = 0;
    double x = to_num(k, a[0], &e);
    struct pairs p = pairs(k, a + 1);
    (void)n;
    return e || p.err ? v_err(e ? e : p.err) : p.yy == 0 ? v_err(SH_ERR_DIV0) : v_num(p.x / p.n + p.xy / p.yy * (x - p.y / p.n));
}

/* The normal distribution, and back (Acklam's fit, one step of Halley's). */
static double normal(double z) { return erfc(-z / 1.4142135623730950488) / 2; }
static double normal_inv(double p)
{
    static const double a[] = { -3.969683028665376e+01, 2.209460984245205e+02, -2.759285104469687e+02, 1.383577518672690e+02,
                                -3.066479806614716e+01, 2.506628277459239e+00 };
    static const double b[] = { -5.447609879822406e+01, 1.615858368580409e+02, -1.556989798598866e+02, 6.680131188771972e+01,
                                -1.328068155288572e+01 };
    static const double c[] = { -7.784894002430293e-03, -3.223964580411365e-01, -2.400758277161838e+00, -2.549732539343734e+00,
                                4.374664141464968e+00, 2.938163982698783e+00 };
    static const double d[] = { 7.784695709041462e-03, 3.224671290700398e-01, 2.445134137142996e+00, 3.754408661907416e+00 };
    double x, q, r;
    if (p < 0.02425 || p > 1 - 0.02425) {
        q = sqrt(-2 * log(p < 0.5 ? p : 1 - p));
        x = (((((c[0] * q + c[1]) * q + c[2]) * q + c[3]) * q + c[4]) * q + c[5]) / ((((d[0] * q + d[1]) * q + d[2]) * q + d[3]) * q + 1);
        if (p > 0.5)
            x = -x;
    } else {
        q = p - 0.5;
        r = q * q;
        x = (((((a[0] * r + a[1]) * r + a[2]) * r + a[3]) * r + a[4]) * r + a[5]) * q /
            (((((b[0] * r + b[1]) * r + b[2]) * r + b[3]) * r + b[4]) * r + 1);
    }
    double e = normal(x) - p, u = e * sqrt(2 * PI) * exp(x * x / 2);
    return x - u / (1 + x * u / 2);
}
F(f_normdist)
{
    int e = 0;
    double x = to_num(k, a[0], &e), m = to_num(k, a[1], &e), s = to_num(k, a[2], &e);
    int whole = to_bool(k, a[3], &e);
    (void)n;
    if (e || s <= 0)
        return v_err(e ? e : SH_ERR_NUM);
    double z = (x - m) / s;
    return v_num(whole ? normal(z) : exp(-z * z / 2) / (s * sqrt(2 * PI)));
}
F(f_norminv)
{
    int e = 0;
    double p = to_num(k, a[0], &e), m = to_num(k, a[1], &e), s = to_num(k, a[2], &e);
    (void)n;
    return e || s <= 0 || p <= 0 || p >= 1 ? v_err(e ? e : SH_ERR_NUM) : v_num(m + s * normal_inv(p));
}
F(f_normsdist)
{
    int e = 0;
    double z = to_num(k, a[0], &e);
    int whole = n > 1 ? to_bool(k, a[1], &e) : 1;
    return e ? v_err(e) : v_num(whole ? normal(z) : exp(-z * z / 2) / sqrt(2 * PI));
}
F(f_normsinv)
{
    int e = 0;
    double p = to_num(k, a[0], &e);
    (void)n;
    return e || p <= 0 || p >= 1 ? v_err(e ? e : SH_ERR_NUM) : v_num(normal_inv(p));
}

struct whole { struct calc *k; double r; int lcm, err; };
static int whole_one(void *data, struct val v, int r, int c)
{
    struct whole *x = data;
    (void)r;
    (void)c;
    double d = floor(to_num(x->k, v, &x->err));
    if (!x->err && (d < 0 || d > 9e15))
        x->err = SH_ERR_NUM;
    if (x->err)
        return 1;
    if (x->lcm)
        x->r = d == 0 || x->r == 0 ? 0 : x->r / gcd2(x->r, d) * d;
    else
        x->r = gcd2(x->r, d);
    return 0;
}
static struct val whole(struct calc *k, struct val *a, int n, int lcm)
{
    struct whole x = { k, lcm, lcm, 0 };
    for (int i = 0; i < n && !x.err; i++)
        each(k, &a[i], whole_one, &x);
    return x.err ? v_err(x.err) : v_num(x.r);
}
F(f_gcd) { return whole(k, a, n, 0); }
F(f_lcm) { return whole(k, a, n, 1); }

F(f_sumproduct)
{
    int rows, cols, r, c;
    double s = 0;
    dims(k, &a[0], &rows, &cols);
    for (int i = 1; i < n; i++) {
        dims(k, &a[i], &r, &c);
        if (r != rows || c != cols)
            return v_err(SH_ERR_VALUE);
    }
    for (int i = 0; i < rows * cols; i++) {
        double p = 1;
        for (int j = 0; j < n; j++) {
            struct val v = item(k, &a[j], i / cols, i % cols);
            if (v.t == V_ERR)
                return v;
            p *= v.t == V_NUM ? v.n : 0;
        }
        s += p;
    }
    return v_num(s);
}

F(f_subtotal)
{
    static struct val (*const how[])(struct calc *, struct val *, int) = {
        f_average, f_count, f_counta, f_max, f_min, f_product, f_stdev, f_stdevp, f_sum, f_var, f_varp
    };
    int e = 0, f = (int)to_num(k, a[0], &e);
    int hidden = f > 100 ? 2 : 1;       /* 109: without any hidden row; 9: without those the filter hides */
    if (f > 100)
        f -= 100;
    if (e || f < 1 || f > 11)
        return v_err(e ? e : SH_ERR_VALUE);
    k->visible = hidden;
    struct val v = how[f - 1](k, a + 1, n - 1);
    k->visible = 0;
    return v;
}

/* ---- With conditions ------------------------------------------------------------------------------------ */

/* What `value` has where all conditions hold: pairs of range, condition. */
static struct val where(struct calc *k, struct val *value, struct val *c, int n, char what)
{
    struct crit crit[64];
    int rows, cols, r, w;
    double count = 0, s = 0, least = 0, most = 0;
    if (n / 2 > 64 || n % 2)
        return v_err(SH_ERR_VALUE);
    dims(k, &c[0], &rows, &cols);
    for (int i = 0; i < n; i += 2) {
        crit_read(k, c[i + 1], &crit[i / 2]);
        dims(k, &c[i], &r, &w);
        if (i && (r != rows || w != cols)) {
            /* A:A and B:B may end at different rows. */
            if (c[i].t != V_REF || c[0].t != V_REF || c[i].r->r1 - c[i].r->r0 != c[0].r->r1 - c[0].r->r0 ||
                c[i].r->c1 - c[i].r->c0 != c[0].r->c1 - c[0].r->c0)
                return v_err(SH_ERR_VALUE);
        }
        if (r > rows) rows = r;
        if (w > cols) cols = w;
    }
    /* SUMIF's sum range is as big as the other, whatever it says. */
    struct ref grown;
    struct val v = value ? *value : (struct val){ 0 };
    if (value && value->t == V_REF) {
        grown = *value->r;
        grown.r1 = grown.r0 + rows - 1 < SH_ROWS ? grown.r0 + rows - 1 : SH_ROWS - 1;
        grown.c1 = grown.c0 + cols - 1 < SH_COLS ? grown.c0 + cols - 1 : SH_COLS - 1;
        v.r = &grown;
    }
    for (int i = 0; i < rows; i++)
        for (int j = 0; j < cols; j++) {
            int ok = 1;
            for (int q = 0; q < n && ok; q += 2)
                ok = crit_ok(k, &crit[q / 2], item(k, &c[q], i, j));
            if (k->want)
                return v_err(SH_ERR_CIRC);
            if (!ok)
                continue;
            if (!value) {
                count++;
                continue;
            }
            struct val x = item(k, &v, i, j);
            if (x.t == V_ERR)
                return x;
            if (x.t != V_NUM)
                continue;
            if (!count || x.n < least) least = x.n;
            if (!count || x.n > most) most = x.n;
            s += x.n;
            count++;
        }
    switch (what) {
    case 'c': return v_num(count);
    case 's': return v_num(s);
    case 'a': return count ? v_num(s / count) : v_err(SH_ERR_DIV0);
    case '<': return v_num(least);
    }
    return v_num(most);
}
F(f_countif) { return where(k, NULL, a, n, 'c'); }
F(f_sumif) { return where(k, n > 2 ? &a[2] : &a[0], a, 2, 's'); }
F(f_averageif) { return where(k, n > 2 ? &a[2] : &a[0], a, 2, 'a'); }
F(f_sumifs) { return where(k, a, a + 1, n - 1, 's'); }
F(f_averageifs) { return where(k, a, a + 1, n - 1, 'a'); }
F(f_minifs) { return where(k, a, a + 1, n - 1, '<'); }
F(f_maxifs) { return where(k, a, a + 1, n - 1, '>'); }

/* ---- Information -------------------------------------------------------------------------------------------- */

F(f_isblank) { UNUSED; return v_bool(a[0].t == V_EMPTY); }
F(f_iserror) { UNUSED; return v_bool(a[0].t == V_ERR); }
F(f_iserr) { UNUSED; return v_bool(a[0].t == V_ERR && a[0].e != SH_ERR_NA); }
F(f_isna) { UNUSED; return v_bool(a[0].t == V_ERR && a[0].e == SH_ERR_NA); }
F(f_isnumber) { UNUSED; return v_bool(a[0].t == V_NUM); }
F(f_istext) { UNUSED; return v_bool(a[0].t == V_STR); }
F(f_isnontext) { UNUSED; return v_bool(a[0].t != V_STR); }
F(f_islogical) { UNUSED; return v_bool(a[0].t == V_BOOL); }
F(f_isref) { UNUSED; return v_bool(a[0].t == V_REF); }
F(f_iseven) { int e = 0; double x = to_num(k, a[0], &e); (void)n; return e ? v_err(e) : v_bool(fmod(trunc(x), 2) == 0); }
F(f_isodd) { int e = 0; double x = to_num(k, a[0], &e); (void)n; return e ? v_err(e) : v_bool(fmod(trunc(x), 2) != 0); }
F(f_isformula)
{
    (void)n;
    return a[0].t != V_REF ? v_err(SH_ERR_VALUE)
                           : v_bool(sh_is_formula(a[0].r->sheet ? a[0].r->sheet : k->sheet, a[0].r->r0, a[0].r->c0));
}
F(f_na) { UNUSED; return v_err(SH_ERR_NA); }
F(f_n) { UNUSED; return a[0].t == V_ERR ? a[0] : v_num(a[0].t == V_NUM || a[0].t == V_BOOL ? a[0].n : 0); }
F(f_type)
{
    (void)n;
    if (is_many(k, &a[0]))
        return v_num(64);
    struct val v = scalar(k, a[0]);
    return v_num(v.t == V_STR ? 2 : v.t == V_BOOL ? 4 : v.t == V_ERR ? 16 : 1);
}
F(f_errortype) { UNUSED; return a[0].t == V_ERR ? v_num(a[0].e) : v_err(SH_ERR_NA); }

/* ---- Money ---------------------------------------------------------------------------------------------------------- */

/* Rate, periods, payment, value now, value at the end, payments at the
   beginning (1) or end (0): each function finds one from the others. */
static double num_or(struct calc *k, struct val *a, int n, int i, double other, int *e)
{
    return i < n && a[i].t != V_MISSING ? to_num(k, a[i], e) : other;
}
static double pmt(double r, double np, double pv, double fv, double when)
{
    if (r == 0)
        return -(pv + fv) / np;
    double q = pow(1 + r, np);
    return -(pv * q + fv) * r / ((1 + r * when) * (q - 1));
}
static double fv_of(double r, double np, double p, double pv, double when)
{
    if (r == 0)
        return -(pv + p * np);
    double q = pow(1 + r, np);
    return -(pv * q + p * (1 + r * when) * (q - 1) / r);
}
static double interest(double r, double per, double np, double pv, double fv, double when)
{
    double p = pmt(r, np, pv, fv, when);
    if (per == 1)
        return when != 0 ? 0 : -pv * r;
    double left = fv_of(r, per - 1, p, pv, when);
    return when != 0 ? left * r / (1 + r) : left * r;     /* paid at the start: a year earlier */
}
F(f_pmt)
{
    int e = 0;
    double r = to_num(k, a[0], &e), np = to_num(k, a[1], &e), pv = to_num(k, a[2], &e), fv = num_or(k, a, n, 3, 0, &e), w = num_or(k, a, n, 4, 0, &e);
    return e || np == 0 ? v_err(e ? e : SH_ERR_NUM) : v_num(pmt(r, np, pv, fv, w != 0));
}
F(f_fv)
{
    int e = 0;
    double r = to_num(k, a[0], &e), np = to_num(k, a[1], &e), p = num_or(k, a, n, 2, 0, &e), pv = num_or(k, a, n, 3, 0, &e), w = num_or(k, a, n, 4, 0, &e);
    return e ? v_err(e) : v_num(fv_of(r, np, p, pv, w != 0));
}
F(f_pv)
{
    int e = 0;
    double r = to_num(k, a[0], &e), np = to_num(k, a[1], &e), p = num_or(k, a, n, 2, 0, &e), fv = num_or(k, a, n, 3, 0, &e), w = num_or(k, a, n, 4, 0, &e) != 0;
    if (e)
        return v_err(e);
    if (r == 0)
        return v_num(-(fv + p * np));
    double q = pow(1 + r, np);
    return v_num(-(fv + p * (1 + r * w) * (q - 1) / r) / q);
}
F(f_nper)
{
    int e = 0;
    double r = to_num(k, a[0], &e), p = to_num(k, a[1], &e), pv = to_num(k, a[2], &e), fv = num_or(k, a, n, 3, 0, &e), w = num_or(k, a, n, 4, 0, &e) != 0;
    if (e)
        return v_err(e);
    if (r == 0)
        return p == 0 ? v_err(SH_ERR_NUM) : v_num(-(pv + fv) / p);
    double q = p * (1 + r * w) / r, x = (q - fv) / (q + pv);
    return x <= 0 ? v_err(SH_ERR_NUM) : v_num(log(x) / log(1 + r));
}

/* Where f is 0: Newton's steps from guess, else halving what lies between
   two rates of different sign. */
struct root { double (*f)(const struct root *x, double r); double a, b, c, d, e; const double *v, *t; size_t n; };
static struct val find_rate(const struct root *x, double guess)
{
    double r = guess;
    for (int i = 0; i < 60; i++) {
        double y = x->f(x, r), h = fabs(r) * 1e-6 + 1e-8, d = (x->f(x, r + h) - x->f(x, r - h)) / (2 * h);
        if (!isfinite(y) || !isfinite(d) || d == 0)
            break;
        double next = r - y / d;
        if (fabs(next - r) < 1e-12 * (1 + fabs(r)))
            return v_num(next);
        r = next <= -1 ? (r - 1) / 2 : next;
    }
    double lo = -0.999999, ylo = x->f(x, lo);
    for (double hi = -0.95; hi < 1000; hi += hi < 2 ? 0.05 : hi) {
        double yhi = x->f(x, hi);
        if (isfinite(ylo) && isfinite(yhi) && (ylo < 0) != (yhi < 0)) {
            for (int i = 0; i < 200; i++) {
                double mid = (lo + hi) / 2, y = x->f(x, mid);
                if ((y < 0) == (ylo < 0)) lo = mid;
                else hi = mid;
            }
            return v_num((lo + hi) / 2);
        }
        lo = hi;
        ylo = yhi;
    }
    return v_err(SH_ERR_NUM);
}
static double rate_at(const struct root *x, double r)
{
    if (fabs(r) < 1e-11)
        return x->c + x->b * x->a + x->d;
    double q = pow(1 + r, x->a);
    return x->c * q + x->b * (1 + r * x->e) * (q - 1) / r + x->d;
}
F(f_rate)
{
    int e = 0;
    struct root x = { .f = rate_at };
    x.a = to_num(k, a[0], &e);
    x.b = to_num(k, a[1], &e);
    x.c = to_num(k, a[2], &e);
    x.d = num_or(k, a, n, 3, 0, &e);
    x.e = num_or(k, a, n, 4, 0, &e) != 0;
    double g = num_or(k, a, n, 5, 0.1, &e);
    return e ? v_err(e) : find_rate(&x, g);
}
static double npv_at(const struct root *x, double r)
{
    double s = 0, q = 1;
    for (size_t i = 0; i < x->n; i++) {
        s += x->t ? x->v[i] / pow(1 + r, (x->t[i] - x->t[0]) / 365) : x->v[i] / q;
        q *= 1 + r;
    }
    return s;
}
F(f_npv)
{
    int e = 0;
    double r = to_num(k, a[0], &e);
    struct sum s = sum(k, a + 1, n - 1, 0, 1);
    if (e || s.err)
        return v_err(e ? e : s.err);
    struct root x = { .v = s.list, .n = (size_t)s.n };
    return r == -1 ? v_err(SH_ERR_DIV0) : v_num(npv_at(&x, r) / (1 + r));
}
F(f_irr)
{
    int e = 0;
    double g = num_or(k, a, n, 1, 0.1, &e);
    struct sum s = sum(k, a, 1, 0, 1);
    if (e || s.err)
        return v_err(e ? e : s.err);
    struct root x = { .f = npv_at, .v = s.list, .n = (size_t)s.n };
    return !s.n || s.min >= 0 || s.max <= 0 ? v_err(SH_ERR_NUM) : find_rate(&x, g);
}
F(f_xnpv)
{
    int e = 0;
    (void)n;
    double r = to_num(k, a[0], &e);
    struct sum v = sum(k, a + 1, 1, 0, 1), t = sum(k, a + 2, 1, 0, 1);
    if (e || v.err || t.err)
        return v_err(e ? e : v.err ? v.err : t.err);
    struct root x = { .v = v.list, .t = t.list, .n = (size_t)v.n };
    return v.n != t.n || !v.n || r <= -1 ? v_err(SH_ERR_NUM) : v_num(npv_at(&x, r));
}
F(f_xirr)
{
    int e = 0;
    double g = num_or(k, a, n, 2, 0.1, &e);
    struct sum v = sum(k, a, 1, 0, 1), t = sum(k, a + 1, 1, 0, 1);
    if (e || v.err || t.err)
        return v_err(e ? e : v.err ? v.err : t.err);
    struct root x = { .f = npv_at, .v = v.list, .t = t.list, .n = (size_t)v.n };
    return v.n != t.n || !v.n || v.min >= 0 || v.max <= 0 ? v_err(SH_ERR_NUM) : find_rate(&x, g);
}
static struct val part(struct calc *k, struct val *a, int n, int principal)
{
    int e = 0;
    double r = to_num(k, a[0], &e), per = to_num(k, a[1], &e), np = to_num(k, a[2], &e), pv = to_num(k, a[3], &e),
           fv = num_or(k, a, n, 4, 0, &e), w = num_or(k, a, n, 5, 0, &e) != 0;
    if (e || per < 1 || per > np)
        return v_err(e ? e : SH_ERR_NUM);
    double i = interest(r, per, np, pv, fv, w);
    return v_num(principal ? pmt(r, np, pv, fv, w) - i : i);
}
F(f_ipmt) { return part(k, a, n, 0); }
F(f_ppmt) { return part(k, a, n, 1); }
static struct val parts(struct calc *k, struct val *a, int principal)
{
    int e = 0;
    double r = to_num(k, a[0], &e), np = to_num(k, a[1], &e), pv = to_num(k, a[2], &e), from = ceil(to_num(k, a[3], &e)),
           to = floor(to_num(k, a[4], &e)), w = to_num(k, a[5], &e) != 0, s = 0;
    if (e || r <= 0 || np <= 0 || pv <= 0 || from < 1 || to < from || to > np || np > 100000)
        return v_err(e ? e : SH_ERR_NUM);
    for (double p = from; p <= to; p++) {
        double i = interest(r, p, np, pv, 0, w);
        s += principal ? pmt(r, np, pv, 0, w) - i : i;
    }
    return v_num(s);
}
F(f_cumipmt) { (void)n; return parts(k, a, 0); }
F(f_cumprinc) { (void)n; return parts(k, a, 1); }
F(f_sln)
{
    int e = 0;
    double c = to_num(k, a[0], &e), s = to_num(k, a[1], &e), l = to_num(k, a[2], &e);
    (void)n;
    return e || l == 0 ? v_err(e ? e : SH_ERR_DIV0) : v_num((c - s) / l);
}
F(f_syd)
{
    int e = 0;
    double c = to_num(k, a[0], &e), s = to_num(k, a[1], &e), l = to_num(k, a[2], &e), p = to_num(k, a[3], &e);
    (void)n;
    return e || l <= 0 || p < 1 || p > l ? v_err(e ? e : SH_ERR_NUM) : v_num((c - s) * (l - p + 1) * 2 / (l * (l + 1)));
}
F(f_ddb)
{
    int e = 0;
    double c = to_num(k, a[0], &e), s = to_num(k, a[1], &e), l = to_num(k, a[2], &e), p = to_num(k, a[3], &e), f = num_or(k, a, n, 4, 2, &e);
    if (e || c < 0 || s < 0 || l <= 0 || p < 1 || p > l || p > 100000 || f <= 0)
        return v_err(e ? e : SH_ERR_NUM);
    double left = c, d = 0;
    for (double i = 1; i <= p; i++) {
        d = left * f / l;
        if (d > left - s)
            d = left > s ? left - s : 0;
        left -= d;
    }
    return v_num(d);
}
TWO(f_effect, 1, (y = floor(y), x <= 0 || y < 1 ? v_err(SH_ERR_NUM) : v_num(pow(1 + x / y, y) - 1)))
TWO(f_nominal, 1, (y = floor(y), x <= 0 || y < 1 ? v_err(SH_ERR_NUM) : v_num((pow(1 + x, 1 / y) - 1) * y)))

/* ---- The table ---------------------------------------------------------------------------------------------------------- */

const struct func sh_funcs[] = {
    { "IF", "s|aa", NULL, f_if, "condition, then, else", "One of two values, by a condition", 0 },
    { "IFS", "sa2+", NULL, f_ifs, "condition, value, ...", "The value after the first condition that is true", F_NEW },
    { "IFERROR", "aa", NULL, f_iferror, "value, other", "The value, or another if it is an error", 0 },
    { "IFNA", "aa", NULL, f_ifna, "value, other", "The value, or another if it is #N/A", F_NEW },
    { "SWITCH", "saa2+", NULL, f_switch, "value, case, result, ..., other", "The result after the case that equals the value", F_NEW },
    { "CHOOSE", "sa+", NULL, f_choose, "number, value1, value2, ...", "The value with that number", 0 },
    { "AND", "a+", f_and, NULL, "condition, ...", "TRUE if all are true", 0 },
    { "OR", "a+", f_or, NULL, "condition, ...", "TRUE if at least one is true", 0 },
    { "XOR", "a+", f_xor, NULL, "condition, ...", "TRUE if an odd number of them is true", F_NEW },
    { "NOT", "s", f_not, NULL, "condition", "TRUE for FALSE, and back", 0 },
    { "TRUE", "", f_true, NULL, "", "TRUE", 0 },
    { "FALSE", "", f_false, NULL, "", "FALSE", 0 },

    { "SUM", "a+", f_sum, NULL, "number, ...", "The sum", 0 },
    { "SUMIF", "as|a", f_sumif, NULL, "range, condition, sum range", "The sum of the cells whose neighbours meet a condition", 0 },
    { "SUMIFS", "aas2+", f_sumifs, NULL, "sum range, range, condition, ...", "The sum of the cells that meet all conditions", 0 },
    { "SUMPRODUCT", "a+", f_sumproduct, NULL, "array, ...", "The products of what stands at the same places, added", 0 },
    { "SUMSQ", "a+", f_sumsq, NULL, "number, ...", "The sum of the squares", 0 },
    { "SUBTOTAL", "sa+", f_subtotal, NULL, "function, range, ...", "1 AVERAGE, 2 COUNT, 3 COUNTA, 4 MAX, 5 MIN, 6 PRODUCT, 7 STDEV, 8 STDEVP, 9 SUM, 10 VAR, 11 VARP", F_VOLATILE },
    { "PRODUCT", "a+", f_product, NULL, "number, ...", "The product", 0 },
    { "ABS", "s", f_abs, NULL, "number", "Without its sign", 0 },
    { "SIGN", "s", f_sign, NULL, "number", "1, 0 or -1", 0 },
    { "INT", "s", f_int, NULL, "number", "The whole number below", 0 },
    { "TRUNC", "s|s", f_rounddown, NULL, "number, places", "Cut off after some places", 0 },
    { "ROUND", "ss", f_round, NULL, "number, places", "Rounded", 0 },
    { "ROUNDDOWN", "ss", f_rounddown, NULL, "number, places", "Rounded towards 0", 0 },
    { "ROUNDUP", "ss", f_roundup, NULL, "number, places", "Rounded away from 0", 0 },
    { "MROUND", "ss", f_mround, NULL, "number, multiple", "The nearest multiple", 0 },
    { "CEILING", "s|s", f_ceiling, NULL, "number, multiple", "The next multiple above", 0 },
    { "FLOOR", "s|s", f_floor, NULL, "number, multiple", "The next multiple below", 0 },
    { "CEILING.MATH", "s|ss", f_ceilingm, NULL, "number, multiple, away", "The next multiple above", F_NEW },
    { "FLOOR.MATH", "s|ss", f_floorm, NULL, "number, multiple, away", "The next multiple below", F_NEW },
    { "EVEN", "s", f_even, NULL, "number", "The next even number, away from 0", 0 },
    { "ODD", "s", f_odd, NULL, "number", "The next odd number, away from 0", 0 },
    { "MOD", "ss", f_mod, NULL, "number, divisor", "What is left of a division", 0 },
    { "QUOTIENT", "ss", f_quotient, NULL, "number, divisor", "The whole part of a division", 0 },
    { "GCD", "a+", f_gcd, NULL, "number, ...", "The greatest common divisor", 0 },
    { "LCM", "a+", f_lcm, NULL, "number, ...", "The least common multiple", 0 },
    { "POWER", "ss", f_power, NULL, "number, exponent", "A power", 0 },
    { "SQRT", "s", f_sqrt, NULL, "number", "The square root", 0 },
    { "EXP", "s", f_exp, NULL, "number", "A power of e", 0 },
    { "LN", "s", f_ln, NULL, "number", "The natural logarithm", 0 },
    { "LOG", "s|s", f_log, NULL, "number, base", "The logarithm, to base 10 if none is given", 0 },
    { "LOG10", "s", f_log10, NULL, "number", "The logarithm to base 10", 0 },
    { "FACT", "s", f_fact, NULL, "number", "The factorial", 0 },
    { "COMBIN", "ss", f_combin, NULL, "number, chosen", "In how many ways some can be chosen", 0 },
    { "PERMUT", "ss", f_permut, NULL, "number, chosen", "The same, their order counting", 0 },
    { "PI", "", f_pi, NULL, "", "3.14159...", 0 },
    { "SIN", "s", f_sin, NULL, "radians", "The sine", 0 },
    { "COS", "s", f_cos, NULL, "radians", "The cosine", 0 },
    { "TAN", "s", f_tan, NULL, "radians", "The tangent", 0 },
    { "ASIN", "s", f_asin, NULL, "number", "The arc sine", 0 },
    { "ACOS", "s", f_acos, NULL, "number", "The arc cosine", 0 },
    { "ATAN", "s", f_atan, NULL, "number", "The arc tangent", 0 },
    { "ATAN2", "ss", f_atan2, NULL, "x, y", "The angle of a point", 0 },
    { "SINH", "s", f_sinh, NULL, "number", "The hyperbolic sine", 0 },
    { "COSH", "s", f_cosh, NULL, "number", "The hyperbolic cosine", 0 },
    { "TANH", "s", f_tanh, NULL, "number", "The hyperbolic tangent", 0 },
    { "ASINH", "s", f_asinh, NULL, "number", "The inverse hyperbolic sine", 0 },
    { "ACOSH", "s", f_acosh, NULL, "number", "The inverse hyperbolic cosine", 0 },
    { "ATANH", "s", f_atanh, NULL, "number", "The inverse hyperbolic tangent", 0 },
    { "DEGREES", "s", f_degrees, NULL, "radians", "Radians as degrees", 0 },
    { "RADIANS", "s", f_radians, NULL, "degrees", "Degrees as radians", 0 },
    { "RAND", "", f_rand, NULL, "", "A random number from 0 to 1", F_VOLATILE },
    { "RANDBETWEEN", "ss", f_randbetween, NULL, "least, most", "A random whole number", F_VOLATILE },

    { "AVERAGE", "a+", f_average, NULL, "number, ...", "The mean", 0 },
    { "AVERAGEA", "a+", f_averagea, NULL, "value, ...", "The mean, text counting as 0", 0 },
    { "AVERAGEIF", "as|a", f_averageif, NULL, "range, condition, mean range", "The mean of the cells whose neighbours meet a condition", 0 },
    { "AVERAGEIFS", "aas2+", f_averageifs, NULL, "mean range, range, condition, ...", "The mean of the cells that meet all conditions", 0 },
    { "COUNT", "a+", f_count, NULL, "value, ...", "How many numbers", 0 },
    { "COUNTA", "a+", f_counta, NULL, "value, ...", "How many cells that are not empty", 0 },
    { "COUNTBLANK", "a", f_countblank, NULL, "range", "How many empty cells", 0 },
    { "COUNTIF", "as", f_countif, NULL, "range, condition", "How many cells meet a condition", 0 },
    { "COUNTIFS", "as2+", f_countif, NULL, "range, condition, ...", "How many meet all conditions", 0 },
    { "MAX", "a+", f_max, NULL, "number, ...", "The largest", 0 },
    { "MAXA", "a+", f_maxa, NULL, "value, ...", "The largest, text counting as 0", 0 },
    { "MAXIFS", "aas2+", f_maxifs, NULL, "range, range, condition, ...", "The largest that meets all conditions", F_NEW },
    { "MIN", "a+", f_min, NULL, "number, ...", "The smallest", 0 },
    { "MINA", "a+", f_mina, NULL, "value, ...", "The smallest, text counting as 0", 0 },
    { "MINIFS", "aas2+", f_minifs, NULL, "range, range, condition, ...", "The smallest that meets all conditions", F_NEW },
    { "MEDIAN", "a+", f_median, NULL, "number, ...", "The one in the middle", 0 },
    { "MODE", "a+", f_mode, NULL, "number, ...", "The most frequent", 0 },
    { "MODE.SNGL", "a+", f_mode, NULL, "number, ...", "The most frequent", F_NEW },
    { "LARGE", "as", f_large, NULL, "range, k", "The k-th largest", 0 },
    { "SMALL", "as", f_small, NULL, "range, k", "The k-th smallest", 0 },
    { "RANK", "sa|s", f_rank, NULL, "number, range, rising", "Its place among the others", 0 },
    { "RANK.EQ", "sa|s", f_rank, NULL, "number, range, rising", "Its place among the others", F_NEW },
    { "RANK.AVG", "sa|s", f_rankavg, NULL, "number, range, rising", "Its place, the mean one of equal numbers", F_NEW },
    { "PERCENTILE", "as", f_percentile, NULL, "range, part", "The value below which a part (0 to 1) lies", 0 },
    { "PERCENTILE.INC", "as", f_percentile, NULL, "range, part", "The value below which a part (0 to 1) lies", F_NEW },
    { "PERCENTILE.EXC", "as", f_percentilex, NULL, "range, part", "The same, 0 and 1 left out", F_NEW },
    { "QUARTILE", "as", f_quartile, NULL, "range, quarter", "The value below which 0 to 4 quarters lie", 0 },
    { "QUARTILE.INC", "as", f_quartile, NULL, "range, quarter", "The value below which 0 to 4 quarters lie", F_NEW },
    { "QUARTILE.EXC", "as", f_quartilex, NULL, "range, quarter", "The same, 0 and 4 left out", F_NEW },
    { "STDEV", "a+", f_stdev, NULL, "number, ...", "The standard deviation, of a sample", 0 },
    { "STDEV.S", "a+", f_stdev, NULL, "number, ...", "The standard deviation, of a sample", F_NEW },
    { "STDEVP", "a+", f_stdevp, NULL, "number, ...", "The standard deviation, of all", 0 },
    { "STDEV.P", "a+", f_stdevp, NULL, "number, ...", "The standard deviation, of all", F_NEW },
    { "VAR", "a+", f_var, NULL, "number, ...", "The variance, of a sample", 0 },
    { "VAR.S", "a+", f_var, NULL, "number, ...", "The variance, of a sample", F_NEW },
    { "VARP", "a+", f_varp, NULL, "number, ...", "The variance, of all", 0 },
    { "VAR.P", "a+", f_varp, NULL, "number, ...", "The variance, of all", F_NEW },
    { "AVEDEV", "a+", f_avedev, NULL, "number, ...", "The mean distance from the mean", 0 },
    { "DEVSQ", "a+", f_devsq, NULL, "number, ...", "The squares of the distances from the mean, added", 0 },
    { "GEOMEAN", "a+", f_geomean, NULL, "number, ...", "The geometric mean", 0 },
    { "HARMEAN", "a+", f_harmean, NULL, "number, ...", "The harmonic mean", 0 },
    { "CORREL", "aa", f_correl, NULL, "range, range", "The correlation", 0 },
    { "PEARSON", "aa", f_correl, NULL, "range, range", "The correlation", 0 },
    { "RSQ", "aa", f_rsq, NULL, "ys, xs", "The correlation's square", 0 },
    { "COVAR", "aa", f_covarp, NULL, "range, range", "The covariance, of all", 0 },
    { "COVARIANCE.P", "aa", f_covarp, NULL, "range, range", "The covariance, of all", F_NEW },
    { "COVARIANCE.S", "aa", f_covars, NULL, "range, range", "The covariance, of a sample", F_NEW },
    { "SLOPE", "aa", f_slope, NULL, "ys, xs", "How steep the line through the points is", 0 },
    { "INTERCEPT", "aa", f_intercept, NULL, "ys, xs", "Where that line meets the y axis", 0 },
    { "FORECAST", "saa", f_forecast, NULL, "x, ys, xs", "Where that line is at x", 0 },
    { "FORECAST.LINEAR", "saa", f_forecast, NULL, "x, ys, xs", "Where that line is at x", F_NEW },
    { "NORMDIST", "ssss", f_normdist, NULL, "x, mean, deviation, cumulative", "The normal distribution", 0 },
    { "NORM.DIST", "ssss", f_normdist, NULL, "x, mean, deviation, cumulative", "The normal distribution", F_NEW },
    { "NORMINV", "sss", f_norminv, NULL, "probability, mean, deviation", "Its inverse", 0 },
    { "NORM.INV", "sss", f_norminv, NULL, "probability, mean, deviation", "Its inverse", F_NEW },
    { "NORMSDIST", "s", f_normsdist, NULL, "z", "The standard normal distribution", 0 },
    { "NORM.S.DIST", "s|s", f_normsdist, NULL, "z, cumulative", "The standard normal distribution", F_NEW },
    { "NORMSINV", "s", f_normsinv, NULL, "probability", "Its inverse", 0 },
    { "NORM.S.INV", "s", f_normsinv, NULL, "probability", "Its inverse", F_NEW },

    { "ISBLANK", "s", f_isblank, NULL, "value", "Is the cell empty?", 0 },
    { "ISERROR", "s", f_iserror, NULL, "value", "Is it an error?", 0 },
    { "ISERR", "s", f_iserr, NULL, "value", "Is it an error other than #N/A?", 0 },
    { "ISNA", "s", f_isna, NULL, "value", "Is it #N/A?", 0 },
    { "ISNUMBER", "s", f_isnumber, NULL, "value", "Is it a number?", 0 },
    { "ISTEXT", "s", f_istext, NULL, "value", "Is it text?", 0 },
    { "ISNONTEXT", "s", f_isnontext, NULL, "value", "Is it anything but text?", 0 },
    { "ISLOGICAL", "s", f_islogical, NULL, "value", "Is it TRUE or FALSE?", 0 },
    { "ISREF", "a", f_isref, NULL, "value", "Is it a cell or range?", 0 },
    { "ISFORMULA", "a", f_isformula, NULL, "cell", "Has the cell a formula?", F_NEW },
    { "ISEVEN", "s", f_iseven, NULL, "number", "Is it even?", 0 },
    { "ISODD", "s", f_isodd, NULL, "number", "Is it odd?", 0 },
    { "N", "s", f_n, NULL, "value", "The value as a number", 0 },
    { "NA", "", f_na, NULL, "", "The error #N/A", 0 },
    { "TYPE", "a", f_type, NULL, "value", "1 number, 2 text, 4 TRUE or FALSE, 16 error, 64 array", 0 },
    { "ERROR.TYPE", "s", f_errortype, NULL, "error", "The error's number", 0 },

    { "PMT", "sss|ss", f_pmt, NULL, "rate, periods, value now, value at the end, at the beginning", "The payment of a loan each period", 0 },
    { "IPMT", "ssss|ss", f_ipmt, NULL, "rate, period, periods, value now, value at the end, at the beginning", "The interest in one payment", 0 },
    { "PPMT", "ssss|ss", f_ppmt, NULL, "rate, period, periods, value now, value at the end, at the beginning", "The repayment in one payment", 0 },
    { "CUMIPMT", "ssssss", f_cumipmt, NULL, "rate, periods, value now, first, last, at the beginning", "The interest of several payments", 0 },
    { "CUMPRINC", "ssssss", f_cumprinc, NULL, "rate, periods, value now, first, last, at the beginning", "The repayments of several payments", 0 },
    { "PV", "ss|sss", f_pv, NULL, "rate, periods, payment, value at the end, at the beginning", "What payments are worth now", 0 },
    { "FV", "ss|sss", f_fv, NULL, "rate, periods, payment, value now, at the beginning", "What payments will be worth", 0 },
    { "NPER", "sss|ss", f_nper, NULL, "rate, payment, value now, value at the end, at the beginning", "How many payments it takes", 0 },
    { "RATE", "sss|sss", f_rate, NULL, "periods, payment, value now, value at the end, at the beginning, guess", "The interest rate of a loan", 0 },
    { "NPV", "sa+", f_npv, NULL, "rate, value, ...", "What future sums are worth now", 0 },
    { "IRR", "a|s", f_irr, NULL, "values, guess", "The rate at which they are worth 0", 0 },
    { "XNPV", "saa", f_xnpv, NULL, "rate, values, dates", "NPV with dates", 0 },
    { "XIRR", "aa|s", f_xirr, NULL, "values, dates, guess", "IRR with dates", 0 },
    { "SLN", "sss", f_sln, NULL, "cost, rest, life", "Depreciation, the same each period", 0 },
    { "SYD", "ssss", f_syd, NULL, "cost, rest, life, period", "Depreciation by the years' digits", 0 },
    { "DDB", "ssss|s", f_ddb, NULL, "cost, rest, life, period, factor", "Depreciation, declining", 0 },
    { "EFFECT", "ss", f_effect, NULL, "rate, periods", "The effective yearly rate", 0 },
    { "NOMINAL", "ss", f_nominal, NULL, "rate, periods", "The nominal yearly rate", 0 },
    { NULL, NULL, NULL, NULL, NULL, NULL, 0 }
};
