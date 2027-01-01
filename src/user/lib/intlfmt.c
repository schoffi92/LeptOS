/*
 * intlfmt.c - numbers, sizes, dates and times in the user's language: see
 * libintl.h. Part of libintl (lib/intl.c gives the language).
 *
 * The rules are lines of the language's file, /usr/share/system/lang/
 * <code>.txt (src/lang), beside its name= line:
 *
 *   decimal=,                      the decimal mark
 *   thousands=.                    between groups of three digits
 *                                  (\s: a space, as French and Hungarian
 *                                  have it)
 *   size_units=B,KiB,MiB,GiB,TiB   for intl_size
 *   date=%d.%m.%Y                  %x       the patterns: intl_strftime's
 *   date_long=%A, %-d. %B %Y       %L       codes
 *   time=%H:%M:%S                  %X
 *   time_short=%H:%M               %R
 *   am=  pm=                       %p (empty where the day has 24 hours)
 *   first_weekday=1                0 Sunday, 1 Monday
 *   months=Januar,Februar,...      12 names, then their short forms in
 *   months_short=Jan.,Feb.,...     months_short; the weekdays, from Sunday,
 *   days=Sonntag,Montag,...        in days and days_short
 *   days_short=So,Mo,...
 *
 * The user can have the clock's other way of counting hours: HOURS=12 or
 * HOURS=24 in the locale file (userdir.h; Settings > Date and Time) sets
 * time and time_short to %-I:%M:%S %p and %-I:%M %p (AM and PM where the
 * language has none), or to %H:%M:%S and %H:%M. intl_set_hours overrides
 * the file.
 *
 * A value is the whole rest of its line, and \s in it is a space (a space
 * at the end of a line is easily lost). A language without a file, or a line its file lacks, gets en_US's. For
 * a bare language ("de", from LANGUAGE) the file de_DE.txt is used; for a
 * country without one ("de_AT"), too.
 *
 * The file is read the first time a rule is needed, and again after
 * intl_set_language.
 */

#ifdef INTL_HOST
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#else
#include "rat.h"
#include "fs.h"
#include "userdir.h"
#endif
#include "libintl.h"

#define INTL_HIDDEN __attribute__((visibility("hidden")))
extern INTL_HIDDEN unsigned intl_generation;
#ifndef INTL_HOST
INTL_HIDDEN const char *intl_env(const char *name);
#endif

#define FILE_MAX 4096

struct rules {
    const char *decimal, *thousands;
    const char *date, *date_long, *time, *time_short, *am, *pm;
    const char *units[5];
    const char *months[12], *months_short[12], *days[7], *days_short[7];
    int first_weekday;
};

static const struct rules en_US = {
    ".", ",",
    "%m/%d/%Y", "%A, %B %-d, %Y", "%-I:%M:%S %p", "%-I:%M %p", "AM", "PM",
    { "B", "KiB", "MiB", "GiB", "TiB" },
    { "January", "February", "March", "April", "May", "June", "July", "August", "September",
      "October", "November", "December" },
    { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" },
    { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" },
    { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" },
    0,
};

static struct rules rules;
static char text[FILE_MAX];             /* the file; the rules point into it */
static int loaded;
static unsigned loaded_generation;
static int hours_set;                   /* intl_set_hours: 0, 12 or 24 */

/* ---- reading the language's file ---- */

static int starts(const char *s, const char *prefix, const char **rest)
{
    while (*prefix)
        if (*s++ != *prefix++)
            return 0;
    *rest = s;
    return 1;
}

/* The file at path into text, 0-terminated; 0 if there is none. */
static int read_text(const char *path)
{
    size_t got = 0;
#ifdef INTL_HOST
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    got = fread(text, 1, FILE_MAX - 1, f);
    fclose(f);
#else
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    while (got < FILE_MAX - 1) {
        int64_t n = fs_read((uint32_t)h, got, text + got, FILE_MAX - 1 - got);
        if (n <= 0)
            break;
        got += (size_t)n;
    }
    fs_close((uint32_t)h);
#endif
    text[got] = '\0';
    return 1;
}

static const char *lang_dir(void)
{
#ifdef INTL_HOST
    const char *d = getenv("INTL_LANG_DIR");      /* tools/intl-check: src/lang */
    return d ? d : "src/lang";
#else
    return LANG_DIR;
#endif
}

/* <dir>/<code>.txt; for "de" (or a "de_AT" without a file) de_DE.txt. */
static int read_language(const char *code)
{
    char path[200];
    size_t k = 0;
    const char *dir = lang_dir();
    while (*dir && k < 150)
        path[k++] = *dir++;
    path[k++] = '/';
    size_t start = k, base = 0;
    while (code[base] && code[base] != '_' && base < 8)
        base++;
    for (size_t i = 0; code[i] && i < 24; i++)
        path[k++] = code[i];
    path[k] = '\0';
    char *end = path + k;
    for (const char *s = ".txt"; *s; s++)
        *end++ = *s;
    *end = '\0';
    if (read_text(path))
        return 1;
    /* de_DE: the language, then the same letters in capitals. */
    k = start + base;
    path[k++] = '_';
    for (size_t i = 0; i < base; i++) {
        char c = code[i];
        path[k++] = c >= 'a' && c <= 'z' ? (char)(c - 32) : c;
    }
    for (const char *s = ".txt"; *s; s++)
        path[k++] = *s;
    path[k] = '\0';
    return read_text(path);
}

/* Split the comma-separated list at v (in text) into n entries. */
static void list(char *v, const char **out, int n)
{
    const char *got[12];
    int k = 0;
    got[k++] = v;
    for (; *v && k < n; v++)
        if (*v == ',') {
            *v = '\0';
            got[k++] = v + 1;
        }
    if (k == n)                         /* only a whole list replaces en_US's */
        for (int i = 0; i < n; i++)
            out[i] = got[i];
}

/* 12 or 24: intl_set_hours's, else the locale file's HOURS; 0 for the
   language's own way. */
static int hours_wanted(void)
{
    if (hours_set)
        return hours_set;
#ifndef INTL_HOST
    char v[8];
    if (user_locale_get(intl_env("LOCALAPPDATA"), "HOURS", v, sizeof v)) {
        if (v[0] == '1' && v[1] == '2' && !v[2])
            return 12;
        if (v[0] == '2' && v[1] == '4' && !v[2])
            return 24;
    }
#endif
    return 0;
}

static void apply_hours(void)
{
    int h = hours_wanted();
    if (h == 24) {
        rules.time = "%H:%M:%S";
        rules.time_short = "%H:%M";
    } else if (h == 12) {
        rules.time = "%-I:%M:%S %p";
        rules.time_short = "%-I:%M %p";
        if (!rules.am[0] || !rules.pm[0]) {
            rules.am = "AM";
            rules.pm = "PM";
        }
    }
}

void intl_set_hours(int hours)
{
    hours_set = hours == 12 || hours == 24 ? hours : 0;
    loaded = 0;
}

static void parse_rules(void);

static void load(void)
{
    if (loaded && loaded_generation == intl_generation)
        return;
    loaded = 1;
    loaded_generation = intl_generation;
    rules = en_US;
    if (read_language(intl_language()))
        parse_rules();
    apply_hours();
}

/* The language's file (in text) into rules. */
static void parse_rules(void)
{
    /* Cut the text into lines; each value is the rest of its line. */
    char *p = text;
    while (*p) {
        char *line = p;
        while (*p && *p != '\n')
            p++;
        if (*p)
            *p++ = '\0';
        size_t n = 0;
        while (line[n])
            n++;
        if (n && line[n - 1] == '\r')
            line[--n] = '\0';
        /* \s: a space. */
        char *w = line;
        for (char *r = line; *r; r++)
            if (r[0] == '\\' && r[1] == 's') {
                *w++ = ' ';
                r++;
            } else {
                *w++ = *r;
            }
        *w = '\0';
        const char *v;
        if (line[0] == '#')
            continue;
        else if (starts(line, "decimal=", &v))
            rules.decimal = v;
        else if (starts(line, "thousands=", &v))
            rules.thousands = v;
        else if (starts(line, "date=", &v))
            rules.date = v;
        else if (starts(line, "date_long=", &v))
            rules.date_long = v;
        else if (starts(line, "time=", &v))
            rules.time = v;
        else if (starts(line, "time_short=", &v))
            rules.time_short = v;
        else if (starts(line, "am=", &v))
            rules.am = v;
        else if (starts(line, "pm=", &v))
            rules.pm = v;
        else if (starts(line, "first_weekday=", &v))
            rules.first_weekday = v[0] == '1';
        else if (starts(line, "size_units=", &v))
            list((char *)v, rules.units, 5);
        else if (starts(line, "months=", &v))
            list((char *)v, rules.months, 12);
        else if (starts(line, "months_short=", &v))
            list((char *)v, rules.months_short, 12);
        else if (starts(line, "days=", &v))
            list((char *)v, rules.days, 7);
        else if (starts(line, "days_short=", &v))
            list((char *)v, rules.days_short, 7);
    }
}

/* ---- writing ---- */

struct out {
    char *buf;
    size_t size, len;
};

static void put(struct out *o, const char *s)
{
    for (; *s; s++)
        if (o->len + 1 < o->size)
            o->buf[o->len++] = *s;
    if (o->size)
        o->buf[o->len < o->size ? o->len : o->size - 1] = '\0';
}

/* v in decimal, at least `width` digits. */
static void put_uint(struct out *o, unsigned long long v, int width)
{
    char d[24];
    int n = 0;
    do {
        d[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    while (n < width)
        d[n++] = '0';
    char s[25];
    for (int i = 0; i < n; i++)
        s[i] = d[n - 1 - i];
    s[n] = '\0';
    put(o, s);
}

/* v with the thousands separator between groups of three. */
static void put_grouped(struct out *o, unsigned long long v)
{
    char d[24];
    int n = 0;
    do {
        d[n++] = (char)('0' + v % 10);
        v /= 10;
    } while (v);
    for (int i = n - 1; i >= 0; i--) {
        char c[2] = { d[i], 0 };
        put(o, c);
        if (i > 0 && i % 3 == 0)
            put(o, rules.thousands);
    }
}

static struct out start(char *buf, size_t size)
{
    struct out o = { buf, size, 0 };
    if (size)
        buf[0] = '\0';
    return o;
}

char *intl_number(char *buf, size_t size, long long value)
{
    load();
    struct out o = start(buf, size);
    unsigned long long m = (unsigned long long)value;
    if (value < 0) {
        put(&o, "-");
        m = 0 - m;
    }
    put_grouped(&o, m);
    return buf;
}

char *intl_fixed(char *buf, size_t size, long long value, int decimals)
{
    load();
    struct out o = start(buf, size);
    unsigned long long m = (unsigned long long)value, scale = 1;
    if (decimals < 0)
        decimals = 0;
    if (decimals > 18)
        decimals = 18;
    for (int i = 0; i < decimals; i++)
        scale *= 10;
    if (value < 0) {
        put(&o, "-");
        m = 0 - m;
    }
    put_grouped(&o, m / scale);
    if (decimals) {
        put(&o, rules.decimal);
        put_uint(&o, m % scale, decimals);
    }
    return buf;
}

char *intl_size(char *buf, size_t size, unsigned long long bytes)
{
    load();
    struct out o = start(buf, size);
    int u = 0;
    unsigned long long div = 1;
    while (u < 4 && bytes >= div * 1024) {
        div *= 1024;
        u++;
    }
    if (u == 0) {
        put_grouped(&o, bytes);
    } else {
        /* Tenths, rounded: one decimal below 100, none above. */
        unsigned long long tenths = bytes / div * 10 + (bytes % div * 10 + div / 2) / div;
        if (tenths < 1000) {
            put_uint(&o, tenths / 10, 1);
            put(&o, rules.decimal);
            put_uint(&o, tenths % 10, 1);
        } else {
            put_grouped(&o, (tenths + 5) / 10);
        }
    }
    put(&o, " ");
    put(&o, rules.units[u]);
    return buf;
}

int intl_first_weekday(void)
{
    load();
    return rules.first_weekday;
}

int intl_weekday(int year, int month, int day)
{
    /* Sakamoto's method: January and February count as months of the
       year before, so the leap day comes last. */
    static const int offset[12] = { 0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4 };
    if (month < 1 || month > 12)
        return 0;
    if (month < 3)
        year--;
    return (year + year / 4 - year / 100 + year / 400 + offset[month - 1] + day) % 7;
}

void intl_time_from_unix(unsigned long long seconds, struct intl_time *t)
{
    /* Howard Hinnant's civil_from_days. */
    long long z = (long long)(seconds / 86400) + 719468;
    long long era = z / 146097;
    long long doe = z - era * 146097;
    long long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    long long mp = (5 * doy + 2) / 153;
    t->day = (int)(doy - (153 * mp + 2) / 5 + 1);
    t->month = (int)(mp < 10 ? mp + 3 : mp - 9);
    t->year = (int)(yoe + era * 400 + (t->month <= 2));
    unsigned long long s = seconds % 86400;
    t->hour = (int)(s / 3600);
    t->minute = (int)(s / 60 % 60);
    t->second = (int)(s % 60);
}

static void format(struct out *o, const char *f, const struct intl_time *t, int depth)
{
    for (; *f; f++) {
        if (*f != '%' || !f[1]) {
            char c[2] = { *f, 0 };
            put(o, c);
            continue;
        }
        f++;
        int pad = 2;
        if (*f == '-' && f[1]) {
            pad = 1;
            f++;
        }
        int m = t->month >= 1 && t->month <= 12 ? t->month - 1 : 0;
        int wd = intl_weekday(t->year, t->month, t->day);
        switch (*f) {
        case 'Y': put_uint(o, (unsigned)t->year, 1); break;
        case 'y': put_uint(o, (unsigned)t->year % 100, pad); break;
        case 'm': put_uint(o, (unsigned)t->month, pad); break;
        case 'd': put_uint(o, (unsigned)t->day, pad); break;
        case 'H': put_uint(o, (unsigned)t->hour, pad); break;
        case 'I': put_uint(o, (unsigned)(t->hour % 12 ? t->hour % 12 : 12), pad); break;
        case 'M': put_uint(o, (unsigned)t->minute, pad); break;
        case 'S': put_uint(o, (unsigned)t->second, pad); break;
        case 'p': put(o, t->hour < 12 ? rules.am : rules.pm); break;
        case 'B': put(o, rules.months[m]); break;
        case 'b': put(o, rules.months_short[m]); break;
        case 'A': put(o, rules.days[wd]); break;
        case 'a': put(o, rules.days_short[wd]); break;
        case '%': put(o, "%"); break;
        /* The language's own patterns (not inside one another). */
        case 'x': if (!depth) format(o, rules.date, t, 1); break;
        case 'L': if (!depth) format(o, rules.date_long, t, 1); break;
        case 'X': if (!depth) format(o, rules.time, t, 1); break;
        case 'R': if (!depth) format(o, rules.time_short, t, 1); break;
        default: {
            char c[3] = { '%', *f, 0 };
            put(o, c);
        }
        }
    }
}

char *intl_strftime(char *buf, size_t size, const char *fmt, const struct intl_time *t)
{
    load();
    struct out o = start(buf, size);
    format(&o, fmt, t, 0);
    /* An empty %p at the end (a 24-hour language) leaves no space behind. */
    while (o.len && buf[o.len - 1] == ' ')
        buf[--o.len] = '\0';
    return buf;
}

char *intl_date(char *buf, size_t size, const struct intl_time *t)
{
    return intl_strftime(buf, size, "%x", t);
}

char *intl_date_long(char *buf, size_t size, const struct intl_time *t)
{
    return intl_strftime(buf, size, "%L", t);
}

char *intl_time_str(char *buf, size_t size, const struct intl_time *t, int seconds)
{
    return intl_strftime(buf, size, seconds ? "%X" : "%R", t);
}
