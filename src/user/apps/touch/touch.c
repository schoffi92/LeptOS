/*
 * touch - set files' times, and make the files that are not there.
 *
 *   touch file...           changed now
 *   touch -r other file...  as `other`
 *   touch -d DATE file...   "2027-01-31", "2027-01-31 14:05[:30]" (a T for the
 *                           space too), local time; "@N": seconds since 1970
 *   touch -t [[CC]YY]MMDDhhmm[.ss] file...
 *
 *   -c  do not make files    -m, -a  the modification time only, the access
 *                            time only (RatFS and FAT keep only the first)
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static void usage(void)
{
    fprintf(stderr, "usage: touch [-acm] [-r file | -d date | -t [[CC]YY]MMDDhhmm[.ss]] file ...\n");
    exit(1);
}

static void bad_date(const char *s)
{
    fprintf(stderr, "touch: %s: not a date\n", s);
    exit(1);
}

/* A local date, checked: mktime would make March 2 of February 30. */
static time_t local(int y, int mo, int d, int h, int mi, int s, const char *arg)
{
    struct tm tm = { .tm_year = y - 1900, .tm_mon = mo - 1, .tm_mday = d,
                     .tm_hour = h, .tm_min = mi, .tm_sec = s, .tm_isdst = -1 };
    if (h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59)
        bad_date(arg);
    time_t t = mktime(&tm);
    if (t == (time_t)-1 || tm.tm_mon != mo - 1 || tm.tm_mday != d)
        bad_date(arg);
    return t;
}

static time_t parse_d(const char *s)
{
    int y, mo, d, h = 0, mi = 0, sec = 0, n = 0;
    if (s[0] == '@') {
        char *end;
        errno = 0;
        long long t = strtoll(s + 1, &end, 10);
        if (end == s + 1 || *end || errno)
            bad_date(s);
        return (time_t)t;
    }
    if (sscanf(s, "%4d-%2d-%2d%n", &y, &mo, &d, &n) != 3)
        bad_date(s);
    const char *p = s + n;
    if (*p == ' ' || *p == 'T') {
        n = 0;
        if (sscanf(++p, "%2d:%2d%n", &h, &mi, &n) != 2 || !n)
            bad_date(s);
        p += n;
        if (*p == ':') {
            n = 0;
            if (sscanf(++p, "%2d%n", &sec, &n) != 1)
                bad_date(s);
            p += n;
        }
    }
    if (*p)
        bad_date(s);
    return local(y, mo, d, h, mi, sec, s);
}

static time_t parse_t(const char *s)
{
    size_t n = strspn(s, "0123456789");
    int sec = 0, v[6], k = 0;
    if ((n != 8 && n != 10 && n != 12) || (s[n] && (s[n] != '.' || strspn(s + n + 1, "0123456789") != 2 || s[n + 3])))
        bad_date(s);
    if (s[n])
        sec = atoi(s + n + 1);
    for (size_t i = 0; i < n; i += 2)
        v[k++] = (s[i] - '0') * 10 + s[i + 1] - '0';
    time_t now = time(NULL);
    int y = localtime(&now)->tm_year + 1900;
    if (n == 12)
        y = v[0] * 100 + v[1];
    else if (n == 10)
        y = v[0] + (v[0] < 69 ? 2000 : 1900);
    int *m = v + k - 4;
    return local(y, m[0], m[1], m[2], m[3], sec, s);
}

int main(int argc, char **argv)
{
    int make = 1, only_a = 0, only_m = 0, c;
    struct timespec ts[2] = { { .tv_nsec = UTIME_NOW }, { .tv_nsec = UTIME_NOW } };
    while ((c = getopt(argc, argv, "acmr:d:t:")) != -1) {
        switch (c) {
        case 'a': only_a = 1; break;
        case 'c': make = 0; break;
        case 'm': only_m = 1; break;
        case 'r': {
            struct stat st;
            if (stat(optarg, &st) != 0) {
                fprintf(stderr, "touch: %s: %s\n", optarg, strerror(errno));
                return 1;
            }
            ts[0] = (struct timespec){ .tv_sec = st.st_atime };
            ts[1] = (struct timespec){ .tv_sec = st.st_mtime };
            break;
        }
        case 'd': case 't':
            ts[0] = ts[1] = (struct timespec){ .tv_sec = c == 'd' ? parse_d(optarg) : parse_t(optarg) };
            break;
        default: usage();
        }
    }
    if (optind >= argc)
        usage();
    if (only_a != only_m)
        ts[only_a].tv_nsec = UTIME_OMIT;

    int rc = 0;
    for (int i = optind; i < argc; i++) {
        int r = utimensat(AT_FDCWD, argv[i], ts, 0);
        if (r != 0 && errno == ENOENT) {
            if (!make)
                continue;
            int fd = open(argv[i], O_WRONLY | O_CREAT, 0666);
            r = fd < 0 ? -1 : futimens(fd, ts);
            int e = errno;
            if (fd >= 0)
                close(fd);
            errno = e;
        }
        if (r != 0) {
            fprintf(stderr, "touch: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}
