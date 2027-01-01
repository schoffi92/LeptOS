/*
 * recur.c - events: when they are, those that repeat, their exceptions and
 * alarms.
 *
 * A rule is gone through period by period (a year, a month, a week, a
 * day): the days it means in one, then the times on them, in order; then
 * BYSETPOS picks. All by the clock of the event's own zone; only the result
 * becomes moments, so that "each Monday at 9" stays at 9 in summer.
 */
#include <ctype.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>

#include "pim_in.h"

#define DAY 86400
#define MOST_PERIODS 2000000            /* gone through for one question */

/* ---- The rule --------------------------------------------------------------------- */

static int day_name(const char *s)
{
    static const char names[] = "MOTUWETHFRSASU";
    for (int i = 0; i < 7; i++)
        if (toupper((unsigned char)s[0]) == names[i * 2] && toupper((unsigned char)s[1]) == names[i * 2 + 1]) return i;
    return -1;
}

int pim_rule(const char *s, PimRule *r)
{
    memset(r, 0, sizeof *r);
    r->interval = 1;
    if (!*s)
        return -1;
    while (*s) {
        size_t n = strcspn(s, ";"), k = strcspn(s, "=;");
        char v[1024];
        const char *part = s;
        if (k >= n || n - k >= sizeof v)
            return -1;
        snprintf(v, sizeof v, "%.*s", (int)(n - k - 1), s + k + 1);
        s += n + (s[n] == ';');
#define IS(name) (k == sizeof name - 1 && !strncasecmp(part, name, k))
        if (IS("FREQ")) {
            static const char *const f[] = { "YEARLY", "MONTHLY", "WEEKLY", "DAILY", "HOURLY", "MINUTELY" };
            for (int i = 0; i < 6; i++)
                if (!strcasecmp(v, f[i])) r->freq = "YMWDHm"[i];
        } else if (IS("INTERVAL")) r->interval = atoi(v);
        else if (IS("COUNT")) {
            r->count = atoi(v);
            if (r->count < 1) return -1;
        } else if (IS("UNTIL")) {
            if (pim_time_parse(v, "", &r->until) != 0) return -1;
            r->has_until = 1;
        } else if (IS("WKST")) {
            r->wkst = day_name(v);
            if (r->wkst < 0) return -1;
        } else if (IS("BYDAY")) {
            for (char *left, *p = strtok_r(v, ",", &left); p; p = strtok_r(NULL, ",", &left)) {
                char *e;
                long nth = strtol(p, &e, 10);
                int d = strlen(e) == 2 ? day_name(e) : -1;
                if (d < 0 || nth < -53 || nth > 53 || r->nday >= 56) return -1;
                r->day[r->nday].nth = (int)nth;
                r->day[r->nday++].day = d;
            }
        } else {
#define LIST(name, array, count, lo, hi) \
            if (IS(name)) { \
                for (char *left, *p = strtok_r(v, ",", &left); p; p = strtok_r(NULL, ",", &left)) { \
                    char *e; \
                    long x = strtol(p, &e, 10); \
                    if (*e || x < (lo) || x > (hi) || (!x && (lo) < 0) || (size_t)r->count >= sizeof r->array / sizeof *r->array) return -1; \
                    r->array[r->count++] = (__typeof__(*r->array))x; \
                } \
            }
            LIST("BYMONTH", month, nmonth, 1, 12)
            else LIST("BYMONTHDAY", mday, nmday, -31, 31)
            else LIST("BYYEARDAY", yday, nyday, -366, 366)
            else LIST("BYWEEKNO", week, nweek, -53, 53)
            else LIST("BYSETPOS", pos, npos, -366, 366)
            else LIST("BYHOUR", hour, nhour, 0, 23)
            else LIST("BYMINUTE", minute, nminute, 0, 59)
            /* BYSECOND and what is no part of the standard: left out */
        }
    }
    return r->freq && r->interval > 0 && r->interval < 100000 ? 0 : -1;
}

static int days_in(int y, int m) { return (int)((pim_day(y, m + 1, 1) - pim_day(y, m, 1)) / DAY); }

static int month_ok(const PimRule *r, int m)
{
    for (int i = 0; i < r->nmonth; i++)
        if (r->month[i] == m) return 1;
    return !r->nmonth;
}

static int mday_ok(const PimRule *r, int y, int m, int d)
{
    int n = days_in(y, m);
    for (int i = 0; i < r->nmday; i++)
        if (r->mday[i] == d || r->mday[i] + n + 1 == d) return 1;
    return !r->nmday;
}

static int wday_ok(const PimRule *r, int64_t day)
{
    int w = pim_weekday(day);
    for (int i = 0; i < r->nday; i++)
        if (r->day[i].day == w) return 1;
    return !r->nday;
}

/* BYDAY within a month or a year, from..to (its days): 2TU is the second one. */
static int nth_ok(const PimRule *r, int64_t day, int64_t from, int64_t to)
{
    int w = pim_weekday(day), up = (int)((day - from) / DAY) / 7 + 1, down = (int)((to - day) / DAY - 1) / 7 + 1;
    for (int i = 0; i < r->nday; i++)
        if (r->day[i].day == w && (!r->day[i].nth || r->day[i].nth == up || r->day[i].nth == -down)) return 1;
    return !r->nday;
}

/* The first day of the year's week 1: that with four of its days in it. */
static int64_t week_one(int y, int wkst)
{
    int64_t jan4 = pim_day(y, 1, 4);
    return jan4 - (int64_t)((pim_weekday(jan4) - wkst + 7) % 7) * DAY;
}

static int week_ok(const PimRule *r, int64_t day, int y)
{
    int64_t one = week_one(y, r->wkst), next = week_one(y + 1, r->wkst);
    if (day < one || day >= next)
        return 0;
    int w = (int)((day - one) / DAY / 7) + 1, n = (int)((next - one) / DAY / 7);
    for (int i = 0; i < r->nweek; i++)
        if (r->week[i] == w || r->week[i] + n + 1 == w) return 1;
    return 0;
}

struct set { int64_t t[1500]; int n; };
static void add(struct set *s, int64_t t) { if (s->n < 1500) s->t[s->n++] = t; }

/* The days of the period that begins at `at`; first: the event's. */
static void days_of(const PimRule *r, int64_t at, int64_t first, struct set *out)
{
    int y, m, d, fy, fm, fd;
    pim_date(at, &y, &m, &d);
    pim_date(first, &fy, &fm, &fd);
    switch (r->freq) {
    case 'Y': {
        int64_t from = pim_day(y, 1, 1), to = pim_day(y + 1, 1, 1);
        int n = (int)((to - from) / DAY);
        if (!r->nmonth && !r->nmday && !r->nday && !r->nyday && !r->nweek) {
            if (fd <= days_in(y, fm)) add(out, pim_day(y, fm, fd));
            return;
        }
        /* A week's days may lie in the years beside. */
        for (int64_t k = r->nweek ? from - 6 * DAY : from; k < (r->nweek ? to + 6 * DAY : to); k += DAY) {
            int ky, km, kd, ok = 1;
            pim_date(k, &ky, &km, &kd);
            if (!month_ok(r, km) || !mday_ok(r, ky, km, kd)) continue;
            if (r->nweek) ok = week_ok(r, k, y);
            if (ok && r->nyday) {
                int no = (int)((k - from) / DAY) + 1;
                ok = 0;
                for (int i = 0; i < r->nyday; i++) ok |= r->yday[i] == no || r->yday[i] + n + 1 == no;
            }
            if (!ok) continue;
            if (r->nday) ok = r->nweek ? wday_ok(r, k) : r->nmonth ? nth_ok(r, k, pim_day(ky, km, 1), pim_day(ky, km + 1, 1)) : nth_ok(r, k, from, to);
            else if (r->nweek) ok = pim_weekday(k) == pim_weekday(first);
            else if (!r->nmday && !r->nyday) ok = kd == fd;     /* only BYMONTH */
            if (ok) add(out, k);
        }
        break;
    }
    case 'M':
        if (!month_ok(r, m))
            return;
        for (int i = 1, n = days_in(y, m); i <= n; i++) {
            int64_t k = pim_day(y, m, i);
            if (r->nmday || r->nday ? mday_ok(r, y, m, i) && nth_ok(r, k, pim_day(y, m, 1), pim_day(y, m + 1, 1)) : i == fd) add(out, k);
        }
        break;
    case 'W':
        for (int i = 0; i < 7; i++) {
            int64_t k = at + i * DAY;
            int km;
            pim_date(k, NULL, &km, NULL);
            if (month_ok(r, km) && (r->nday ? wday_ok(r, k) : pim_weekday(k) == pim_weekday(first))) add(out, k);
        }
        break;
    default:
        if (month_ok(r, m) && mday_ok(r, y, m, d) && wday_ok(r, at)) add(out, at);
    }
}

static int by_time(const void *a, const void *b)
{
    int64_t x = *(const int64_t *)a, y = *(const int64_t *)b;
    return x < y ? -1 : x > y;
}

static int64_t down(int64_t a, int64_t b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

/* Each time by the clock, from the event's own on, in order, until fn wants
   no more or one is past `to`. Before `from` they need not be given. */
static void go_through(const PimRule *r, int64_t start, int date, int64_t from, int64_t to, int64_t until, int (*fn)(void *, int64_t), void *data)
{
    int64_t first = down(start, DAY) * DAY, time = start - first, period = first;
    int sub = r->freq == 'H' || r->freq == 'm', y, m, d, left = r->count;
    int64_t unit = r->freq == 'H' ? 3600 : r->freq == 'm' ? 60 : r->freq == 'W' ? 7 * DAY : DAY;
    struct set *days = malloc(sizeof *days), *all = malloc(sizeof *all);
    pim_date(first, &y, &m, &d);
    if (r->freq == 'W') period = first - (int64_t)((pim_weekday(first) - r->wkst + 7) % 7) * DAY;
    if (sub) period = start;
    /* The event's own time comes first, whether the rule has it or not. */
    int more = days && all && start <= until && !fn(data, start);
    if (left && !--left) more = 0;
    int64_t k = 0;
    if (!r->count && from > start) {            /* nothing to count: straight there */
        if (r->freq == 'Y' || r->freq == 'M') {
            int fy, fm;
            pim_date(from, &fy, &fm, NULL);
            k = r->freq == 'Y' ? fy - y - 1 : (int64_t)(fy - y) * 12 + fm - m - 1;
        } else k = (from - period) / unit - 1;
        k = k > 0 ? k / r->interval : 0;
    }
    for (int turns = 0; more && turns < MOST_PERIODS; turns++, k++) {
        int64_t step = k * r->interval;
        int64_t at = r->freq == 'Y' ? pim_day(y + (int)step, 1, 1) : r->freq == 'M' ? pim_day(y, m + (int)step, 1) : period + step * unit;
        if (at > to || at - 7 * DAY > until)
            break;
        all->n = days->n = 0;
        if (sub) {
            int64_t day = down(at, DAY) * DAY;
            int h = (int)((at - day) / 3600), mi = (int)((at - day) / 60 % 60), ok = !r->nhour;
            for (int i = 0; i < r->nhour; i++) ok |= r->hour[i] == h;
            days_of(r, day, first, days);
            if (r->freq == 'm' && r->nminute) {
                int in = 0;
                for (int i = 0; i < r->nminute; i++) in |= r->minute[i] == mi;
                ok &= in;
            }
            if (!ok || !days->n) continue;
            if (r->freq == 'H' && r->nminute)
                for (int i = 0; i < r->nminute; i++) add(all, day + h * 3600 + r->minute[i] * 60 + time % 60);
            else add(all, at);
        } else {
            days_of(r, at, first, days);
            for (int i = 0; i < days->n; i++)
                for (int a = 0; a < (r->nhour && !date ? r->nhour : 1); a++)
                    for (int b = 0; b < (r->nminute && !date ? r->nminute : 1); b++) {
                        int64_t h = r->nhour && !date ? r->hour[a] : time / 3600, mi = r->nminute && !date ? r->minute[b] : time / 60 % 60;
                        add(all, days->t[i] + h * 3600 + mi * 60 + time % 60);
                    }
        }
        qsort(all->t, (size_t)all->n, sizeof *all->t, by_time);
        for (int i = 0; i < all->n && more; i++) {
            if (r->npos) {
                int in = 0;
                for (int p = 0; p < r->npos; p++) in |= r->pos[p] == i + 1 || r->pos[p] + all->n == i;
                if (!in) continue;
            }
            int64_t t = all->t[i];
            if (t <= start || (i && t == all->t[i - 1])) continue;
            if (t > to || t > until || fn(data, t)) more = 0;
            if (left && !--left) more = 0;
        }
    }
    free(days);
    free(all);
}

/* ---- What happens ------------------------------------------------------------------- */

/* DTSTART and how long. */
static int event_time(const PimNode *cal, const PimNode *ev, PimTime *t, int64_t *length)
{
    PimTime e;
    if (pim_time(pim_prop(ev, "DTSTART"), t) != 0)
        return -1;
    *length = t->date ? DAY : 0;
    if (pim_time(pim_prop(ev, "DTEND"), &e) == 0) *length = t->date || e.date ? e.clock - t->clock : pim_moment(cal, &e) - pim_moment(cal, t);
    else if (*pim_value(ev, "DURATION")) pim_duration(pim_value(ev, "DURATION"), length);
    if (*length < 0 || (t->date && *length < DAY)) *length = t->date ? DAY : 0;
    return 0;
}

struct walk {
    const PimNode *cal, *ev;
    PimTime t;
    int64_t length, from, to;
    int64_t *skip; int nskip, cap;      /* moments: EXDATE, and those with an event of their own */
    int64_t *skipday; int nskipday, capday;     /* whole days, by the clock */
    int (*fn)(void *, const PimOccur *);
    void *data;
    int repeats, stopped;
};

static void add_to(int64_t **a, int *n, int *cap, int64_t v)
{
    if (*n == *cap) {
        int c = *cap ? *cap * 2 : 16;
        int64_t *p = realloc(*a, (size_t)c * sizeof *p);
        if (!p)
            return;
        *a = p;
        *cap = c;
    }
    (*a)[(*n)++] = v;
}

static int give(struct walk *w, const PimTime *t, int64_t original)
{
    PimOccur o = { .all_day = t->date, .original = original, .event = w->ev, .repeats = w->repeats };
    o.start = pim_moment(w->cal, t);
    if (t->date) {
        PimTime e = *t;
        e.clock += w->length;
        o.end = pim_moment(w->cal, &e);
    } else o.end = o.start + w->length;
    if (o.start >= w->to || (o.end <= w->from && !(o.start == o.end && o.start == w->from)))
        return 0;
    return w->stopped = w->fn(w->data, &o) != 0;
}

static int one(void *data, int64_t clock)
{
    struct walk *w = data;
    PimTime t = w->t;
    t.clock = clock;
    int64_t at = pim_moment(w->cal, &t);
    for (int i = 0; i < w->nskip; i++)
        if (w->skip[i] == at) return 0;
    for (int i = 0; i < w->nskipday; i++)
        if (w->skipday[i] == down(clock, DAY)) return 0;
    return give(w, &t, at);
}

/* EXDATE, RDATE: several in one line, a period's beginning. */
static void each_time(const PimNode *ev, const char *name, void (*fn)(struct walk *, const PimTime *), struct walk *w)
{
    for (const PimProp *p = pim_prop(ev, name); p; p = pim_prop_next(p))
        for (const char *s = p->value; *s; ) {
            PimTime t;
            if (pim_time_parse(s, pim_param(p, "TZID"), &t) == 0) fn(w, &t);
            s += strcspn(s, ",");
            s += *s == ',';
        }
}

static void skip_one(struct walk *w, const PimTime *t)
{
    if (t->date) add_to(&w->skipday, &w->nskipday, &w->capday, down(t->clock, DAY));
    else add_to(&w->skip, &w->nskip, &w->cap, pim_moment(w->cal, t));
}

static void more_one(struct walk *w, const PimTime *t)
{
    PimTime x = *t;
    if (w->stopped)
        return;
    if (x.date && !w->t.date) return;
    x.date = w->t.date;
    int64_t at = pim_moment(w->cal, &x);
    for (int i = 0; i < w->nskip; i++)
        if (w->skip[i] == at) return;
    give(w, &x, at);
}

int pim_occurrences(const PimNode *cal, int64_t from, int64_t to, int (*fn)(void *, const PimOccur *), void *data)
{
    for (const PimNode *ev = pim_child(cal, "VEVENT"); ev; ev = pim_next(ev, "VEVENT")) {
        struct walk w = { .cal = cal, .ev = ev, .from = from, .to = to, .fn = fn, .data = data };
        PimTime t;
        PimRule r;
        if (!strcasecmp(pim_value(ev, "STATUS"), "CANCELLED") || event_time(cal, ev, &w.t, &w.length) != 0) continue;
        if (pim_time(pim_prop(ev, "RECURRENCE-ID"), &t) == 0) {         /* instead of one of a series */
            w.repeats = 1;
            if (give(&w, &w.t, pim_moment(cal, &t))) return 1;
            continue;
        }
        const char *uid = pim_value(ev, "UID");
        for (const PimNode *x = pim_child(cal, "VEVENT"); x; x = pim_next(x, "VEVENT"))
            if (x != ev && !strcmp(pim_value(x, "UID"), uid) && pim_time(pim_prop(x, "RECURRENCE-ID"), &t) == 0) skip_one(&w, &t);
        each_time(ev, "EXDATE", skip_one, &w);
        int rule = pim_rule(pim_value(ev, "RRULE"), &r) == 0;
        w.repeats = rule || pim_prop(ev, "RDATE");
        if (!rule) one(&w, w.t.clock);
        else {
            /* The range by the event's clock, with room for any zone; an
               occurrence that began before it may last into it. */
            int64_t until = INT64_MAX;
            if (r.has_until) {
                if (r.until.date) until = r.until.clock + DAY - 1;
                else if (w.t.date) until = down(r.until.clock, DAY) * DAY;
                else if (!strcmp(r.until.zone, "UTC")) {
                    /* The moment, by the event's clock: twice, for its zone's offset there. */
                    int64_t m = r.until.clock;
                    t = w.t;
                    t.clock = m;
                    until = m + (m - pim_moment(cal, &t));
                    t.clock = until;
                    until += m - pim_moment(cal, &t);
                } else until = r.until.clock;
            }
            go_through(&r, w.t.clock, w.t.date, from - w.length - 2 * DAY, to + 2 * DAY, until, one, &w);
        }
        if (!w.stopped) each_time(ev, "RDATE", more_one, &w);
        free(w.skip);
        free(w.skipday);
        if (w.stopped)
            return 1;
    }
    return 0;
}

PimNode *pim_master(const PimNode *cal)
{
    PimNode *ev = pim_child(cal, "VEVENT");
    while (ev && pim_prop(ev, "RECURRENCE-ID")) ev = pim_next(ev, "VEVENT");
    return ev;
}

/* ---- Alarms ---------------------------------------------------------------------------- */

int pim_alarm(const PimNode *ev, int i, PimAlarm *a)
{
    memset(a, 0, sizeof *a);
    for (const PimNode *n = pim_child(ev, "VALARM"); n; n = pim_next(n, "VALARM")) {
        const PimProp *p = pim_prop(n, "TRIGGER");
        PimTime t;
        if (!p || (pim_duration(p->value, &a->seconds) != 0 && pim_time_parse(p->value, "UTC", &t) != 0) || i--) continue;
        if (pim_duration(p->value, &a->seconds) != 0) {
            a->absolute = 1;
            a->seconds = pim_moment(NULL, &t);
        } else a->from_end = !strcasecmp(pim_param(p, "RELATED"), "END");
        return 0;
    }
    return -1;
}

void pim_set_alarm(PimNode *ev, int minutes)
{
    PimNode *n;
    char t[32];
    while ((n = pim_child(ev, "VALARM"))) pim_free(n);
    if (minutes < 0 || !(n = pim_new(ev, "VALARM")))
        return;
    pim_add(n, "ACTION", "DISPLAY");
    char *what = pim_text_of(ev, "SUMMARY");
    pim_set_text(n, "DESCRIPTION", what && *what ? what : "Reminder");
    free(what);
    snprintf(t, sizeof t, "-PT%dM", minutes);
    pim_add(n, "TRIGGER", t);
}

/* ---- Changing ------------------------------------------------------------------------------ */

void pim_new_uid(char out[40])
{
    unsigned char b[16];
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0 || read(fd, b, sizeof b) != sizeof b) {
        static int n;
        long long t = (long long)time(NULL) ^ ((long long)getpid() << 32), c = (long long)clock() + ++n;
        memcpy(b, &t, 8);
        memcpy(b + 8, &c, 8);
    }
    if (fd >= 0) close(fd);
    b[6] = (unsigned char)((b[6] & 15) | 0x40);
    b[8] = (unsigned char)((b[8] & 63) | 0x80);
    for (int i = 0, k = 0; i < 16; i++) k += snprintf(out + k, (size_t)(40 - k), "%s%02x", i == 4 || i == 6 || i == 8 || i == 10 ? "-" : "", b[i]);
}

void pim_touch(PimNode *ev)
{
    PimTime now = { .clock = time(NULL), .zone = "UTC" };
    char t[40];
    int card = !strcmp(ev->name, "VCARD");
    if (!*pim_value(ev, "UID")) {
        pim_new_uid(t);
        pim_set(ev, "UID", t);
    } else if (!card) {
        snprintf(t, sizeof t, "%d", atoi(pim_value(ev, "SEQUENCE")) + 1);
        pim_set(ev, "SEQUENCE", t);
    }
    if (card) pim_set_time(ev, "REV", &now);
    else {
        pim_set_time(ev, "DTSTAMP", &now);
        pim_set_time(ev, "LAST-MODIFIED", &now);
    }
}

PimNode *pim_new_calendar(void)
{
    PimNode *c = pim_new(NULL, "VCALENDAR");
    if (!c || !pim_add(c, "VERSION", "2.0") || !pim_add(c, "PRODID", "-//LeptOS//libpim//EN")) {
        pim_free(c);
        return NULL;
    }
    return c;
}

/* The time of one of a series, as its DTSTART is written. */
static int original_time(const PimNode *cal, const PimOccur *o, PimTime *t)
{
    const PimNode *ev = pim_master(cal);
    if (!ev || pim_time(pim_prop(ev, "DTSTART"), t) != 0)
        return -1;
    int64_t was = t->clock;
    t->clock = o->original;                     /* by its clock: twice, for its zone's offset there */
    t->clock = o->original + (o->original - pim_moment(cal, t));
    t->clock += o->original - pim_moment(cal, t);
    if (t->date) t->clock = was + down(t->clock - was + DAY / 2, DAY) * DAY;
    return 0;
}

static PimNode *exception_of(const PimNode *cal, const PimOccur *o)
{
    PimTime t;
    for (PimNode *x = pim_child(cal, "VEVENT"); x; x = pim_next(x, "VEVENT"))
        if (pim_time(pim_prop(x, "RECURRENCE-ID"), &t) == 0 && pim_moment(cal, &t) == o->original) return x;
    return NULL;
}

int pim_leave_out(PimNode *cal, const PimOccur *o)
{
    PimTime t;
    PimNode *ev = pim_master(cal), *x = exception_of(cal, o), *tmp;
    if (!ev || original_time(cal, o, &t) != 0 || !(tmp = pim_new(cal, "X-TMP")))
        return -1;
    PimProp *p = pim_set_time(tmp, "EXDATE", &t), *q = p ? pim_add(ev, "EXDATE", p->value) : NULL;
    for (int i = 0; q && i < p->nparams; i++) pim_set_param(q, p->params[i * 2], p->params[i * 2 + 1]);
    pim_free(tmp);
    if (!q)
        return -1;
    if (x && x != ev) pim_free(x);
    pim_touch(ev);
    return 0;
}

PimNode *pim_exception(PimNode *cal, const PimOccur *o)
{
    PimTime t, e;
    PimNode *ev = pim_master(cal), *x = exception_of(cal, o);
    if (x)
        return x;
    if (!ev || original_time(cal, o, &t) != 0 || !(x = pim_copy(ev)))
        return NULL;
    static const char *const out[] = { "RRULE", "RDATE", "EXDATE", "EXRULE" };
    for (int i = 0; i < 4; i++) pim_set(x, out[i], NULL);
    pim_adopt(cal, x);
    int64_t length = 0;
    PimTime s;
    if (pim_time(pim_prop(ev, "DTSTART"), &s) == 0 && pim_time(pim_prop(ev, "DTEND"), &e) == 0) {
        length = e.clock - s.clock;             /* by the clock: it may end in another zone */
        e.clock = t.clock + length;
        pim_set_time(x, "DTEND", &e);
    }
    pim_set_time(x, "DTSTART", &t);
    pim_set_time(x, "RECURRENCE-ID", &t);
    return x;
}

int pim_end_before(PimNode *cal, const PimOccur *o)
{
    PimTime t;
    PimNode *ev = pim_master(cal), *next;
    const char *rule = pim_value(ev, "RRULE");
    if (!ev || !*rule || original_time(cal, o, &t) != 0)
        return -1;
    struct buf b = { 0 };
    for (const char *s = rule; *s; ) {
        size_t n = strcspn(s, ";");
        if (strncasecmp(s, "UNTIL=", 6) && strncasecmp(s, "COUNT=", 6)) {
            if (b.n) puts_(&b, ";");
            put(&b, s, n);
        }
        s += n + (s[n] == ';');
    }
    if (t.date) t.clock -= DAY;
    else {
        t.clock = o->original - 1;
        snprintf(t.zone, sizeof t.zone, "UTC");
    }
    int y, m, d, s = (int)(((t.clock % DAY) + DAY) % DAY);
    pim_date(t.clock, &y, &m, &d);
    if (t.date) putf(&b, ";UNTIL=%04d%02d%02d", y, m, d);
    else putf(&b, ";UNTIL=%04d%02d%02dT%02d%02d%02dZ", y, m, d, s / 3600, s / 60 % 60, s % 60);
    char *r = take(&b);
    int ok = r && pim_set(ev, "RRULE", r);
    free(r);
    for (PimNode *x = pim_child(cal, "VEVENT"); x; x = next) {          /* its exceptions from there on */
        next = pim_next(x, "VEVENT");
        PimTime u;
        if (x != ev && pim_time(pim_prop(x, "RECURRENCE-ID"), &u) == 0 && pim_moment(cal, &u) >= o->original) pim_free(x);
    }
    pim_touch(ev);
    return ok ? 0 : -1;
}
