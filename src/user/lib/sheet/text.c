/*
 * text.c - numbers and dates: as typed, and as a format shows them.
 *
 * Format codes are the ones the files have ("#,##0.00;[Red]-#,##0.00",
 * "yyyy-mm-dd"), always in the American spelling; the book's language only
 * chooses the signs and the names of months and days.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wctype.h>

#include "sheet_in.h"

static const struct lang langs[] = {
    { "en", '.', ",", ',', ',', ';', "mdy", '/', "m/d/yyyy", "\"$\"#,##0.00",
      { "January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December" },
      { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
      { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" },
      { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" } },
    { "hu", ',', "\xC2\xA0", ';', '\\', ';', "ymd", '.', "yyyy\".\" mm\".\" dd\".\"", "#,##0\" Ft\"",
      { "január", "február", "március", "április", "május", "június", "július", "augusztus", "szeptember", "október", "november", "december" },
      { "jan.", "febr.", "márc.", "ápr.", "máj.", "jún.", "júl.", "aug.", "szept.", "okt.", "nov.", "dec." },
      { "vasárnap", "hétfő", "kedd", "szerda", "csütörtök", "péntek", "szombat" },
      { "V", "H", "K", "Sze", "Cs", "P", "Szo" } },
    { "de", ',', ".", ';', '\\', ';', "dmy", '.', "dd\".\"mm\".\"yyyy", "#,##0.00\" €\"",
      { "Januar", "Februar", "März", "April", "Mai", "Juni", "Juli", "August", "September", "Oktober", "November", "Dezember" },
      { "Jan", "Feb", "Mrz", "Apr", "Mai", "Jun", "Jul", "Aug", "Sep", "Okt", "Nov", "Dez" },
      { "Sonntag", "Montag", "Dienstag", "Mittwoch", "Donnerstag", "Freitag", "Samstag" },
      { "So", "Mo", "Di", "Mi", "Do", "Fr", "Sa" } },
    { "fr", ',', "\xE2\x80\xAF", ';', '\\', ';', "dmy", '/', "dd/mm/yyyy", "#,##0.00\" €\"",
      { "janvier", "février", "mars", "avril", "mai", "juin", "juillet", "août", "septembre", "octobre", "novembre", "décembre" },
      { "janv.", "févr.", "mars", "avr.", "mai", "juin", "juil.", "août", "sept.", "oct.", "nov.", "déc." },
      { "dimanche", "lundi", "mardi", "mercredi", "jeudi", "vendredi", "samedi" },
      { "dim.", "lun.", "mar.", "mer.", "jeu.", "ven.", "sam." } },
};

const struct lang *sh_lang(const char *name)
{
    for (size_t i = 0; name && i < sizeof langs / sizeof *langs; i++)
        if (!strncasecmp(name, langs[i].name, 2))
            return &langs[i];
    return &langs[0];
}

/* ---- UTF-8 ------------------------------------------------------------------------------- */

size_t utf8_get(const char *s, uint32_t *c)
{
    const unsigned char *p = (const unsigned char *)s;
    if (!*p)
        return 0;
    if (*p < 0x80) {
        *c = *p;
        return 1;
    }
    int n = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : *p >= 0xC0 ? 1 : 0;
    uint32_t v = n == 3 ? *p & 7 : n == 2 ? *p & 15 : *p & 31;
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80) {
            n = 0;
            break;
        }
        v = v << 6 | (p[i] & 63);
    }
    *c = n ? v : 0xFFFD;
    return (size_t)n + 1;
}

size_t utf8_put(char *s, uint32_t c)
{
    if (c < 0x80) {
        s[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        s[0] = (char)(0xC0 | c >> 6);
        s[1] = (char)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        s[0] = (char)(0xE0 | c >> 12);
        s[1] = (char)(0x80 | (c >> 6 & 63));
        s[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    s[0] = (char)(0xF0 | (c >> 18 & 7));
    s[1] = (char)(0x80 | (c >> 12 & 63));
    s[2] = (char)(0x80 | (c >> 6 & 63));
    s[3] = (char)(0x80 | (c & 63));
    return 4;
}

/* The C library's towlower asks for the locale: the letters of European
   languages are done here. */
static uint32_t other_case(uint32_t c, int up)
{
    if (c < 0x80)
        return up ? (c >= 'a' && c <= 'z' ? c - 32 : c) : (c >= 'A' && c <= 'Z' ? c + 32 : c);
    if (c == 0xFF)
        return up ? 0x178 : c;
    if (c == 0x178)
        return up ? c : 0xFF;
    if (c >= 0xC0 && c <= 0xFE && c != 0xD7 && c != 0xF7 && c != 0xDF)
        return up ? c & ~0x20u : c | 0x20;
    if (c == 0x130 || c == 0x131 || c == 0x138 || c == 0x149 || c == 0x17F)
        return c;
    if ((c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E))       /* capitals are odd here */
        return up ? c - !(c & 1) : c + (c & 1);
    if ((c >= 0x100 && c <= 0x177) || (c >= 0x218 && c <= 0x21B) || (c >= 0x460 && c <= 0x481) || (c >= 0x48A && c <= 0x4BF) ||
        (c >= 0x4D0 && c <= 0x52F) || (c >= 0x1E00 && c <= 0x1E95) || (c >= 0x1EA0 && c <= 0x1EFF))
        return up ? c & ~1u : c | 1;
    if (c >= 0x391 && c <= 0x3A9)
        return up ? c : c + 32;
    if (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2)
        return up ? c - 32 : c;
    if (c >= 0x410 && c <= 0x42F)
        return up ? c : c + 32;
    if (c >= 0x430 && c <= 0x44F)
        return up ? c - 32 : c;
    if (c >= 0x400 && c <= 0x40F)
        return up ? c : c + 80;
    if (c >= 0x450 && c <= 0x45F)
        return up ? c - 80 : c;
    return c;
}
uint32_t fold(uint32_t c) { return other_case(c, 0); }
uint32_t upper(uint32_t c) { return other_case(c, 1); }

/* ---- Numbers ------------------------------------------------------------------------------- */

/* As short as it goes and still the same number (15 digits if they do). */
void num_text(double v, char *out, size_t n, char decimal)
{
    char s[40];
    if (v == 0)
        v = 0;                          /* no -0 */
    snprintf(s, sizeof s, "%.15g", v);
    if (strtod(s, NULL) != v)
        snprintf(s, sizeof s, "%.17g", v);
    char *e = strchr(s, 'e');
    if (e) {                            /* 1e+20 -> 1E+20 */
        *e = 'E';
    }
    char *d = strchr(s, '.');
    if (d)
        *d = decimal;
    snprintf(out, n, "%s", s);
}

/* ---- Dates ------------------------------------------------------------------------------------ */

static long floor_div(long a, long b) { return a / b - (a % b < 0); }

/* Days since 1899-12-30. */
long days_of(int y, int m, int d)
{
    long mm = (long)y * 12 + m - 1;
    long yy = floor_div(mm, 12);
    m = (int)(mm - yy * 12) + 1;
    long yr = m <= 2 ? yy - 1 : yy, era = floor_div(yr, 400), yoe = yr - era * 400;
    long doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468 + 25569 + d - 1;
}

void day_parts(long days, int *y, int *m, int *d)
{
    long z = days - 25569 + 719468, era = floor_div(z, 146097), doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

double sh_date(int year, int month, int day) { return (double)days_of(year, month, day); }

void sh_date_parts(double v, int *year, int *month, int *day, int *hour, int *minute, int *second)
{
    int t[6];
    if (!(v > -700000 && v < 3000000))
        v = 0;
    double days = floor(v), secs = floor((v - days) * 86400 + 0.5);
    if (secs >= 86400) {
        secs -= 86400;
        days++;
    }
    day_parts((long)days, &t[0], &t[1], &t[2]);
    t[3] = (int)secs / 3600;
    t[4] = (int)secs / 60 % 60;
    t[5] = (int)secs % 60;
    int *to[6] = { year, month, day, hour, minute, second };
    for (int i = 0; i < 6; i++)
        if (to[i])
            *to[i] = t[i];
}

static int month_days(int y, int m)
{
    return (int)(days_of(y, m + 1, 1) - days_of(y, m, 1));
}

/* ---- What was typed --------------------------------------------------------------------------------- */

static const char *skip(const char *s)
{
    for (;;) {
        if (*s == ' ' || *s == '\t')
            s++;
        else if (!strncmp(s, "\xC2\xA0", 2))
            s += 2;
        else if (!strncmp(s, "\xE2\x80\xAF", 3))
            s += 3;
        else
            return s;
    }
}

static int digits(const char **s, int most, int *v)
{
    int n = 0;
    *v = 0;
    while (isdigit((unsigned char)**s) && n < most) {
        *v = *v * 10 + (*(*s)++ - '0');
        n++;
    }
    return isdigit((unsigned char)**s) ? 0 : n;
}

/* "13:45", "1:05:30.5", "9:30 pm" */
static const char *read_time(const struct lang *l, const char *s, double *v, char *format)
{
    int h, m = 0, sec = 0, n, seconds = 0, half = 0;
    double part = 0;
    if (!digits(&s, 4, &h) || *s++ != ':' || !(n = digits(&s, 2, &m)) || m > 59)
        return NULL;
    if (*s == ':') {
        s++;
        if (!digits(&s, 2, &sec) || sec > 59)
            return NULL;
        seconds = 1;
        if ((*s == '.' || *s == l->decimal) && isdigit((unsigned char)s[1])) {
            double unit = 0.1;
            for (s++; isdigit((unsigned char)*s); s++, unit /= 10)
                part += (*s - '0') * unit;
        }
    }
    const char *q = skip(s);
    if ((*q == 'a' || *q == 'A' || *q == 'p' || *q == 'P') && (q[1] == 'm' || q[1] == 'M')) {
        if (h < 1 || h > 12)
            return NULL;
        half = 1;
        h = h % 12 + (tolower((unsigned char)*q) == 'p' ? 12 : 0);
        s = q + 2;
    }
    *v = (h * 3600.0 + m * 60 + sec + part) / 86400;
    snprintf(format, 40, "%s%s%s", h > 23 ? "[h]:mm" : half ? "h:mm" : "hh:mm", seconds ? ":ss" : "", half ? " AM/PM" : "");
    return s;
}

/* A year of two digits: 1930-2029. */
static int full_year(int y, int n) { return n > 2 ? y : y < 30 ? y + 2000 : y + 1900; }

static const char *read_date(const struct lang *l, const char *s, double *v, char *format)
{
    int a, b, c, na, nb, nc, y, m, d;
    const char *p = s;
    na = digits(&p, 4, &a);
    if (!na)
        return NULL;
    if (na == 4 && *p == '-') {         /* 2026-12-30 everywhere */
        p++;
        if (!digits(&p, 2, &m) || *p++ != '-' || !digits(&p, 2, &d))
            return NULL;
        y = a;
        strcpy(format, "yyyy-mm-dd");
    } else if (*p == '/' || *p == '.' || *p == '-') {
        char sep = *p++;
        const char *q = skip(p);
        if (sep == '.')
            p = q;
        nb = digits(&p, 2, &b);
        if (!nb || *p != sep)
            return NULL;
        p++;
        q = skip(p);
        if (sep == '.')
            p = q;
        nc = digits(&p, 4, &c);
        int year_first = na == 4;
        if (!nc) {                      /* "12.30." this year; "12/30" is a sum's part, not a date */
            return NULL;
        }
        if (year_first) {
            y = a; m = b; d = c;
        } else if (!strcmp(l->order, "ymd")) {
            y = full_year(a, na); m = b; d = c;
            if (nc > 2)
                return NULL;
        } else {
            int us = !strcmp(l->order, "mdy") && sep != '.';
            m = us ? a : b;
            d = us ? b : a;
            y = full_year(c, nc);
        }
        if (sep == '.' && !strcmp(l->order, "ymd") && *p == '.')
            p++;
        if (sep == '.' && l->decimal == '.' && na <= 2 && nc <= 2)
            return NULL;                /* "1.2.3" where . is the decimal sign */
        strcpy(format, l->date);
    } else {
        return NULL;
    }
    if (m < 1 || m > 12 || d < 1 || d > month_days(y, m) || y < 1583 || y > 9999)
        return NULL;
    *v = (double)days_of(y, m, d);
    return p;
}

int parse_number(const struct lang *l, double epoch, const char *s, double *v, char *format)
{
    char f[96] = "", fd[96] = "", ft[96] = "";
    double date, time;
    s = skip(s);
    const char *p = read_date(l, s, &date, fd);
    if (p) {
        const char *q = skip(p);
        if (q == p && *q == 'T')
            q++;
        date -= epoch;
        if (!*q) {
            *v = date;
            strcpy(format, fd);
            return 1;
        }
        p = read_time(l, q, &time, ft);
        if (p && !*skip(p) && time < 1) {
            *v = date + time;
            snprintf(format, 96, "%.47s %.47s", fd, ft);
            return 1;
        }
        return 0;
    }
    p = read_time(l, s, &time, ft);
    if (p && !*skip(p)) {
        *v = time;
        strcpy(format, ft);
        return 1;
    }

    /* A number: a sign, a currency, groups of three, a decimal sign, an
       exponent, a % or a currency after it. */
    char t[80];
    size_t n = 0;
    int neg = 0, money = 0, decimals = -1, grouped = 0, lead, any = 0, exponent = 0, bracket = 0;
    const char *sign = NULL;
    static const char *const signs[] = { "$", "€", "£", "Ft", "kr", "zł", "Kč" };
    if (*s == '(') {                    /* (12) in books: -12 */
        bracket = neg = 1;
        s++;
    }
    for (int i = 0; i < 2; i++) {
        s = skip(s);
        if (!bracket && (*s == '-' || *s == '+') && !neg) {
            neg = *s == '-';
            s++;
        } else if (!money && (*s == '$' || !strncmp(s, "€", 3) || !strncmp(s, "£", 2))) {
            sign = *s == '$' ? "$" : *s == '\xE2' ? "€" : "£";
            s += strlen(sign);
            money = 1;
        }
    }
    s = skip(s);
    lead = 0;
    size_t gl = strlen(l->group);
    while (n < sizeof t - 8) {
        if (isdigit((unsigned char)*s)) {
            t[n++] = *s++;
            any = 1;
            if (decimals >= 0)
                decimals++;
            else
                lead++;
        } else if (*s == l->decimal && decimals < 0) {
            t[n++] = '.';
            s++;
            decimals = 0;
        } else if (decimals < 0 && lead && lead <= 3 && (!strncmp(s, l->group, gl) || (*s == ' ' && *l->group != ',')) &&
                   (grouped ? lead == 3 : 1)) {
            const char *q = s + (*s == ' ' ? 1 : gl);
            if (!(isdigit((unsigned char)q[0]) && isdigit((unsigned char)q[1]) && isdigit((unsigned char)q[2]) &&
                  !isdigit((unsigned char)q[3])))
                break;
            s = q;
            lead = 0;
            grouped = 1;
        } else {
            break;
        }
    }
    if (!any || (grouped && lead != 3))
        return 0;
    if (*s == 'e' || *s == 'E') {
        const char *q = s + 1;
        if (*q == '+' || *q == '-')
            q++;
        if (isdigit((unsigned char)*q)) {
            t[n++] = 'e';
            for (s++; s < q || isdigit((unsigned char)*s); s++)
                if (n < sizeof t - 1)
                    t[n++] = *s;
            exponent = 1;
        }
    }
    t[n] = '\0';
    *v = strtod(t, NULL);
    if (!isfinite(*v))
        return 0;
    s = skip(s);
    if (bracket) {
        if (*s != ')')
            return 0;
        s = skip(s + 1);
    }
    if (*s == '%' && !money) {
        *v /= 100;
        strcpy(f, decimals > 0 ? "0.00%" : "0%");
        s = skip(s + 1);
    } else if (!money) {
        for (size_t i = 0; i < sizeof signs / sizeof *signs; i++)
            if (!strncmp(s, signs[i], strlen(signs[i]))) {
                snprintf(f, sizeof f, decimals > 0 ? "#,##0.00\" %s\"" : "#,##0\" %s\"", signs[i]);
                s = skip(s + strlen(signs[i]));
                break;
            }
    } else {
        snprintf(f, sizeof f, decimals > 0 ? "\"%s\"#,##0.00" : "\"%s\"#,##0", sign);
    }
    if (*s)
        return 0;
    if (!*f && exponent)
        strcpy(f, "0.00E+00");
    if (!*f && grouped)
        strcpy(f, decimals > 0 ? "#,##0.00" : "#,##0");
    if (neg)
        *v = -*v;
    strcpy(format, f);
    return 1;
}

int sh_parse_number(const ShBook *b, const char *typed, double *v, char format[96])
{
    return parse_number(b->lang, b->epoch, typed, v, format);
}

/* ---- What is shown ------------------------------------------------------------------------------------ */

/* Text going into a buffer that may be too short: the whole length counts. */
struct put { char *p; size_t cap, n; };
static void put(struct put *o, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++, o->n++)
        if (o->n + 1 < o->cap)
            o->p[o->n] = s[i];
    if (o->cap)
        o->p[o->n < o->cap ? o->n : o->cap - 1] = '\0';
}
static void puts_(struct put *o, const char *s) { put(o, s, strlen(s)); }

/* A number with no format: up to 11 characters, as Excel and LibreOffice
   have it. */
static void general(struct put *o, double v, const struct lang *l)
{
    char s[64];
    double a = fabs(v);
    if (v == 0) {
        puts_(o, "0");
        return;
    }
    if (a >= 1e15 || a < 1e-9) {
        snprintf(s, sizeof s, "%.5E", v);
        /* 1.50000E+20 -> 1.5E+20 */
        char *e = strchr(s, 'E'), *q = e;
        while (q > s && q[-1] == '0')
            q--;
        if (q > s && q[-1] == '.')
            q--;
        memmove(q, e, strlen(e) + 1);
    } else {
        int whole = a < 1 ? 1 : (int)floor(log10(a)) + 1;
        int places = 10 - whole;
        snprintf(s, sizeof s, "%.*f", places < 0 ? 0 : places, v);
        if (strchr(s, '.')) {
            char *e = s + strlen(s);
            while (e[-1] == '0')
                *--e = '\0';
            if (e[-1] == '.')
                *--e = '\0';
        }
        if (!strcmp(s, "-0"))
            strcpy(s, "0");
        if (!strcmp(s, "0"))
            snprintf(s, sizeof s, "%.5E", v);
    }
    char *d = strchr(s, '.');
    if (d)
        *d = l->decimal;
    puts_(o, s);
}

static const struct { const char *name; long rgb; } colors[] = {
    { "black", 0x000000 }, { "blue", 0x0000FF }, { "cyan", 0x00FFFF }, { "green", 0x008000 }, { "magenta", 0xFF00FF },
    { "red", 0xFF0000 }, { "white", 0xFFFFFF }, { "yellow", 0xFFFF00 },
};

/* A section of a format: from s to e, with what its [ ] said. */
struct section { const char *s, *e; long color; int hascond, op; double cond; };

static const char *next_section(const char *s, struct section *x)
{
    memset(x, 0, sizeof *x);
    x->color = -1;
    while (*s == '[') {
        const char *q = strchr(s, ']');
        char w[40];
        if (!q || q - s > 38)
            break;
        memcpy(w, s + 1, (size_t)(q - s - 1));
        w[q - s - 1] = '\0';
        size_t i, n = sizeof colors / sizeof *colors;
        for (i = 0; i < n && strcasecmp(w, colors[i].name); i++)
            ;
        if (i < n) {
            x->color = colors[i].rgb;
        } else if (*w == '<' || *w == '>' || *w == '=') {
            x->hascond = 1;
            const char *t = w + 1;
            x->op = *w == '<' ? X_LT : *w == '>' ? X_GT : X_EQ;
            if (*w == '<' && *t == '>') { x->op = X_NE; t++; }
            else if (*t == '=') { x->op = *w == '<' ? X_LE : X_GE; t++; }
            x->cond = strtod(t, NULL);
        } else if (strncasecmp(w, "color", 5)) {
            break;                      /* [h], [$€-407]: the body's */
        }
        s = q + 1;
    }
    x->s = s;
    for (; *s && *s != ';'; s++) {
        if (*s == '"') {
            const char *q = strchr(s + 1, '"');
            if (!q) {
                s += strlen(s);
                break;
            }
            s = q;
        } else if (*s == '\\' && s[1]) {
            s++;
        } else if (*s == '[') {
            const char *q = strchr(s, ']');
            if (q)
                s = q;
        }
    }
    x->e = s;
    return *s ? s + 1 : NULL;
}

static int cond_ok(const struct section *x, double v)
{
    switch (x->op) {
    case X_LT: return v < x->cond;
    case X_LE: return v <= x->cond;
    case X_GT: return v > x->cond;
    case X_GE: return v >= x->cond;
    case X_NE: return v != x->cond;
    }
    return v == x->cond;
}

/* The next piece of a section: what it is, and where it ends. */
enum piece { P_END, P_LITERAL, P_SKIP, P_DIGIT, P_POINT, P_COMMA, P_PERCENT, P_EXP, P_SLASH, P_AT, P_DATE, P_AMPM, P_ELAPSED, P_GENERAL };
static const char *piece(const char *s, const char *e, enum piece *what, const char **from, size_t *len)
{
    *from = s;
    *len = 1;
    if (s >= e) {
        *what = P_END;
        return e;
    }
    switch (*s) {
    case '"': {
        const char *q = memchr(s + 1, '"', (size_t)(e - s - 1));
        *what = P_LITERAL;
        *from = s + 1;
        *len = (size_t)((q ? q : e) - s - 1);
        return q ? q + 1 : e;
    }
    case '\\':
    case '!': {
        uint32_t c;
        *what = P_LITERAL;
        if (s + 1 >= e) {
            *len = 0;
            return e;
        }
        *from = s + 1;
        *len = utf8_get(s + 1, &c);
        return s + 1 + *len;
    }
    case '_':                           /* a space as wide as the next character */
        *what = P_LITERAL;
        *from = " ";
        return s + 1 < e ? s + 2 : e;
    case '*':                           /* fill the cell: left out */
        *what = P_SKIP;
        return s + 1 < e ? s + 2 : e;
    case '[': {
        const char *q = memchr(s, ']', (size_t)(e - s));
        if (!q)
            break;
        char c = (char)tolower((unsigned char)s[1]);
        if (s[1] == '$') {              /* [$€-407] */
            const char *d = memchr(s, '-', (size_t)(q - s));
            *what = P_LITERAL;
            *from = s + 2;
            *len = (size_t)((d ? d : q) - s - 2);
        } else if (c == 'h' || c == 'm' || c == 's') {
            *what = P_ELAPSED;
            *from = s + 1;
            *len = (size_t)(q - s - 1);
        } else {
            *what = P_SKIP;
        }
        return q + 1;
    }
    case '0': case '#': case '?': *what = P_DIGIT; return s + 1;
    case '.': *what = P_POINT; return s + 1;
    case ',': *what = P_COMMA; return s + 1;
    case '%': *what = P_PERCENT; return s + 1;
    case '/': *what = P_SLASH; return s + 1;
    case '@': *what = P_AT; return s + 1;
    case 'E': case 'e':
        if (s + 1 < e && (s[1] == '+' || s[1] == '-')) {
            *what = P_EXP;
            *len = 2;
            return s + 2;
        }
        *what = P_DATE;                 /* e: a year */
        return s + 1;
    case 'A': case 'a':
        if (e - s >= 5 && !strncasecmp(s, "AM/PM", 5)) { *what = P_AMPM; *len = 5; return s + 5; }
        if (e - s >= 3 && !strncasecmp(s, "A/P", 3)) { *what = P_AMPM; *len = 3; return s + 3; }
        break;
    case 'G': case 'g':
        if (e - s >= 7 && !strncasecmp(s, "General", 7)) { *what = P_GENERAL; *len = 7; return s + 7; }
        break;
    case 'S': case 's':
        if (e - s >= 8 && !strncasecmp(s, "Standard", 8)) { *what = P_GENERAL; *len = 8; return s + 8; }
        /* fall through */
    case 'y': case 'Y': case 'm': case 'M': case 'd': case 'D': case 'h': case 'H': {
        const char *q = s;
        while (q < e && tolower((unsigned char)*q) == tolower((unsigned char)*s))
            q++;
        *what = P_DATE;
        *len = (size_t)(q - s);
        return q;
    }
    }
    uint32_t c;
    *what = P_LITERAL;
    *len = utf8_get(s, &c);
    return s + *len;
}

/* The same pieces, the brackets told apart. */
const char *format_piece(const char *s, int *what, const char **from, size_t *len)
{
    static const int kinds[] = { FP_END, FP_TEXT, FP_TEXT, FP_DIGIT, FP_POINT, FP_COMMA, FP_PERCENT, FP_EXP, FP_SLASH, FP_AT, FP_DATE, FP_AMPM, FP_ELAPSED, FP_GENERAL };
    enum piece w;
    if (!*s || *s == ';') {
        *what = FP_END;
        *len = 0;
        return s;
    }
    const char *q = piece(s, s + strlen(s), &w, from, len);
    *what = kinds[w];
    if (*s == '[' && w == P_LITERAL)
        *what = FP_CURRENCY;
    else if (*s == '[' && w == P_SKIP) {
        *what = FP_BRACKET;
        *from = s + 1;
        *len = (size_t)(q - s - 2);
    } else if (w == P_SKIP)
        *len = 0;
    return q;
}

static void show_date(struct put *o, const struct lang *l, double epoch, double v, const struct section *x)
{
    enum piece w, before = P_END;
    const char *from, *s;
    size_t len;
    char t[40], last = 0;
    int half = 0, y, m, d, h, mi, sec, frac = 0;
    if (v < -657434 || v + epoch > 2958466) {
        puts_(o, "#####");
        return;
    }
    for (s = x->s; s < x->e;) {
        const char *was = s;
        s = piece(s, x->e, &w, &from, &len);
        if (w == P_AMPM)
            half = 1;
        if (w == P_POINT) {             /* ss.00 */
            int k = 0;
            while (was + 1 + k < x->e && was[1 + k] == '0')
                k++;
            if (k > frac)
                frac = k;
        }
    }
    /* Seconds are rounded where they end, and carried over. */
    double unit = 86400 * pow(10, frac > 3 ? 3 : frac);
    v = floor(v * unit + 0.5) / unit;
    double days = floor(v + 1e-11), secs = (v - days) * 86400;
    if (secs < 0)
        secs = 0;
    int whole = (int)floor(secs + 1e-5);
    double part = secs - whole;
    day_parts((long)(days + epoch), &y, &m, &d);
    long wd = ((long)(days + epoch) + 6) % 7;
    if (wd < 0)
        wd += 7;
    h = whole / 3600;
    mi = whole / 60 % 60;
    sec = whole % 60;
    for (s = x->s; s < x->e;) {
        s = piece(s, x->e, &w, &from, &len);
        char c = (char)tolower((unsigned char)*from);
        *t = '\0';
        if (w == P_DATE && c == 'm') {
            /* Minutes after hours or before seconds, else the month. */
            const char *q = s, *f;
            enum piece nw = P_LITERAL;
            size_t n;
            while (q < x->e && nw != P_DATE && nw != P_ELAPSED) {
                q = piece(q, x->e, &nw, &f, &n);
                if (nw == P_DATE || nw == P_ELAPSED)
                    break;
            }
            int minutes = (before == P_DATE && last == 'h') || ((nw == P_DATE || nw == P_ELAPSED) && q > s && tolower((unsigned char)*f) == 's');
            if (minutes)
                snprintf(t, sizeof t, len > 1 ? "%02d" : "%d", mi);
            else if (len >= 5) {        /* the first letter */
                uint32_t u;
                snprintf(t, utf8_get(l->months[m - 1], &u) + 1, "%s", l->months[m - 1]);
            } else if (len >= 3)
                snprintf(t, sizeof t, "%s", len == 3 ? l->mon[m - 1] : l->months[m - 1]);
            else
                snprintf(t, sizeof t, len == 2 ? "%02d" : "%d", m);
            before = P_DATE;
            last = 'm';
        } else if (w == P_DATE) {
            if (c == 'y')
                snprintf(t, sizeof t, len <= 2 ? "%02d" : "%04d", len <= 2 ? (y % 100 + 100) % 100 : y);
            else if (c == 'e')
                snprintf(t, sizeof t, "%d", y);
            else if (c == 'd')
                len >= 3 ? snprintf(t, sizeof t, "%s", len == 3 ? l->day[wd] : l->days[wd])
                         : snprintf(t, sizeof t, len == 2 ? "%02d" : "%d", d);
            else if (c == 'h')
                snprintf(t, sizeof t, len > 1 ? "%02d" : "%d", half ? (h + 11) % 12 + 1 : h);
            else if (c == 's')
                snprintf(t, sizeof t, len > 1 ? "%02d" : "%d", sec);
            before = P_DATE;
            last = c;
        } else if (w == P_ELAPSED) {
            double all = floor(v * 86400 + 1e-5);
            all = floor(c == 'h' ? all / 3600 : c == 'm' ? all / 60 : all);
            snprintf(t, sizeof t, "%0*.0f", (int)(len > 9 ? 9 : len), all);
            before = P_DATE;
            last = c;
        } else if (w == P_AMPM) {
            snprintf(t, sizeof t, "%s", len == 3 ? (h < 12 ? "A" : "P") : h < 12 ? "AM" : "PM");
        } else if (w == P_POINT && s < x->e && *s == '0') {
            int k = 0;
            while (s < x->e && *s == '0') {
                s++;
                k++;
            }
            k = k > 3 ? 3 : k;
            snprintf(t, sizeof t, "%c%0*d", l->decimal, k, (int)(part * pow(10, k) + 0.5));
        } else if (w != P_SKIP && w != P_END) {
            put(o, from, len);
        }
        puts_(o, t);
    }
}

/* "# ?/?": the nearest fraction with that many digits below. */
static void show_fraction(struct put *o, double v, const struct section *x)
{
    const char *slash = NULL, *from;
    enum piece w;
    size_t len;
    int whole = 0, low = 0, high = 0;
    double fixed = 0;
    for (const char *s = x->s; s < x->e;) {
        const char *was = s;
        s = piece(s, x->e, &w, &from, &len);
        if (w == P_SLASH)
            slash = was;
    }
    const char *space = NULL;
    for (const char *s = x->s; s < slash; s++)
        if (*s == ' ' && (space || strchr("0#?", s[-1 + (s == x->s)])))
            space = s;
    for (const char *s = x->s; s < slash; s++)
        if (strchr("0#?", *s)) {
            if (space && s < space) whole++;
            else high++;
        }
    for (const char *s = slash + 1; s < x->e; s++) {
        if (isdigit((unsigned char)*s) && (*s != '0' || fixed))
            fixed = fixed * 10 + (*s - '0');
        if (strchr("0#?", *s))
            low++;
    }
    double i = whole ? floor(v) : 0, f = v - i, best = 2, n = 0, dn = 1;
    double most = fixed ? fixed : pow(10, low < 1 ? 1 : low > 4 ? 4 : low) - 1;
    for (double q = fixed ? fixed : 1; q <= most; q++) {
        double p = floor(f * q + 0.5), off = fabs(f - p / q);
        if (off < best - 1e-12) {
            best = off;
            n = p;
            dn = q;
        }
    }
    if (whole && n == dn) {
        i++;
        n = 0;
    }
    char t[80];
    if (whole && n == 0)
        snprintf(t, sizeof t, "%.0f", i);
    else if (whole && i != 0)
        snprintf(t, sizeof t, "%.0f %.0f/%.0f", i, n, dn);
    else
        snprintf(t, sizeof t, "%.0f/%.0f", n, dn);
    puts_(o, t);
}

static void show_number(struct put *o, const struct lang *l, double v, const struct section *x)
{
    enum piece w;
    const char *from, *s;
    size_t len;
    int ints = 0, zeros = 0, places = 0, needed = 0, point = 0, group = 0, scale = 0, percent = 0, ex = 0, exdigits = 0, slash = 0;
    int commas = 0, digit = 0;
    for (s = x->s; s < x->e;) {
        s = piece(s, x->e, &w, &from, &len);
        if (w == P_DIGIT) {
            digit = 1;
            if (ex) {
                exdigits++;
            } else if (point) {
                places++;
                if (*from != '#')
                    needed = places;
            } else {
                if (commas)
                    group = 1;
                ints++;
                if (*from == '0' || zeros)
                    zeros++;
            }
            commas = 0;
        } else if (w == P_COMMA) {
            if (digit)
                commas++;
        } else {
            if (w == P_POINT || w == P_EXP || w == P_PERCENT || w == P_LITERAL)
                scale += commas;
            commas = 0;
            if (w == P_POINT) point = 1;
            if (w == P_PERCENT) percent++;
            if (w == P_EXP) ex = 1;
            if (w == P_SLASH) slash = 1;
        }
    }
    scale += commas;
    if (slash && digit) {
        show_fraction(o, v, x);
        return;
    }
    while (percent-- > 0)
        v *= 100;
    while (scale-- > 0)
        v /= 1000;
    char t[400], e[16] = "";
    if (places > 30)
        places = 30;
    if (ex) {
        /* As many digits before the point as the format has. */
        int p = v == 0 ? 0 : (int)floor(log10(v) + 1e-12), step = ints < 1 ? 1 : ints;
        p = step > 1 ? (int)floor((double)p / step) * step : p;
        double k = v == 0 ? 0 : v / pow(10, p);
        snprintf(t, sizeof t, "%.*f", places, k);
        if (strtod(t, NULL) >= pow(10, step)) {
            p += step;
            snprintf(t, sizeof t, "%.*f", places, v / pow(10, p));
        }
        snprintf(e, sizeof e, "%0*d", exdigits < 8 ? exdigits : 8, abs(p) % 1000);
        ex = p < 0 ? -1 : 1;
    } else {
        /* 1.005 is a little less in binary: 15 digits count, as they are
           shown, and are rounded. */
        char q[40];
        snprintf(q, sizeof q, "%.15g", v);
        double r = strtod(q, NULL), unit = pow(10, places);
        if (v < 1e13 && places < 12) {
            double y = r * unit, fl = floor(y);
            snprintf(q, sizeof q, "%.15g", y);
            y = strtod(q, NULL);
            fl = floor(y + 0.5);
            snprintf(t, sizeof t, "%.*f", places, fl / unit);
        } else {
            snprintf(t, sizeof t, "%.*f", places, v);
        }
    }
    char *dot = strchr(t, '.');
    const char *frac = dot ? dot + 1 : "";
    if (dot)
        *dot = '\0';
    int n = (int)strlen(t);             /* digits before the point */
    if (n == 1 && *t == '0' && !zeros)
        n = 0;                          /* "#.00": .50 */
    int nf = (int)strlen(frac);
    while (nf > needed && frac[nf - 1] == '0')
        nf--;

    /* Written along the format: its digit places from the left, what does
       not fit into them before the first. */
    int seen = 0, fseen = 0, inexp = 0, total = n > zeros ? n : zeros;
    point = 0;
    for (s = x->s; s < x->e;) {
        s = piece(s, x->e, &w, &from, &len);
        switch (w) {
        case P_DIGIT:
            if (inexp) {
                if (inexp++ == 1)
                    puts_(o, e);
            } else if (point) {
                if (fseen < nf)
                    put(o, frac + fseen, 1);
                else if (*from == '?')
                    puts_(o, " ");
                fseen++;
            } else {
                int left = ints - seen, first = seen == 0;
                int show = first ? (total > left ? total - left + 1 : (total == left)) : total >= left;
                int pos = first ? total : left;             /* places from here to the point */
                if (!show && *from == '?')
                    puts_(o, " ");
                for (int i = 0; i < show; i++, pos--) {
                    char c = pos > n ? '0' : t[n - pos];
                    put(o, &c, 1);
                    if (group && pos > 1 && (pos - 1) % 3 == 0)
                        puts_(o, l->group);
                }
                seen++;
            }
            break;
        case P_POINT:
            if (!ints && n && !point)
                puts_(o, t);
            if (nf > 0 || needed > 0 || !places)
                put(o, &l->decimal, 1);
            point = 1;
            break;
        case P_PERCENT:
            puts_(o, "%");
            break;
        case P_EXP:
            puts_(o, "E");
            if (ex < 0 || from[1] == '+')
                puts_(o, ex < 0 ? "-" : "+");
            inexp = 1;
            break;
        case P_GENERAL:
            general(o, v, l);
            break;
        case P_LITERAL:
        case P_SLASH:
            put(o, from, len);
            break;
        default:
            break;
        }
    }
}

/* Has it days or hours in it? */
static int is_date(const struct section *x)
{
    enum piece w;
    const char *from;
    size_t len;
    for (const char *s = x->s; s < x->e;) {
        s = piece(s, x->e, &w, &from, &len);
        if (w == P_DATE || w == P_ELAPSED || w == P_AMPM)
            return 1;
    }
    return 0;
}

int sh_format_dates(const char *format)
{
    int has = 0, month = 0;
    for (const char *s = *format ? format : "General"; s;) {
        struct section x = { 0 };
        s = next_section(s, &x);
        for (const char *p = x.s; p < x.e;) {
            enum piece w;
            const char *from;
            size_t len;
            p = piece(p, x.e, &w, &from, &len);
            int c = tolower((unsigned char)*from);
            if (w == P_ELAPSED || w == P_AMPM || (w == P_DATE && (c == 'h' || c == 's'))) has |= SH_CLOCK;
            else if (w == P_DATE && c == 'm') month = 1;
            else if (w == P_DATE) has |= SH_DAYS;
        }
    }
    return has ? has : month ? SH_DAYS : 0;     /* m alone: a month */
}

size_t format_value(const ShBook *b, const ShValue *v, const char *format, char *out, size_t n, long *color)
{
    struct put o = { out, n, 0 };
    struct section x[4] = { 0 };
    int count = 0;
    if (n)
        *out = '\0';
    if (color)
        *color = -1;
    if (v->type == SH_EMPTY)
        return 0;
    if (v->type == SH_ERROR) {
        puts_(&o, sh_error_name(v->error));
        return o.n;
    }
    if (v->type == SH_BOOL) {
        puts_(&o, v->number ? "TRUE" : "FALSE");
        return o.n;
    }
    for (const char *s = *format ? format : "General"; s && count < 4; count++)
        s = next_section(s, &x[count]);

    if (v->type == SH_TEXT) {
        const struct section *t = NULL;
        if (count == 4)
            t = &x[3];
        else
            for (int i = 0; i < count && !t; i++)
                if (memchr(x[i].s, '@', (size_t)(x[i].e - x[i].s)))
                    t = &x[i];
        if (!t) {
            puts_(&o, v->text);
            return o.n;
        }
        if (color)
            *color = t->color;
        for (const char *s = t->s; s < t->e;) {
            enum piece w;
            const char *from;
            size_t len;
            s = piece(s, t->e, &w, &from, &len);
            if (w == P_AT)
                puts_(&o, v->text);
            else if (w == P_GENERAL)
                puts_(&o, v->text);
            else if (w != P_SKIP && w != P_END)
                put(&o, from, len);
        }
        return o.n;
    }

    /* Which section: by its condition, or by the sign. */
    double a = v->number;
    int at = 0, minus = 0;
    if (count == 4)
        count = 3;
    if (x[0].hascond || (count > 1 && x[1].hascond)) {
        while (at < count - 1 && x[at].hascond && !cond_ok(&x[at], a))
            at++;
        minus = a < 0;
        a = fabs(a);
    } else if (a < 0) {
        at = count > 1 ? 1 : 0;
        minus = at == 0;
        a = -a;
    } else if (a == 0 && count > 2) {
        at = 2;
    }
    if (color)
        *color = x[at].color;
    if (x[at].s == x[at].e)
        return 0;                       /* an empty section hides it */
    if (is_date(&x[at])) {
        if (minus && a >= 1.0 / 86400 / 2 && memchr(x[at].s, '[', (size_t)(x[at].e - x[at].s)))
            puts_(&o, "-");             /* [h]:mm of a negative time */
        else if (v->number < 0)
            a = v->number;
        show_date(&o, b->lang, b->epoch, a, &x[at]);
        return o.n;
    }
    if ((x[at].e - x[at].s == 7 && !strncasecmp(x[at].s, "General", 7)) || (x[at].e - x[at].s == 1 && *x[at].s == '@')) {
        general(&o, minus ? -a : a, b->lang);
        return o.n;
    }
    char *start = out;
    if (minus)
        puts_(&o, "-");
    size_t was = o.n;
    show_number(&o, b->lang, a, &x[at]);
    if (minus && n && o.n < n) {        /* "-0.00" is "0.00" */
        int zero = 1;
        for (const char *p = start + was; *p && zero; p++)
            zero = !(*p >= '1' && *p <= '9');
        if (zero && a < 1) {
            memmove(start, start + 1, o.n);
            o.n--;
        }
    }
    return o.n;
}

size_t sh_format(const ShBook *b, double v, const char *format, char *out, size_t n, long *color)
{
    ShValue x = { SH_NUMBER, v, 0, NULL };
    return format_value(b, &x, format ? format : "", out, n, color);
}
