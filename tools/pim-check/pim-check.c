/*
 * pim-check.c - libpim's synchronising (src/user/lib/pim/dav.c) on this
 * machine, with the libcurl and libexpat of the sources, against a server
 * that misbehaves (server.py, which starts this program).
 */
#include "../../src/user/lib/pim/dav.c"

static int failures;
static void check(int ok, const char *what)
{
    printf("pim-check: %s %s\n", ok ? "PASS" : "FAIL", what);
    failures += !ok;
}

static PimAccount acc = { .id = "t", .user = "u", .password = "p" };
static const char *root, *tmp;
static char why[300], dirs[2][300];
static PimStore *st[2];

static void begin(const char *mode)     /* two computers with the same calendar */
{
    for (int i = 0; i < 2; i++) {
        snprintf(dirs[i], sizeof dirs[i], "%s/%s-%d", tmp, mode, i);
        st[i] = pim_store_open(dirs[i], PIM_CALENDAR, 1);
        snprintf(st[i]->url, sizeof st[i]->url, "%s/%s/", root, mode);
        pim_store_save(st[i]);
    }
}
static void end(void) { for (int i = 0; i < 2; i++) pim_store_close(st[i]); }

static int sync1(int i)
{
    int r = pim_sync(dirs[i], PIM_CALENDAR, &acc, why, sizeof why);
    pim_store_reload(st[i]);
    return r;
}

/* stamp: LAST-MODIFIED and so on by hand; NULL: now. */
static PimNode *event(const char *uid, const char *title, const char *stamp)
{
    PimNode *c = pim_new_calendar(), *e = pim_new(c, "VEVENT");
    pim_set(e, "UID", uid);
    pim_set_text(e, "SUMMARY", title);
    pim_set(e, "DTSTART", "20260601T080000Z");
    pim_add(e, "ORGANIZER", "mailto:me@example.org");
    pim_add(e, "ATTENDEE", "mailto:boss@example.org");
    if (stamp) pim_set(e, "LAST-MODIFIED", stamp);
    else pim_touch(e);
    return c;
}
static void add(int i, const char *uid, const char *title, const char *stamp)
{
    PimNode *c = event(uid, title, stamp);
    pim_store_put(st[i], uid, c);
    pim_free(c);
}

static char *talk(const char *path, const char *post)   /* past libpim, to the server */
{
    struct dav d;
    char url[600];
    snprintf(url, sizeof url, "%s%s", root, path);
    dav_open(&d, &acc);
    ask(&d, post ? "POST" : "GET", url, -1, "text/calendar", NULL, post);
    char *s = strdup(d.body.s ? d.body.s : "");
    dav_close(&d);
    return s;
}
static void elsewhere(const char *path, const char *uid, const char *title, const char *stamp)
{
    PimNode *c = event(uid, title, stamp);
    char *t = pim_write(c, NULL);
    free(talk(path, t));
    free(t);
    pim_free(c);
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

/* "title,title..." of a store, sorted; * after what is not sent. */
static const char *has(int i)
{
    static char t[500];
    char *one[40];
    size_t k = 0;
    int n = 0;
    *t = 0;
    for (; n < st[i]->nitems && n < 40; n++) {
        const PimItem *it = &st[i]->items[n];
        if (asprintf(&one[n], "%s%s", pim_value(pim_child(it->node, "VEVENT"), "SUMMARY"), it->flags & PIM_DELETED ? "-" : it->flags ? "*" : "") < 0) exit(2);
    }
    qsort(one, (size_t)n, sizeof *one, by_name);
    for (int m = 0; m < n; m++) {
        k += (size_t)snprintf(t + k, sizeof t - k, "%s%s", k ? "," : "", one[m]);
        free(one[m]);
    }
    return t;
}
static void is(int i, const char *want, const char *what)
{
    check(!strcmp(has(i), want), what);
    if (strcmp(has(i), want)) printf("    has  %s\n    want %s\n", has(i), want);
}

static unsigned long serial_of(const char *dir)          /* counts what is written */
{
    char p[330], l[64] = "";
    snprintf(p, sizeof p, "%s/data", dir);
    FILE *f = fopen(p, "r");
    if (f && !fgets(l, sizeof l, f)) *l = 0;
    if (f) fclose(f);
    return strtoul(l + 6, NULL, 10);
}

static void hosts(void)
{
    static const struct { const char *account, *contacts, *url; int ok; } c[] = {
        { "https://cal.example.org/", "", "https://cal.example.org:8443/x", 1 },
        { "https://example.org/", "", "https://dav.example.org/", 1 },
        { "https://caldav.icloud.com/", "https://contacts.icloud.com/", "https://p42-caldav.icloud.com/", 1 },
        { "https://caldav.fastmail.com/", "https://carddav.fastmail.com/", "https://carddav.fastmail.com/", 1 },
        { "https://name.example.net/", "https://book.example.org/", "https://book.example.org/", 1 },
        { "https://name.co.uk/", "", "https://other.co.uk/", 0 },
        { "https://name.dyndns.example/", "", "https://other.dyndns.example/", 0 },
        { "https://example.org/", "", "https://badexample.org/", 0 },
        { "https://example.org/", "", "http://example.org/", 0 },
        { "https://example.org/", "", "http://127.example.org/", 0 },
        { "http://127.0.0.1:5232/", "", "http://127.0.0.1:5232/x", 1 },
        { "http://localhost/", "", "http://localhost/x", 1 },
    };
    for (size_t i = 0; i < sizeof c / sizeof *c; i++) {
        PimAccount a = { 0 };
        char t[200];
        snprintf(a.url, sizeof a.url, "%s", c[i].account);
        snprintf(a.contacts, sizeof a.contacts, "%s", c[i].contacts);
        snprintf(t, sizeof t, "the password of %s %s to %s", c[i].account, c[i].ok ? "may go" : "must not go", c[i].url);
        check(trusted(&a, c[i].url) == c[i].ok, t);
    }
}

int main(int argc, char **argv)
{
    if (argc != 3)
        return 2;
    root = argv[1];
    tmp = argv[2];
    snprintf(acc.url, sizeof acc.url, "%s/", root);
    hosts();

    begin("lost");
    add(0, "a", "One", NULL);
    check(sync1(0) == -1, "an answer is lost");
    sync1(0);
    is(0, "One", "the event is there once");
    check(!strcmp(st[0]->items[0].href, "/lost/a.ics"), "by its own name");
    add(0, "b@x y", "Two", "20260101T000000Z");
    sync1(0);
    add(0, "b@x y", "Two again", "20260101T000100Z");
    sync1(0);
    is(0, "One,Two again", "lost, and changed here since: ours is sent");
    sync1(1);
    is(1, "One,Two again", "the other computer has the same");
    add(0, "c", "Three", "20260101T000000Z");
    sync1(0);
    elsewhere("/lost/c.ics", "c", "Three there", "20260102T000000Z");
    sync1(0);
    is(0, "One,Three (2),Three there,Two again", "lost, and changed there since: both are kept");
    end();

    begin("plain");
    add(0, "a", "One", NULL);
    sync1(0);
    sync1(1);
    free(talk("/log/plain", NULL));
    unsigned long was = serial_of(dirs[0]);
    check(sync1(0) == 0 && serial_of(dirs[0]) == was, "nothing new: nothing is written");
    char *l = talk("/log/plain", NULL);
    check(!strcmp(l, "LIST"), "and nothing fetched");
    free(l);
    add(0, "a", "Theirs", NULL);
    add(1, "a", "Ours", NULL);
    sync1(0);
    sync1(1);
    is(1, "Ours (2),Theirs", "changed on both computers");
    const PimNode *mine = NULL, *theirs = NULL;
    for (int i = 0; i < st[1]->nitems; i++) {
        const PimNode *e = pim_child(st[1]->items[i].node, "VEVENT");
        if (!strcmp(pim_value(e, "UID"), "a")) theirs = e;
        else mine = e;
    }
    check(mine && !pim_prop(mine, "ATTENDEE") && !pim_prop(mine, "ORGANIZER") && pim_prop(theirs, "ATTENDEE"), "our copy invites nobody");
    elsewhere("/plain/other-name.ics", "inv", "Invitation", "20260101T000000Z");
    add(0, "inv", "Invitation", "20260101T000000Z");
    st[0]->readonly = 1;                /* (as if it was not sent yet) */
    pim_store_save(st[0]);
    sync1(0);
    is(0, "Invitation,Ours (2),Theirs", "added here and there: it is one");
    end();

    begin("full");
    add(0, "a", "One", NULL);
    sync1(0);
    sync1(1);
    free(talk("/log/full", NULL));
    check(sync1(1) == 0, "whole addresses: nothing new");
    l = talk("/log/full", NULL);
    check(!strcmp(l, "LIST"), "nothing is fetched again");
    free(l);
    snprintf(why, sizeof why, "%s/full/a.ics", root);
    pim_store_begin(st[1]);
    set_text(&st[1]->items[0].href, why);       /* as older versions kept it */
    pim_store_end(st[1]);
    add(1, "a", "Changed", NULL);
    sync1(1);
    is(1, "Changed", "a change is sent, once");
    sync1(0);
    is(0, "Changed", "and comes");
    pim_store_delete(st[0], "a");
    sync1(0);
    sync1(1);
    is(1, "", "a deletion comes");
    end();

    begin("err");
    add(1, "z", "From there", NULL);
    sync1(1);
    add(0, "a", "One", NULL);
    add(0, "b", "Bad", NULL);
    add(0, "c", "Three", NULL);
    check(sync1(0) == -1 && strstr(why, "Bad") && strstr(why, "500"), "one the server cannot take: it is named");
    is(0, "Bad*,From there,One,Three", "the others go and come");
    free(talk("/log/err", NULL));
    for (int i = 0; i < 8; i++) {
        char u[16];
        snprintf(u, sizeof u, "n%d", i);
        add(0, u, "Bad", NULL);
    }
    sync1(0);
    l = talk("/log/err", NULL);
    check(!strcmp(l, "PUT,PUT,PUT,LIST"), "a server that only fails is not asked for each");
    free(l);
    end();

    if (failures) printf("pim-check: %d FAILED\n", failures);
    else printf("pim-check: all passed\n");
    return failures != 0;
}
