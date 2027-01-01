/* edit.c - see app.h: an event's dialog, and changing one of a series. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "app.h"

/* ---- Days and hours typed ------------------------------------------------------------- */

static int64_t floor_day(int64_t c) { return c - ((c % DAY) + DAY) % DAY; }

/* 9, 9:30, 9.30, 0930, 14h30, 9 pm. */
int parse_clock(const char *s, int *minutes)
{
    int h = 0, m = 0, digits = 0;
    while (*s == ' ') s++;
    for (; isdigit((unsigned char)*s) && digits < 4; s++, digits++) h = h * 10 + *s - '0';
    if (!digits)
        return -1;
    if (digits > 2) {
        m = h % 100;
        h /= 100;
    } else if (*s == ':' || *s == '.' || *s == 'h' || *s == 'H') {
        s++;
        for (digits = 0; isdigit((unsigned char)*s) && digits < 2; s++, digits++) m = m * 10 + *s - '0';
    }
    while (*s && !isalpha((unsigned char)*s) && !isdigit((unsigned char)*s)) s++;       /* (also a narrow space) */
    if ((*s == 'p' || *s == 'P') && h < 12) h += 12;
    else if ((*s == 'a' || *s == 'A') && h == 12) h = 0;
    if (isdigit((unsigned char)*s) || h > 24 || m > 59 || h * 60 + m > 1440)
        return -1;
    *minutes = h * 60 + m;
    return 0;
}

/* ---- Rules --------------------------------------------------------------------------------- */

enum { R_NONE, R_DAILY, R_WEEKLY, R_WORKDAYS, R_FORTNIGHT, R_MONTHLY, R_NTH, R_YEARLY, R_AS_IS };

void rule_text(int which, int64_t day, char *out, size_t n)
{
    static const char *const days[] = { "MO", "TU", "WE", "TH", "FR", "SA", "SU" };
    static const char *const rules[] = { "", "FREQ=DAILY", "FREQ=WEEKLY", "FREQ=WEEKLY;BYDAY=MO,TU,WE,TH,FR", "FREQ=WEEKLY;INTERVAL=2", "FREQ=MONTHLY", "", "FREQ=YEARLY" };
    int d;
    pim_date(day, NULL, NULL, &d);
    if (which == R_NTH) snprintf(out, n, "FREQ=MONTHLY;BYDAY=%d%s", d > 28 ? -1 : (d + 6) / 7, days[pim_weekday(day)]);
    else snprintf(out, n, "%s", which > 0 && which <= R_YEARLY ? rules[which] : "");
}

/* Which of the dialog's a rule is. */
static int rule_which(const char *s, int64_t start)
{
    PimRule r;
    int d, mo;
    if (!*s)
        return R_NONE;
    if (pim_rule(s, &r) != 0 || r.count || r.nweek || r.nyday || r.npos || r.nhour || r.nminute || r.nmday > 1 || r.nmonth > 1)
        return R_AS_IS;
    pim_date(start, NULL, &mo, &d);
    int plain = !r.nday && !r.nmday && !r.nmonth;
    int its_day = r.nday == 1 && r.day[0].nth == 0 && r.day[0].day == pim_weekday(start);
    if (r.freq == 'W' && r.interval == 1 && r.nday == 5 && !r.nmonth && !r.nmday) {
        int set = 0;
        for (int i = 0; i < 5; i++) set |= 1 << r.day[i].day;
        return set == 31 ? R_WORKDAYS : R_AS_IS;
    }
    if (r.freq == 'W' && r.interval <= 2 && !r.nmonth && !r.nmday && (plain || its_day)) return r.interval == 2 ? R_FORTNIGHT : R_WEEKLY;
    if (r.interval != 1) return R_AS_IS;
    if (r.freq == 'D' && plain) return R_DAILY;
    if (r.freq == 'M' && !r.nday && !r.nmonth && (!r.nmday || r.mday[0] == d)) return R_MONTHLY;
    if (r.freq == 'M' && r.nday == 1 && !r.nmday && !r.nmonth) {
        char a[60], b[60];
        rule_text(R_NTH, start, a, sizeof a);
        snprintf(b, sizeof b, "FREQ=MONTHLY;BYDAY=%d", r.day[0].nth);
        return r.day[0].day == pim_weekday(start) && !strncmp(a, b, strlen(b)) ? R_NTH : R_AS_IS;
    }
    if (r.freq == 'Y' && !r.nday && (!r.nmday || r.mday[0] == d) && (!r.nmonth || r.month[0] == mo)) return R_YEARLY;
    return R_AS_IS;
}

/* A rule without some of its parts: cut "UNTIL=" and, if count, "COUNT=". */
static void rule_cut(const char *s, int count, char *out, size_t n)
{
    size_t k = 0;
    *out = 0;
    while (*s) {
        size_t m = strcspn(s, ";");
        if (m && strncasecmp(s, "UNTIL=", 6) && (!count || strncasecmp(s, "COUNT=", 6)) && k + m + 2 < n) {
            if (k) out[k++] = ';';
            memcpy(out + k, s, m);
            out[k += m] = 0;
        }
        s += m + (s[m] == ';');
    }
}

/* ---- Doing it ----------------------------------------------------------------------------------- */

/* The moment and the day a time of an event's is written with: in the zone
   it had, or here. */
static void set_when(PimNode *cal, PimNode *ev, const char *name, int64_t clock, int all_day, const char *zone)
{
    PimTime t = { .clock = clock, .date = all_day };
    if (!all_day) {
        snprintf(t.zone, sizeof t.zone, "%s", zone);
        if (*zone) t.clock = pim_clock_in(cal, pim_from_clock(clock, NULL), zone);
    }
    pim_set_time(ev, name, &t);
}

/* Every time of a kind in an event, moved (an EXDATE has several). */
static void shift(PimNode *ev, const char *name, int64_t by)
{
    for (PimProp *p = pim_prop(ev, name); p; p = pim_prop_next(p)) {
        const char *s = p->value;
        size_t room = strlen(s) * 2 + 40, k = 0;
        char *out = malloc(room), one[80];
        if (!out)
            return;
        *out = 0;
        while (*s) {
            size_t m = strcspn(s, ",");
            PimTime t;
            snprintf(one, sizeof one, "%.*s", (int)(m < 79 ? m : 79), s);
            if (pim_time_parse(one, "", &t) == 0) {
                int y, mo, d;
                t.clock += by;
                int sec = (int)(((t.clock % DAY) + DAY) % DAY);
                pim_date(t.clock, &y, &mo, &d);
                if (t.date) snprintf(one, sizeof one, "%04d%02d%02d", y, mo, d);
                else snprintf(one, sizeof one, "%04d%02d%02dT%02d%02d%02d%s", y, mo, d, sec / 3600, sec / 60 % 60, sec % 60, !strcmp(t.zone, "UTC") ? "Z" : "");
            }
            k += (size_t)snprintf(out + k, room - k, "%s%s", k ? "," : "", one);
            if (k >= room) break;
            s += m + (s[m] == ',');
        }
        free(p->value);
        p->value = out;
    }
}

struct count { int64_t before; int n; };
static int count_one(void *data, const PimOccur *o)
{
    struct count *c = data;
    c->n += o->original < c->before;
    return 0;
}

static int64_t master_start(const PimNode *cal, const PimNode *ev)     /* by the clock here */
{
    PimTime t;
    if (pim_time(pim_prop(ev, "DTSTART"), &t) != 0) return 0;
    return t.date ? t.clock : pim_clock(pim_moment(cal, &t), NULL);
}

static void fill(PimNode *cal, PimNode *ev, const struct wanted *w, int64_t start, int64_t end, int with_rule)
{
    PimTime t;
    char zone[64], rule[600], was[600];
    int had = pim_time(pim_prop(ev, "DTSTART"), &t) == 0;
    snprintf(zone, sizeof zone, "%s", had && !t.date ? t.zone : pim_here());
    if (w->title) pim_set_text(ev, "SUMMARY", w->title);
    if (w->place) pim_set_text(ev, "LOCATION", w->place);
    if (w->notes) {
        char *n = pim_text_of(ev, "DESCRIPTION");
        if (!n || strcmp(n, w->notes)) {
            pim_set_text(ev, "DESCRIPTION", w->notes);
            pim_set(ev, "X-ALT-DESC", NULL);    /* (the same as HTML: it would be the old one) */
        }
        free(n);
    }
    int64_t was_start = had ? master_start(cal, ev) : 0, was_end = was_start;
    if (pim_time(pim_prop(ev, "DTEND"), &t) == 0) was_end = t.date ? t.clock : pim_clock(pim_moment(cal, &t), NULL);
    else was_end = -1;
    int was_day = had && pim_time(pim_prop(ev, "DTSTART"), &t) == 0 && t.date;
    if (!had || was_day != w->all_day || was_start != start || was_end != end) {
        set_when(cal, ev, "DTSTART", start, w->all_day, zone);
        pim_set(ev, "DURATION", NULL);
        set_when(cal, ev, "DTEND", end, w->all_day, zone);
    }
    if (w->alarm != -2) pim_set_alarm(ev, w->alarm);
    if (!with_rule)
        return;
    if (w->rule == R_NONE) {
        pim_set(ev, "RRULE", NULL);
        pim_set(ev, "RDATE", NULL);
        pim_set(ev, "EXDATE", NULL);
        return;
    }
    if (w->rule == R_AS_IS) rule_cut(pim_value(ev, "RRULE"), w->until != 0, was, sizeof was);
    else rule_text(w->rule, start, was, sizeof was);
    snprintf(rule, sizeof rule, "%s", was);
    if (w->until && *was) {
        int y, m, d;
        int64_t last = w->all_day || !*zone ? w->until : pim_from_clock(w->until + DAY - 1, NULL);
        pim_date(last, &y, &m, &d);
        int s = (int)(((last % DAY) + DAY) % DAY);
        if (w->all_day) snprintf(rule, sizeof rule, "%.500s;UNTIL=%04d%02d%02d", was, y, m, d);
        else if (!*zone) snprintf(rule, sizeof rule, "%.500s;UNTIL=%04d%02d%02dT235959", was, y, m, d);
        else snprintf(rule, sizeof rule, "%.500s;UNTIL=%04d%02d%02dT%02d%02d%02dZ", was, y, m, d, s / 3600, s / 60 % 60, s % 60);
    }
    pim_set(ev, "RRULE", *rule ? rule : NULL);
}

static PimNode *calendar_of(const struct happening *h)
{
    PimItem *it = pim_store_find(h->b->s, h->uid);
    return it && it->node ? pim_copy(it->node) : NULL;
}

int event_apply(const struct happening *h, const struct wanted *w)
{
    PimNode *cal, *ev, *more = NULL;
    int bad = 0;
    if (!h) {
        if (!(cal = pim_new_calendar()) || !(ev = pim_new(cal, "VEVENT"))) {
            pim_free(cal);
            return -1;
        }
        fill(cal, ev, w, w->start, w->end, 1);
        pim_touch(ev);
        bad = pim_store_put(w->to->s, pim_value(ev, "UID"), cal);
        pim_free(cal);
        return bad ? -1 : 0;
    }
    if (!(cal = calendar_of(h)))
        return -1;
    PimNode *m = pim_master(cal);
    int64_t move = w->start - h->start, length = w->end - w->start;
    int scope = h->o.repeats ? w->scope : SCOPE_ALL;
    char *uid = strdup(h->uid);
    if (!uid) {
        pim_free(cal);
        return -1;
    }
    if (!m) scope = SCOPE_ONE;
    if (scope == SCOPE_LATER && master_start(cal, m) >= pim_clock(h->o.original, NULL)) scope = SCOPE_ALL;
    if (scope == SCOPE_ONE) {
        ev = m || h->o.repeats ? pim_exception(cal, &h->o) : pim_child(cal, "VEVENT");
        if (ev) {
            fill(cal, ev, w, w->start, w->end, 0);
            pim_touch(ev);
        } else bad = 1;
    } else if (scope == SCOPE_ALL) {
        PimTime t;
        int was_day = pim_time(pim_prop(m, "DTSTART"), &t) == 0 && t.date;
        int64_t start = h->o.repeats ? master_start(cal, m) + move : w->start;
        /* What was changed in single ones follows the series; when days become hours it cannot. */
        for (PimNode *x = pim_child(cal, "VEVENT"), *next; x; x = next) {
            next = pim_next(x, "VEVENT");
            if (x == m) continue;
            if (was_day != w->all_day || w->rule == R_NONE) pim_free(x);
            else if (move) shift(x, "RECURRENCE-ID", move);
        }
        if (was_day != w->all_day) pim_set(m, "EXDATE", NULL);
        else if (move) shift(m, "EXDATE", move);
        fill(cal, m, w, start, start + length, 1);
        pim_touch(m);
    } else {
        /* From this one on it is a series of its own. */
        struct count c = { h->o.original, 0 };
        PimRule r;
        char nuid[40];
        int counted = pim_rule(pim_value(m, "RRULE"), &r) == 0 && r.count;
        if (counted) pim_occurrences(cal, pim_from_clock(master_start(cal, m), NULL) - DAY, h->o.original + DAY, count_one, &c);
        if ((more = pim_copy(cal)) && pim_end_before(cal, &h->o) == 0) {
            PimNode *n = pim_master(more);
            for (PimNode *x = pim_child(more, "VEVENT"), *next; x; x = next) {
                next = pim_next(x, "VEVENT");
                PimTime t;
                if (x == n) continue;
                if (pim_time(pim_prop(x, "RECURRENCE-ID"), &t) != 0 || pim_moment(more, &t) <= h->o.original) pim_free(x);
                else if (move) shift(x, "RECURRENCE-ID", move);
            }
            pim_new_uid(nuid);
            for (PimNode *x = pim_child(more, "VEVENT"); x; x = pim_next(x, "VEVENT")) pim_set(x, "UID", nuid);
            if (move) shift(n, "EXDATE", move);
            fill(more, n, w, w->start, w->end, 1);
            if (counted && w->rule == R_AS_IS && !w->until) {
                char base[500], rule[600];
                rule_cut(pim_value(n, "RRULE"), 1, base, sizeof base);
                snprintf(rule, sizeof rule, "%s;COUNT=%d", base, r.count > c.n ? r.count - c.n : 1);
                pim_set(n, "RRULE", rule);
            }
            pim_touch(n);
        } else bad = 1;
    }
    /* The new place first: nothing is lost if the second write fails. */
    if (!bad && more) bad = pim_store_put(w->to->s, pim_value(pim_child(more, "VEVENT"), "UID"), more) != 0;
    int moved = (scope == SCOPE_ALL || !m) && w->to != h->b;
    if (!bad) bad = pim_store_put(moved ? w->to->s : h->b->s, uid, cal) != 0;
    if (!bad && moved) bad = pim_store_delete(h->b->s, uid) != 0;
    pim_free(cal);
    pim_free(more);
    free(uid);
    return bad ? -1 : 0;
}

int event_remove(const struct happening *h, int scope)
{
    int bad;
    PimNode *cal = h->o.repeats && scope != SCOPE_ALL ? calendar_of(h) : NULL, *m = cal ? pim_master(cal) : NULL;
    char *uid = strdup(h->uid);
    if (!uid)
        return -1;
    if (m && scope == SCOPE_LATER && master_start(cal, m) < pim_clock(h->o.original, NULL)) bad = pim_end_before(cal, &h->o) || pim_store_put(h->b->s, uid, cal);
    else if (m && scope == SCOPE_ONE) bad = pim_leave_out(cal, &h->o) || pim_store_put(h->b->s, uid, cal);
    else if (cal && !m) {                       /* exceptions alone: this one goes */
        bad = 1;
        for (PimNode *x = pim_child(cal, "VEVENT"); x; x = pim_next(x, "VEVENT")) {
            PimTime t;
            if (pim_time(pim_prop(x, "RECURRENCE-ID"), &t) != 0 || pim_moment(cal, &t) != h->o.original) continue;
            pim_free(x);
            bad = pim_child(cal, "VEVENT") ? pim_store_put(h->b->s, uid, cal) : pim_store_delete(h->b->s, uid);
            break;
        }
    } else bad = pim_store_delete(h->b->s, uid);
    pim_free(cal);
    free(uid);
    return bad ? -1 : 0;
}

/* ---- Which of a series --------------------------------------------------------------------------------- */

MgfWidget *asking;

static int ask_scope(MgfWidget *owner, const char *title, const char *question, int one)    /* -1: none */
{
    MgfWidget *d = mgf_dialog(owner, title, 380, 200);
    if (!d)
        return -1;
    MgfWidget *col = mgf_vbox(d), *box = mgf_groupbox(col, question), *r[3];
    r[0] = mgf_radio(box, _("&Only this one"));
    r[1] = mgf_radio(box, _("This one and all &later ones"));
    r[2] = mgf_radio(box, _("&All of them"));
    mgf_set_enabled(r[0], one);
    mgf_set_checked(r[one ? 0 : 1], 1);
    mgf_set_stretch(mgf_spacer(col), 1);
    mgf_dialog_buttons(d, col, MGF_OK | MGF_CANCEL);
    mgf_set_focus(r[one ? 0 : 1]);
    asking = d;
    int ok = mgf_dialog_run(d);
    asking = NULL;
    int s = mgf_checked(r[0]) ? SCOPE_ONE : mgf_checked(r[1]) ? SCOPE_LATER : SCOPE_ALL;
    mgf_close(d);
    return ok ? s : -1;
}

static void delete_it(const struct happening *h)
{
    char q[600];
    int scope = SCOPE_ALL;
    PimNode *cal = h->o.repeats ? calendar_of(h) : NULL;
    int series = cal && pim_master(cal);        /* no: a single day of one that is somewhere else */
    pim_free(cal);
    if (h->b->s->readonly) {
        mgf_message(win, "info", "ok", _("This calendar can only be read."));
        return;
    }
    if (series) {
        if ((scope = ask_scope(win, _("Delete"), _("It repeats. Delete:"), 1)) < 0) return;
    } else {
        snprintf(q, sizeof q, _("Delete \"%.300s\"?"), h->title);
        if (!sure(win, q)) return;
        if (h->o.repeats) scope = SCOPE_ONE;
    }
    if (event_remove(h, scope) != 0) mgf_message(win, "error", "ok", _("It could not be deleted."));
    changed();
}

/* ---- The dialog -------------------------------------------------------------------------------------------- */

struct box {
    MgfWidget *d, *title, *place, *book, *all_day, *day[2], *time[2], *rule, *until, *until_day, *alarm, *notes;
    int64_t start, end;                 /* as shown last: the end follows the start */
    int all_day_was, readonly;
};
static const int alarms[] = { -1, 0, 5, 10, 15, 30, 60, 120, 1440, 2880, 10080 };
#define NALARMS (int)(sizeof alarms / sizeof *alarms)

static void alarm_name(int m, char *out, size_t n)
{
    if (m < 0) snprintf(out, n, "%s", _("None"));
    else if (m == 0) snprintf(out, n, "%s", _("When it begins"));
    else if (m % 10080 == 0) snprintf(out, n, ngettext("%d week before", "%d weeks before", (unsigned)(m / 10080)), m / 10080);
    else if (m % 1440 == 0) snprintf(out, n, ngettext("%d day before", "%d days before", (unsigned)(m / 1440)), m / 1440);
    else if (m % 60 == 0) snprintf(out, n, ngettext("%d hour before", "%d hours before", (unsigned)(m / 60)), m / 60);
    else snprintf(out, n, ngettext("%d minute before", "%d minutes before", (unsigned)m), m);
}

static void show_when(struct box *g)
{
    char t[60];
    int64_t last = g->end - (g->all_day_was ? DAY : 0);
    short_day(g->start, t, sizeof t);
    mgf_set_text(g->day[0], t);
    short_day(last, t, sizeof t);
    mgf_set_text(g->day[1], t);
    if (!g->all_day_was) {
        hour_text(g->start, t, sizeof t);
        mgf_set_text(g->time[0], t);
        hour_text(g->end, t, sizeof t);
        mgf_set_text(g->time[1], t);
    }
    for (int i = 0; i < 2; i++) mgf_set_enabled(g->time[i], !g->all_day_was && !g->readonly);
}

static void rules_named(struct box *g)          /* "every month on the second Tuesday": by the day */
{
    static const char *const nth[] = { N_("Every month, the first %s"), N_("Every month, the second %s"), N_("Every month, the third %s"), N_("Every month, the fourth %s"), N_("Every month, the last %s") };
    int at = mgf_combo_current(g->rule), as_is = mgf_combo_count(g->rule) > R_AS_IS, d;
    char day[60], t[200];
    struct intl_time it = { 0 };
    pim_date(g->start, &it.year, &it.month, &it.day);
    d = it.day;
    intl_strftime(day, sizeof day, "%A", &it);
    mgf_combo_clear(g->rule);
    mgf_combo_add(g->rule, _("Never"));
    mgf_combo_add(g->rule, _("Every day"));
    snprintf(t, sizeof t, _("Every week, on %s"), day);
    mgf_combo_add(g->rule, t);
    mgf_combo_add(g->rule, _("Monday to Friday"));
    snprintf(t, sizeof t, _("Every other week, on %s"), day);
    mgf_combo_add(g->rule, t);
    snprintf(t, sizeof t, _("Every month, on day %d"), d);
    mgf_combo_add(g->rule, t);
    snprintf(t, sizeof t, _(nth[d > 28 ? 4 : (d - 1) / 7]), day);
    mgf_combo_add(g->rule, t);
    mgf_combo_add(g->rule, _("Every year"));
    if (as_is) mgf_combo_add(g->rule, _("Another way (kept as it is)"));
    mgf_combo_set_current(g->rule, at < 0 ? 0 : at);
}

/* What the fields say, or 0 and a message. */
static int read_when(struct box *g, int loud)
{
    int64_t a, b;
    int m[2] = { 0, 0 }, all = mgf_checked(g->all_day);
    const char *wrong = NULL;
    if (parse_day(mgf_text(g->day[0]), &a) != 0 || parse_day(mgf_text(g->day[1]), &b) != 0) wrong = _("One of the days is not a date.");
    else if (!all && (parse_clock(mgf_text(g->time[0]), &m[0]) != 0 || parse_clock(mgf_text(g->time[1]), &m[1]) != 0)) wrong = _("One of the times is not a time of the day.");
    if (wrong) {
        if (loud) mgf_message(g->d, "warning", "ok", wrong);
        return 0;
    }
    a += m[0] * 60;
    b += all ? DAY : m[1] * 60;
    int64_t length = g->end - g->start;
    if (a != g->start && b == g->end && length >= 0) b = a + length;    /* it moves as a whole */
    if (b < a || (all && b == a)) {
        if (loud) {
            mgf_message(g->d, "warning", "ok", _("It would end before it begins."));
            return 0;
        }
        b = a + (all ? DAY : 3600);
    }
    int other = floor_day(a) != floor_day(g->start);
    g->start = a;
    g->end = b;
    if (other) rules_named(g);
    return 1;
}

static void on_left(MgfWidget *w, void *data)   /* a day's or an hour's field */
{
    struct box *g = data;
    (void)w;
    if (read_when(g, 0)) show_when(g);
}

static void on_all_day(MgfWidget *w, void *data)
{
    struct box *g = data;
    (void)w;
    int all = mgf_checked(g->all_day);
    if (all == g->all_day_was)
        return;
    if (all) {
        g->start = floor_day(g->start);
        g->end = floor_day(g->end > g->start ? g->end - 1 : g->end) + DAY;
        if (g->end <= g->start) g->end = g->start + DAY;
    } else {
        g->end += 10 * 3600 - DAY;
        g->start += 9 * 3600;
    }
    g->all_day_was = all;
    show_when(g);
}

static int64_t picking;
static MgfWidget *picker;
static void picked(int64_t day) { picking = day; mgf_dialog_done(picker, 1); }

static void pick(struct box *g, MgfWidget *field)
{
    if (parse_day(mgf_text(field), &picking) != 0) picking = today();
    picker = mgf_dialog(g->d, _("Day"), 230, 200);
    if (!picker)
        return;
    MgfWidget *col = mgf_vbox(picker), *s = small_new(col, &picking, picked);
    mgf_set_stretch(s, 1);
    if (mgf_dialog_run(picker) == 1) {
        char t[60];
        short_day(picking, t, sizeof t);
        mgf_set_text(field, t);
        if (field != g->until_day) on_left(NULL, g);
        else mgf_set_checked(g->until, 1);
    }
    mgf_close(picker);
}
static void on_pick0(MgfWidget *w, void *data) { (void)w; pick(data, ((struct box *)data)->day[0]); }
static void on_pick1(MgfWidget *w, void *data) { (void)w; pick(data, ((struct box *)data)->day[1]); }
static void on_pick2(MgfWidget *w, void *data) { (void)w; pick(data, ((struct box *)data)->until_day); }

static void on_rule(MgfWidget *w, void *data)
{
    struct box *g = data;
    int on = mgf_combo_current(g->rule) > 0 && !g->readonly;
    (void)w;
    mgf_set_enabled(g->until, on);
    mgf_set_enabled(g->until_day, on && mgf_checked(g->until));
    if (on && mgf_checked(g->until) && !*mgf_text(g->until_day)) {
        char t[60];
        short_day(g->start + 30 * DAY, t, sizeof t);
        mgf_set_text(g->until_day, t);
    }
}

static struct wanted *want;
static void on_ok(MgfWidget *w, void *data)
{
    struct box *g = data;
    int64_t day;
    (void)w;
    if (!read_when(g, 1))
        return;
    int rule = mgf_combo_current(g->rule);
    want->until = 0;
    if (rule > 0 && mgf_checked(g->until)) {
        if (parse_day(mgf_text(g->until_day), &day) != 0 || day < floor_day(g->start)) {
            mgf_message(g->d, "warning", "ok", _("The last day of the series is not a date after its first one."));
            return;
        }
        want->until = day;
    }
    want->rule = rule;
    mgf_dialog_done(g->d, 1);
}

static MgfWidget *when_row(struct box *g, MgfWidget *form, const char *label, int i, MgfHandler on_pick)
{
    MgfWidget *row = mgf_hbox(form);
    g->day[i] = mgf_lineedit(row, "");
    mgf_set_stretch(g->day[i], 3);
    MgfWidget *b = mgf_button(row, "...");
    mgf_set_size_hint(b, 34, -1);
    mgf_set_enabled(b, !g->readonly);
    mgf_on(b, MGF_CLICKED, on_pick, g);
    g->time[i] = mgf_lineedit(row, "");
    mgf_set_stretch(g->time[i], 2);
    MgfWidget *l = mgf_form_row(form, label, row);
    mgf_label_set_buddy(l, g->day[i]);
    mgf_on(g->day[i], MGF_FOCUS_OUT, on_left, g);
    mgf_on(g->time[i], MGF_FOCUS_OUT, on_left, g);
    return row;
}

/* h NULL: a new one, start..end. */
static void dialog(const struct happening *h, int64_t start, int64_t end, int all_day)
{
    struct wanted w = { .alarm = -2 };
    struct box g = { .start = start, .end = end, .all_day_was = all_day, .readonly = h && h->b->s->readonly };
    struct book *mine[200];
    PimNode *cal = h ? calendar_of(h) : NULL;
    const PimNode *ev = NULL, *m = cal ? pim_master(cal) : NULL;
    char t[200], *notes = NULL, *title_was = NULL, *place_was = NULL;
    int n = 0, at = 0, had_alarm = -1;
    if (!h && !book_to_write()) {
        mgf_message(win, "info", "ok", _("There is no calendar that can be written. View, New Calendar makes one."));
        return;
    }
    if (h && !cal)
        return;
    if (h) {
        /* This one of the series: its own description, if it has one. */
        for (const PimNode *x = pim_child(cal, "VEVENT"); x; x = pim_next(x, "VEVENT")) {
            PimTime r;
            if (pim_time(pim_prop(x, "RECURRENCE-ID"), &r) == 0 && pim_moment(cal, &r) == h->o.original) ev = x;
        }
        if (!ev) ev = m ? m : pim_child(cal, "VEVENT");
        notes = pim_text_of(ev, "DESCRIPTION");
    }
    g.d = mgf_dialog(win, h ? _("Event") : _("New Event"), 500, 500);
    if (!g.d) {
        free(notes);
        pim_free(cal);
        return;
    }
    want = &w;
    MgfWidget *col = mgf_vbox(g.d), *form = mgf_form(col), *row;
    g.title = mgf_lineedit(form, h ? h->title : "");
    mgf_lineedit_set_max(g.title, 200);
    mgf_form_row(form, _("&What:"), g.title);
    g.place = mgf_lineedit(form, h ? h->place : "");
    mgf_lineedit_set_max(g.place, 200);
    mgf_form_row(form, _("W&here:"), g.place);
    if (h) {                                    /* (a field may show less than there is) */
        title_was = strdup(mgf_text(g.title));
        place_was = strdup(mgf_text(g.place));
    }
    g.all_day = mgf_checkbox(form, _("The whole &day"), all_day);
    mgf_form_row(form, "", g.all_day);
    when_row(&g, form, _("&Begins:"), 0, on_pick0);
    when_row(&g, form, _("&Ends:"), 1, on_pick1);
    g.rule = mgf_combobox(form);
    mgf_form_row(form, _("&Repeats:"), g.rule);
    row = mgf_hbox(form);
    g.until = mgf_checkbox(row, _("&until"), 0);
    g.until_day = mgf_lineedit(row, "");
    mgf_set_stretch(g.until_day, 1);
    MgfWidget *b = mgf_button(row, "...");
    mgf_set_size_hint(b, 34, -1);
    mgf_set_enabled(b, !g.readonly);
    mgf_on(b, MGF_CLICKED, on_pick2, &g);
    mgf_form_row(form, "", row);
    g.alarm = mgf_combobox(form);
    mgf_form_row(form, _("Re&minder:"), g.alarm);
    g.book = mgf_combobox(form);
    mgf_form_row(form, _("&Calendar:"), g.book);

    const char *rule = m ? pim_value(m, "RRULE") : "";
    int which = m && h->o.repeats ? *rule ? rule_which(rule, master_start(cal, m)) : R_AS_IS : R_NONE;
    /* (a master on another weekday than this one: the names go by this one) */
    if (which != R_NONE && which != R_AS_IS && which != R_DAILY && which != R_WORKDAYS && h && h->o.start != h->o.original) which = R_AS_IS;
    if (h && h->o.repeats && !m) which = R_AS_IS;
    for (int i = 0; i <= (which == R_AS_IS ? R_AS_IS : R_YEARLY); i++) mgf_combo_add(g.rule, "");
    mgf_combo_set_current(g.rule, which);
    rules_named(&g);
    PimRule r;
    if (*rule && pim_rule(rule, &r) == 0 && r.has_until) {
        w.until = floor_day(r.until.date || !*r.until.zone ? r.until.clock : pim_clock(pim_moment(cal, &r.until), NULL));
        short_day(w.until, t, sizeof t);
        mgf_set_text(g.until_day, t);
        mgf_set_checked(g.until, 1);
    }
    int64_t until_was = w.until;
    on_rule(NULL, &g);
    if (h && h->o.repeats && !m) mgf_set_enabled(g.rule, 0);
    mgf_on(g.rule, MGF_CHANGED, on_rule, &g);
    mgf_on(g.until, MGF_CHANGED, on_rule, &g);
    mgf_on(g.all_day, MGF_CHANGED, on_all_day, &g);

    PimAlarm a;
    int extra = 0;
    if (ev && pim_alarm(ev, 0, &a) == 0) {
        had_alarm = -2;
        for (int i = 1; i < NALARMS; i++)
            if (!a.absolute && !a.from_end && a.seconds == -60 * (int64_t)alarms[i]) had_alarm = alarms[i];
        PimAlarm second;
        if (pim_alarm(ev, 1, &second) == 0) had_alarm = -2;
        extra = had_alarm == -2;
    }
    for (int i = 0; i < NALARMS; i++) {
        alarm_name(alarms[i], t, sizeof t);
        mgf_combo_add(g.alarm, t);
        if (alarms[i] == had_alarm) at = i;
    }
    if (extra) at = mgf_combo_add(g.alarm, _("Another one (kept as it is)"));
    mgf_combo_set_current(g.alarm, extra ? NALARMS : at);

    at = 0;
    for (int i = 0; i < nbooks && n < 200; i++) {
        if (books[i].s->readonly && !(h && h->b == &books[i])) continue;
        if (h && h->b == &books[i]) at = n;
        mine[n++] = &books[i];
        mgf_combo_add(g.book, books[i].s->name);
    }
    mgf_combo_set_current(g.book, at);
    MgfWidget *l = mgf_label(col, _("&Notes:"));
    g.notes = mgf_textedit(col, notes ? notes : "");
    mgf_textedit_set_wrap(g.notes, 1);
    mgf_label_set_buddy(l, g.notes);
    mgf_set_stretch(g.notes, 1);
    const PimProp *who = ev ? pim_prop(ev, "ORGANIZER") : NULL;
    if (who) {
        const char *cn = pim_param(who, "CN"), *v = who->value;
        if (!strncasecmp(v, "mailto:", 7)) v += 7;
        snprintf(t, sizeof t, _("Invited by %s"), *cn ? cn : v);
        MgfWidget *label = mgf_label(col, "");
        char q[400];                            /* its & are no shortcuts */
        size_t k = 0;
        for (const char *p = t; *p && k < sizeof q - 2; p++) {
            if (*p == '&') q[k++] = '&';
            q[k++] = *p;
        }
        q[k] = 0;
        mgf_set_text(label, q);
    }
    show_when(&g);
    row = mgf_hbox(col);
    mgf_spacer(row);
    if (!g.readonly) {
        MgfWidget *ok = mgf_button(row, _("OK"));
        mgf_button_set_default(ok, 1);
        mgf_on(ok, MGF_CLICKED, on_ok, &g);
    } else {
        MgfWidget *off[] = { g.title, g.place, g.all_day, g.day[0], g.day[1], g.rule, g.until, g.until_day, g.alarm, g.book };
        for (size_t i = 0; i < sizeof off / sizeof *off; i++) mgf_set_enabled(off[i], 0);
        mgf_textedit_set_readonly(g.notes, 1);
    }
    mgf_dialog_buttons(g.d, row, MGF_CANCEL);
    mgf_set_focus(g.readonly ? g.notes : g.title);
    int ok = mgf_dialog_run(g.d) == 1;
    if (ok) {
        w.title = title_was && !strcmp(title_was, mgf_text(g.title)) ? NULL : mgf_text(g.title);
        w.place = place_was && !strcmp(place_was, mgf_text(g.place)) ? NULL : mgf_text(g.place);
        w.notes = mgf_text(g.notes);
        w.start = g.start;
        w.end = g.end;
        w.all_day = g.all_day_was;
        w.to = mine[mgf_combo_current(g.book) < 0 ? 0 : mgf_combo_current(g.book)];
        int i = mgf_combo_current(g.alarm);
        w.alarm = i >= NALARMS || i < 0 || (h && alarms[i] == had_alarm) ? -2 : alarms[i];
        w.scope = SCOPE_ALL;
        if (h && h->o.repeats && m) {
            int rule_same = w.rule == which && w.until == until_was;
            w.scope = ask_scope(g.d, _("Event"), _("It repeats. Change:"), rule_same && w.to == h->b);
            if (w.scope == SCOPE_ONE) w.rule = R_AS_IS;
        }
        if (w.scope >= 0 && event_apply(h, &w) != 0) mgf_message(g.d, "error", "ok", errno == ENOSPC ? _("The disk is full.") : _("It could not be saved."));
    }
    mgf_close(g.d);
    free(notes);
    free(title_was);
    free(place_was);
    pim_free(cal);
    if (ok) changed();
}

/* (the happening goes when the calendars are looked at again: a copy stays) */
static void with_copy(const struct happening *h, void (*fn)(const struct happening *))
{
    struct happening c = *h;
    c.uid = strdup(h->uid);
    c.title = strdup(h->title);
    c.place = strdup(h->place);
    if (c.uid && c.title && c.place) fn(&c);
    free(c.uid);
    free(c.title);
    free(c.place);
}

static void open_it(const struct happening *h) { dialog(h, h->start, h->end, h->o.all_day); }
void event_open(const struct happening *h) { with_copy(h, open_it); }
void event_delete(const struct happening *h) { with_copy(h, delete_it); }

void event_new(int64_t start, int minutes)
{
    if (minutes == 0) dialog(NULL, floor_day(start), floor_day(start) + DAY, 1);
    else dialog(NULL, start, start + minutes * 60, 0);
}

/* ---- Files ------------------------------------------------------------------------------------------------------ */

struct first { PimOccur o; int have; };
static int first_one(void *data, const PimOccur *o)
{
    struct first *f = data;
    if (!f->have || o->start < f->o.start) f->o = *o;
    f->have = 1;
    return 0;
}

int import_node(MgfWidget *owner, const PimNode *file, const char *name)
{
    int n = 0, cancelled = 0;
    char text[1500] = "", t[700];
    struct book *mine[200];
    int nmine = 0;
    for (const PimNode *cal = pim_child(file, "VCALENDAR"); cal; cal = pim_next(cal, "VCALENDAR")) {
        cancelled |= !strcasecmp(pim_value(cal, "METHOD"), "CANCEL");
        for (const PimNode *ev = pim_child(cal, "VEVENT"); ev; ev = pim_next(ev, "VEVENT")) {
            if (pim_prop(ev, "RECURRENCE-ID")) continue;
            if (n++ >= 5) continue;
            PimTime at;
            char day[100] = "", hour[60] = "";
            char *title = pim_text_of(ev, "SUMMARY"), *place = pim_text_of(ev, "LOCATION");
            if (pim_time(pim_prop(ev, "DTSTART"), &at) == 0) {
                int64_t c = at.date ? at.clock : pim_clock(pim_moment(cal, &at), NULL);
                day_text(c, day, sizeof day);
                if (!at.date) hour_text(c, hour, sizeof hour);
            }
            snprintf(t, sizeof t, "%s%.200s\n    %s%s%s%s%.200s", *text ? "\n" : "", title && *title ? title : _("(no title)"), day, *hour ? ", " : "", hour, place && *place ? "\n    " : "", place ? place : "");
            strncat(text, t, sizeof text - strlen(text) - 1);
            free(title);
            free(place);
        }
    }
    if (!n) {
        mgf_message(owner, "warning", "ok", _("There are no events in this file."));
        return 0;
    }
    if (n > 5) {
        snprintf(t, sizeof t, ngettext("\n... and %d more", "\n... and %d more", (unsigned)(n - 5)), n - 5);
        strncat(text, t, sizeof text - strlen(text) - 1);
    }
    MgfWidget *d = mgf_dialog(owner, name, 460, 320);
    if (!d)
        return 0;
    MgfWidget *col = mgf_vbox(d);
    if (cancelled) mgf_label_set_wrap(mgf_label(col, _("The organiser called this off. Adding it changes the event that is here.")), 2);
    MgfWidget *what = mgf_textedit(col, text), *form = mgf_form(col), *to = mgf_combobox(form);
    mgf_textedit_set_readonly(what, 1);
    mgf_textedit_set_wrap(what, 1);
    mgf_set_stretch(what, 1);
    mgf_form_row(form, _("&Add to:"), to);
    for (int i = 0; i < nbooks && nmine < 200; i++)
        if (!books[i].s->readonly) {
            mine[nmine++] = &books[i];
            mgf_combo_add(to, books[i].s->name);
        }
    mgf_combo_set_current(to, 0);
    mgf_dialog_buttons(d, col, MGF_OK | MGF_CANCEL);
    mgf_set_focus(to);
    int ok = mgf_dialog_run(d) == 1 && nmine, at = mgf_combo_current(to), k = 0;
    mgf_close(d);
    if (ok) {
        k = pim_import(mine[at < 0 ? 0 : at]->s, file);
        if (k < 0) mgf_message(owner, "error", "ok", _("They could not be saved."));
        changed();
        const PimNode *cal = pim_child(file, "VCALENDAR");
        struct first f = { 0 };
        pim_occurrences(cal, 0, (int64_t)1 << 33, first_one, &f);
        if (f.have && k > 0) go_to(floor_day(pim_clock(f.o.start, NULL)));
    }
    return k;
}
