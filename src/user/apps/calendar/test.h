/* test.h - calendar --test: events made, moved, taken out of a series and
   drawn, in a home of its own; no server is asked (pimtest does that). A
   part of calendar.c. */

static int failures;
static void check(int ok, const char *what)
{
    printf("calendar: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static char *starts(const char *name)           /* the days it happens on, from the cursor's month */
{
    static char t[600];
    size_t k = 0;
    int m, d;
    *t = 0;
    for (int i = 0; i < nhaps; i++) {
        if (strcmp(haps[i].title, name)) continue;
        pim_date(haps[i].start, NULL, &m, &d);
        k += (size_t)snprintf(t + k, sizeof t - k, "%s%d/%d@%d", k ? " " : "", m, d, (int)(haps[i].start % DAY / 60));
        if (k > 560) break;
    }
    return t;
}
static const struct happening *hap(const char *name, int n)
{
    for (int i = 0; i < nhaps; i++)
        if (!strcmp(haps[i].title, name) && n-- == 0) return &haps[i];
    return NULL;
}
static long colored(MgfWidget *of, uint32_t c)
{
    int w, h;
    long n = 0;
    mgf_repaint(win);
    MgfRect r = mgf_window_rect(of);
    const uint32_t *p = mgf_window_pixels(win, &w, &h);
    for (int y = r.y < 0 ? 0 : r.y; y < r.y + r.h && y < h; y++)
        for (int x = r.x; x < r.x + r.w && x < w; x++) n += (p[y * w + x] & 0xFFFFFF) == c;
    return n;
}
static void is(const char *name, const char *want, const char *what)
{
    int ok = !strcmp(starts(name), want);
    check(ok, what);
    if (!ok) printf("    %s\n    %s\n", starts(name), want);
}

/* While "only this one?" is open, a sync brings another event: the list is
   made anew, everything in it stands elsewhere. Then OK. */
static void meanwhile(void *unused)
{
    (void)unused;
    struct wanted w = { .title = "Early", .place = "", .notes = "", .start = pim_day(2026, 9, 1), .end = pim_day(2026, 9, 1) + 3600, .alarm = -1, .to = &books[0] };
    if (!asking) return;
    event_apply(NULL, &w);
    look_again();
    mgf_dialog_done(asking, 1);
}

static void of_others(void)
{
    /* Zones only the file knows, one day of a series alone, a long place. */
    char *ics = NULL, longer[700];
    memset(longer, 'x', sizeof longer - 1);
    longer[sizeof longer - 1] = 0;
    if (asprintf(&ics, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VTIMEZONE\r\nTZID:Customized\r\nBEGIN:STANDARD\r\nDTSTART:19700101T000000\r\nTZOFFSETFROM:-0500\r\nTZOFFSETTO:-0500\r\nEND:STANDARD\r\nEND:VTIMEZONE\r\n"
                 "BEGIN:VEVENT\r\nUID:zone\r\nSUMMARY:Far\r\nLOCATION:%s\r\nDTSTART;TZID=Customized:20260914T100000\r\nDTEND;TZID=Customized:20260914T110000\r\nEND:VEVENT\r\n"
                 "BEGIN:VEVENT\r\nUID:alone\r\nSUMMARY:Alone\r\nRECURRENCE-ID:20260915T080000Z\r\nDTSTART:20260915T090000Z\r\nDTEND:20260915T100000Z\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", longer) < 0) return;
    PimNode *file = pim_parse(ics, strlen(ics));
    free(ics);
    cursor = pim_day(2026, 9, 1);
    check(pim_import(books[0].s, file) == 2, "events of other programs");
    pim_free(file);
    look_again();
    const struct happening *h = hap("Far", 0);
    if (h) {
        int64_t was = h->o.start;
        struct wanted w = { .notes = NULL, .start = h->start + 3600, .end = h->end + 3600, .alarm = -2, .to = &books[0] };
        check(event_apply(h, &w) == 0, "one in a zone of its file's own is moved");
        look_again();
        h = hap("Far", 0);
        check(h && h->o.start == was + 3600 && h->o.end == was + 7200, "by an hour, and no more");
        check(h && !strcmp(h->place, longer), "what was not changed is whole: a long place");
    }
    h = hap("Alone", 0);
    check(h && h->o.repeats && event_remove(h, SCOPE_ONE) == 0, "a single day of somebody's series deleted");
    look_again();
    check(!hap("Alone", 0), "it is gone");

    struct wanted w = { .title = "Row", .place = "", .notes = "", .start = pim_day(2026, 9, 2), .end = pim_day(2026, 9, 2) + 3600, .alarm = -1, .rule = 2, .to = &books[0] };
    event_apply(NULL, &w);
    look_again();
    mgf_timer(1, 0, meanwhile, NULL);
    for (int i = 0; i < nhaps; i++)
        if (!strcmp(haps[i].title, "Row") && haps[i].start == pim_day(2026, 9, 16)) {
            event_delete(&haps[i]);
            break;
        }
    is("Row", "9/2@0 9/9@0 9/23@0 9/30@0 10/7@0", "deleted is what was asked about, whatever came meanwhile");
    check(hap("Early", 0) != NULL, "and what came is there");
}

static int test(void)
{
    char dir[100], t[200], t2[200];
    int m;
    int64_t d;
    testing = 1;
    snprintf(dir, sizeof dir, "/tmp/calapp-%d", (int)getpid());
    mkdir(dir, 0700);
    setenv("HOME", dir, 1);
    intl_set_language("en_US");

    check(parse_clock("9", &m) == 0 && m == 540 && parse_clock("0930", &m) == 0 && m == 570 && parse_clock("14h30", &m) == 0 && m == 870 && parse_clock("12:15 AM", &m) == 0 && m == 15 && parse_clock("9 pm", &m) == 0 && m == 1260, "hours as people write them");
    check(parse_clock("25", &m) && parse_clock("9:60", &m) && parse_clock("x", &m) && parse_clock("", &m), "what is no hour");
    d = 0;
    check(parse_day("2026-12-30", &d) == 0 && d == pim_day(2026, 12, 30), "a day the ISO way");
    int ok = 1;
    static const char *const langs[] = { "en_US", "hu_HU", "de_DE", "fr_FR" };
    for (int i = 0; i < 4; i++) {
        struct intl_time it = { .year = 2027, .month = 2, .day = 3 };
        intl_set_language(langs[i]);
        intl_date(t, sizeof t, &it);
        ok &= parse_day(t, &d) == 0 && d == pim_day(2027, 2, 3);
        hour_text(pim_day(2027, 2, 3) + 21 * 3600 + 300, t, sizeof t);
        ok &= parse_clock(t, &m) == 0 && m == 21 * 60 + 5;
    }
    check(ok, "days and hours as each language writes them");
    intl_set_language("en_US");
    check(parse_day("2026-02-30", &d) != 0 && parse_day("5", &d) != 0, "what is no day");
    rule_text(6, pim_day(2026, 6, 9), t, sizeof t);
    rule_text(6, pim_day(2026, 6, 30), t2, sizeof t2);
    check(!strcmp(t, "FREQ=MONTHLY;BYDAY=2TU") && !strcmp(t2, "FREQ=MONTHLY;BYDAY=-1TU"), "the second Tuesday, the last one");

    /* June 2026: the 1st is a Monday. */
    cursor = pim_day(2026, 6, 1);
    win = mgf_window_offscreen(960, 660);
    books_load(PIM_CALENDAR);
    check(nbooks == 1, "a first calendar is made");
    build();
    show_view(V_MONTH);
    mgf_layout(win);
    check(have_from == pim_day(2026, 5, 31) && have_to == have_from + 42 * DAY, "a month begins with its week's Sunday");
    struct wanted w = { .title = "Gym", .place = "Hall", .notes = "towel", .start = pim_day(2026, 6, 2) + 18 * 3600, .end = pim_day(2026, 6, 2) + 19 * 3600, .alarm = 30, .rule = 2, .to = &books[0] };
    check(event_apply(NULL, &w) == 0, "a new event");
    look_again();
    is("Gym", "6/2@1080 6/9@1080 6/16@1080 6/23@1080 6/30@1080 7/7@1080", "every week");
    PimAlarm a;
    const struct happening *h = hap("Gym", 0);
    check(h && pim_alarm(h->o.event, 0, &a) == 0 && a.seconds == -1800, "its reminder");
    if (h) {
        long c = colored(pages[0], h->color);
        check(c > 100, "it is drawn");
        h = hap("Gym", 1);
        w.start = h->start + DAY + 3600;
        w.end = w.start + 3600;
        w.alarm = -2;
        w.rule = 8;
        w.scope = SCOPE_ONE;
        check(event_apply(h, &w) == 0, "one is moved");
        look_again();
        is("Gym", "6/2@1080 6/10@1140 6/16@1080 6/23@1080 6/30@1080 7/7@1080", "the others stay");
        check(event_remove(hap("Gym", 2), SCOPE_ONE) == 0, "one is left out");
        look_again();
        is("Gym", "6/2@1080 6/10@1140 6/23@1080 6/30@1080 7/7@1080", "it is gone alone");
        h = hap("Gym", 0);
        w.start = h->start - 3600;
        w.end = w.start + 5400;
        w.rule = 2;
        w.scope = SCOPE_ALL;
        check(event_apply(h, &w) == 0, "all of them an hour earlier");
        look_again();
        is("Gym", "6/2@1020 6/10@1140 6/23@1020 6/30@1020 7/7@1020", "what was changed alone keeps its place");
        h = hap("Gym", 2);
        w.title = "Swim";
        w.start = h->start + 1800;
        w.end = w.start + 3600;
        w.scope = SCOPE_LATER;
        w.until = pim_day(2026, 6, 30);
        check(event_apply(h, &w) == 0, "another thing from one on");
        look_again();
        is("Gym", "6/2@1020 6/10@1140", "the first ones end there");
        is("Swim", "6/23@1050 6/30@1050", "the later ones, until their last day");
        check(event_remove(hap("Swim", 1), SCOPE_LATER) == 0, "the later ones deleted");
        look_again();
        is("Swim", "6/23@1050", "the earlier one stays");
    }
    w = (struct wanted){ .title = "Holiday", .notes = "", .start = pim_day(2026, 6, 10), .end = pim_day(2026, 6, 13), .all_day = 1, .alarm = -1, .to = &books[0] };
    check(event_apply(NULL, &w) == 0, "three days");
    look_again();
    h = hap("Holiday", 0);
    check(h && h->o.all_day && h->end - h->start == 3 * DAY, "whole days");

    cursor = pim_day(2026, 6, 10);
    static const char *const names[] = { "month", "week", "day", "agenda" };
    for (int v = 0; v < 4; v++) {
        show_view(v);
        mgf_layout(win);
        chosen = -1;
        snprintf(t, sizeof t, "the %s shows them", names[v]);
        check(hap("Holiday", 0) && hap("Gym", 0) && colored(v == V_MONTH ? pages[0] : v == V_AGENDA ? pages[2] : pages[1], color_of(books[0].s->color)) > 100, t);
    }
    check(!strcmp(agenda_cell(list, 0, 1, NULL), "3 days") && strstr(agenda_cell(list, 1, 1, NULL), "7:00") != NULL, "the agenda says when");
    mgf_set_text(search, "swi");
    refresh();
    check(nhaps == 1 && !strcmp(haps[0].title, "Swim"), "search");
    mgf_set_text(search, "");

    /* The pointer and the keys. */
    show_view(V_MONTH);
    mgf_repaint(win);
    MgfRect r = mgf_window_rect(pages[0]);
    int head = mgf_text_height() + 6, cw = r.w / 7, ch = (r.h - head) / 6;
    mgf_feed_mouse(win, 1, r.x + cw / 2 + 4 * cw, r.y + head + ch + ch - 4, 1, 0);
    mgf_feed_mouse(win, 2, r.x + cw / 2 + 4 * cw, r.y + head + ch + ch - 4, 0, 0);
    check(cursor == pim_day(2026, 6, 11), "a click chooses a day");
    mgf_feed_key(win, 0x50, 1, 1, 0, "");
    check(cursor == pim_day(2026, 6, 18), "the arrow goes a week on");
    for (int i = 0; i < 2; i++) mgf_feed_key(win, 0x50, 1, 1, 0, "");
    pim_date(cursor, NULL, &m, NULL);
    check(m == 7 && !strcmp(mgf_text(title), "July 2026"), "and into the next month");
    flip(0);
    check(nhaps == 0, "a calendar hidden");
    flip(0);

    /* A file: what it has comes in, as one with its exceptions. */
    static const char ics[] = "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nMETHOD:REQUEST\r\nBEGIN:VEVENT\r\nUID:x@y\r\nSUMMARY:Meeting\r\nDTSTART:20260720T100000Z\r\nDTEND:20260720T110000Z\r\nORGANIZER;CN=Ann:mailto:ann@example.org\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
    PimNode *file = pim_parse(ics, sizeof ics - 1);
    check(pim_import(books[0].s, file) == 1 && pim_import(books[0].s, file) == 1, "an invitation added, twice");
    pim_free(file);
    look_again();
    check(hap("Meeting", 0) && !hap("Meeting", 1), "it is there once");
    size_t n;
    char *all = pim_export(books[0].s, &n);
    check(all && strstr(all, "SUMMARY:Meeting") && strstr(all, "RRULE:FREQ=WEEKLY;UNTIL="), "exported");
    free(all);
    haps_free();
    char *d0 = strdup(books[0].dir);
    books_free();
    books_load(PIM_CALENDAR);
    look_again();
    check(nbooks == 1 && hap("Meeting", 0), "all of it is on the disk");
    of_others();
    books_free();
    snprintf(t, sizeof t, "rm -rf %s", dir);
    if (system(t) != 0) printf("calendar: %s stays\n", d0);
    free(d0);
    if (failures) printf("calendar: %d FAILED\n", failures);
    else printf("calendar: all passed\n");
    return failures != 0;
}
