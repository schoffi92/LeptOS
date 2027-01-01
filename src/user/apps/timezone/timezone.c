/*
 * timezone - show or set the system's time zone.
 *
 *   timezone              the zone, its abbreviation and offset now:
 *                         Europe/Budapest  CET  UTC+01:00
 *   timezone -l [TEXT]    the zones LeptOS knows (those whose names hold
 *                         TEXT, in any case), each with its offset now
 *   timezone -r [ZONE]    the zone's POSIX TZ rule (the system's zone's
 *                         without ZONE): CET-1CEST,M3.5.0,M10.5.0/3
 *   timezone ZONE         make ZONE the system's zone (root only:
 *                         sudo timezone Europe/Budapest); a name in other
 *                         case is taken too (europe/budapest)
 *
 * The zone is a line in /etc/timezone, and its rule comes from
 * /usr/share/zoneinfo/zones.txt (lib/tz.h). The clocks on the screen (the
 * tray, Clock, the lock screen) follow a change within half a minute;
 * POSIX programs (date, Lua's os.date) take it from TZ, which is set at
 * login, so theirs changes at the next login. The real-time clock keeps
 * UTC whatever the zone.
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include "tz.h"

static void usage(void)
{
    fprintf(stderr, "usage: timezone [-l [TEXT] | -r [ZONE] | ZONE]\n");
    exit(2);
}

/* "UTC+01:00", "UTC-03:30", "UTC" */
static void offset_text(int32_t off, char *buf, size_t cap)
{
    if (off == 0) {
        snprintf(buf, cap, "UTC");
        return;
    }
    int32_t a = off < 0 ? -off : off;
    snprintf(buf, cap, "UTC%c%02d:%02d", off < 0 ? '-' : '+', (int)(a / 3600), (int)(a / 60 % 60));
}

/* The zone's abbreviation and offset now; 0, or -1 if its rule is bad. */
static int now_in(const char *rule, char *abbrev, size_t acap, char *off, size_t ocap)
{
    struct tz_rule r;
    if (tz_parse(rule, &r) < 0)
        return -1;
    int dst;
    int32_t o = tz_offset(&r, (int64_t)time(NULL), &dst);
    snprintf(abbrev, acap, "%s", tz_abbrev(&r, dst));
    offset_text(o, off, ocap);
    return 0;
}

static int contains_nocase(const char *s, const char *text)
{
    size_t n = strlen(text);
    for (; *s; s++) {
        size_t i = 0;
        while (i < n && s[i] && tolower((unsigned char)s[i]) == tolower((unsigned char)text[i]))
            i++;
        if (i == n)
            return 1;
    }
    return n == 0;
}

/* Each zone of zones.txt: fn(name, rule). */
static int each_zone(int (*fn)(const char *name, const char *rule, void *arg), void *arg)
{
    FILE *f = fopen(TZ_ZONES_FILE, "r");
    if (!f) {
        perror(TZ_ZONES_FILE);
        return -1;
    }
    char line[256];
    int stop = 0;
    while (!stop && fgets(line, sizeof line, f)) {
        if (line[0] == '#' || line[0] == '\n')
            continue;
        line[strcspn(line, "\r\n")] = '\0';
        char *sp = strchr(line, ' ');
        if (!sp)
            continue;
        *sp = '\0';
        stop = fn(line, sp + 1, arg);
    }
    fclose(f);
    return 0;
}

static int list_one(const char *name, const char *rule, void *arg)
{
    const char *text = arg;
    char abbrev[16], off[16];
    if (contains_nocase(name, text) && now_in(rule, abbrev, sizeof abbrev, off, sizeof off) == 0)
        printf("%-32s %-9s %s\n", name, off, abbrev);
    return 0;
}

/* The zone whose name is `want` in any case: its proper name. */
struct find { const char *want; char name[TZ_NAME_MAX]; };
static int find_one(const char *name, const char *rule, void *arg)
{
    (void)rule;
    struct find *f = arg;
    if (strlen(name) == strlen(f->want) && contains_nocase(name, f->want)) {
        snprintf(f->name, sizeof f->name, "%s", name);
        return 1;
    }
    return 0;
}

/* The zone named `want` (any case) into name/rule: 0, or -1. */
static int find_zone(const char *want, char *name, char *rule)
{
    if (tz_lookup(want, rule, TZ_RULE_MAX) == 0) {
        snprintf(name, TZ_NAME_MAX, "%s", want);
        return 0;
    }
    struct find f = { want, "" };
    if (!tz_name_ok(want) || each_zone(find_one, &f) < 0 || !f.name[0] ||
        tz_lookup(f.name, rule, TZ_RULE_MAX) != 0)
        return -1;
    snprintf(name, TZ_NAME_MAX, "%s", f.name);
    return 0;
}

static int show(void)
{
    char name[TZ_NAME_MAX], rule[TZ_RULE_MAX], abbrev[16], off[16];
    if (tz_system(name, sizeof name, rule, sizeof rule) < 0)
        fprintf(stderr, "timezone: %s names no zone LeptOS knows: UTC\n", TZ_SYSTEM_FILE);
    if (now_in(rule, abbrev, sizeof abbrev, off, sizeof off) < 0) {
        fprintf(stderr, "timezone: %s: a rule this cannot read: %s\n", name, rule);
        return 1;
    }
    printf("%s  %s  %s\n", name, abbrev, off);
    return 0;
}

static int set(const char *want)
{
    char name[TZ_NAME_MAX], rule[TZ_RULE_MAX], abbrev[16], off[16];
    if (find_zone(want, name, rule) < 0) {
        fprintf(stderr, "timezone: no zone called %s (timezone -l lists them)\n", want);
        return 1;
    }
    if (geteuid() != 0) {
        fprintf(stderr, "timezone: only root can change the system's time zone "
                        "(sudo timezone %s)\n", name);
        return 1;
    }
    FILE *f = fopen(TZ_SYSTEM_FILE, "w");
    if (!f || fprintf(f, "%s\n", name) < 0 || fclose(f) != 0) {
        perror(TZ_SYSTEM_FILE);
        return 1;
    }
    now_in(rule, abbrev, sizeof abbrev, off, sizeof off);
    printf("The time zone is now %s (%s, %s).\n", name, abbrev, off);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 1)
        return show();
    if (strcmp(argv[1], "-l") == 0) {
        if (argc > 3)
            usage();
        return each_zone(list_one, (void *)(argc == 3 ? argv[2] : "")) < 0;
    }
    if (strcmp(argv[1], "-r") == 0) {
        char name[TZ_NAME_MAX], rule[TZ_RULE_MAX];
        if (argc > 3)
            usage();
        if (argc == 2)
            tz_system(name, sizeof name, rule, sizeof rule);    /* UTC0 if none */
        else if (find_zone(argv[2], name, rule) < 0) {
            fprintf(stderr, "timezone: no zone called %s\n", argv[2]);
            return 1;
        }
        printf("%s\n", rule);
        return 0;
    }
    if (argv[1][0] == '-' || argc > 2)
        usage();
    return set(argv[1]);
}
