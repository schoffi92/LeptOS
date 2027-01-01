/*
 * tztest - checks of time zones at boot (docs/settings.md, "Date and Time").
 *
 *   1. zones.txt and tz_lookup: known zones, unknown and malformed names
 *   2. tz_parse and tz_offset: offsets and the changes to and from summer
 *      time at known moments, north and south, half and three-quarter hours
 *   3. tz_libc_rule: the rule newlib can read (Greenland's negative time)
 *   4. newlib's localtime against tz_offset, every zone, three years
 *   5. the 12/24-hour choice: the locale file's HOURS, intl_set_hours
 *   6. the timezone and date commands; as root timezone sets the zone
 *      (and it is put back), as user jack it refuses
 *   7. setting the clock (rtc driver): clock_settime and date -s as root,
 *      read back by other programs; refused for jack and outside
 *      2000-2099; the clock put back
 *
 * Run as root by init (launch.list); it runs a copy of itself as jack.
 */

#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "tz.h"
#include "userdir.h"
#include "libintl.h"

extern char **environ;
static int failures, checks;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        printf("FAILED: %s\n", what);
    }
}

/* Run argv (a full path first) with env; its output (both streams) into out.
   The exit status, or -1. */
static int run(char *const argv[], char *const env[], char *out, size_t size)
{
    int pf[2];
    if (pipe(pf) < 0)
        return -1;
    fcntl(pf[0], F_SETFD, FD_CLOEXEC);
    fcntl(pf[1], F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pf[1], 1);
    posix_spawn_file_actions_adddup2(&fa, pf[1], 2);
    pid_t pid;
    int err = posix_spawn(&pid, argv[0], &fa, NULL, argv, env);
    posix_spawn_file_actions_destroy(&fa);
    close(pf[1]);
    size_t got = 0;
    ssize_t r;
    while (!err && got + 1 < size && (r = read(pf[0], out + got, size - 1 - got)) > 0)
        got += (size_t)r;
    out[got] = '\0';
    close(pf[0]);
    int status = 0;
    if (err || waitpid(pid, &status, 0) != pid)
        return -1;
    return WEXITSTATUS(status);
}

static int32_t offset_at(const char *zone, int64_t utc, int *dst)
{
    char rule[TZ_RULE_MAX];
    struct tz_rule r;
    if (tz_lookup(zone, rule, sizeof rule) != 0 || tz_parse(rule, &r) != 0)
        return -999999;
    return tz_offset(&r, utc, dst);
}

static void lookups(void)
{
    char rule[TZ_RULE_MAX];
    check(tz_lookup("Europe/Budapest", rule, sizeof rule) == 0 &&
          !strcmp(rule, "CET-1CEST,M3.5.0,M10.5.0/3"), "zones.txt: Europe/Budapest's rule");
    check(tz_lookup("UTC", rule, sizeof rule) == 0 && !strcmp(rule, "UTC0"), "zones.txt: UTC");
    check(tz_lookup("Pacific/Kiritimati", rule, sizeof rule) == 0, "zones.txt: the last line's region");
    check(tz_lookup("Africa/Abidjan", rule, sizeof rule) == 0, "zones.txt: the first zone");
    check(tz_lookup("Europe/Budapes", rule, sizeof rule) != 0, "no zone for a name cut short");
    check(tz_lookup("Nowhere/City", rule, sizeof rule) != 0, "no zone for an unknown name");
    check(tz_lookup("../etc/passwd", rule, sizeof rule) != 0 && !tz_name_ok("../etc/passwd") &&
          !tz_name_ok("/etc") && !tz_name_ok(""), "malformed names refused");
}

static void offsets(void)
{
    int dst;
    int64_t jan = tz_unix(2026, 1, 15, 12, 0, 0), jul = tz_unix(2026, 7, 15, 12, 0, 0);
    check(offset_at("Europe/Budapest", jan, &dst) == 3600 && !dst, "Budapest in January: +1");
    check(offset_at("Europe/Budapest", jul, &dst) == 7200 && dst, "Budapest in July: +2, summer time");
    /* Europe changes at 1:00 UTC on the last Sunday of March and October. */
    check(offset_at("Europe/Budapest", tz_unix(2026, 3, 29, 0, 59, 59), 0) == 3600 &&
          offset_at("Europe/Budapest", tz_unix(2026, 3, 29, 1, 0, 0), 0) == 7200,
          "Budapest: summer time from 29 March 2026, 1:00 UTC");
    check(offset_at("Europe/Budapest", tz_unix(2026, 10, 25, 0, 59, 59), 0) == 7200 &&
          offset_at("Europe/Budapest", tz_unix(2026, 10, 25, 1, 0, 0), 0) == 3600,
          "Budapest: back on 25 October 2026, 1:00 UTC");
    check(offset_at("America/New_York", jul, 0) == -4 * 3600 &&
          offset_at("America/New_York", jan, 0) == -5 * 3600, "New York: -4 in July, -5 in January");
    /* The south: summer time across the new year. */
    check(offset_at("Australia/Sydney", jan, &dst) == 11 * 3600 && dst &&
          offset_at("Australia/Sydney", jul, &dst) == 10 * 3600 && !dst, "Sydney: +11 in January, +10 in July");
    check(offset_at("Asia/Kolkata", jan, 0) == 5 * 3600 + 1800, "Kolkata: +5:30");
    check(offset_at("Asia/Kathmandu", jul, 0) == 5 * 3600 + 2700, "Kathmandu: +5:45");
    check(offset_at("Pacific/Chatham", jan, 0) == 13 * 3600 + 2700, "Chatham: +13:45 in its summer");
    check(offset_at("Asia/Tehran", jul, &dst) == 3 * 3600 + 1800 && !dst, "Tehran: +3:30, no summer time");
    char rule[TZ_RULE_MAX];
    struct tz_rule r;
    check(tz_lookup("Asia/Tehran", rule, sizeof rule) == 0 && tz_parse(rule, &r) == 0 &&
          !strcmp(tz_abbrev(&r, 0), "+0330"), "an abbreviation in <...>");
    check(tz_parse("CET-1CEST,M3.5.0,M10.5.0/3,", &r) != 0 && tz_parse("", &r) != 0 &&
          tz_parse("CET-1CEST,M13.5.0,M10.5.0", &r) != 0, "malformed rules refused");
    check(tz_unix(1970, 1, 1, 0, 0, 0) == 0 && tz_unix(2000, 3, 1, 0, 0, 0) == 951868800,
          "tz_unix");
}

static void libc_rules(void)
{
    char out[TZ_RULE_MAX];
    tz_libc_rule("<-02>2<-01>,M3.5.0/-1,M10.5.0/0", out, sizeof out);
    check(!strcmp(out, "<-02>2<-01>,M3.5.0/0,M10.5.0/0"), "tz_libc_rule: a time below 0 becomes 0");
    tz_libc_rule("IST-2IDT,M3.4.4/26,M10.5.0", out, sizeof out);
    check(!strcmp(out, "IST-2IDT,M3.4.4/26,M10.5.0"), "tz_libc_rule: other rules as they are");
}

/* newlib's localtime, with each zone's rule in TZ, against tz_offset. */
static void newlib_agrees(void)
{
    FILE *f = fopen(TZ_ZONES_FILE, "r");
    check(f != NULL, "zones.txt opens");
    if (!f)
        return;
    char line[256], what[600];
    int zones = 0, bad = 0;
    long compared = 0;
    while (fgets(line, sizeof line, f)) {
        if (line[0] == '#')
            continue;
        line[strcspn(line, "\r\n")] = '\0';
        char *rule = strchr(line, ' ');
        if (!rule)
            continue;
        *rule++ = '\0';
        char libc[TZ_RULE_MAX];
        struct tz_rule r;
        tz_libc_rule(rule, libc, sizeof libc);
        if (tz_parse(libc, &r) != 0) {
            snprintf(what, sizeof what, "%s: rule %s parses", line, libc);
            check(0, what);
            continue;
        }
        setenv("TZ", libc, 1);
        tzset();
        zones++;
        /* Every 4 days and 5 hours, 2026 to 2028: each hour of the day and
           each day of the week comes round. */
        for (int64_t t = tz_unix(2026, 1, 1, 0, 0, 0); t < tz_unix(2029, 1, 1, 0, 0, 0); t += 4 * 86400 + 5 * 3600) {
            time_t tt = (time_t)t;
            struct tm tm;
            localtime_r(&tt, &tm);
            int dst;
            int32_t ours = tz_offset(&r, t, &dst);
            int64_t theirs = tz_unix(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                                     tm.tm_min, tm.tm_sec) - t;
            compared++;
            if (theirs != ours || (tm.tm_isdst > 0) != dst ||
                strcmp(tzname[tm.tm_isdst > 0], tz_abbrev(&r, dst))) {
                if (bad++ < 5) {
                    snprintf(what, sizeof what, "%s at %lld: newlib %+lld %s, ours %+d %s", line,
                             (long long)t, (long long)theirs, tzname[tm.tm_isdst > 0], (int)ours,
                             tz_abbrev(&r, dst));
                    check(0, what);
                }
            }
        }
    }
    fclose(f);
    unsetenv("TZ");
    check(zones > 400 && bad == 0, "newlib's localtime agrees with tz_offset in every zone");
    printf("tztest: %d zones, %ld moments: newlib and lib/tz %s\n", zones, compared,
           bad ? "DISAGREE" : "agree");
}

static void hours(void)
{
    const char *dir = "/tmp/tztest";
    mkdir(dir, 0755);
    char v[32];
    unlink("/tmp/tztest/locale");
    check(user_lang_save(dir, "hu_HU") == 0 && user_locale_set(dir, "HOURS", "24") == 0 &&
          user_locale_get(dir, "HOURS", v, sizeof v) && !strcmp(v, "24") &&
          user_locale_get(dir, "LANG", v, sizeof v) && !strcmp(v, "hu_HU.UTF-8"),
          "the locale file: HOURS beside LANG");
    check(user_lang_save(dir, "de_DE") == 0 && user_locale_get(dir, "HOURS", v, sizeof v) &&
          !strcmp(v, "24"), "a new language keeps HOURS");
    check(user_locale_set(dir, "HOURS", "") == 0 && !user_locale_get(dir, "HOURS", v, sizeof v) &&
          user_locale_get(dir, "LANG", v, sizeof v) && !strcmp(v, "de_DE.UTF-8"),
          "an empty value removes the key");
    check(user_locale_set(dir, "HOURS", "1\n2") != 0, "no newline in a value");
    unlink("/tmp/tztest/locale");
    rmdir(dir);

    struct intl_time t = { 2026, 12, 18, 15, 4, 5 };
    char buf[32];
    intl_set_language("en_US");
    intl_set_hours(0);
    check(!strcmp(intl_time_str(buf, sizeof buf, &t, 0), "3:04 PM"), "en_US: 3:04 PM");
    intl_set_hours(24);
    check(!strcmp(intl_time_str(buf, sizeof buf, &t, 0), "15:04"), "en_US with 24 hours: 15:04");
    intl_set_language("de_DE");
    intl_set_hours(0);
    check(!strcmp(intl_time_str(buf, sizeof buf, &t, 1), "15:04:05"), "de_DE: 15:04:05");
    intl_set_hours(12);
    check(!strcmp(intl_time_str(buf, sizeof buf, &t, 0), "3:04 PM"),
          "de_DE with 12 hours: 3:04 PM (German has no am/pm of its own)");
    intl_set_language("hu_HU");
    check(!strcmp(intl_time_str(buf, sizeof buf, &t, 0), "3:04 du."), "hu_HU with 12 hours: 3:04 du.");
    intl_set_hours(0);
    intl_set_language(NULL);
}

static char *const no_tz_env[] = { "PATH=/bin", NULL };

static int timezone_cmd(char *out, size_t size, char *a1, char *a2)
{
    char *argv[] = { "/bin/timezone", a1, a2, NULL };
    return run(argv, no_tz_env, out, size);
}

static void commands(void)
{
    static char out[65536], saved[TZ_NAME_MAX + 8];
    char name[TZ_NAME_MAX], rule[TZ_RULE_MAX];
    /* Keep the zone as it was, to put it back. */
    FILE *f = fopen(TZ_SYSTEM_FILE, "r");
    if (!f || !fgets(saved, sizeof saved, f))
        strcpy(saved, "UTC\n");
    if (f)
        fclose(f);

    check(timezone_cmd(out, sizeof out, "-r", "Asia/Kolkata") == 0 && !strcmp(out, "IST-5:30\n"),
          "timezone -r Asia/Kolkata");
    check(timezone_cmd(out, sizeof out, "-l", "kolk") == 0 && strstr(out, "Asia/Kolkata") &&
          strstr(out, "UTC+05:30") && !strchr(strchr(out, '\n') + 1, '\n'),
          "timezone -l kolk: one zone, with its offset");
    check(timezone_cmd(out, sizeof out, "-l", NULL) == 0 && strlen(out) > 10000,
          "timezone -l: every zone");
    check(timezone_cmd(out, sizeof out, "Nowhere/City", NULL) == 1 && strstr(out, "no zone"),
          "timezone: an unknown zone refused");
    check(timezone_cmd(out, sizeof out, "-x", NULL) == 2, "timezone: wrong usage");

    check(timezone_cmd(out, sizeof out, "europe/budapest", NULL) == 0 &&
          strstr(out, "Europe/Budapest") && tz_system(name, sizeof name, rule, sizeof rule) == 0 &&
          !strcmp(name, "Europe/Budapest"), "timezone europe/budapest (root): set, in its own case");
    check(timezone_cmd(out, sizeof out, NULL, NULL) == 0 && !strncmp(out, "Europe/Budapest  CE", 19),
          "timezone: shows it");

    /* date: the system's zone without TZ, a zone's name in TZ. */
    char *date_argv[] = { "/bin/date", "-d", "@0", "+%H:%M %Z", NULL };
    check(run(date_argv, no_tz_env, out, sizeof out) == 0 && !strcmp(out, "01:00 CET\n"),
          "date without TZ: the system's zone");
    char *kolkata_env[] = { "PATH=/bin", "TZ=Asia/Kolkata", NULL };
    check(run(date_argv, kolkata_env, out, sizeof out) == 0 && !strcmp(out, "05:30 IST\n"),
          "date with TZ=Asia/Kolkata (a zone's name)");
    char *date_utc[] = { "/bin/date", "-u", "-d", "@0", "+%H:%M %Z", NULL };
    check(run(date_utc, no_tz_env, out, sizeof out) == 0 && !strcmp(out, "00:00 UTC\n"), "date -u");

    /* As user jack: refused, and the file stays. */
    char *user_argv[] = { "/apps/tests/bin/tztest", "as-user", NULL };
    check(run(user_argv, environ, out, sizeof out) == 0, "as user jack: timezone refuses");
    if (strstr(out, "FAILED"))
        printf("%s", out);
    check(tz_system(name, sizeof name, rule, sizeof rule) == 0 && !strcmp(name, "Europe/Budapest"),
          "the zone unchanged by jack");

    /* 7. Setting the clock, while the zone is Europe/Budapest. */
    struct timespec m0, m1;
    clock_gettime(CLOCK_MONOTONIC, &m0);
    time_t t0 = time(NULL);
    struct timespec ts = { .tv_sec = t0 + 3600, .tv_nsec = 0 };
    check(clock_settime(CLOCK_REALTIME, &ts) == 0, "clock_settime as root");
    time_t t1 = time(NULL);
    check(t1 >= t0 + 3600 && t1 <= t0 + 3602, "time() follows at once");
    char *date_s[] = { "/bin/date", "-u", "+%s", NULL };
    long long other = run(date_s, no_tz_env, out, sizeof out) == 0 ? atoll(out) : 0;
    check(other >= t0 + 3600 && other <= t0 + 3603, "another program sees the new time");
    char *set_local[] = { "/bin/date", "-s", "2030-06-15 12:00:00", "+%H:%M %Z", NULL };
    check(run(set_local, no_tz_env, out, sizeof out) == 0 && !strcmp(out, "12:00 CEST\n"),
          "date -s 2030-06-15 12:00:00 (in the zone's summer time)");
    char *iso_utc[] = { "/bin/date", "-u", "+%Y-%m-%dT%H:%M", NULL };
    check(run(iso_utc, no_tz_env, out, sizeof out) == 0 && !strcmp(out, "2030-06-15T10:00\n"),
          "... which is 10:00 UTC");
    char *set_bad[] = { "/bin/date", "-s", "2026-02-31 10:00", NULL };
    check(run(set_bad, no_tz_env, out, sizeof out) == 1 && strstr(out, "not a time"),
          "date -s: 31 February refused");
    char *set_old[] = { "/bin/date", "-s", "@0", NULL };
    check(run(set_old, no_tz_env, out, sizeof out) == 1 && strstr(out, "cannot set"),
          "date -s: 1970 refused (the chip keeps 2000-2099)");
    clock_gettime(CLOCK_MONOTONIC, &m1);
    ts.tv_sec = t0 + (m1.tv_sec - m0.tv_sec) + (m1.tv_nsec >= m0.tv_nsec ? 0 : -1);
    ts.tv_nsec = (m1.tv_nsec - m0.tv_nsec + 1000000000) % 1000000000;
    check(clock_settime(CLOCK_REALTIME, &ts) == 0 && time(NULL) - t0 < 60, "the clock put back");

    /* Put the zone back. */
    saved[strcspn(saved, "\r\n")] = '\0';
    check(timezone_cmd(out, sizeof out, saved, NULL) == 0, "the zone put back");
}

static int as_user(void)
{
    if (setgid(100) != 0 || setuid(1000) != 0) {
        printf("FAILED: becoming jack\n");
        return 1;
    }
    char out[512];
    int st = timezone_cmd(out, sizeof out, "Europe/Paris", NULL);
    if (st != 1 || !strstr(out, "only root")) {
        printf("FAILED: timezone as jack: status %d, %s", st, out);
        return 1;
    }
    struct timespec ts = { .tv_sec = time(NULL) + 3600, .tv_nsec = 0 };
    if (clock_settime(CLOCK_REALTIME, &ts) == 0 || errno != EPERM) {
        printf("FAILED: clock_settime as jack was not refused with EPERM\n");
        return 1;
    }
    char *set[] = { "/bin/date", "-s", "12:00", NULL };
    st = run(set, no_tz_env, out, sizeof out);
    if (st != 1 || !strstr(out, "only root")) {
        printf("FAILED: date -s as jack: status %d, %s", st, out);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "as-user"))
        return as_user();
    lookups();
    offsets();
    libc_rules();
    newlib_agrees();
    hours();
    if (getuid() == 0)
        commands();
    else
        printf("tztest: not root, the commands are not tried\n");
    if (failures) {
        printf("tztest: %d of %d check(s) FAILED\n", failures, checks);
        return 1;
    }
    printf("tztest: all %d checks passed\n", checks);
    return 0;
}
