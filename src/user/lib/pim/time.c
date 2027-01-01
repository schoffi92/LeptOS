/*
 * time.c - iCalendar's times: days, clocks in a zone, moments. The zones
 * are the system's (lib/tz.c, in libc.so); one it does not know by name is
 * taken from the file's own VTIMEZONE.
 */
#include <ctype.h>
#include <pthread.h>

#include "../tz.h"
#include "pim_in.h"

/* Microsoft's names, which Outlook and Exchange write. */
static const char *const windows[][2] = {
    { "Dateline Standard Time", "Etc/GMT+12" }, { "Hawaiian Standard Time", "Pacific/Honolulu" }, { "Alaskan Standard Time", "America/Anchorage" },
    { "Pacific Standard Time", "America/Los_Angeles" }, { "US Mountain Standard Time", "America/Phoenix" }, { "Mountain Standard Time", "America/Denver" },
    { "Central Standard Time", "America/Chicago" }, { "Eastern Standard Time", "America/New_York" }, { "Atlantic Standard Time", "America/Halifax" },
    { "Newfoundland Standard Time", "America/St_Johns" }, { "E. South America Standard Time", "America/Sao_Paulo" }, { "Argentina Standard Time", "America/Argentina/Buenos_Aires" },
    { "UTC", "UTC" }, { "GMT Standard Time", "Europe/London" }, { "Greenwich Standard Time", "Atlantic/Reykjavik" },
    { "W. Europe Standard Time", "Europe/Berlin" }, { "Central Europe Standard Time", "Europe/Budapest" }, { "Romance Standard Time", "Europe/Paris" },
    { "Central European Standard Time", "Europe/Warsaw" }, { "GTB Standard Time", "Europe/Bucharest" }, { "E. Europe Standard Time", "Europe/Chisinau" },
    { "FLE Standard Time", "Europe/Kiev" }, { "Turkey Standard Time", "Europe/Istanbul" }, { "Israel Standard Time", "Asia/Jerusalem" },
    { "Egypt Standard Time", "Africa/Cairo" }, { "South Africa Standard Time", "Africa/Johannesburg" }, { "Russian Standard Time", "Europe/Moscow" },
    { "Arab Standard Time", "Asia/Riyadh" }, { "Arabian Standard Time", "Asia/Dubai" }, { "Iran Standard Time", "Asia/Tehran" },
    { "Pakistan Standard Time", "Asia/Karachi" }, { "India Standard Time", "Asia/Kolkata" }, { "SE Asia Standard Time", "Asia/Bangkok" },
    { "China Standard Time", "Asia/Shanghai" }, { "Singapore Standard Time", "Asia/Singapore" }, { "Taipei Standard Time", "Asia/Taipei" },
    { "Tokyo Standard Time", "Asia/Tokyo" }, { "Korea Standard Time", "Asia/Seoul" }, { "AUS Eastern Standard Time", "Australia/Sydney" },
    { "E. Australia Standard Time", "Australia/Brisbane" }, { "W. Australia Standard Time", "Australia/Perth" }, { "New Zealand Standard Time", "Pacific/Auckland" },
};

/* ---- Zones --------------------------------------------------------------------- */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;        /* tz_lookup has one buffer */
static struct known { char name[64]; int found; struct tz_rule rule; } known[24];
static int nknown;

static int look(const char *name, struct tz_rule *r)
{
    char text[TZ_RULE_MAX];
    int found = -1, i;
    pthread_mutex_lock(&lock);
    for (i = 0; i < nknown && i < 24; i++)
        if (!strcmp(known[i].name, name)) break;
    if (i < nknown && i < 24) {
        found = known[i].found;
        *r = known[i].rule;
    } else {
        if (tz_lookup(name, text, sizeof text) == 0 && tz_parse(text, r) == 0) found = 0;
        struct known *k = &known[nknown++ % 24];
        if (nknown >= 48) nknown -= 24;         /* (all 24 are in use from the first 24 on) */
        snprintf(k->name, sizeof k->name, "%s", name);
        k->found = found;
        if (!found) k->rule = *r;
    }
    pthread_mutex_unlock(&lock);
    return found;
}

/* +hhmm[ss] */
static int offset(const char *s)
{
    int sign = *s == '-' ? -1 : 1, v = 0, n = 0;
    if (*s == '+' || *s == '-') s++;
    for (; isdigit((unsigned char)*s) && n < 6; s++, n++) v = v * 10 + (*s - '0');
    if (n <= 4) v *= 100;
    return sign * (v / 10000 * 3600 + v / 100 % 100 * 60 + v % 100);
}

static int change_of(const PimNode *n, struct tz_change *c)
{
    PimRule r;
    PimTime t;
    if (pim_rule(pim_value(n, "RRULE"), &r) != 0 || pim_time(pim_prop(n, "DTSTART"), &t) != 0)
        return -1;
    int y, m, d;
    pim_date(t.clock, &y, &m, &d);
    memset(c, 0, sizeof *c);
    c->kind = 'M';
    c->month = r.nmonth ? r.month[0] : (int16_t)m;
    c->time = (int32_t)(((t.clock % 86400) + 86400) % 86400);
    if (r.nday) {
        int nth = r.day[0].nth;
        if (!nth && r.nmday) nth = r.mday[0] > 0 ? (r.mday[0] + 6) / 7 : -1;    /* BYDAY=SU;BYMONTHDAY=8,9,... */
        c->week = (int16_t)(nth < 0 ? 5 : nth ? nth : 1);
        c->day = (int16_t)((r.day[0].day + 1) % 7);
    } else {
        c->week = (int16_t)((d + 6) / 7);
        c->day = (int16_t)((pim_weekday(t.clock) + 1) % 7);
    }
    return c->week <= 5 ? 0 : -1;
}

/* The rule in force last, of the file's own description. */
static int described(const PimNode *cal, const char *name, struct tz_rule *r)
{
    const PimNode *z = pim_child(cal, "VTIMEZONE"), *last[2] = { NULL, NULL };
    while (z && strcmp(pim_value(z, "TZID"), name)) z = pim_next(z, "VTIMEZONE");
    if (!z)
        return -1;
    for (const PimNode *c = z->child; c; c = c->next) {
        int k = !strcmp(c->name, "DAYLIGHT");
        if (!k && strcmp(c->name, "STANDARD")) continue;
        if (!last[k] || strcmp(pim_value(c, "DTSTART"), pim_value(last[k], "DTSTART")) >= 0) last[k] = c;
    }
    if (!last[0]) last[0] = last[1];
    if (!last[0])
        return -1;
    memset(r, 0, sizeof *r);
    r->std_offset = r->dst_offset = offset(pim_value(last[0], "TZOFFSETTO"));
    if (last[1] && last[1] != last[0] && change_of(last[0], &r->end) == 0 && change_of(last[1], &r->start) == 0) {
        r->has_dst = 1;
        r->dst_offset = offset(pim_value(last[1], "TZOFFSETTO"));
    }
    return 0;
}

const char *pim_here(void)
{
    static char name[TZ_NAME_MAX];
    char rule[TZ_RULE_MAX];
    pthread_mutex_lock(&lock);
    if (!*name) tz_system(name, sizeof name, rule, sizeof rule);
    pthread_mutex_unlock(&lock);
    return name;
}

static void zone(const PimNode *cal, const char *name, struct tz_rule *r)
{
    if (!name || !*name) name = pim_here();
    if (!strcmp(name, "UTC") || !strcmp(name, "GMT") || !strcmp(name, "Etc/UTC")) {
        memset(r, 0, sizeof *r);
        return;
    }
    if (look(name, r) == 0)
        return;
    for (size_t i = 0; i < sizeof windows / sizeof *windows; i++)
        if (!strcmp(windows[i][0], name) && look(windows[i][1], r) == 0) return;
    while (cal && cal->parent && strcmp(cal->name, "VCALENDAR")) cal = cal->parent;
    if (described(cal, name, r) == 0)
        return;
    /* "/freeassociation.sourceforge.net/Europe/Budapest" */
    for (const char *s = strchr(name, '/'); s; s = strchr(s + 1, '/'))
        if (look(s + 1, r) == 0) return;
    if (look(pim_here(), r) != 0) memset(r, 0, sizeof *r);
}

/* A clock's reading as a moment. Shown twice (the clock is set back): the
   first; skipped (set forward): as if it had not been. */
static int64_t to_moment(const struct tz_rule *r, int64_t clock)
{
    if (!r->has_dst)
        return clock - r->std_offset;
    int32_t hi = r->std_offset > r->dst_offset ? r->std_offset : r->dst_offset, lo = r->std_offset + r->dst_offset - hi;
    if (tz_offset(r, clock - hi, NULL) == hi) return clock - hi;
    return clock - lo;
}

int64_t pim_moment(const PimNode *cal, const PimTime *t)
{
    struct tz_rule r;
    zone(cal, t->date ? "" : t->zone, &r);
    return to_moment(&r, t->clock);
}

int64_t pim_from_clock(int64_t clock, const char *name)
{
    struct tz_rule r;
    zone(NULL, name, &r);
    return to_moment(&r, clock);
}

int64_t pim_clock(int64_t moment, const char *name) { return pim_clock_in(NULL, moment, name); }

int64_t pim_clock_in(const PimNode *cal, int64_t moment, const char *name)
{
    struct tz_rule r;
    zone(cal, name, &r);
    return moment + tz_offset(&r, moment, NULL);
}

/* ---- Dates ------------------------------------------------------------------------ */

static int64_t floor_div(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

void pim_date(int64_t clock, int *year, int *month, int *day)
{
    int64_t days = floor_div(clock, 86400) + 719468, era = floor_div(days, 146097), doe = days - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int m = (int)(mp < 10 ? mp + 3 : mp - 9);
    if (year) *year = (int)(yoe + era * 400 + (m <= 2));
    if (month) *month = m;
    if (day) *day = (int)(doy - (153 * mp + 2) / 5 + 1);
}

int64_t pim_day(int year, int month, int day)
{
    int64_t m = (int64_t)year * 12 + month - 1;
    return tz_unix((int)floor_div(m, 12), (int)(m - floor_div(m, 12) * 12) + 1, 1, 0, 0, 0) + ((int64_t)day - 1) * 86400;
}

int pim_weekday(int64_t clock)
{
    int64_t d = floor_div(clock, 86400) + 3;            /* 1970-01-01 was a Thursday */
    return (int)(d - floor_div(d, 7) * 7);
}

/* ---- As written ---------------------------------------------------------------------- */

static int digits(const char *s, int n)
{
    int v = 0;
    for (int i = 0; i < n; i++) {
        if (!isdigit((unsigned char)s[i])) return -1;
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

int pim_time_parse(const char *s, const char *z, PimTime *t)
{
    memset(t, 0, sizeof *t);
    int dash = strlen(s) >= 10 && s[4] == '-' && s[7] == '-';   /* vCard's 1980-05-17 */
    int y = digits(s, 4), m = y < 0 ? -1 : digits(s + 4 + dash, 2), d = m < 0 ? -1 : digits(s + 6 + 2 * dash, 2);
    if (y < 1 || m < 1 || m > 12 || d < 1 || d > 31)
        return -1;
    s += 8 + 2 * dash;
    t->clock = tz_unix(y, m, d, 0, 0, 0);
    if (*s != 'T') {
        t->date = 1;
        return 0;
    }
    int h = digits(++s, 2), mi, se;
    int colon = h >= 0 && s[2] == ':';
    mi = h < 0 ? -1 : digits(s + 2 + colon, 2);
    if (h < 0 || h > 24 || mi < 0 || mi > 59)
        return -1;
    s += 4 + colon;
    if (*s == ':') s++;
    se = digits(s, 2);
    if (se < 0) se = 0;
    else s += 2;
    t->clock += h * 3600 + mi * 60 + (se > 59 ? 59 : se);
    snprintf(t->zone, sizeof t->zone, "%s", *s == 'Z' ? "UTC" : z ? z : "");
    return 0;
}

int pim_time(const PimProp *p, PimTime *t)
{
    return p ? pim_time_parse(p->value, pim_param(p, "TZID"), t) : -1;
}

static void put_change(PimNode *z, const char *name, const struct tz_change *c, int from, int to, const char *abbrev)
{
    static const char *const days[] = { "SU", "MO", "TU", "WE", "TH", "FR", "SA" };
    PimNode *n = pim_new(z, name);
    char t[80];
    int time = c ? c->time : 0;
    if (time < 0) time = 0;                     /* (Greenland: an hour before midnight) */
    if (time > 86399) time = 86399;
    if (c) {
        /* The first such day from 1970 on. */
        int64_t first = pim_day(1970, c->month, 1);
        int wd = (c->day + 6) % 7, d = 1 + (wd - pim_weekday(first) + 7) % 7 + (c->week - 1) * 7, y, m, dd;
        int64_t day = pim_day(1970, c->month, d);
        pim_date(day, &y, &m, &dd);
        if (m != c->month) pim_date(day - 7 * 86400, &y, &m, &dd);
        snprintf(t, sizeof t, "1970%02d%02dT%02d%02d%02d", m, dd, time / 3600, time / 60 % 60, time % 60);
        pim_add(n, "DTSTART", t);
        snprintf(t, sizeof t, "FREQ=YEARLY;BYMONTH=%d;BYDAY=%d%s", c->month, c->week == 5 ? -1 : c->week, days[c->day]);
        pim_add(n, "RRULE", t);
    } else pim_add(n, "DTSTART", "19700101T000000");
    for (int i = 0; i < 2; i++) {
        int o = i ? to : from, a = o < 0 ? -o : o;
        snprintf(t, sizeof t, "%c%02d%02d", o < 0 ? '-' : '+', a / 3600 % 24, a / 60 % 60);
        pim_add(n, i ? "TZOFFSETTO" : "TZOFFSETFROM", t);
    }
    if (*abbrev) pim_add(n, "TZNAME", abbrev);
}

/* A calendar describes the zones it uses. */
static void describe(PimNode *cal, const char *name)
{
    struct tz_rule r;
    for (PimNode *z = pim_child(cal, "VTIMEZONE"); z; z = pim_next(z, "VTIMEZONE"))
        if (!strcmp(pim_value(z, "TZID"), name)) return;
    if (look(name, &r) != 0 || (r.has_dst && (r.start.kind != 'M' || r.end.kind != 'M')))
        return;
    PimNode *z = pim_new(NULL, "VTIMEZONE");
    if (!z)
        return;
    pim_add(z, "TZID", name);
    put_change(z, "STANDARD", r.has_dst ? &r.end : NULL, r.has_dst ? r.dst_offset : r.std_offset, r.std_offset, r.std_name);
    if (r.has_dst) put_change(z, "DAYLIGHT", &r.start, r.std_offset, r.dst_offset, r.dst_name);
    /* Before the events. */
    z->parent = cal;
    z->next = cal->child;
    cal->child = z;
}

static void time_text(const PimTime *t, char out[32])
{
    int y, m, d, s = (int)(((t->clock % 86400) + 86400) % 86400);
    pim_date(t->clock, &y, &m, &d);
    if (t->date) snprintf(out, 32, "%04d%02d%02d", y, m, d);
    else snprintf(out, 32, "%04d%02d%02dT%02d%02d%02d%s", y, m, d, s / 3600, s / 60 % 60, s % 60, strcmp(t->zone, "UTC") ? "" : "Z");
}

PimProp *pim_set_time(PimNode *n, const char *name, const PimTime *t)
{
    char s[32];
    time_text(t, s);
    PimProp *p = pim_set(n, name, s);
    int named = !t->date && *t->zone && strcmp(t->zone, "UTC");
    pim_set_param(p, "VALUE", t->date ? "DATE" : NULL);
    pim_set_param(p, "TZID", named ? t->zone : NULL);
    PimNode *cal = n;
    while (cal && strcmp(cal->name, "VCALENDAR")) cal = cal->parent;
    if (named && cal) describe(cal, t->zone);
    return p;
}

int pim_duration(const char *s, int64_t *seconds)
{
    int sign = *s == '-' ? -1 : 1, any = 0;
    int64_t sum = 0;
    if (*s == '-' || *s == '+') s++;
    if (*s++ != 'P')
        return -1;
    for (; *s; s++) {
        if (*s == 'T') continue;
        int64_t v = 0;
        if (!isdigit((unsigned char)*s))
            return -1;
        while (isdigit((unsigned char)*s)) {
            if (v < 100000000) v = v * 10 + (*s - '0');
            s++;
        }
        int u = *s == 'W' ? 604800 : *s == 'D' ? 86400 : *s == 'H' ? 3600 : *s == 'M' ? 60 : *s == 'S' ? 1 : 0;
        if (!u)
            return -1;
        sum += v * u;
        any = 1;
    }
    *seconds = sign * sum;
    return any ? 0 : -1;
}
