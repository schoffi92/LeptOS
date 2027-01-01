/*
 * pimd - the calendars' service of a session (/etc/session): shows an
 * event's alarm as a notification, and brings calendars and contacts and
 * their servers together every quarter of an hour. Calendar and Contacts
 * need not run.
 *
 *   pimd           run
 *   pimd --test    the alarms, on made-up calendars
 *   pimd --once    synchronise now, and say what went wrong
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "gfx.h"
#include "libintl.h"
#include "pim.h"

#define _(s) gettext(s)
#define EACH 20                         /* seconds between two looks */
#define SYNC (15 * 60)
#define MISSED (24 * 3600)              /* alarms from while the computer was off: this old at most */

/* ---- Alarms ------------------------------------------------------------------- */

typedef void (*show_fn)(const PimOccur *o, const char *title, const char *place);

struct look { int64_t from, to; PimAlarm a; const PimNode *event; show_fn show; };

static int one(void *data, const PimOccur *o)
{
    struct look *l = data;
    int64_t at = l->a.absolute ? l->a.seconds : (l->a.from_end ? o->end : o->start) + l->a.seconds;
    if (o->event != l->event || at <= l->from || at > l->to || o->end + 60 < l->to) return 0;
    char *title = pim_text_of(o->event, "SUMMARY"), *place = pim_text_of(o->event, "LOCATION");
    l->show(o, title && *title ? title : _("(no title)"), place ? place : "");
    free(title);
    free(place);
    return l->a.absolute;               /* once, not for each of a series */
}

/* The alarms of a calendar later than from, until to. */
static void alarms(const PimNode *cal, int64_t from, int64_t to, show_fn show)
{
    for (const PimNode *ev = pim_child(cal, "VEVENT"); ev; ev = pim_next(ev, "VEVENT")) {
        struct look l = { .from = from, .to = to, .event = ev, .show = show };
        for (int i = 0; i < 20 && pim_alarm(ev, i, &l.a) == 0; i++) {
            if (l.a.absolute) {
                if (l.a.seconds > from && l.a.seconds <= to) pim_occurrences(cal, to - MISSED, to + 366 * 86400, one, &l);
            } else if (l.a.from_end) pim_occurrences(cal, from - l.a.seconds - 1, to - l.a.seconds + 30 * 86400, one, &l);
            else pim_occurrences(cal, from - l.a.seconds, to - l.a.seconds + 1, one, &l);
        }
    }
}

static void when_text(const PimOccur *o, int64_t now, char *out, size_t n)
{
    struct intl_time t;
    char a[60] = "", d[60] = "";
    int64_t c = pim_clock(o->start, NULL), today = pim_clock(now, NULL);
    intl_time_from_unix((unsigned long long)c, &t);
    int days = (int)(c / 86400 - today / 86400);
    if (days == 1) snprintf(d, sizeof d, "%s", _("Tomorrow"));
    else if (days == 0) snprintf(d, sizeof d, "%s", _("Today"));
    else intl_date_long(d, sizeof d, &t);
    if (!o->all_day) intl_time_str(a, sizeof a, &t, 0);
    int left = (int)((o->start - now + 59) / 60);
    if (!o->all_day && left > 0 && left < 60) {
        char m[60];
        snprintf(m, sizeof m, ngettext("in %d minute", "in %d minutes", (unsigned)left), left);
        snprintf(out, n, "%s, %s", a, m);
    } else snprintf(out, n, "%s%s%s", d, *a ? ", " : "", a);
}

static int shown;                       /* since the last `until` */
static void notify(const PimOccur *o, const char *title, const char *place)
{
    shown = 1;
    char w[160], t[400];
    when_text(o, time(NULL), w, sizeof w);
    snprintf(t, sizeof t, "%s%s%.200s", w, *place ? "\n" : "", place);
    int r = -1;
    for (int i = 0; i < 10 && (r = gfx_notify_full(_("Calendar"), title, t, "/usr/share/icons/calendar.bmp", 20000)) < 0; i++) sleep(2);  /* (notifyd has just started) */
    if (r < 0) fprintf(stderr, "pimd: %s could not be shown (%d)\n", title, r);
}

/* ---- The calendars --------------------------------------------------------------- */

static struct { char *dir; PimStore *s; } *open_;
static int nopen;

static void look_for_stores(void)
{
    char **dirs;
    int n = pim_store_dirs(PIM_CALENDAR, &dirs), same = n == nopen;
    for (int i = 0; same && i < n; i++) same = !strcmp(dirs[i], open_[i].dir);
    if (!same && n >= 0) {
        for (int i = 0; i < nopen; i++) {
            pim_store_close(open_[i].s);
            free(open_[i].dir);
        }
        free(open_);
        open_ = calloc((size_t)n + 1, sizeof *open_);
        nopen = 0;
        for (int i = 0; open_ && i < n; i++) {
            PimStore *s = pim_store_open(dirs[i], PIM_CALENDAR, 0);
            char *d = s ? strdup(dirs[i]) : NULL;
            if (d) {
                open_[nopen].dir = d;
                open_[nopen++].s = s;
            } else pim_store_close(s);
        }
    } else for (int i = 0; i < nopen; i++) pim_store_reload(open_[i].s);
    free(dirs);
}

/* Until when the alarms were shown: over a restart. Written when one was, and
   once an hour: not at every look, a disk's writes are counted. */
static void until(int64_t *t, int write)
{
    char p[400], q[410];
    const char *h = getenv("HOME");
    if (!h || snprintf(p, sizeof p, "%s/.local/share/pim/reminded", h) >= (int)sizeof p)
        return;
    snprintf(q, sizeof q, "%s.new", p);
    FILE *f = fopen(write ? q : p, write ? "w" : "r");
    long long v = 0;
    if (!f)
        return;
    if (write) fprintf(f, "%lld\n", (long long)*t);
    else if (fscanf(f, "%lld", &v) == 1) *t = v;
    if (fclose(f) == 0 && write) rename(q, p);
}

/* ---- Servers ------------------------------------------------------------------------ */

static int sync_all(int loud)
{
    PimAccount *a;
    int n = pim_accounts(&a), bad = 0;
    for (int kind = PIM_CALENDAR; n > 0 && kind <= PIM_CONTACTS; kind++) {
        char **dirs, why[300];
        int m = pim_store_dirs(kind, &dirs);
        for (int i = 0; i < m; i++) {
            PimStore *s = pim_store_open(dirs[i], kind, 0);
            for (int k = 0; s && *s->url && k < n; k++)
                if (!strcmp(a[k].id, s->account) && pim_sync(dirs[i], kind, &a[k], why, sizeof why) == -1) {
                    bad = 1;
                    if (loud) fprintf(stderr, "pimd: %s: %s\n", s->name, why);
                }
            pim_store_close(s);
        }
        free(dirs);
    }
    for (int k = 0; k < n; k++) memset(a[k].password, 0, sizeof a[k].password);
    free(a);
    return bad;
}

static void *sync_now_and_then(void *unused)
{
    (void)unused;
    sleep(30);
    for (;;) {
        sync_all(0);
        sleep(SYNC);
    }
    return NULL;
}

/* ---- Checks --------------------------------------------------------------------------- */

static char seen[1000];
static void note(const PimOccur *o, const char *title, const char *place)
{
    size_t k = strlen(seen);
    snprintf(seen + k, sizeof seen - k, "%s@%lld%s ", title, (long long)o->start, place);
}

static int test(void)
{
    static const char t[] =
        "BEGIN:VCALENDAR\nBEGIN:VEVENT\nUID:1\nSUMMARY:a\nDTSTART:20260601T080000Z\nDTEND:20260601T090000Z\nRRULE:FREQ=DAILY\nBEGIN:VALARM\nTRIGGER:-PT15M\nEND:VALARM\nEND:VEVENT\n"
        "BEGIN:VEVENT\nUID:1\nSUMMARY:b\nLOCATION:x\nRECURRENCE-ID:20260603T080000Z\nDTSTART:20260603T120000Z\nDTEND:20260603T130000Z\nBEGIN:VALARM\nTRIGGER:-PT1H\nEND:VALARM\nEND:VEVENT\n"
        "BEGIN:VEVENT\nUID:2\nSUMMARY:c\nDTSTART:20260601T080000Z\nDTEND:20260601T100000Z\nBEGIN:VALARM\nTRIGGER;RELATED=END:-PT30M\nEND:VALARM\nBEGIN:VALARM\nTRIGGER;VALUE=DATE-TIME:20260601T050000Z\nEND:VALARM\nEND:VEVENT\nEND:VCALENDAR\n";
    PimNode *f = pim_parse(t, sizeof t - 1), *cal = pim_child(f, "VCALENDAR");
    const int64_t first = 1780300800;                   /* 2026-06-01 8:00 UTC */
    const struct { int64_t from, to; const char *want, *what; } c[] = {
        { first - 901, first - 899, "a@1780300800 ", "a quarter of an hour before" },
        { first - 899, first - 800, "", "not twice" },
        { first + 86400 - 1000, first + 86400 - 800, "a@1780387200 ", "the next day again" },
        { first + 2 * 86400 - 1000, first + 2 * 86400 - 800, "", "not for the one that was moved" },
        { first + 2 * 86400 + 4 * 3600 - 3700, first + 2 * 86400 + 4 * 3600 - 3500, "b@1780488000x ", "but at its own time" },
        { first + 7200 - 1801, first + 7200 - 1799, "c@1780300800 ", "before the end" },
        { first - 3 * 3600 - 1, first - 3 * 3600 + 1, "c@1780300800 ", "at a moment of its own" },
        { first + 5 * 86400 - 2 * 86400, first + 5 * 86400 + 40, "a@1780732800 ", "after two days off: only what is not over" },
    };
    int bad = 0;
    for (size_t i = 0; i < sizeof c / sizeof *c; i++) {
        *seen = 0;
        alarms(cal, c[i].from, c[i].to, note);
        int ok = !strcmp(seen, c[i].want);
        printf("pimd: %s %s\n", ok ? "PASS" : "FAIL", c[i].what);
        if (!ok) printf("    %s / %s\n", seen, c[i].want);
        bad += !ok;
    }
    pim_free(f);
    if (bad) printf("pimd: %d FAILED\n", bad);
    else printf("pimd: all passed\n");
    return bad != 0;
}

int main(int argc, char **argv)
{
    bindtextdomain("calendar", "/apps/calendar/locale");
    textdomain("calendar");
    if (argc > 1 && !strcmp(argv[1], "--test")) return test();
    if (argc > 1 && !strcmp(argv[1], "--once")) return sync_all(1);
    signal(SIGPIPE, SIG_IGN);
    pthread_t id;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 1u << 20);
    if (pthread_create(&id, &attr, sync_now_and_then, NULL) == 0) pthread_detach(id);
    pthread_attr_destroy(&attr);
    int64_t last = time(NULL), written = 0;
    until(&last, 0);
    for (;;) {
        int64_t now = time(NULL);
        if (last > now || now - last > MISSED) last = last > now ? now : now - MISSED;  /* (the clock was set) */
        look_for_stores();
        if (nopen && now > last) {
            for (int i = 0; i < nopen; i++)
                for (int k = 0; k < open_[i].s->nitems; k++) {
                    const PimItem *it = &open_[i].s->items[k];
                    if (it->node && !(it->flags & PIM_DELETED)) alarms(it->node, last, now, notify);
                }
            last = now;
            if (shown || now - written >= 3600 || written > now) {
                until(&last, 1);
                written = now;
                shown = 0;
            }
        }
        sleep(EACH);
    }
}
