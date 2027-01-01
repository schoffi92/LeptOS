/* tz.c - time zones: the system's zone and POSIX TZ rules. See tz.h. */
#include "tz.h"
#include "fs.h"
#include "rat.h"

/* ---- the files ---------------------------------------------------------- */

/* The first `cap - 1` bytes of the file, 0-terminated; the count, or < 0. */
static int64_t read_file(const char *path, char *buf, size_t cap)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    uint64_t got = 0;
    while (got < cap - 1) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, cap - 1 - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    buf[got] = '\0';
    return (int64_t)got;
}

static int is_digit_c(char c) { return c >= '0' && c <= '9'; }

static void copy(char *out, size_t cap, const char *s, size_t n)
{
    if (!cap)
        return;
    if (n >= cap)
        n = cap - 1;
    for (size_t i = 0; i < n; i++)
        out[i] = s[i];
    out[n] = '\0';
}

int tz_name_ok(const char *name)
{
    size_t n = 0;
    for (; name[n]; n++) {
        char c = name[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '/' || c == '_' || c == '-' || c == '+'))
            return 0;
    }
    return n > 0 && n < TZ_NAME_MAX && name[0] != '/';
}

/* zones.txt is read in pieces (it is about 20 KB): a line at a time. */
int tz_lookup(const char *name, char *rule, size_t cap)
{
    if (!tz_name_ok(name))
        return -1;
    struct fs_stat st;
    int64_t h = fs_open(TZ_ZONES_FILE, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return -1;
    static char buf[4096];
    uint64_t off = 0;
    size_t have = 0, nlen = 0;
    while (name[nlen])
        nlen++;
    int found = -1;
    for (;;) {
        int64_t n = fs_read((uint32_t)h, off, buf + have, sizeof buf - 1 - have);
        if (n > 0) {
            off += (uint64_t)n;
            have += (size_t)n;
        }
        buf[have] = '\0';
        size_t i = 0;
        while (i < have) {
            size_t e = i;
            while (e < have && buf[e] != '\n')
                e++;
            if (e == have && n > 0)
                break;                  /* a line cut off: read more */
            if (buf[i] != '#' && e - i > nlen && buf[i + nlen] == ' ') {
                size_t k = 0;
                while (k < nlen && buf[i + k] == name[k])
                    k++;
                if (k == nlen) {
                    copy(rule, cap, buf + i + nlen + 1, e - i - nlen - 1);
                    found = 0;
                    goto done;
                }
            }
            i = e + 1;
        }
        if (n <= 0)
            break;
        for (size_t k = i; k < have; k++)       /* keep the unfinished line */
            buf[k - i] = buf[k];
        have -= i < have ? i : have;
    }
done:
    fs_close((uint32_t)h);
    return found;
}

void tz_libc_rule(const char *rule, char *out, size_t cap)
{
    size_t n = 0;
    if (!cap)
        return;
    for (const char *s = rule; *s && n + 1 < cap; s++) {
        if (s[0] == '/' && s[1] == '-') {
            out[n++] = '/';
            if (n + 1 < cap)
                out[n++] = '0';
            s += 2;
            while (*s == ':' || is_digit_c(*s))
                s++;
            s--;
            continue;
        }
        out[n++] = *s;
    }
    out[n] = '\0';
}

int tz_system(char *name, size_t name_cap, char *rule, size_t rule_cap)
{
    char text[TZ_NAME_MAX + 8];
    if (read_file(TZ_SYSTEM_FILE, text, sizeof text) > 0) {
        size_t n = 0;
        while (text[n] && text[n] != '\n' && text[n] != '\r' && text[n] != ' ')
            n++;
        text[n] = '\0';
        if (tz_lookup(text, rule, rule_cap) == 0) {
            copy(name, name_cap, text, n);
            return 0;
        }
    }
    copy(name, name_cap, "UTC", 3);
    copy(rule, rule_cap, "UTC0", 4);
    return -1;
}

/* ---- parsing a rule ----------------------------------------------------- */

static int is_digit(char c) { return c >= '0' && c <= '9'; }
static int is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

/* A zone abbreviation: letters ("CET"), or <...> ("<+0330>"). */
static const char *parse_name(const char *s, char *out)
{
    size_t n = 0;
    if (*s == '<') {
        s++;
        while (*s && *s != '>' && n < 11)
            out[n++] = *s++;
        if (*s != '>')
            return 0;
        s++;
    } else {
        while (is_alpha(*s) && n < 11)
            out[n++] = *s++;
    }
    out[n] = '\0';
    return n ? s : 0;
}

/* [+-]hh[:mm[:ss]] as seconds; the text after it, or NULL. */
static const char *parse_time(const char *s, int32_t *secs)
{
    int sign = 1;
    if (*s == '+' || *s == '-')
        sign = *s++ == '-' ? -1 : 1;
    if (!is_digit(*s))
        return 0;
    int32_t part[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++) {
        if (i && *s != ':')
            break;
        if (i)
            s++;
        if (!is_digit(*s))
            return 0;
        while (is_digit(*s))
            part[i] = part[i] * 10 + (*s++ - '0');
    }
    *secs = sign * (part[0] * 3600 + part[1] * 60 + part[2]);
    return s;
}

static const char *parse_number(const char *s, int16_t *v)
{
    if (!is_digit(*s))
        return 0;
    int x = 0;
    while (is_digit(*s))
        x = x * 10 + (*s++ - '0');
    *v = (int16_t)x;
    return s;
}

/* Mm.w.d, Jn or n, then an optional /time (default 2:00). */
static const char *parse_change(const char *s, struct tz_change *c)
{
    c->time = 7200;
    if (*s == 'M') {
        c->kind = 'M';
        if (!(s = parse_number(s + 1, &c->month)) || *s != '.' ||
            !(s = parse_number(s + 1, &c->week)) || *s != '.' ||
            !(s = parse_number(s + 1, &c->day)))
            return 0;
        if (c->month < 1 || c->month > 12 || c->week < 1 || c->week > 5 || c->day > 6)
            return 0;
    } else if (*s == 'J') {
        c->kind = 'J';
        if (!(s = parse_number(s + 1, &c->yday)) || c->yday < 1 || c->yday > 365)
            return 0;
    } else {
        c->kind = 'D';
        if (!(s = parse_number(s, &c->yday)) || c->yday > 365)
            return 0;
    }
    if (*s == '/' && !(s = parse_time(s + 1, &c->time)))
        return 0;
    return s;
}

int tz_parse(const char *rule, struct tz_rule *r)
{
    const char *s = rule;
    int32_t off;
    *r = (struct tz_rule){ 0 };
    if (!(s = parse_name(s, r->std_name)) || !(s = parse_time(s, &off)))
        return -1;
    r->std_offset = -off;               /* POSIX counts west */
    r->dst_offset = r->std_offset;
    if (!*s)
        return 0;
    if (!(s = parse_name(s, r->dst_name)))
        return -1;
    r->has_dst = 1;
    r->dst_offset = r->std_offset + 3600;
    if (*s && *s != ',') {
        if (!(s = parse_time(s, &off)))
            return -1;
        r->dst_offset = -off;
    }
    if (!*s) {                          /* no dates: the US rule, as POSIX suggests */
        r->start = (struct tz_change){ 'M', 3, 2, 0, 0, 7200 };
        r->end = (struct tz_change){ 'M', 11, 1, 0, 0, 7200 };
        return 0;
    }
    if (*s != ',' || !(s = parse_change(s + 1, &r->start)) || *s != ',' ||
        !(s = parse_change(s + 1, &r->end)) || *s)
        return -1;
    return 0;
}

/* ---- computing ---------------------------------------------------------- */

/* Days from 1970-01-01 to y-m-d (H. Hinnant's days_from_civil). */
static int64_t days_from_civil(int64_t y, int m, int d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static int64_t floor_div(int64_t a, int64_t b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

/* The year (proleptic Gregorian) that day number `days` falls in. */
static int64_t year_of(int64_t days)
{
    days += 719468;
    int64_t era = (days >= 0 ? days : days - 146096) / 146097;
    int64_t doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    return yoe + era * 400 + (m <= 2);
}

int64_t tz_unix(int year, int month, int day, int hour, int minute, int second)
{
    return days_from_civil(year, month, day) * 86400 + hour * 3600 + minute * 60 + second;
}

static int leap(int64_t y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }

/* The local moment (seconds since 1970, in local clock time) of a change
   in year y. */
static int64_t change_local(const struct tz_change *c, int64_t y)
{
    int64_t day;
    if (c->kind == 'J') {               /* 1-365, February 29 never counted */
        day = days_from_civil(y, 1, 1) + c->yday - 1;
        if (leap(y) && c->yday >= 60)
            day++;
    } else if (c->kind == 'D') {        /* 0-365, February 29 counted */
        day = days_from_civil(y, 1, 1) + c->yday;
    } else {
        int64_t first = days_from_civil(y, c->month, 1);
        int wd_first = (int)(((first % 7) + 7 + 4) % 7);        /* 1970-01-01 was a Thursday */
        int64_t d = first + ((c->day - wd_first + 7) % 7) + (int64_t)(c->week - 1) * 7;
        int next_m = c->month == 12 ? 1 : c->month + 1;
        int64_t next = days_from_civil(c->month == 12 ? y + 1 : y, next_m, 1);
        while (d >= next)               /* week 5: the last such day */
            d -= 7;
        day = d;
    }
    return day * 86400 + c->time;
}

int32_t tz_offset(const struct tz_rule *r, int64_t utc, int *dst)
{
    if (dst)
        *dst = 0;
    if (!r->has_dst)
        return r->std_offset;
    int64_t y = year_of(floor_div(utc + r->std_offset, 86400));
    /* The start is given in standard time, the end in summer time. */
    int64_t start = change_local(&r->start, y) - r->std_offset;
    int64_t end = change_local(&r->end, y) - r->dst_offset;
    int in;
    if (start < end)
        in = utc >= start && utc < end;         /* the northern half */
    else
        in = !(utc >= end && utc < start);      /* the southern: across the new year */
    if (dst)
        *dst = in;
    return in ? r->dst_offset : r->std_offset;
}

const char *tz_abbrev(const struct tz_rule *r, int dst)
{
    return dst && r->has_dst ? r->dst_name : r->std_name;
}

/* ---- for programs that show times --------------------------------------- */

int64_t tz_local(int64_t utc)
{
    static struct tz_rule zone;
    static int64_t checked = -1;
    int64_t now = sys_clock();
    if (checked < 0 || now - checked > 30000000000ll) {
        char name[TZ_NAME_MAX], rule[TZ_RULE_MAX];
        tz_system(name, sizeof name, rule, sizeof rule);
        if (tz_parse(rule, &zone) < 0)
            tz_parse("UTC0", &zone);
        checked = now;
    }
    return utc + tz_offset(&zone, utc, NULL);
}
