/*
 * date - print the date and time.
 *
 *   date                 Thu Dec 17 16:08:03 UTC 2026
 *   date +FORMAT         strftime's: date +%Y-%m-%d, date '+%H:%M:%S', %s seconds
 *   date -u              in UTC (else in the time zone in $TZ: a POSIX rule
 *                        such as CET-1CEST,M3.5.0,M10.5.0/3, or a zone's name,
 *                        TZ=Europe/Paris; without TZ, the system's zone, from
 *                        /etc/timezone: see the timezone command)
 *   date -d @SECONDS     that moment rather than now
 *   date -r FILE         the file's last change (where the filesystem keeps one)
 *   date -I / -R         ISO 8601 (2026-12-17) / RFC 5322 (mail headers)
 *   date -s TIME         set the clock (root: sudo date -s ...), then print
 *                        it. TIME is "2026-12-18 14:30[:05]", "14:30[:05]"
 *                        (today), in the time zone (in UTC with -u), or
 *                        @SECONDS since 1970
 *
 * Setting goes to the rtc driver (clock_settime), which keeps the clock in
 * UTC and writes the battery-backed chip.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <errno.h>
#include <unistd.h>
#include "tz.h"

/* TIME of date -s as seconds since 1970, read in the TZ now in force:
   0, or -1 if it is not a time this understands. */
static int parse_set(const char *s, time_t now, time_t *out)
{
    char *end;
    if (s[0] == '@') {
        long long v = strtoll(s + 1, &end, 10);
        if (!s[1] || *end)
            return -1;
        *out = (time_t)v;
        return 0;
    }
    struct tm tm = *localtime(&now);
    int y, mo, d, h, mi, sec = 0, n = 0;
    if (sscanf(s, "%d-%d-%d %d:%d:%d%n", &y, &mo, &d, &h, &mi, &sec, &n) == 6 && !s[n]) {
    } else if (sec = 0, n = 0, sscanf(s, "%d-%d-%d %d:%d%n", &y, &mo, &d, &h, &mi, &n) == 5 && !s[n]) {
    } else if (n = 0, sscanf(s, "%d:%d:%d%n", &h, &mi, &sec, &n) == 3 && !s[n]) {
        y = tm.tm_year + 1900, mo = tm.tm_mon + 1, d = tm.tm_mday;
    } else if (sec = 0, n = 0, sscanf(s, "%d:%d%n", &h, &mi, &n) == 2 && !s[n]) {
        y = tm.tm_year + 1900, mo = tm.tm_mon + 1, d = tm.tm_mday;
    } else {
        return -1;
    }
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 || mi < 0 || mi > 59 ||
        sec < 0 || sec > 60)
        return -1;
    struct tm want = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d, .tm_hour = h,
                       .tm_min = mi, .tm_sec = sec, .tm_isdst = -1 };
    time_t t = mktime(&want);
    if (t == (time_t)-1 || want.tm_mday != d)       /* 31 February */
        return -1;
    *out = t;
    return 0;
}

int main(int argc, char **argv)
{
    int utc = 0, c;
    time_t t = time(NULL);
    const char *set = NULL;
    const char *format = "%a %b %e %H:%M:%S %Z %Y";
    while ((c = getopt(argc, argv, "ud:r:IRs:")) != -1) {
        switch (c) {
        case 's':
            set = optarg;
            break;
        case 'u':
            utc = 1;
            break;
        case 'd': {
            char *end;
            if (optarg[0] != '@' || (t = (time_t)strtoll(optarg + 1, &end, 10), *end) || !optarg[1]) {
                fprintf(stderr, "date: -d: only @SECONDS is understood here\n");
                return 1;
            }
            break;
        }
        case 'r': {
            struct stat st;
            if (stat(optarg, &st) != 0) {
                perror(optarg);
                return 1;
            }
            t = st.st_mtime;
            break;
        }
        case 'I': format = "%Y-%m-%d"; break;
        case 'R': format = "%a, %d %b %Y %H:%M:%S %z"; break;
        default:
            fprintf(stderr, "usage: date [-u] [-d @SECONDS | -r FILE | -s TIME] [-I | -R] [+FORMAT]\n");
            return 1;
        }
    }
    if (optind < argc) {
        if (argv[optind][0] != '+' || optind + 1 < argc) {
            fprintf(stderr, "date: a format starts with + (to set the clock: date -s TIME)\n");
            return 1;
        }
        format = argv[optind] + 1;
    }
    /* UTC (by that name) when asked; the system's zone when no TZ is set;
       a zone's name as its rule */
    const char *tz = getenv("TZ");
    char rule[TZ_RULE_MAX], libc_rule[TZ_RULE_MAX], name[TZ_NAME_MAX];
    if (utc)
        setenv("TZ", "UTC0", 1);
    else if (!tz || !*tz) {
        tz_system(name, sizeof name, rule, sizeof rule);
        tz_libc_rule(rule, libc_rule, sizeof libc_rule);
        setenv("TZ", libc_rule, 1);
    } else if (tz_lookup(tz[0] == ':' ? tz + 1 : tz, rule, sizeof rule) == 0) {
        tz_libc_rule(rule, libc_rule, sizeof libc_rule);
        setenv("TZ", libc_rule, 1);
    } else if (!strpbrk(tz, "0123456789") && tz[0] != ':' && strlen(tz) < 32) {
        /* a bare name ("UTC", as glibc takes it): newlib wants an offset */
        char z[40];
        snprintf(z, sizeof z, "%s0", tz);
        setenv("TZ", z, 1);
    }
    tzset();
    if (set) {
        time_t want;
        if (parse_set(set, t, &want) < 0) {
            fprintf(stderr, "date: -s: not a time: %s (2026-12-18 14:30, 14:30:05 or @SECONDS)\n", set);
            return 1;
        }
        struct timespec ts = { .tv_sec = want, .tv_nsec = 0 };
        if (clock_settime(CLOCK_REALTIME, &ts) != 0) {
            if (errno == EPERM)
                fprintf(stderr, "date: only root can set the clock (sudo date -s ...)\n");
            else
                fprintf(stderr, "date: cannot set the clock: %s\n", strerror(errno));
            return 1;
        }
        t = want;
    }
    struct tm *tm = localtime(&t);
    if (!tm) {
        fprintf(stderr, "date: the time is out of range\n");
        return 1;
    }
    /* %s (seconds since 1970) is not in every strftime: done here */
    char fmt[1024], num[32];
    size_t o = 0;
    for (const char *p = format; *p && o < sizeof fmt - 32; p++) {
        if (p[0] == '%' && p[1] == 's') {
            snprintf(num, sizeof num, "%lld", (long long)t);
            for (char *q = num; *q; q++)
                fmt[o++] = *q;
            p++;
        } else if (p[0] == '%' && p[1] == '%') {
            fmt[o++] = '%';
            fmt[o++] = '%';
            p++;
        } else {
            fmt[o++] = *p;
        }
    }
    fmt[o] = '\0';
    char out[1024];
    size_t n = strftime(out, sizeof out, fmt, tm);
    if (!n && *fmt) {
        fprintf(stderr, "date: the format gave nothing (or too much)\n");
        return 1;
    }
    puts(out);
    if (fflush(stdout) != 0) {
        fprintf(stderr, "date: write error: %s\n", strerror(errno));
        return 1;
    }
    return 0;
}
