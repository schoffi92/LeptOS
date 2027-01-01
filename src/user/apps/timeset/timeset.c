/*
 * timeset - the Date and Time panel (Settings > Date and Time).
 *
 *   timeset               the window (run as the user)
 *   timeset --apply [--zone ZONE] [--auto yes|no] [--set 'YYYY-MM-DD HH:MM:SS']
 *                         make the changes (root: the window runs this
 *                         through sudo); ends with "timeset: done"
 *
 * The window shows the time now, the time zones (a search box and a list),
 * whether the clock is set from the internet (timesync) and how that last
 * went, the date and time to set by hand, and how the clock counts hours.
 *
 * What only concerns the user, the 12 or 24 hours, is saved at once in
 * their locale file (HOURS=, userdir.h). The rest changes the whole system,
 * so OK gathers it into one `timeset --apply ...` run as root (lib/rootrun:
 * sudo, one password prompt): the zone (/etc/timezone), the time service
 * (enabled= in /etc/timesync; turned on, it sets the clock at once), and
 * the clock (clock_settime, in the chosen zone). "Set from the internet
 * now" runs `timesync -q` as root and shows what it said.
 */

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "gfx.h"
#include "libintl.h"
#include "rootrun.h"
#include "tz.h"
#include "uiform.h"
#include "userdir.h"

#define _(s)  gettext(s)
#define N_(s) (s)

#define TIMESYNC_CONFIG "/etc/timesync"
#define TIMESYNC_STATUS "/var/lib/timesync/status"

extern char **environ;

/* The hours choices: the combo box's items, in English (its values). */
static const char *const hours_items[3] = {
    N_("As the language has it"), N_("12 hours (3:04 PM)"), N_("24 hours (15:04)"),
};
static const char *const hours_values[3] = { "", "12", "24" };

/* ---- small helpers ------------------------------------------------------ */

/* The system's zone, parsed: its name too. */
static void system_zone(char *name, size_t cap, struct tz_rule *r)
{
    char rule[TZ_RULE_MAX];
    tz_system(name, cap, rule, sizeof rule);
    if (tz_parse(rule, r) < 0)
        tz_parse("UTC0", r);
}

/* The local calendar time of `utc` in zone r. */
static void local_time(const struct tz_rule *r, time_t utc, struct intl_time *it, int *dst)
{
    int64_t t = (int64_t)utc + tz_offset(r, (int64_t)utc, dst);
    intl_time_from_unix((unsigned long long)t, it);
}

static void offset_text(int32_t off, char *buf, size_t cap)
{
    int32_t a = off < 0 ? -off : off;
    if (!off)
        snprintf(buf, cap, "UTC");
    else
        snprintf(buf, cap, "UTC%c%02d:%02d", off < 0 ? '-' : '+', (int)(a / 3600), (int)(a / 60 % 60));
}

/* key's value in a key=value file: 1 if found. */
static int file_value(const char *path, const char *key, char *out, size_t cap)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    char line[256];
    size_t k = strlen(key);
    int found = 0;
    while (!found && fgets(line, sizeof line, f))
        if (!strncmp(line, key, k) && line[k] == '=') {
            line[strcspn(line, "\r\n")] = '\0';
            snprintf(out, cap, "%s", line + k + 1);
            found = 1;
        }
    fclose(f);
    return found;
}

static int auto_enabled(void)
{
    char v[16];
    if (!file_value(TIMESYNC_CONFIG, "enabled", v, sizeof v))
        return 1;
    return !strcmp(v, "yes") || !strcmp(v, "1") || !strcmp(v, "true");
}

/* s, XML-escaped, appended at o; the new end. */
static size_t add(char *out, size_t o, size_t cap, const char *s, int escape)
{
    for (; *s; s++) {
        const char *e = !escape ? 0 : *s == '&' ? "&amp;" : *s == '<' ? "&lt;" : *s == '>' ? "&gt;"
                      : *s == '"' ? "&quot;" : 0;
        char one[2] = { *s, 0 };
        for (const char *t = e ? e : one; *t; t++)
            if (o + 1 < cap)
                out[o++] = *t;
    }
    out[o < cap ? o : cap - 1] = '\0';
    return o;
}

/* ---- --apply: the changes, as root -------------------------------------- */

/* /etc/timesync with its enabled= line set (the other lines kept). */
static int set_enabled(int on)
{
    char text[4096] = "", out[4200];
    FILE *f = fopen(TIMESYNC_CONFIG, "r");
    size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[n] = '\0';
    size_t o = 0;
    int done = 0;
    for (char *p = text; *p; ) {
        char *e = strchr(p, '\n');
        size_t len = e ? (size_t)(e - p) : strlen(p);
        if (!strncmp(p, "enabled=", 8)) {
            o += (size_t)snprintf(out + o, sizeof out - o, "enabled=%s\n", on ? "yes" : "no");
            done = 1;
        } else {
            o += (size_t)snprintf(out + o, sizeof out - o, "%.*s\n", (int)len, p);
        }
        p += len + (e ? 1 : 0);
        if (o >= sizeof out)
            return -1;
    }
    if (!done)
        o += (size_t)snprintf(out + o, sizeof out - o, "enabled=%s\n", on ? "yes" : "no");
    f = fopen(TIMESYNC_CONFIG ".new", "w");
    if (!f || fwrite(out, 1, o, f) != o || fclose(f) != 0 || rename(TIMESYNC_CONFIG ".new", TIMESYNC_CONFIG) != 0)
        return -1;
    return 0;
}

/* "YYYY-MM-DD HH:MM[:SS]" in the system's zone as seconds since 1970. */
static int parse_local(const char *s, time_t *out)
{
    int y, mo, d, h, mi, sec = 0, n = 0;
    if (!((sscanf(s, "%d-%d-%d %d:%d:%d%n", &y, &mo, &d, &h, &mi, &sec, &n) == 6 && !s[n]) ||
          (sec = 0, n = 0, sscanf(s, "%d-%d-%d %d:%d%n", &y, &mo, &d, &h, &mi, &n) == 5 && !s[n])))
        return -1;
    if (y < 2000 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 ||
        mi < 0 || mi > 59 || sec < 0 || sec > 59)
        return -1;
    char name[TZ_NAME_MAX], rule[TZ_RULE_MAX], libc[TZ_RULE_MAX];
    tz_system(name, sizeof name, rule, sizeof rule);
    tz_libc_rule(rule, libc, sizeof libc);
    setenv("TZ", libc, 1);
    tzset();
    struct tm tm = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h,
                     .tm_min = mi, .tm_sec = sec, .tm_isdst = -1 };
    time_t t = mktime(&tm);
    if (t == (time_t)-1 || tm.tm_mday != d)
        return -1;
    *out = t;
    return 0;
}

static int run_wait(char *const argv[])
{
    pid_t pid;
    if (posix_spawn(&pid, argv[0], NULL, NULL, argv, environ) != 0)
        return -1;
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
        ;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int apply(int argc, char **argv)
{
    const char *zone = NULL, *autos = NULL, *set = NULL;
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--zone"))
            zone = argv[i + 1];
        else if (!strcmp(argv[i], "--auto"))
            autos = argv[i + 1];
        else if (!strcmp(argv[i], "--set"))
            set = argv[i + 1];
        else {
            printf("timeset: unknown option %s\n", argv[i]);
            return 2;
        }
    }
    if ((argc - 2) % 2) {
        printf("timeset: %s needs a value\n", argv[argc - 1]);
        return 2;
    }
    if (geteuid() != 0) {
        printf("timeset: --apply needs root\n");
        return 1;
    }
    int bad = 0;
    if (zone) {
        char rule[TZ_RULE_MAX];
        FILE *f;
        if (tz_lookup(zone, rule, sizeof rule) != 0) {
            printf("timeset: no time zone called %s\n", zone);
            bad = 1;
        } else if (!(f = fopen(TZ_SYSTEM_FILE, "w")) || fprintf(f, "%s\n", zone) < 0 || fclose(f) != 0) {
            printf("timeset: cannot write %s: %s\n", TZ_SYSTEM_FILE, strerror(errno));
            bad = 1;
        } else {
            printf("timeset: the time zone is %s\n", zone);
        }
    }
    if (set) {
        time_t t;
        struct timespec ts;
        if (parse_local(set, &t) < 0) {
            printf("timeset: not a date and time (2000-2099): %s\n", set);
            bad = 1;
        } else if (ts.tv_sec = t, ts.tv_nsec = 0, clock_settime(CLOCK_REALTIME, &ts) != 0) {
            printf("timeset: cannot set the clock: %s\n", strerror(errno));
            bad = 1;
        } else {
            printf("timeset: the clock is set to %s\n", set);
        }
    }
    if (autos) {
        int on = !strcmp(autos, "yes");
        if (set_enabled(on) < 0) {
            printf("timeset: cannot write %s: %s\n", TIMESYNC_CONFIG, strerror(errno));
            bad = 1;
        } else {
            printf("timeset: setting the clock from the internet is %s\n", on ? "on" : "off");
            if (on && !set) {
                fflush(stdout);
                char *sync[] = { "/bin/timesync", "-q", NULL };
                run_wait(sync);         /* says itself how it went */
            }
        }
    }
    if (bad)
        return 1;
    printf("timeset: done\n");
    return 0;
}

/* ---- the window --------------------------------------------------------- */

#include "timeset_ui.c"
static char ui[160 * 1024];
static char zones[96 * 1024];

/* Every zone as a list item: "Europe/Budapest (UTC+01:00)". The current
   zone's item text into `current`. */
static void build_zones(const char *cur_name, char *current, size_t cap)
{
    size_t o = 0;
    int first = 1;
    zones[0] = '\0';
    current[0] = '\0';
    FILE *f = fopen(TZ_ZONES_FILE, "r");
    char line[256];
    time_t now = time(NULL);
    while (f && fgets(line, sizeof line, f)) {
        if (line[0] == '#')
            continue;
        line[strcspn(line, "\r\n")] = '\0';
        char *rule = strchr(line, ' ');
        if (!rule)
            continue;
        *rule++ = '\0';
        struct tz_rule r;
        if (tz_parse(rule, &r) < 0)
            continue;
        char off[16], item[300];
        offset_text(tz_offset(&r, (int64_t)now, NULL), off, sizeof off);
        snprintf(item, sizeof item, "%s (%s)", line, off);
        if (!strcmp(line, cur_name))
            snprintf(current, cap, "%s", item);
        if (!first)
            o = add(zones, o, sizeof zones, "</string></property></item><item><property name=\"text\"><string>", 0);
        first = 0;
        o = add(zones, o, sizeof zones, item, 1);
    }
    if (f)
        fclose(f);
}

/* "Friday, December 18, 2026, 3:04 PM (CET, UTC+01:00, Europe/Budapest)" */
static void now_text(const char *zone, const struct tz_rule *r, char *out, size_t cap)
{
    struct intl_time it;
    int dst;
    time_t now = time(NULL);
    local_time(r, now, &it, &dst);
    char d[96], t[32], off[16];
    intl_date_long(d, sizeof d, &it);
    intl_time_str(t, sizeof t, &it, 0);
    offset_text(tz_offset(r, (int64_t)now, NULL), off, sizeof off);
    /* TRANSLATORS: the date, the time, then the zone's abbreviation, its
       offset from UTC and its name: "Friday, December 18, 2026, 3:04 PM
       (CET, UTC+01:00, Europe/Budapest)". */
    if (!strcmp(tz_abbrev(r, dst), zone))         /* UTC: its name says it all */
        /* TRANSLATORS: the date, the time, then the time zone: "Friday,
           December 18, 2026, 3:04 PM (UTC)". */
        snprintf(out, cap, _("%s, %s (%s)"), d, t, zone);
    else
        snprintf(out, cap, _("%s, %s (%s, %s, %s)"), d, t, tz_abbrev(r, dst), off, zone);
}

/* The last result of timesync, in a sentence. */
static void sync_text(const struct tz_rule *r, char *out, size_t cap)
{
    char when_s[32], result[32], server[128], error[160], offset[32];
    if (!file_value(TIMESYNC_STATUS, "time", when_s, sizeof when_s) ||
        !file_value(TIMESYNC_STATUS, "result", result, sizeof result)) {
        snprintf(out, cap, "%s", _("The clock has not been set from the internet yet."));
        return;
    }
    struct intl_time it;
    local_time(r, (time_t)atoll(when_s), &it, NULL);
    char when[64];
    intl_strftime(when, sizeof when, "%x %R", &it);
    if (!strcmp(result, "failed")) {
        if (!file_value(TIMESYNC_STATUS, "error", error, sizeof error))
            error[0] = '\0';
        snprintf(out, cap, _("The last try, %s, failed: %s"), when, error);
        return;
    }
    if (!file_value(TIMESYNC_STATUS, "server", server, sizeof server))
        server[0] = '\0';
    if (!file_value(TIMESYNC_STATUS, "offset_ms", offset, sizeof offset))
        strcpy(offset, "0");
    long long ms = atoll(offset);
    char secs[32];
    intl_fixed(secs, sizeof secs, (ms < 0 ? -ms : ms) / 100, 1);
    if (!strcmp(result, "set"))
        snprintf(out, cap, _("Last set %s from %s: it was %s s off."), when, server, secs);
    else
        snprintf(out, cap, _("Last checked %s with %s: the clock was right."), when, server);
}

struct choice {
    char zone_item[300];        /* the zone list's selection */
    int automatic, manual, hours;
    char date[256], time[256];
};

static void write_values(const char *path, const struct choice *c)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return;
    fprintf(f, "zone=%s\nauto=%d\nmanual=%d\ndate=%s\ntime=%s\nhours=%s\n", c->zone_item,
            c->automatic, c->manual, c->date, c->time, hours_items[c->hours]);
    fclose(f);
}

static void read_result(const char *res, struct choice *c)
{
    char v[256];
    if (gfx_form_get(res, "zone", v, sizeof v) && v[0])
        snprintf(c->zone_item, sizeof c->zone_item, "%s", v);
    if (gfx_form_get(res, "auto", v, sizeof v))
        c->automatic = v[0] == '1';
    if (gfx_form_get(res, "manual", v, sizeof v))
        c->manual = v[0] == '1';
    if (gfx_form_get(res, "date", v, sizeof v))
        snprintf(c->date, sizeof c->date, "%s", v);
    if (gfx_form_get(res, "time", v, sizeof v))
        snprintf(c->time, sizeof c->time, "%s", v);
    if (gfx_form_get(res, "hours", v, sizeof v))
        for (int i = 0; i < 3; i++)
            if (!strcmp(v, hours_items[i]))
                c->hours = i;
}

/* The user's HOURS as an index into hours_values. */
static int current_hours(void)
{
    char v[8] = "";
    user_locale_get(getenv("LOCALAPPDATA"), "HOURS", v, sizeof v);
    return !strcmp(v, "12") ? 1 : !strcmp(v, "24") ? 2 : 0;
}

/* Show what a root command said, if it did not end well; 0 if it did. */
static int report(int r, const char *out, const char *done_marker)
{
    if (r == 0 && (!done_marker || strstr(out, done_marker)))
        return 0;
    char msg[2200];
    if (r < 0)
        snprintf(msg, sizeof msg, _("Could not run sudo: %s."), strerror(errno));
    else
        snprintf(msg, sizeof msg, "%s\n\n%s", _("The change was not made."), out);
    gfx_error(msg);
    return -1;
}

static int run_window(void)
{
    char values[48];
    snprintf(values, sizeof values, "/tmp/.timeset-%d", (int)getpid());
    struct choice c = { "", 0, 0, 0, "", "" }, start;
    int have_choice = 0;
    for (;;) {
        char zone[TZ_NAME_MAX];
        struct tz_rule r;
        system_zone(zone, sizeof zone, &r);
        char cur_item[300], now[300], sync[400];
        build_zones(zone, cur_item, sizeof cur_item);
        now_text(zone, &r, now, sizeof now);
        sync_text(&r, sync, sizeof sync);
        const char *kv[] = { "now", now, "zones", zones, "sync", sync, 0 };
        if (uf_fill(ui, sizeof ui, timeset_ui, kv) < 0) {
            gfx_error(_("Date and Time: the zone list does not fit in its window."));
            return 1;
        }
        /* What the form starts with: the system's state, or what the user
           had chosen before "Set from the internet now". */
        struct intl_time it;
        local_time(&r, time(NULL), &it, NULL);
        if (!have_choice) {
            snprintf(c.zone_item, sizeof c.zone_item, "%s", cur_item);
            c.automatic = auto_enabled();
            c.manual = 0;
            c.hours = current_hours();
        }
        if (!have_choice || !c.manual) {        /* a date being typed in stays */
            snprintf(c.date, sizeof c.date, "%04d-%02d-%02d", it.year, it.month, it.day);
            snprintf(c.time, sizeof c.time, "%02d:%02d:%02d", it.hour, it.minute, it.second);
        }
        if (!have_choice) {
            start = c;
            snprintf(start.zone_item, sizeof start.zone_item, "%s", cur_item);
            start.automatic = auto_enabled();
        }
        write_values(values, &c);
        static char res[4096];
        int fr = gfx_form(ui, values, res, sizeof res);
        unlink(values);
        if (fr != 0)
            return fr == 1 ? 0 : 1;
        read_result(res, &c);
        have_choice = 1;

        char v[8];
        if (gfx_form_get(res, "syncNow", v, sizeof v) && v[0] == '1') {
            static char out[2048];
            char *argv[] = { "/bin/timesync", "-q", NULL };
            int rr = root_run(argv, out, sizeof out);
            if (rr == 0)
                gfx_info(out[0] ? out : _("Done."));
            else
                report(rr, out, NULL);
            continue;
        }

        /* OK. The user's own part first: it needs no password. */
        if (c.hours != current_hours() &&
            user_locale_set(getenv("LOCALAPPDATA"), "HOURS", hours_values[c.hours]) != 0)
            gfx_error(_("Could not save the clock's hours in your settings."));

        char new_zone[TZ_NAME_MAX] = "", when[80] = "";
        size_t zl = strcspn(c.zone_item, " ");
        if (c.zone_item[0] && zl < sizeof new_zone && strcmp(c.zone_item, start.zone_item)) {
            memcpy(new_zone, c.zone_item, zl);
            new_zone[zl] = '\0';
        }
        if (c.manual) {
            if (c.automatic) {
                gfx_error(_("To set the date and time by hand, turn off setting it automatically "
                            "from the internet: it would soon set the clock back."));
                continue;
            }
            int y, mo, d, h, mi, s = 0, n = 0;
            if (sscanf(c.date, "%d-%d-%d%n", &y, &mo, &d, &n) != 3 || c.date[n] ||
                !((sscanf(c.time, "%d:%d:%d%n", &h, &mi, &s, &n) == 3 && !c.time[n]) ||
                  (s = 0, n = 0, sscanf(c.time, "%d:%d%n", &h, &mi, &n) == 2 && !c.time[n])) ||
                y < 2000 || y > 2099 || mo < 1 || mo > 12 || d < 1 || d > 31 || h > 23 || mi > 59 || s > 59) {
                gfx_error(_("The date is written 2026-12-18 and the time 14:30 or 14:30:05 "
                            "(years 2000 to 2099)."));
                continue;
            }
            snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d:%02d", y, mo, d, h, mi, s);
        }
        char *argv[12];
        int a = 0;
        argv[a++] = "/bin/timeset";
        argv[a++] = "--apply";
        if (new_zone[0]) {
            argv[a++] = "--zone";
            argv[a++] = new_zone;
        }
        if (c.automatic != start.automatic) {
            argv[a++] = "--auto";
            argv[a++] = c.automatic ? "yes" : "no";
        }
        if (when[0]) {
            argv[a++] = "--set";
            argv[a++] = when;
        }
        argv[a] = NULL;
        if (a == 2)
            return 0;                   /* nothing for root to do */
        static char out[4096];
        if (report(root_run(argv, out, sizeof out), out, "timeset: done") == 0)
            return 0;
        /* Not made: show the form again, as the user left it. */
    }
}

int main(int argc, char **argv)
{
    textdomain("timeset");
    if (argc >= 2 && !strcmp(argv[1], "--apply"))
        return apply(argc, argv);
    return run_window();
}
