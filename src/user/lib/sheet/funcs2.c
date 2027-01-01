/*
 * funcs2.c - functions: text, dates and times, looking up.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "sheet_in.h"

#define F(name) static struct val name(struct calc *k, struct val *a, int n)
#define UNUSED (void)k; (void)a; (void)n

static int given(struct val *a, int n, int i) { return i < n && a[i].t != V_MISSING; }
static double num_or(struct calc *k, struct val *a, int n, int i, double other, int *e)
{
    return given(a, n, i) ? to_num(k, a[i], e) : other;
}

/* ---- Text ------------------------------------------------------------------------------ */

/* Characters, not bytes. */
static size_t length(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        n += ((unsigned char)*s & 0xC0) != 0x80;
    return n;
}
static const char *at_char(const char *s, double i)
{
    uint32_t c;
    for (; i >= 1 && *s; i--)
        s += utf8_get(s, &c);
    return s;
}

F(f_len) { int e = 0; const char *s = to_str(k, a[0], &e); (void)n; return e ? v_err(e) : v_num((double)length(s)); }
F(f_left)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e);
    double c = num_or(k, a, n, 1, 1, &e);
    return e || c < 0 ? v_err(e ? e : SH_ERR_VALUE) : v_str(k, s, (size_t)(at_char(s, c) - s));
}
F(f_right)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e);
    double c = num_or(k, a, n, 1, 1, &e), all = (double)length(s);
    return e || c < 0 ? v_err(e ? e : SH_ERR_VALUE) : v_text(at_char(s, c >= all ? 0 : all - floor(c)));
}
F(f_mid)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e);
    double from = to_num(k, a[1], &e), c = to_num(k, a[2], &e);
    (void)n;
    if (e || from < 1 || c < 0)
        return v_err(e ? e : SH_ERR_VALUE);
    s = at_char(s, floor(from) - 1);
    return v_str(k, s, (size_t)(at_char(s, c) - s));
}

static struct val cased(struct calc *k, struct val v, int how)
{
    int e = 0, inside = 0;
    const char *s = to_str(k, v, &e);
    char *o = pool_get(k->pool, strlen(s) * 2 + 5), *p = o;
    for (uint32_t c; *s;) {
        s += utf8_get(s, &c);
        int letter = upper(c) != fold(c) || c == 0xDF;
        p += utf8_put(p, how == 'U' || (how == 'P' && !inside) ? upper(c) : fold(c));
        inside = letter;
    }
    return e ? v_err(e) : v_text(o);
}
F(f_upper) { (void)n; return cased(k, a[0], 'U'); }
F(f_lower) { (void)n; return cased(k, a[0], 'L'); }
F(f_proper) { (void)n; return cased(k, a[0], 'P'); }

F(f_trim)
{
    int e = 0, space = 0;
    const char *s = to_str(k, a[0], &e);
    char *o = pool_get(k->pool, strlen(s) + 1), *p = o;
    (void)n;
    for (; *s; s++) {
        if (*s == ' ') {
            space = p > o;
            continue;
        }
        if (space)
            *p++ = ' ';
        space = 0;
        *p++ = *s;
    }
    return e ? v_err(e) : v_text(o);
}
F(f_clean)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e);
    char *o = pool_get(k->pool, strlen(s) + 1), *p = o;
    (void)n;
    for (; *s; s++)
        if ((unsigned char)*s >= 32)
            *p++ = *s;
    return e ? v_err(e) : v_text(o);
}

struct joined { struct calc *k; struct out o; const char *between; int skip, any, err; };
static int join_one(void *data, struct val v, int r, int c)
{
    struct joined *x = data;
    (void)r;
    (void)c;
    const char *s = to_str(x->k, v, &x->err);
    if (x->skip && !*s)
        return 0;
    if (x->any)
        out_str(&x->o, x->between);
    x->any = 1;
    out_str(&x->o, s);
    return x->err != 0 || x->o.n > 1000000;
}
static struct val joined(struct joined *x)
{
    struct val v = x->err ? v_err(x->err) : x->o.n > 1000000 ? v_err(SH_ERR_VALUE) : v_str(x->k, x->o.p ? x->o.p : "", x->o.n);
    free(x->o.p);
    return v;
}
F(f_concat)
{
    struct joined x = { .k = k, .between = "" };
    for (int i = 0; i < n && !x.err; i++)
        each(k, &a[i], join_one, &x);
    return joined(&x);
}
F(f_textjoin)
{
    struct joined x = { .k = k };
    x.between = to_str(k, a[0], &x.err);
    x.skip = to_bool(k, a[1], &x.err);
    for (int i = 2; i < n && !x.err; i++) {
        if (x.skip || (a[i].t != V_REF && a[i].t != V_ARR)) {
            each(k, &a[i], join_one, &x);
            continue;
        }
        int r, c;                       /* empty cells count too */
        dims(k, &a[i], &r, &c);
        for (int j = 0; j < r * c && !x.err; j++)
            join_one(&x, item(k, &a[i], j / c, j % c), 0, 0);
    }
    return joined(&x);
}

F(f_exact) { int e = 0; const char *s = to_str(k, a[0], &e), *t = to_str(k, a[1], &e); (void)n; return e ? v_err(e) : v_bool(!strcmp(s, t)); }
F(f_rept)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e);
    double c = floor(to_num(k, a[1], &e));
    size_t l = strlen(s);
    (void)n;
    if (e || c < 0 || c * (double)l > 1000000)
        return v_err(e ? e : SH_ERR_VALUE);
    char *o = pool_get(k->pool, (size_t)c * l + 1);
    for (size_t i = 0; i < (size_t)c; i++)
        memcpy(o + i * l, s, l);
    return v_text(o);
}

/* The place of a in b from a character on: FIND by the letter, SEARCH
   whatever their size and with * and ?. */
static struct val find(struct calc *k, struct val *a, int n, int loose)
{
    int e = 0;
    const char *what = to_str(k, a[0], &e), *s = to_str(k, a[1], &e);
    double from = floor(num_or(k, a, n, 2, 1, &e));
    if (e || from < 1 || from > (double)length(s) + 1)
        return v_err(e ? e : SH_ERR_VALUE);
    const char *p = at_char(s, from - 1);
    if (!loose) {
        p = strstr(p, what);
        return p ? v_num((double)length(v_str(k, s, (size_t)(p - s)).s) + 1) : v_err(SH_ERR_VALUE);
    }
    size_t l = strlen(what);
    char *pattern = pool_get(k->pool, l + 2);
    memcpy(pattern, what, l);
    pattern[l] = '*';
    for (double i = from;; i++) {
        uint32_t c;
        if (wild(pattern, p))
            return v_num(i);
        if (!*p)
            return v_err(SH_ERR_VALUE);
        p += utf8_get(p, &c);
    }
}
F(f_find) { return find(k, a, n, 0); }
F(f_search) { return find(k, a, n, 1); }

F(f_replace)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e), *with = to_str(k, a[3], &e);
    double from = to_num(k, a[1], &e), c = to_num(k, a[2], &e);
    (void)n;
    if (e || from < 1 || c < 0)
        return v_err(e ? e : SH_ERR_VALUE);
    const char *p = at_char(s, floor(from) - 1), *q = at_char(p, c);
    struct joined x = { .k = k };
    out_bytes(&x.o, s, (size_t)(p - s));
    out_str(&x.o, with);
    out_str(&x.o, q);
    return joined(&x);
}
F(f_substitute)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e), *old = to_str(k, a[1], &e), *with = to_str(k, a[2], &e), *p;
    double which = floor(num_or(k, a, n, 3, 0, &e));
    if (e || (given(a, n, 3) && which < 1))
        return v_err(e ? e : SH_ERR_VALUE);
    if (!*old)
        return v_text(s);
    struct joined x = { .k = k };
    for (double i = 1; (p = strstr(s, old)) && x.o.n < 1000000; i++) {
        out_bytes(&x.o, s, (size_t)(p - s));
        out_str(&x.o, which == 0 || i == which ? with : old);
        s = p + strlen(old);
    }
    out_str(&x.o, s);
    return joined(&x);
}

F(f_char)
{
    int e = 0;
    double c = floor(to_num(k, a[0], &e));
    char s[5] = "";
    (void)n;
    if (e || c < 1 || c > 255)
        return v_err(e ? e : SH_ERR_VALUE);
    return v_str(k, s, utf8_put(s, (uint32_t)c));
}
F(f_unichar)
{
    int e = 0;
    double c = floor(to_num(k, a[0], &e));
    char s[5] = "";
    (void)n;
    if (e || c < 1 || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000))
        return v_err(e ? e : SH_ERR_VALUE);
    return v_str(k, s, utf8_put(s, (uint32_t)c));
}
F(f_code)
{
    int e = 0;
    uint32_t c = 0;
    const char *s = to_str(k, a[0], &e);
    (void)n;
    return e || !utf8_get(s, &c) ? v_err(e ? e : SH_ERR_VALUE) : v_num(c);
}
F(f_t) { UNUSED; return a[0].t == V_STR || a[0].t == V_ERR ? a[0] : v_text(""); }

/* A format code written in the book's language: "0,00" in a book with a
   decimal comma. */
static const char *neutral(struct calc *k, const char *f)
{
    const struct lang *l = k->b->lang;
    if (l->decimal == '.')
        return f;
    char *o = pool_str(k->pool, f, strlen(f));
    for (char *p = o; *p; p++) {
        if (*p == '"') {
            p = strchr(p + 1, '"');
            if (!p)
                break;
        } else if (*p == ',') {
            *p = '.';
        } else if (*p == '.' && strpbrk(f, "0#") && !strpbrk(f, "ymdhsYMDHS")) {
            *p = ',';
        }
    }
    return o;
}
F(f_text)
{
    int e = 0;
    char o[SH_SHOWN * 2];
    const char *f = to_str(k, a[1], &e);
    ShValue v = { SH_NUMBER, 0, 0, NULL };
    double d;
    char g[96];
    (void)n;
    if (e || a[0].t == V_ERR)
        return v_err(e ? e : a[0].e);
    if (a[0].t == V_STR && !parse_number(k->b->lang, k->b->epoch, a[0].s, &d, g)) {
        v.type = SH_TEXT;
        v.text = a[0].s;
    } else if (a[0].t == V_BOOL) {
        return v_text(a[0].n ? "TRUE" : "FALSE");
    } else {
        v.number = to_num(k, a[0], &e);
    }
    if (!*f)
        return v_text("");
    size_t l = format_value(k->b, &v, neutral(k, f), o, sizeof o, NULL);
    return v_str(k, o, l < sizeof o ? l : sizeof o - 1);
}
F(f_value)
{
    int e = 0;
    double v = to_num(k, a[0], &e);
    (void)n;
    return e ? v_err(e) : v_num(v);
}
F(f_numbervalue)
{
    int e = 0, dot = 0, percent = 0;
    const char *s = to_str(k, a[0], &e);
    const char *dec = given(a, n, 1) ? to_str(k, a[1], &e) : ".", *group = given(a, n, 2) ? to_str(k, a[2], &e) : ",";
    char t[100], *end;
    size_t m = 0;
    for (; *s && m < sizeof t - 1; s++) {
        if (*s == ' ' || *s == *group)
            continue;
        if (*s == *dec && !dot) {
            t[m++] = '.';
            dot = 1;
        } else if (*s == '%') {
            percent++;
        } else {
            t[m++] = *s;
        }
    }
    t[m] = '\0';
    double v = m ? strtod(t, &end) : 0;
    if (e || (m && *end) || strpbrk(t, "xXnNiI"))
        return v_err(e ? e : SH_ERR_VALUE);
    while (percent--)
        v /= 100;
    return v_num(v);
}
F(f_fixed)
{
    int e = 0;
    double v = to_num(k, a[0], &e), p = floor(num_or(k, a, n, 1, 2, &e));
    int plain = given(a, n, 2) && to_bool(k, a[2], &e);
    char f[80], o[SH_SHOWN];
    if (e || p > 30)
        return v_err(e ? e : SH_ERR_VALUE);
    if (p < 0) {
        double u = pow(10, -p);
        v = floor(fabs(v) / u + 0.5) * u * (v < 0 ? -1 : 1);
        p = 0;
    }
    size_t m = (size_t)snprintf(f, sizeof f, plain ? "0" : "#,##0");
    if (p > 0) {
        f[m++] = '.';
        while (p-- > 0)
            f[m++] = '0';
        f[m] = '\0';
    }
    m = sh_format(k->b, v, f, o, sizeof o, NULL);
    return v_str(k, o, m < sizeof o ? m : sizeof o - 1);
}

/* ---- Dates ------------------------------------------------------------------------------------ */

static struct val dated(struct calc *k, double days)
{
    double v = days - k->b->epoch;
    return v < 0 || v > 2958465 ? v_err(SH_ERR_NUM) : v_num(v);
}
static double day_of(struct calc *k, struct val v, int *e)
{
    double d = to_num(k, v, e);
    if (!*e && (d < 0 || d > 2958466))
        *e = SH_ERR_NUM;
    return *e ? 0 : d + k->b->epoch;
}

F(f_date)
{
    int e = 0;
    double y = floor(to_num(k, a[0], &e)), m = floor(to_num(k, a[1], &e)), d = floor(to_num(k, a[2], &e));
    (void)n;
    if (y >= 0 && y < 1900)
        y += 1900;
    if (e || y < 0 || y > 9999 || fabs(m) > 100000 || fabs(d) > 3000000)
        return v_err(e ? e : SH_ERR_NUM);
    return dated(k, (double)days_of((int)y, (int)m, (int)d));
}
F(f_time)
{
    int e = 0;
    double s = trunc(to_num(k, a[0], &e)) * 3600 + trunc(to_num(k, a[1], &e)) * 60 + trunc(to_num(k, a[2], &e));
    (void)n;
    return e || s < 0 ? v_err(e ? e : SH_ERR_NUM) : v_num(fmod(s, 86400) / 86400);
}

static struct val date_part(struct calc *k, struct val v, int which)
{
    int e = 0, t[6];
    double d = day_of(k, v, &e);
    if (e)
        return v_err(e);
    sh_date_parts(d, &t[0], &t[1], &t[2], &t[3], &t[4], &t[5]);
    return v_num(t[which]);
}
F(f_year) { (void)n; return date_part(k, a[0], 0); }
F(f_month) { (void)n; return date_part(k, a[0], 1); }
F(f_day) { (void)n; return date_part(k, a[0], 2); }
F(f_hour) { (void)n; return date_part(k, a[0], 3); }
F(f_minute) { (void)n; return date_part(k, a[0], 4); }
F(f_second) { (void)n; return date_part(k, a[0], 5); }

static double now(void)
{
    struct timespec t;
    struct tm tm;
    clock_gettime(CLOCK_REALTIME, &t);
    localtime_r(&t.tv_sec, &tm);
    return (double)days_of(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday) + (tm.tm_hour * 3600 + tm.tm_min * 60 + tm.tm_sec) / 86400.0;
}
F(f_now) { UNUSED; return dated(k, now()); }
F(f_today) { UNUSED; return dated(k, floor(now())); }

/* 1 Monday ... 7 Sunday */
static int weekday(long d) { long w = (d + 5) % 7; return (int)(w < 0 ? w + 7 : w) + 1; }

F(f_weekday)
{
    int e = 0;
    int w = weekday((long)floor(day_of(k, a[0], &e))), t = (int)num_or(k, a, n, 1, 1, &e);
    if (e)
        return v_err(e);
    if (t == 1) return v_num(w % 7 + 1);
    if (t == 2) return v_num(w);
    if (t == 3) return v_num(w - 1);
    if (t >= 11 && t <= 17) return v_num((w - (t - 10) + 7) % 7 + 1);
    return v_err(SH_ERR_NUM);
}
static int iso_week(long d)
{
    int y, m, dd;
    long thursday = d - weekday(d) + 4;
    day_parts(thursday, &y, &m, &dd);
    return (int)((thursday - days_of(y, 1, 1)) / 7) + 1;
}
F(f_isoweeknum) { int e = 0; double d = day_of(k, a[0], &e); (void)n; return e ? v_err(e) : v_num(iso_week((long)floor(d))); }
F(f_weeknum)
{
    int e = 0, y, m, dd;
    long d = (long)floor(day_of(k, a[0], &e));
    int t = (int)num_or(k, a, n, 1, 1, &e);
    if (e)
        return v_err(e);
    if (t == 21)
        return v_num(iso_week(d));
    int first = t == 1 || t == 17 ? 7 : t == 2 || t == 11 ? 1 : t >= 12 && t <= 16 ? t - 10 : 0;    /* the day weeks begin with */
    if (!first)
        return v_err(SH_ERR_NUM);
    day_parts(d, &y, &m, &dd);
    long jan = days_of(y, 1, 1);
    int off = (weekday(jan) - first + 7) % 7;
    return v_num((double)((d - jan + off) / 7) + 1);
}

static long add_months(long d, double months, int end)
{
    int y, m, dd;
    day_parts(d, &y, &m, &dd);
    long first = days_of(y, m + (int)months, 1), last = days_of(y, m + (int)months + 1, 1) - 1;
    return end || first + dd - 1 > last ? last : first + dd - 1;
}
F(f_edate)
{
    int e = 0;
    double d = floor(day_of(k, a[0], &e)), m = trunc(to_num(k, a[1], &e));
    (void)n;
    return e || fabs(m) > 120000 ? v_err(e ? e : SH_ERR_NUM) : dated(k, (double)add_months((long)d, m, 0));
}
F(f_eomonth)
{
    int e = 0;
    double d = floor(day_of(k, a[0], &e)), m = trunc(to_num(k, a[1], &e));
    (void)n;
    return e || fabs(m) > 120000 ? v_err(e ? e : SH_ERR_NUM) : dated(k, (double)add_months((long)d, m, 1));
}
F(f_days) { int e = 0; double x = floor(day_of(k, a[0], &e)), y = floor(day_of(k, a[1], &e)); (void)n; return e ? v_err(e) : v_num(x - y); }

static double days360(long x, long y, int european)
{
    int y0, m0, d0, y1, m1, d1;
    day_parts(x, &y0, &m0, &d0);
    day_parts(y, &y1, &m1, &d1);
    if (european) {
        if (d0 == 31) d0 = 30;
        if (d1 == 31) d1 = 30;
    } else {
        if (d0 == 31 || (m0 == 2 && days_of(y0, 3, 1) - 1 == x)) d0 = 30;
        if (d1 == 31 && d0 == 30) d1 = 30;
    }
    return (y1 - y0) * 360.0 + (m1 - m0) * 30 + d1 - d0;
}
F(f_days360)
{
    int e = 0;
    double x = floor(day_of(k, a[0], &e)), y = floor(day_of(k, a[1], &e));
    int eu = given(a, n, 2) && to_bool(k, a[2], &e);
    return e ? v_err(e) : v_num(days360((long)x, (long)y, eu));
}
F(f_yearfrac)
{
    int e = 0;
    long x = (long)floor(day_of(k, a[0], &e)), y = (long)floor(day_of(k, a[1], &e));
    int basis = (int)num_or(k, a, n, 2, 0, &e);
    if (e || basis < 0 || basis > 4)
        return v_err(e ? e : SH_ERR_NUM);
    if (x > y) {
        long t = x;
        x = y;
        y = t;
    }
    if (basis == 0 || basis == 4)
        return v_num(days360(x, y, basis == 4) / 360);
    if (basis == 2) return v_num((double)(y - x) / 360);
    if (basis == 3) return v_num((double)(y - x) / 365);
    int y0, m0, d0, y1, m1, d1;
    day_parts(x, &y0, &m0, &d0);
    day_parts(y, &y1, &m1, &d1);
    double length;
    if (y0 == y1 || (y1 == y0 + 1 && (m1 < m0 || (m1 == m0 && d1 <= d0)))) {        /* a year at most: with a 29 February in it? */
        int leap = 0;
        for (int i = y0; i <= y1; i++)
            if (days_of(i, 3, 1) - days_of(i, 2, 1) == 29 && (y0 == y1 || (days_of(i, 2, 29) >= x && days_of(i, 2, 29) <= y)))
                leap = 1;
        length = 365 + leap;
    } else {
        length = (double)(days_of(y1 + 1, 1, 1) - days_of(y0, 1, 1)) / (y1 - y0 + 1);
    }
    return v_num((double)(y - x) / length);
}
F(f_datedif)
{
    int e = 0, y0, m0, d0, y1, m1, d1;
    long x = (long)floor(day_of(k, a[0], &e)), y = (long)floor(day_of(k, a[1], &e));
    const char *u = to_str(k, a[2], &e);
    (void)n;
    if (e || x > y)
        return v_err(e ? e : SH_ERR_NUM);
    day_parts(x, &y0, &m0, &d0);
    day_parts(y, &y1, &m1, &d1);
    int months = (y1 - y0) * 12 + m1 - m0 - (d1 < d0);
    if (!strcasecmp(u, "D")) return v_num((double)(y - x));
    if (!strcasecmp(u, "M")) return v_num(months);
    if (!strcasecmp(u, "Y")) return v_num(months / 12);
    if (!strcasecmp(u, "YM")) return v_num(months % 12);
    if (!strcasecmp(u, "MD")) return v_num((double)(y - add_months(x, months, 0)));
    if (!strcasecmp(u, "YD")) return v_num((double)(y - add_months(x, months / 12 * 12, 0)));
    return v_err(SH_ERR_NUM);
}
F(f_datevalue)
{
    int e = 0;
    double v = to_num(k, a[0], &e);
    (void)n;
    return e || a[0].t != V_STR ? v_err(e ? e : SH_ERR_VALUE) : v_num(floor(v));
}
F(f_timevalue)
{
    int e = 0;
    double v = to_num(k, a[0], &e);
    (void)n;
    return e || a[0].t != V_STR ? v_err(e ? e : SH_ERR_VALUE) : v_num(v - floor(v));
}

struct free_days { struct calc *k; long *d; int n, cap, err; };
static int free_one(void *data, struct val v, int r, int c)
{
    struct free_days *x = data;
    (void)r;
    (void)c;
    if (x->n < x->cap)
        x->d[x->n++] = (long)floor(day_of(x->k, v, &x->err));
    return x->err;
}
static struct free_days free_days(struct calc *k, struct val *a, int n, int i)
{
    struct free_days x = { .k = k };
    if (given(a, n, i)) {
        x.cap = 2000;
        x.d = pool_get(k->pool, (size_t)x.cap * sizeof *x.d);
        each(k, &a[i], free_one, &x);
    }
    return x;
}
static int works(const struct free_days *x, long d)
{
    if (weekday(d) > 5)
        return 0;
    for (int i = 0; i < x->n; i++)
        if (x->d[i] == d)
            return 0;
    return 1;
}
F(f_networkdays)
{
    int e = 0, sign = 1;
    long x = (long)floor(day_of(k, a[0], &e)), y = (long)floor(day_of(k, a[1], &e));
    struct free_days f = free_days(k, a, n, 2);
    double c = 0;
    if (e || f.err)
        return v_err(e ? e : f.err);
    if (x > y) {
        long t = x;
        x = y;
        y = t;
        sign = -1;
    }
    for (long d = x; d <= y; d++)
        c += works(&f, d);
    return v_num(sign * c);
}
F(f_workday)
{
    int e = 0;
    long d = (long)floor(day_of(k, a[0], &e));
    double c = trunc(to_num(k, a[1], &e));
    struct free_days f = free_days(k, a, n, 2);
    if (e || f.err || fabs(c) > 1000000)
        return v_err(e ? e : f.err ? f.err : SH_ERR_NUM);
    int by = c < 0 ? -1 : 1;
    for (c = fabs(c); c > 0 && d > 0;) {
        d += by;
        c -= works(&f, d);
    }
    return dated(k, (double)d);
}

/* ---- Looking up ----------------------------------------------------------------------------------- */

static struct val place(struct calc *k, struct ref r)
{
    struct ref *p = pool_get(k->pool, sizeof *p);
    if (r.r0 < 0 || r.c0 < 0 || r.r1 >= SH_ROWS || r.c1 >= SH_COLS || r.r0 > r.r1 || r.c0 > r.c1)
        return v_err(SH_ERR_REF);
    *p = r;
    p->flags = r.r0 != r.r1 || r.c0 != r.c1 ? R_AREA : 0;
    return (struct val){ .t = V_REF, .r = p };
}

F(f_row)
{
    int row = k->row;
    if (n && a[0].t != V_REF)
        return v_err(SH_ERR_VALUE);
    if (n) {
        row = a[0].r->r0;
        int c = a[0].r->r1 - row + 1;
        if (c > 1) {
            struct val v = v_arr(k, c, 1);
            for (int i = 0; v.t == V_ARR && i < c; i++)
                v.a->v[i] = v_num(row + 1 + i);
            return v;
        }
    }
    return v_num(row + 1);
}
F(f_column)
{
    int col = k->col;
    if (n && a[0].t != V_REF)
        return v_err(SH_ERR_VALUE);
    if (n) {
        col = a[0].r->c0;
        int c = a[0].r->c1 - col + 1;
        if (c > 1) {
            struct val v = v_arr(k, 1, c);
            for (int i = 0; v.t == V_ARR && i < c; i++)
                v.a->v[i] = v_num(col + 1 + i);
            return v;
        }
    }
    return v_num(col + 1);
}
F(f_rows) { int r, c; (void)n; if (a[0].t == V_REF) return v_num(a[0].r->r1 - a[0].r->r0 + 1); dims(k, &a[0], &r, &c); return v_num(r); }
F(f_columns) { int r, c; (void)n; if (a[0].t == V_REF) return v_num(a[0].r->c1 - a[0].r->c0 + 1); dims(k, &a[0], &r, &c); return v_num(c); }

F(f_address)
{
    int e = 0;
    double r = to_num(k, a[0], &e), c = to_num(k, a[1], &e), abs = num_or(k, a, n, 2, 1, &e);
    if (e || r < 1 || r > SH_ROWS || c < 1 || c > SH_COLS || abs < 1 || abs > 4)
        return v_err(e ? e : SH_ERR_VALUE);
    char name[24], t[40];
    struct joined x = { .k = k };
    if (given(a, n, 4)) {
        const char *s = to_str(k, a[4], &x.err);
        out_str(&x.o, s);
        out_str(&x.o, "!");
    }
    if (given(a, n, 3) && !to_bool(k, a[3], &x.err)) {
        snprintf(t, sizeof t, abs == 1 || abs == 2 ? "R%.0f" : "R[%.0f]", r);
        out_str(&x.o, t);
        snprintf(t, sizeof t, abs == 1 || abs == 3 ? "C%.0f" : "C[%.0f]", c);
        out_str(&x.o, t);
    } else {
        sh_cell_name(-1, (int)c - 1, 0, name);
        snprintf(t, sizeof t, "%s%s%s%.0f", abs == 1 || abs == 3 ? "$" : "", name, abs == 1 || abs == 2 ? "$" : "", floor(r));
        out_str(&x.o, t);
    }
    return joined(&x);
}

F(f_index)
{
    int e = 0, rows, cols;
    double r = floor(num_or(k, a, n, 1, 0, &e)), c = floor(num_or(k, a, n, 2, 0, &e));
    if (e || r < 0 || c < 0)
        return v_err(e ? e : SH_ERR_VALUE);
    if (a[0].t == V_ERR)
        return a[0];
    if (a[0].t == V_REF) {
        rows = a[0].r->r1 - a[0].r->r0 + 1;
        cols = a[0].r->c1 - a[0].r->c0 + 1;
    } else {
        dims(k, &a[0], &rows, &cols);
    }
    if (!given(a, n, 2) && rows == 1) { /* one number for one row: the column */
        c = r;
        r = rows == 1 && cols > 1 ? 1 : r;
    }
    if (r > rows || c > cols)
        return v_err(SH_ERR_REF);
    if (a[0].t == V_REF) {
        struct ref p = *a[0].r;
        if (r > 0) p.r1 = p.r0 += (int)r - 1;
        if (c > 0) p.c1 = p.c0 += (int)c - 1;
        return place(k, p);
    }
    if ((r > 0 || rows == 1) && (c > 0 || cols == 1))
        return item(k, &a[0], r > 0 ? (int)r - 1 : 0, c > 0 ? (int)c - 1 : 0);
    struct val v = v_arr(k, r > 0 ? 1 : rows, c > 0 ? 1 : cols);
    for (int i = 0; v.t == V_ARR && i < v.a->rows; i++)
        for (int j = 0; j < v.a->cols; j++)
            v.a->v[i * v.a->cols + j] = item(k, &a[0], r > 0 ? (int)r - 1 : i, c > 0 ? (int)c - 1 : j);
    return v;
}

F(f_offset)
{
    int e = 0;
    if (a[0].t != V_REF)
        return v_err(SH_ERR_VALUE);
    struct ref p = *a[0].r;
    double r = trunc(to_num(k, a[1], &e)), c = trunc(to_num(k, a[2], &e));
    double h = trunc(num_or(k, a, n, 3, p.r1 - p.r0 + 1, &e)), w = trunc(num_or(k, a, n, 4, p.c1 - p.c0 + 1, &e));
    if (e || h < 1 || w < 1 || fabs(r) > SH_ROWS || fabs(c) > SH_COLS || h > SH_ROWS || w > SH_COLS)
        return v_err(e ? e : SH_ERR_REF);
    p.r0 += (int)r;
    p.c0 += (int)c;
    p.r1 = p.r0 + (int)h - 1;
    p.c1 = p.c0 + (int)w - 1;
    return place(k, p);
}

F(f_indirect)
{
    int e = 0;
    const char *s = to_str(k, a[0], &e);
    struct ref r;
    if (e || (given(a, n, 1) && !to_bool(k, a[1], &e)))
        return v_err(e ? e : SH_ERR_REF);
    size_t m = ref_parse(k->b, s, D_USER, &r);
    if (m && !s[m] && !(r.flags & R_BAD)) {
        struct ref *p = pool_get(k->pool, sizeof *p);
        *p = r;
        return (struct val){ .t = V_REF, .r = p };
    }
    const struct named *d = find_name(k->b, k->sheet, s);
    if (d && k->depth < 20) {
        k->depth++;
        struct val v = eval(k, d->expr->root, 1);
        k->depth--;
        return v;
    }
    return v_err(SH_ERR_REF);
}

/* The place of v among the n values of a row or column. mode 0: equal
   (with * and ?); 1: the last not above it, in rising order; -1: the last
   not below it, in falling order. -1: none. */
struct line { struct calc *k; const struct val *v; int down, n; };
static struct val on_line(const struct line *l, int i) { return item(l->k, l->v, l->down ? i : 0, l->down ? 0 : i); }
static int same_kind(struct val a, struct val b)
{
    return (a.t == V_NUM && b.t == V_NUM) || (a.t == V_STR && b.t == V_STR) || (a.t == V_BOOL && b.t == V_BOOL);
}

struct seek { struct calc *k; struct val v; int iswild, at, down; };
static int seek_one(void *data, struct val x, int r, int c)
{
    struct seek *s = data;
    if (!same_kind(x, s->v))
        return 0;
    if (s->iswild ? !wild(s->v.s, x.s) : compare(s->k, x, s->v) != 0)
        return 0;
    s->at = s->down ? r : c;
    return 1;
}
static int seek(const struct line *l, struct val v, int mode, int wildcards)
{
    if (v.t == V_EMPTY || v.t == V_MISSING)
        v = v_num(0);
    if (mode == 0) {
        struct seek s = { l->k, v, wildcards && v.t == V_STR && strpbrk(v.s, "*?~"), -1, l->down };
        if (l->v->t == V_REF || l->v->t == V_ARR) {
            struct ref r;
            struct val one = *l->v;
            if (one.t == V_REF) {       /* its first row or column only */
                r = *one.r;
                if (l->down) r.c1 = r.c0;
                else r.r1 = r.r0;
                one.r = &r;
                each(l->k, &one, seek_one, &s);
                return s.at;
            }
        }
        for (int i = 0; i < l->n; i++)
            if (seek_one(&s, on_line(l, i), i, i))
                return i;
        return -1;
    }
    /* Halving; what is of another kind is passed over. */
    int lo = 0, hi = l->n - 1, best = -1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2, m = mid;
        struct val x = on_line(l, m);
        while (m > lo && !same_kind(x, v))
            x = on_line(l, --m);
        if (!same_kind(x, v)) {
            lo = mid + 1;
            continue;
        }
        int d = compare(l->k, x, v);
        if (mode > 0 ? d <= 0 : d >= 0) {
            best = m;
            lo = mid + 1;
        } else {
            hi = m - 1;
        }
        if (l->k->want)
            return -1;
    }
    return best;
}

static struct val table(struct calc *k, struct val *a, int n, int down)
{
    int e = 0, rows, cols;
    double i = floor(to_num(k, a[2], &e));
    int near = given(a, n, 3) ? to_bool(k, a[3], &e) : n < 4;
    if (a[0].t == V_ERR || a[1].t == V_ERR)
        return a[0].t == V_ERR ? a[0] : a[1];
    dims(k, &a[1], &rows, &cols);
    if (e || i < 1)
        return v_err(e ? e : SH_ERR_VALUE);
    if (i > (down ? cols : rows))
        return v_err(SH_ERR_REF);
    struct line l = { k, &a[1], down, down ? rows : cols };
    int at = seek(&l, a[0], near, 1);
    if (at < 0)
        return v_err(SH_ERR_NA);
    return item(k, &a[1], down ? at : (int)i - 1, down ? (int)i - 1 : at);
}
F(f_vlookup) { return table(k, a, n, 1); }
F(f_hlookup) { return table(k, a, n, 0); }

F(f_match)
{
    int e = 0, rows, cols;
    double mode = num_or(k, a, n, 2, 1, &e);
    if (e || a[0].t == V_ERR)
        return e ? v_err(e) : a[0];
    if (a[1].t == V_ERR)
        return a[1];
    dims(k, &a[1], &rows, &cols);
    if (rows > 1 && cols > 1)
        return v_err(SH_ERR_NA);
    struct line l = { k, &a[1], cols == 1, rows > cols ? rows : cols };
    int at = seek(&l, a[0], (mode > 0) - (mode < 0), 1);
    return at < 0 ? v_err(SH_ERR_NA) : v_num(at + 1);
}

F(f_lookup)
{
    int rows, cols, r2, c2;
    if (a[0].t == V_ERR)
        return a[0];
    dims(k, &a[1], &rows, &cols);
    struct line l = { k, &a[1], rows >= cols, rows >= cols ? rows : cols };
    int at = seek(&l, a[0], 1, 0);
    if (at < 0)
        return v_err(SH_ERR_NA);
    if (given(a, n, 2)) {
        dims(k, &a[2], &r2, &c2);
        return item(k, &a[2], r2 > 1 ? at : 0, r2 > 1 ? 0 : at);
    }
    return item(k, &a[1], l.down ? at : rows - 1, l.down ? cols - 1 : at);
}

/* XLOOKUP's and XMATCH's search. match 0: equal, -1: or the next smaller,
   1: or the next larger, 2: with * and ?. way 1: from the first, -1: from
   the last (2, -2: halving, which here gives the same answer). */
static int xseek(const struct line *l, struct val v, int match, int way)
{
    int best = -1;
    struct val b = { 0 };
    if (v.t == V_EMPTY || v.t == V_MISSING)
        v = v_num(0);
    if (way > 0 && (match == 0 || match == 2))
        return seek(l, v, 0, match == 2);
    for (int j = 0; j < l->n; j++) {
        int i = way < 0 ? l->n - 1 - j : j;
        struct val x = on_line(l, i);
        if (!same_kind(x, v))
            continue;
        if (match == 2 && v.t == V_STR) {
            if (wild(v.s, x.s))
                return i;
            continue;
        }
        int d = compare(l->k, x, v);
        if (!d)
            return i;
        if ((match == -1 && d < 0 && (best < 0 || compare(l->k, x, b) > 0)) ||
            (match == 1 && d > 0 && (best < 0 || compare(l->k, x, b) < 0))) {
            best = i;
            b = x;
        }
    }
    return best;
}
F(f_xmatch)
{
    int e = 0, rows, cols;
    int match = (int)num_or(k, a, n, 2, 0, &e), way = (int)num_or(k, a, n, 3, 1, &e);
    if (e || a[0].t == V_ERR)
        return e ? v_err(e) : a[0];
    dims(k, &a[1], &rows, &cols);
    struct line l = { k, &a[1], cols == 1, rows > cols ? rows : cols };
    int at = rows > 1 && cols > 1 ? -1 : xseek(&l, a[0], match, way);
    return at < 0 ? v_err(SH_ERR_NA) : v_num(at + 1);
}
F(f_xlookup)
{
    int e = 0, rows, cols, r2, c2;
    int match = (int)num_or(k, a, n, 4, 0, &e), way = (int)num_or(k, a, n, 5, 1, &e);
    if (e || a[0].t == V_ERR)
        return e ? v_err(e) : a[0];
    dims(k, &a[1], &rows, &cols);
    if (rows > 1 && cols > 1)
        return v_err(SH_ERR_VALUE);
    struct line l = { k, &a[1], cols == 1, rows > cols ? rows : cols };
    int at = xseek(&l, a[0], match, way);
    if (at < 0)
        return given(a, n, 3) ? a[3] : v_err(SH_ERR_NA);
    dims(k, &a[2], &r2, &c2);
    if (l.down ? c2 == 1 : r2 == 1)
        return item(k, &a[2], l.down ? at : 0, l.down ? 0 : at);
    if (a[2].t == V_REF) {              /* a whole row or column of it */
        struct ref p = *a[2].r;
        if (l.down) p.r1 = p.r0 += at;
        else p.c1 = p.c0 += at;
        return place(k, p);
    }
    return item(k, &a[2], l.down ? at : 0, l.down ? 0 : at);
}

F(f_transpose)
{
    int rows, cols;
    (void)n;
    dims(k, &a[0], &rows, &cols);
    struct val v = v_arr(k, cols, rows);
    for (int i = 0; v.t == V_ARR && i < rows * cols; i++)
        v.a->v[i % cols * rows + i / cols] = item(k, &a[0], i / cols, i % cols);
    return v;
}
F(f_hyperlink) { UNUSED; return given(a, n, 1) ? a[1] : a[0]; }

const struct func sh_funcs2[] = {
    { "CONCATENATE", "a+", f_concat, NULL, "text, ...", "Texts, one after the other", 0 },
    { "CONCAT", "a+", f_concat, NULL, "text, ...", "Texts, one after the other", F_NEW },
    { "TEXTJOIN", "ssa+", f_textjoin, NULL, "between, leave out empty, text, ...", "Texts with something between them", F_NEW },
    { "LEFT", "s|s", f_left, NULL, "text, count", "The first characters", 0 },
    { "RIGHT", "s|s", f_right, NULL, "text, count", "The last characters", 0 },
    { "MID", "sss", f_mid, NULL, "text, from, count", "Characters from the middle", 0 },
    { "LEN", "s", f_len, NULL, "text", "How many characters", 0 },
    { "UPPER", "s", f_upper, NULL, "text", "In capitals", 0 },
    { "LOWER", "s", f_lower, NULL, "text", "In small letters", 0 },
    { "PROPER", "s", f_proper, NULL, "text", "Each Word With A Capital", 0 },
    { "TRIM", "s", f_trim, NULL, "text", "Without spaces at the ends and double ones", 0 },
    { "CLEAN", "s", f_clean, NULL, "text", "Without control characters", 0 },
    { "EXACT", "ss", f_exact, NULL, "text, text", "Are they the same, capitals too?", 0 },
    { "FIND", "ss|s", f_find, NULL, "what, text, from", "Its place in the text", 0 },
    { "SEARCH", "ss|s", f_search, NULL, "what, text, from", "The same, capitals or not, with * and ?", 0 },
    { "REPLACE", "ssss", f_replace, NULL, "text, from, count, new", "Characters replaced by their place", 0 },
    { "SUBSTITUTE", "sss|s", f_substitute, NULL, "text, old, new, which", "Every old replaced by new", 0 },
    { "REPT", "ss", f_rept, NULL, "text, count", "The text several times", 0 },
    { "TEXT", "ss", f_text, NULL, "number, format", "The number as a format shows it", 0 },
    { "FIXED", "s|ss", f_fixed, NULL, "number, places, no separators", "The number as text", 0 },
    { "VALUE", "s", f_value, NULL, "text", "The number a text says", 0 },
    { "NUMBERVALUE", "s|ss", f_numbervalue, NULL, "text, decimal sign, separator", "The same, whatever the book's language", F_NEW },
    { "T", "s", f_t, NULL, "value", "The value if it is text", 0 },
    { "CHAR", "s", f_char, NULL, "number", "The character with that code", 0 },
    { "CODE", "s", f_code, NULL, "text", "The first character's code", 0 },
    { "UNICHAR", "s", f_unichar, NULL, "number", "The Unicode character", F_NEW },
    { "UNICODE", "s", f_code, NULL, "text", "The first character's Unicode number", F_NEW },

    { "DATE", "sss", f_date, NULL, "year, month, day", "A date", 0 },
    { "TIME", "sss", f_time, NULL, "hour, minute, second", "A time", 0 },
    { "TODAY", "", f_today, NULL, "", "Today's date", F_VOLATILE },
    { "NOW", "", f_now, NULL, "", "Date and time", F_VOLATILE },
    { "YEAR", "s", f_year, NULL, "date", "Its year", 0 },
    { "MONTH", "s", f_month, NULL, "date", "Its month, 1 to 12", 0 },
    { "DAY", "s", f_day, NULL, "date", "Its day of the month", 0 },
    { "HOUR", "s", f_hour, NULL, "time", "Its hour", 0 },
    { "MINUTE", "s", f_minute, NULL, "time", "Its minute", 0 },
    { "SECOND", "s", f_second, NULL, "time", "Its second", 0 },
    { "WEEKDAY", "s|s", f_weekday, NULL, "date, kind", "Its day of the week; kind 2: Monday is 1", 0 },
    { "WEEKNUM", "s|s", f_weeknum, NULL, "date, kind", "Its week in the year", 0 },
    { "ISOWEEKNUM", "s", f_isoweeknum, NULL, "date", "Its week by ISO 8601", F_NEW },
    { "DAYS", "ss", f_days, NULL, "end, start", "The days between two dates", F_NEW },
    { "DAYS360", "ss|s", f_days360, NULL, "start, end, European", "The same, with months of 30 days", 0 },
    { "DATEDIF", "sss", f_datedif, NULL, "start, end, unit", "The difference in \"Y\", \"M\", \"D\", \"YM\", \"MD\", \"YD\"", 0 },
    { "YEARFRAC", "ss|s", f_yearfrac, NULL, "start, end, basis", "The difference in years", 0 },
    { "EDATE", "ss", f_edate, NULL, "date, months", "Some months later", 0 },
    { "EOMONTH", "ss", f_eomonth, NULL, "date, months", "The last day of that month", 0 },
    { "NETWORKDAYS", "ss|a", f_networkdays, NULL, "start, end, holidays", "How many days from Monday to Friday", 0 },
    { "WORKDAY", "ss|a", f_workday, NULL, "start, days, holidays", "The date so many of them later", 0 },
    { "DATEVALUE", "s", f_datevalue, NULL, "text", "The date a text says", 0 },
    { "TIMEVALUE", "s", f_timevalue, NULL, "text", "The time a text says", 0 },

    { "VLOOKUP", "sas|s", f_vlookup, NULL, "value, table, column, near", "Find it in the first column, give another", 0 },
    { "HLOOKUP", "sas|s", f_hlookup, NULL, "value, table, row, near", "Find it in the first row, give another", 0 },
    { "XLOOKUP", "saa|sss", f_xlookup, NULL, "value, where, results, if none, match, way", "Find it in one range, give from another", F_NEW },
    { "LOOKUP", "sa|a", f_lookup, NULL, "value, where, results", "The same in a sorted range", 0 },
    { "INDEX", "a|ss", f_index, NULL, "range, row, column", "The cell at a place in a range", 0 },
    { "MATCH", "sa|s", f_match, NULL, "value, range, kind", "Its place in a range; kind 0: exactly", 0 },
    { "XMATCH", "sa|ss", f_xmatch, NULL, "value, range, match, way", "Its place in a range", F_NEW },
    { "OFFSET", "ass|ss", f_offset, NULL, "cell, rows, columns, height, width", "A range so far from a cell", F_VOLATILE },
    { "INDIRECT", "s|s", f_indirect, NULL, "text, A1", "The cell a text names", F_VOLATILE },
    { "ADDRESS", "ss|sss", f_address, NULL, "row, column, kind, A1, sheet", "A cell's name", 0 },
    { "ROW", "|a", f_row, NULL, "cell", "Its row's number", 0 },
    { "COLUMN", "|a", f_column, NULL, "cell", "Its column's number", 0 },
    { "ROWS", "a", f_rows, NULL, "range", "How many rows", 0 },
    { "COLUMNS", "a", f_columns, NULL, "range", "How many columns", 0 },
    { "TRANSPOSE", "a", f_transpose, NULL, "range", "Rows as columns", 0 },
    { "HYPERLINK", "s|s", f_hyperlink, NULL, "address, text", "The text of a link", 0 },
    { NULL, NULL, NULL, NULL, NULL, NULL, 0 }
};

const struct func *func_find(const char *name, size_t n)
{
    for (int t = 0; t < 2; t++)
        for (const struct func *f = t ? sh_funcs2 : sh_funcs; f->name; f++)
            if (strlen(f->name) == n && !strncasecmp(f->name, name, n))
                return f;
    return NULL;
}

const char *sh_function(int i, const char **args, const char **about)
{
    for (int t = 0; t < 2; t++)
        for (const struct func *f = t ? sh_funcs2 : sh_funcs; f->name; f++)
            if (i-- == 0) {
                if (args) *args = f->args;
                if (about) *about = f->about;
                return f->name;
            }
    return NULL;
}
