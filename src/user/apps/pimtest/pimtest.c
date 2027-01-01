/*
 * pimtest - checks libpim: files read and written, times in their zones,
 * events that repeat, alarms, the store (docs/pim.md).
 *
 *   pimtest                       the checks (the boot tests run them)
 *   pimtest URL USER PASSWORD     against a server, too (tools of the tests)
 *   pimtest --rule START RULE TO  what a rule gives, one a line
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "pim.h"

static int failed;
static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    failed += !ok;
}

/* ---- Trees -------------------------------------------------------------------- */

static void trees(void)
{
    static const char t[] =
        "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:a1\r\nSUMMARY;LANGUAGE=en:Meeting\\, the \r\n long one\\nsecond line\r\n"
        "ATTENDEE;CN=\"Lee; Ann\";PARTSTAT=ACCEPTED:mailto:ann@example.org\r\nX-KEEP;A=^nb^'c:some;thing\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
    PimNode *f = pim_parse(t, sizeof t - 1), *cal = pim_child(f, "VCALENDAR"), *ev = pim_child(cal, "VEVENT");
    char *s = pim_text_of(ev, "SUMMARY");
    check(s && !strcmp(s, "Meeting, the long one\nsecond line"), "a folded line and its backslashes");
    free(s);
    check(!strcmp(pim_param(pim_prop(ev, "ATTENDEE"), "CN"), "Lee; Ann") && !strcmp(pim_value(ev, "ATTENDEE"), "mailto:ann@example.org"), "a parameter in quotes");
    check(!strcmp(pim_param(pim_prop(ev, "X-KEEP"), "A"), "\nb\"c"), "a parameter's ^ signs");
    char *w = pim_write(f, NULL);
    PimNode *g = w ? pim_parse(w, strlen(w)) : NULL;
    char *w2 = g ? pim_write(g, NULL) : NULL;
    check(w2 && !strcmp(w, w2) && strstr(w, "X-KEEP;A=^nb^'c:some;thing\r\n"), "written and read again: the same, unknown things too");
    free(w);
    free(w2);
    pim_free(g);
    char many[600] = "";
    for (int i = 0; i < 90; i++) strcat(many, i % 3 ? "\xC3\xA9" : "\xE2\x82\xAC");
    pim_set_text(ev, "SUMMARY", many);
    w = pim_write(f, NULL);
    int longest = 0, split = 0;
    for (char *l = w; l && *l; l = strchr(l, '\n') + 1) {
        int n = (int)strcspn(l, "\r");
        if (n > longest) longest = n;
        split |= ((unsigned char)(*l == ' ' ? l[1] : *l) & 0xC0) == 0x80;
    }
    g = w ? pim_parse(w, strlen(w)) : NULL;
    s = pim_text_of(pim_child(pim_child(g, "VCALENDAR"), "VEVENT"), "SUMMARY");
    check(longest <= 75 && !split && s && !strcmp(s, many), "long lines are folded between letters");
    free(s);
    free(w);
    pim_free(g);
    /* Cut off anywhere, and lines that are none. */
    for (size_t i = 0; i < sizeof t; i++) pim_free(pim_parse(t, i));
    static const char odd[] = "END:VCARD\nBEGIN:VCARD\nFN\n:x\nBEGIN:A\nBEGIN:B\nEND:VCARD\nBEGIN:VCARD\nFN:Bob\nEND:VCARD";
    g = pim_parse(odd, sizeof odd - 1);
    check(g && pim_next(pim_child(g, "VCARD"), "VCARD") && !strcmp(pim_value(pim_next(pim_child(g, "VCARD"), "VCARD"), "FN"), "Bob"), "damaged files do no harm");
    pim_free(g);
    pim_free(f);
}

static void cards(void)
{
    static const char t[] =
        "BEGIN:VCARD\r\nVERSION:3.0\r\nN:Lee;Ann;Mary\\, Jane;;\r\nFN:Ann Lee\r\nitem1.EMAIL;TYPE=INTERNET,HOME;type=pref:ann@example.org\r\nitem1.X-ABLabel:Home\r\n"
        "ADR;TYPE=work:;;1 Main St\\;2;Town;;1234;Land\r\nEND:VCARD\r\n"
        "BEGIN:VCARD\r\nVERSION:2.1\r\nN;CHARSET=UTF-8;ENCODING=QUOTED-PRINTABLE:K=C3=B6nig;J=C3=B6=\r\nrg\r\nTEL;CELL;PREF:+36 1 234\r\nEND:VCARD\r\n";
    PimNode *f = pim_parse(t, sizeof t - 1), *a = pim_child(f, "VCARD"), *b = pim_next(a, "VCARD");
    char *x = pim_field(pim_prop(a, "N"), 2), *y = pim_field(pim_prop(a, "ADR"), 2), *z = pim_field(pim_prop(a, "ADR"), 9);
    check(x && !strcmp(x, "Mary, Jane") && y && !strcmp(y, "1 Main St;2") && z && !*z, "a card's fields");
    const PimProp *m = pim_prop(a, "EMAIL");
    check(m && m->group && !strcmp(m->group, "item1") && pim_has_type(m, "home") && pim_has_type(m, "PREF") && !pim_has_type(m, "work"), "its kinds, and groups");
    free(x);
    free(y);
    x = pim_field(pim_prop(b, "N"), 0);
    y = pim_field(pim_prop(b, "N"), 1);
    check(x && !strcmp(x, "K\xC3\xB6nig") && y && !strcmp(y, "J\xC3\xB6rg") && pim_has_type(pim_prop(b, "TEL"), "cell"), "an old telephone's card (2.1)");
    free(x);
    free(y);
    free(z);
    pim_free(f);
}

/* ---- Times ---------------------------------------------------------------------- */

static int64_t at(const char *s, const char *zone)
{
    PimTime t;
    return pim_time_parse(s, zone, &t) == 0 ? pim_moment(NULL, &t) : -1;
}

static void times(void)
{
    int y, m, d;
    check(at("20261230T190000Z", "") == 1798657200, "a time in UTC");
    check(at("20260701T120000", "Europe/Budapest") == at("20260701T100000Z", "") && at("20261230T120000", "Europe/Budapest") == at("20261230T110000Z", ""), "summer and winter");
    check(at("20261025T023000", "Europe/Budapest") == at("20261025T003000Z", ""), "an hour that comes twice: the first");
    check(at("20260329T023000", "Europe/Budapest") == at("20260329T013000Z", ""), "an hour that is left out");
    check(at("20260701T120000", "W. Europe Standard Time") == at("20260701T100000Z", "") && at("20260701T120000", "/x.org/Europe/London") == at("20260701T110000Z", ""), "other programs' names of zones");
    pim_date(pim_day(2026, 14, 31), &y, &m, &d);
    check(y == 2027 && m == 3 && d == 3 && pim_weekday(pim_day(2026, 12, 30)) == 2 && pim_weekday(pim_day(1969, 12, 28)) == 6, "days and weekdays");
    int64_t s = 0, u = 0, bad = 0;
    check(pim_duration("-P1DT2H30M", &s) == 0 && s == -(86400 + 9000) && pim_duration("P2W", &u) == 0 && u == 1209600 && pim_duration("P", &bad) != 0, "durations");
    static const char own[] =
        "BEGIN:VCALENDAR\nBEGIN:VTIMEZONE\nTZID:Mine\nBEGIN:STANDARD\nDTSTART:19701025T030000\nRRULE:FREQ=YEARLY;BYDAY=-1SU;BYMONTH=10\nTZOFFSETFROM:+0530\nTZOFFSETTO:+0430\nEND:STANDARD\n"
        "BEGIN:DAYLIGHT\nDTSTART:19700329T020000\nRRULE:FREQ=YEARLY;BYDAY=-1SU;BYMONTH=3\nTZOFFSETFROM:+0430\nTZOFFSETTO:+0530\nEND:DAYLIGHT\nEND:VTIMEZONE\n"
        "BEGIN:VEVENT\nDTSTART;TZID=Mine:20260701T120000\nDTEND;TZID=Mine:20261230T120000\nEND:VEVENT\nEND:VCALENDAR\n";
    PimNode *f = pim_parse(own, sizeof own - 1), *cal = pim_child(f, "VCALENDAR"), *ev = pim_child(cal, "VEVENT");
    PimTime a = { 0 }, b = { 0 };
    pim_time(pim_prop(ev, "DTSTART"), &a);
    pim_time(pim_prop(ev, "DTEND"), &b);
    check(pim_moment(cal, &a) == at("20260701T063000Z", "") && pim_moment(cal, &b) == at("20261230T073000Z", ""), "a zone the file describes");
    pim_free(f);
    cal = pim_new_calendar();
    ev = pim_new(cal, "VEVENT");
    pim_time_parse("20260701T120000", "Europe/Budapest", &a);
    pim_set_time(ev, "DTSTART", &a);
    pim_set_time(ev, "DTEND", &a);
    char *w = pim_write(cal, NULL);
    check(w && strstr(w, "DTSTART;TZID=Europe/Budapest:20260701T120000\r\n") && strstr(w, "RRULE:FREQ=YEARLY;BYMONTH=3;BYDAY=-1SU\r\n") && strstr(w, "DTSTART:19700329T020000\r\n")
          && strstr(w, "TZOFFSETTO:+0200\r\n") && strstr(w, "BEGIN:VTIMEZONE") < strstr(w, "BEGIN:VEVENT") && !strstr(strstr(w, "END:VTIMEZONE") + 5, "BEGIN:VTIMEZONE"), "a zone is described in the file, once");
    free(w);
    pim_free(cal);
}

/* ---- Events that repeat ------------------------------------------------------------ */

struct list { char text[2000]; int n; const char *zone; PimOccur last; };
static int note(void *data, const PimOccur *o)
{
    struct list *l = data;
    int y, m, d, s;
    int64_t c = pim_clock(o->start, l->zone);
    pim_date(c, &y, &m, &d);
    s = (int)(c - pim_day(y, m, d));
    size_t k = strlen(l->text);
    if (k + 40 < sizeof l->text) snprintf(l->text + k, sizeof l->text - k, "%s%04d%02d%02dT%02d%02d", k ? " " : "", y, m, d, s / 3600, s / 60 % 60);
    l->n++;
    l->last = *o;
    return 0;
}

static struct list happen(const char *events, const char *from, const char *to)
{
    struct list l = { .zone = "Europe/Budapest" };
    char t[3000];
    snprintf(t, sizeof t, "BEGIN:VCALENDAR\n%sEND:VCALENDAR\n", events);
    PimNode *f = pim_parse(t, strlen(t));
    pim_occurrences(pim_child(f, "VCALENDAR"), at(from, l.zone), at(to, l.zone), note, &l);
    pim_free(f);
    l.last.event = NULL;
    return l;
}

static void rule_is(const char *start, const char *rule, const char *more, const char *want, const char *what)
{
    char t[1000];
    snprintf(t, sizeof t, "BEGIN:VEVENT\nUID:1\nDTSTART;TZID=Europe/Budapest:%s\nDURATION:PT1H\nRRULE:%s\n%sEND:VEVENT\n", start, rule, more);
    struct list l = happen(t, "20260101T0000", "20270101T0000");
    int ok = !strcmp(l.text, want);
    check(ok, what);
    if (!ok) printf("    %s\n    %s\n", l.text, want);
}

static void repeats(void)
{
    rule_is("20260323T0900", "FREQ=WEEKLY;COUNT=3", "", "20260323T0900 20260330T0900 20260406T0900", "each Monday at 9, over the change to summer");
    rule_is("20260101T0800", "FREQ=MONTHLY;BYDAY=-1FR;UNTIL=20260501T000000Z", "", "20260101T0800 20260130T0800 20260227T0800 20260327T0800 20260424T0800", "the last Friday of the month");
    rule_is("20260131T0800", "FREQ=MONTHLY;COUNT=4", "", "20260131T0800 20260331T0800 20260531T0800 20260731T0800", "the 31st, where there is one");
    rule_is("20260105T0800", "FREQ=MONTHLY;BYDAY=MO,TU,WE,TH,FR;BYSETPOS=1,-1;COUNT=4", "", "20260105T0800 20260130T0800 20260202T0800 20260227T0800", "the first and the last weekday");
    rule_is("20260106T0800", "FREQ=WEEKLY;INTERVAL=2;BYDAY=TU,SU;WKST=SU;COUNT=4", "", "20260106T0800 20260118T0800 20260120T0800 20260201T0800", "every other week, which begins on Sunday");
    rule_is("20200229T0800", "FREQ=YEARLY", "", "", "the 29th of February, in a year without");
    rule_is("20200101T0800", "FREQ=YEARLY;BYWEEKNO=20;BYDAY=MO", "", "20260511T0800", "Monday of week 20");
    rule_is("20260601T0800", "FREQ=DAILY;COUNT=5", "EXDATE;TZID=Europe/Budapest:20260602T080000,20260604T080000\nRDATE;TZID=Europe/Budapest:20260620T080000\n", "20260601T0800 20260603T0800 20260605T0800 20260620T0800", "days left out, and one more");
    rule_is("20260601T0800", "FREQ=DAILY;BYHOUR=8,20;UNTIL=20260602T180000Z", "", "20260601T0800 20260601T2000 20260602T0800 20260602T2000", "twice a day");
    rule_is("20260601T2200", "FREQ=HOURLY;INTERVAL=3;COUNT=3", "", "20260601T2200 20260602T0100 20260602T0400", "every three hours");

    struct list l = happen("BEGIN:VEVENT\nUID:1\nDTSTART;TZID=Europe/Budapest:20260601T0800\nDTEND;TZID=Europe/Budapest:20260601T0900\nRRULE:FREQ=DAILY;COUNT=4\nSUMMARY:a\nEND:VEVENT\n"
                           "BEGIN:VEVENT\nUID:1\nRECURRENCE-ID:20260602T060000Z\nDTSTART:20260610T100000Z\nDTEND:20260610T110000Z\nEND:VEVENT\n"
                           "BEGIN:VEVENT\nUID:1\nRECURRENCE-ID;TZID=Europe/Budapest:20260603T080000\nSTATUS:CANCELLED\nDTSTART:20260603T100000Z\nEND:VEVENT\n", "20260601T0000", "20260701T0000");
    check(!strcmp(l.text, "20260601T0800 20260604T0800 20260610T1200") && l.last.repeats && l.last.original == at("20260602T060000Z", ""), "one of a series moved, one cancelled");

    /* A day is a day wherever one is. */
    char *zone = strdup(pim_here());
    l = happen("BEGIN:VEVENT\nUID:2\nDTSTART;VALUE=DATE:20260601\nDTEND;VALUE=DATE:20260603\nRRULE:FREQ=WEEKLY;UNTIL=20260615\nEND:VEVENT\n", "20260601T1200", "20260701T0000");
    check(l.n == 3 && l.last.all_day && l.last.end - l.last.start == 2 * 86400 && l.last.start == pim_from_clock(pim_day(2026, 6, 15), zone), "whole days");
    free(zone);
    l = happen("BEGIN:VEVENT\nUID:3\nDTSTART:19700101T080000Z\nDURATION:PT5M\nRRULE:FREQ=MINUTELY;INTERVAL=10\nEND:VEVENT\n", "20260601T0800", "20260601T0831");
    check(!strcmp(l.text, "20260601T0800 20260601T0810 20260601T0820 20260601T0830"), "from long ago, at once");
    PimRule r;
    check(pim_rule("FREQ=DAILY;BYDAY=XX", &r) != 0 && pim_rule("FREQ=DAILY;INTERVAL=0", &r) != 0 && pim_rule("BYDAY=MO", &r) != 0 && pim_rule("", &r) != 0, "rules that are none");
}

static int first_from(void *data, const PimOccur *o)
{
    PimOccur *out = data;
    if (!out->event || o->start < out->start) *out = *o;
    return 0;
}

static int count_one(void *data, const PimOccur *o)
{
    (void)o;
    ++*(int *)data;
    return 0;
}

static void changing(void)
{
    PimNode *cal = pim_new_calendar(), *ev = pim_new(cal, "VEVENT");
    PimTime t;
    PimAlarm a;
    pim_time_parse("20260302T0900", "Europe/Budapest", &t);
    pim_set_time(ev, "DTSTART", &t);
    t.clock += 3600;
    pim_set_time(ev, "DTEND", &t);
    pim_set_text(ev, "SUMMARY", "Team; weekly");
    pim_set(ev, "RRULE", "FREQ=WEEKLY");
    pim_set_alarm(ev, 15);
    pim_touch(ev);
    check(strlen(pim_value(ev, "UID")) == 36 && pim_alarm(ev, 0, &a) == 0 && a.seconds == -900 && pim_alarm(ev, 1, &a) != 0, "a new event with an alarm");
    int64_t year = at("20270101T000000Z", "");
    PimOccur o = { 0 };
    pim_occurrences(cal, at("20260401T000000Z", ""), year, first_from, &o);         /* in summer: the 6th */
    PimNode *x = pim_exception(cal, &o);
    check(x && !strcmp(pim_value(x, "DTSTART"), "20260406T090000") && !strcmp(pim_value(x, "RECURRENCE-ID"), "20260406T090000") && !pim_prop(x, "RRULE") && x == pim_exception(cal, &o), "one of them as an event of its own");
    if (x) {
        pim_time_parse("20260407T1000", "Europe/Budapest", &t);
        pim_set_time(x, "DTSTART", &t);
        t.clock += 3600;
        pim_set_time(x, "DTEND", &t);
    }
    int n = 0;
    pim_occurrences(cal, at("20260406T000000", "Europe/Budapest"), at("20260408T000000", "Europe/Budapest"), count_one, &n);
    memset(&o, 0, sizeof o);
    pim_occurrences(cal, at("20260406T000000", "Europe/Budapest"), year, first_from, &o);
    check(n == 1 && o.start == at("20260407T080000Z", ""), "moved to the next day");
    memset(&o, 0, sizeof o);
    pim_occurrences(cal, at("20260412T000000Z", ""), year, first_from, &o);
    check(pim_leave_out(cal, &o) == 0 && !strcmp(pim_value(pim_master(cal), "EXDATE"), "20260413T090000"), "one taken out");
    memset(&o, 0, sizeof o);
    pim_occurrences(cal, at("20260412T000000Z", ""), year, first_from, &o);
    check(o.start == at("20260420T070000Z", ""), "the next one stays");
    n = 0;
    check(pim_end_before(cal, &o) == 0, "the series ends before it");
    pim_occurrences(cal, at("20260101T000000Z", ""), year, count_one, &n);
    check(n == 6, "five of the rule and the one moved are left");
    pim_free(cal);
    static const char alone[] = "BEGIN:VCALENDAR\nBEGIN:VTIMEZONE\nTZID:Odd\nBEGIN:STANDARD\nDTSTART:19700101T000000\nTZOFFSETTO:-0500\nEND:STANDARD\nEND:VTIMEZONE\nBEGIN:VEVENT\nUID:1\nRECURRENCE-ID:20260601T080000Z\nDTSTART:20260601T090000Z\nEND:VEVENT\nEND:VCALENDAR\n";
    PimNode *f = pim_parse(alone, sizeof alone - 1);
    cal = pim_child(f, "VCALENDAR");
    check(!pim_master(cal) && pim_leave_out(cal, &o) != 0, "an exception alone has no series");
    check(pim_clock_in(cal, at("20260601T080000Z", ""), "Odd") == at("20260601T030000Z", ""), "a clock in the file's own zone");
    pim_free(f);
}

/* ---- The store -------------------------------------------------------------------------- */

static void wipe(const char *dir)
{
    static const char *const names[] = { "data", "data.new", "lock", "sync" };
    char p[300];
    for (int i = 0; i < 4; i++) {
        snprintf(p, sizeof p, "%s/%s", dir, names[i]);
        unlink(p);
    }
    rmdir(dir);
}

static PimNode *event(const char *what, const char *start)
{
    PimNode *cal = pim_new_calendar(), *ev = pim_new(cal, "VEVENT");
    PimTime t;
    pim_time_parse(start, "Europe/Budapest", &t);
    pim_set_time(ev, "DTSTART", &t);
    pim_set_text(ev, "SUMMARY", what);
    pim_touch(ev);
    return cal;
}

static void store(void)
{
    char dir[64], uid[40];
    snprintf(dir, sizeof dir, "/tmp/pimtest-%d", (int)getpid());
    wipe(dir);
    check(!pim_store_open(dir, PIM_CALENDAR, 0) && errno == ENOENT, "no store there yet");
    PimStore *s = pim_store_open(dir, PIM_CALENDAR, 1), *o = pim_store_open(dir, PIM_CALENDAR, 0);
    check(s && o, "a store made");
    if (!s || !o)
        return;
    snprintf(s->name, sizeof s->name, "Work\nX");
    check(pim_store_save(s) == 0 && pim_store_changed(o) && pim_store_reload(o) == 1 && !strcmp(o->name, "Work X"), "another program sees the change");
    PimNode *a = event("A", "20260601T0800"), *b = event("B", "20260602T0800");
    snprintf(uid, sizeof uid, "%s", pim_value(pim_child(a, "VEVENT"), "UID"));
    check(pim_store_put(s, uid, a) == 0 && pim_store_put(o, pim_value(pim_child(b, "VEVENT"), "UID"), b) == 0 && o->nitems == 2 && s->nitems == 1, "two programs write");
    pim_set_text(pim_child(a, "VEVENT"), "SUMMARY", "A2");
    check(pim_store_put(s, uid, a) == 0 && s->nitems == 2 && pim_store_find(s, uid) && !strcmp(pim_value(pim_master(pim_store_find(s, uid)->node), "SUMMARY"), "A2"), "neither loses the other's");
    check(pim_store_delete(o, uid) == 0 && o->nitems == 1 && !pim_store_find(o, uid), "one deleted");
    pim_free(a);
    pim_free(b);
    static const char file[] =
        "BEGIN:VCALENDAR\nBEGIN:VTIMEZONE\nTZID:Q\nEND:VTIMEZONE\nBEGIN:VEVENT\nUID:i1\nDTSTART;TZID=Q:20260101T100000\nRRULE:FREQ=DAILY\nEND:VEVENT\n"
        "BEGIN:VEVENT\nUID:i2\nDTSTART:20260101\nEND:VEVENT\nBEGIN:VEVENT\nUID:i1\nRECURRENCE-ID;TZID=Q:20260102T100000\nDTSTART;TZID=Q:20260102T110000\nEND:VEVENT\nEND:VCALENDAR\n";
    PimNode *f = pim_parse(file, sizeof file - 1);
    check(pim_import(s, f) == 2 && s->nitems == 3 && pim_import(s, f) == 2 && s->nitems == 3, "a file taken in, twice: no doubles");
    PimItem *i1 = pim_store_find(s, "i1"), *i2 = pim_store_find(s, "i2");
    check(i1 && i2 && pim_child(i1->node, "VTIMEZONE") && pim_next(pim_child(i1->node, "VEVENT"), "VEVENT") && !pim_child(i2->node, "VTIMEZONE"), "each with what belongs to it");
    char *all = pim_export(s, NULL);
    pim_free(f);
    f = all ? pim_parse(all, strlen(all)) : NULL;
    int n = 0;
    for (PimNode *c = pim_child(pim_child(f, "VCALENDAR"), "VEVENT"); c; c = pim_next(c, "VEVENT")) n++;
    check(n == 4 && !pim_next(pim_child(f, "VCALENDAR"), "VCALENDAR"), "all of it as one file");
    free(all);
    pim_free(f);
    pim_store_close(s);
    pim_store_close(o);
    /* A damaged file. */
    char p[80];
    snprintf(p, sizeof p, "%s/data", dir);
    FILE *w = fopen(p, "wb");
    if (w) {
        fputs("pim 1 7\nname x\n@ 0 1 9999\ta\tb\nBEGIN", w);
        fclose(w);
    }
    s = pim_store_open(dir, PIM_CALENDAR, 0);
    check(s && s->nitems == 0 && !strcmp(s->name, "x"), "a damaged one");
    pim_store_close(s);
    wipe(dir);
}

/* ---- A server --------------------------------------------------------------------------------- */

static PimStore *linked(const char *dir, const PimCollection *c)
{
    wipe(dir);
    PimStore *s = pim_store_open(dir, c->kind, 1);
    snprintf(s->url, sizeof s->url, "%s", c->url);
    pim_store_save(s);
    return s;
}

static int sync2(const char *dir, int kind, const PimAccount *a)
{
    char why[300];
    int r = pim_sync(dir, kind, a, why, sizeof why);
    if (r < 0) printf("    sync: %d %s\n", r, why);
    return r;
}

static const char *what(PimStore *s, const char *uid)
{
    PimItem *i = pim_store_find(s, uid);
    return i ? pim_value(pim_master(i->node), "SUMMARY") : "(none)";
}

static void rename_to(PimStore *s, const char *uid, const char *to)
{
    PimItem *i = pim_store_find(s, uid);
    PimNode *k = i ? pim_copy(i->node) : NULL;
    if (!k) return;
    pim_set_text(pim_master(k), "SUMMARY", to);
    pim_touch(pim_master(k));
    pim_store_put(s, uid, k);
    pim_free(k);
}

static void server(const char *url, const char *user, const char *password)
{
    PimAccount a = { .id = "t" };
    PimCollection *c = NULL;
    char why[300] = "", uid[40], uid2[40];
    snprintf(a.url, sizeof a.url, "%s", url);
    snprintf(a.user, sizeof a.user, "%s", user);
    snprintf(a.password, sizeof a.password, "wrong");
    check(pim_discover(&a, &c, why, sizeof why) < 0 && strstr(why, "password"), "a wrong password");
    snprintf(a.password, sizeof a.password, "%s", password);
    int n = pim_discover(&a, &c, why, sizeof why);
    printf("    %d found %s\n", n, n < 0 ? why : "");
    const PimCollection *cal = NULL, *book = NULL;
    for (int i = 0; i < n; i++) {
        printf("    %s %s %s %s%s\n", c[i].kind == PIM_CALENDAR ? "calendar" : "contacts", c[i].name, c[i].color, c[i].url, c[i].readonly ? " (read only)" : "");
        if (c[i].kind == PIM_CALENDAR && !cal) cal = &c[i];
        if (c[i].kind == PIM_CONTACTS && !book) book = &c[i];
    }
    check(cal && book, "a calendar and an address book found");
    if (!cal || !book)
        return;
    PimStore *x = linked("/tmp/pimtest-x", cal), *y = linked("/tmp/pimtest-y", cal);
    check(sync2("/tmp/pimtest-x", PIM_CALENDAR, &a) >= 0, "the first time");
    pim_store_reload(x);
    int had = x->nitems;
    PimNode *e = event("One \xC3\xA9", "20260601T0800"), *g = event("Two", "20260602T0800");
    snprintf(uid, sizeof uid, "%s", pim_value(pim_child(e, "VEVENT"), "UID"));
    snprintf(uid2, sizeof uid2, "%s", pim_value(pim_child(g, "VEVENT"), "UID"));
    pim_store_put(x, uid, e);
    pim_store_put(x, uid2, g);
    pim_free(e);
    pim_free(g);
    check(sync2("/tmp/pimtest-x", PIM_CALENDAR, &a) >= 0 && pim_store_reload(x) && !pim_store_find(x, uid)->flags && *pim_store_find(x, uid)->href, "two events sent");
    check(sync2("/tmp/pimtest-y", PIM_CALENDAR, &a) == 1 && pim_store_reload(y) && y->nitems == had + 2 && !strcmp(what(y, uid), "One \xC3\xA9"), "another computer gets them");
    check(sync2("/tmp/pimtest-y", PIM_CALENDAR, &a) == 0 && sync2("/tmp/pimtest-x", PIM_CALENDAR, &a) == 0, "nothing new");
    rename_to(x, uid, "One, changed");
    sync2("/tmp/pimtest-x", PIM_CALENDAR, &a);
    check(sync2("/tmp/pimtest-y", PIM_CALENDAR, &a) == 1 && pim_store_reload(y) && !strcmp(what(y, uid), "One\\, changed"), "a change goes over");
    rename_to(x, uid, "Theirs");
    rename_to(y, uid, "Ours");
    sync2("/tmp/pimtest-x", PIM_CALENDAR, &a);
    sync2("/tmp/pimtest-y", PIM_CALENDAR, &a);
    pim_store_reload(y);
    int ours = 0, left = 0;
    for (int i = 0; i < y->nitems; i++) ours += !strcmp(pim_value(pim_master(y->items[i].node), "SUMMARY"), "Ours (2)"), left += y->items[i].flags;
    check(!strcmp(what(y, uid), "Theirs") && ours == 1 && !left && y->nitems == had + 3, "both changed it: both versions are kept");
    pim_store_delete(y, uid2);
    pim_store_reload(x);
    rename_to(x, uid2, "Two, kept");
    sync2("/tmp/pimtest-y", PIM_CALENDAR, &a);
    sync2("/tmp/pimtest-x", PIM_CALENDAR, &a);
    pim_store_reload(x);
    check(!strcmp(what(x, uid2), "Two\\, kept") && x->nitems == had + 3, "deleted there, changed here: it stays");
    pim_store_reload(y);
    while (y->nitems) {
        PimNode *m = pim_master(y->items[0].node);
        char u[100];
        snprintf(u, sizeof u, "%s", pim_value(m, "UID"));
        int k = y->nitems;
        pim_store_begin(y);
        pim_store_delete(y, u);
        y->nitems = k;                          /* (marked, not gone) */
        for (int i = 0; i < y->nitems; i++) {
            snprintf(u, sizeof u, "%s", pim_value(pim_master(y->items[i].node), "UID"));
            pim_store_delete(y, u);
        }
        pim_store_end(y);
        break;
    }
    sync2("/tmp/pimtest-y", PIM_CALENDAR, &a);
    sync2("/tmp/pimtest-y", PIM_CALENDAR, &a);
    sync2("/tmp/pimtest-x", PIM_CALENDAR, &a);
    pim_store_reload(x);
    pim_store_reload(y);
    check(y->nitems == 1 && x->nitems == 1 && !strcmp(what(x, uid2), "Two\\, kept"), "all of ours deleted there, too");
    pim_store_delete(y, uid2);
    sync2("/tmp/pimtest-y", PIM_CALENDAR, &a);
    pim_store_close(x);
    pim_store_close(y);
    PimStore *b = linked("/tmp/pimtest-b", book), *b2 = linked("/tmp/pimtest-c", book);
    pim_store_begin(b);
    for (int i = 0; i < 100; i++) {
        PimNode *k = pim_new(NULL, "VCARD");
        char t[40];
        pim_add(k, "VERSION", "3.0");
        snprintf(t, sizeof t, "Person %03d", i);
        pim_set_text(k, "FN", t);
        pim_add(k, "N", ";;;;");
        pim_touch(k);
        pim_store_put(b, pim_value(k, "UID"), k);
        pim_free(k);
    }
    pim_store_end(b);
    check(sync2("/tmp/pimtest-b", PIM_CONTACTS, &a) >= 0 && sync2("/tmp/pimtest-c", PIM_CONTACTS, &a) == 1 && pim_store_reload(b2) && b2->nitems == 100, "a hundred cards");
    pim_store_reload(b);
    pim_store_begin(b);
    for (int i = 0; i < 100; i++) {
        char u[100];
        snprintf(u, sizeof u, "%s", pim_value(b->items[i].node, "UID"));
        pim_store_delete(b, u);
    }
    pim_store_end(b);
    check(sync2("/tmp/pimtest-b", PIM_CONTACTS, &a) >= 0 && sync2("/tmp/pimtest-c", PIM_CONTACTS, &a) == 1 && pim_store_reload(b2) && b2->nitems == 0, "and gone again");
    pim_store_close(b);
    pim_store_close(b2);
    wipe("/tmp/pimtest-x");
    wipe("/tmp/pimtest-y");
    wipe("/tmp/pimtest-b");
    wipe("/tmp/pimtest-c");
    free(c);
}

static int show_one(void *data, const PimOccur *o)
{
    (void)data;
    int y, m, d;
    int64_t c = pim_clock(o->start, "UTC");
    pim_date(c, &y, &m, &d);
    int s = (int)(c - pim_day(y, m, d));
    printf("%04d%02d%02dT%02d%02d%02d\n", y, m, d, s / 3600, s / 60 % 60, s % 60);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 5 && !strcmp(argv[1], "--rule")) {
        char t[2000];
        snprintf(t, sizeof t, "BEGIN:VCALENDAR\nBEGIN:VEVENT\nDTSTART:%sZ\nRRULE:%s\nEND:VEVENT\nEND:VCALENDAR\n", argv[2], argv[3]);
        PimNode *f = pim_parse(t, strlen(t));
        pim_occurrences(pim_child(f, "VCALENDAR"), at(argv[2], "UTC"), at(argv[4], "UTC"), show_one, NULL);
        pim_free(f);
        return 0;
    }
    trees();
    cards();
    times();
    repeats();
    changing();
    store();
    if (argc == 4) server(argv[1], argv[2], argv[3]);
    if (failed) printf("pimtest: %d FAILED\n", failed);
    else printf("pimtest: all passed\n");
    return failed != 0;
}
