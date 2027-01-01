/*
 * unzip - list, test or unpack a .zip archive.
 *
 *   unzip archive.zip [name...]   unpack (all, or those names; * ? [...] work)
 *   unzip -l archive.zip          list: size, date, name
 *   unzip -t archive.zip          test: unpack in memory, check each CRC
 *   unzip -p archive.zip name     to standard output
 *
 *   -d dir  unpack there          -o  replace files without asking
 *   -n      never replace         -q  quiet
 *
 * Stored and deflated members (what zip programs write); no zip64, no
 * encryption. Names with ".." or a leading '/' are refused / made
 * relative, so an archive cannot write outside where it is unpacked.
 * Without -o or -n, an existing file is kept and reported.
 */

#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "tool.h"

static unsigned char *zip;
static size_t zsize;
static int quiet, overwrite, never, status;

static uint16_t rd16(const unsigned char *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

static uint32_t rd32(const unsigned char *p)
{
    return (uint32_t)rd16(p) | (uint32_t)rd16(p + 2) << 16;
}

struct member {
    char name[1024];
    uint16_t method, time, date;
    uint32_t crc, csize, usize, offset, attr;
};

static void die(const char *msg)
{
    fprintf(stderr, "unzip: %s\n", msg);
    exit(9);
}

/* The member's data: where it starts in the archive. */
static const unsigned char *data_of(const struct member *m)
{
    if ((size_t)m->offset + 30 > zsize || rd32(zip + m->offset) != 0x04034b50)
        die("a local header is damaged");
    size_t at = (size_t)m->offset + 30 + rd16(zip + m->offset + 26) + rd16(zip + m->offset + 28);
    if (at + m->csize > zsize)
        die("a member runs past the end of the archive");
    return zip + at;
}

/* The member unpacked (malloc'ed, usize bytes); NULL with a message. */
static unsigned char *unpack(const struct member *m)
{
    const unsigned char *src = data_of(m);
    unsigned char *dst = tool_alloc(m->usize ? m->usize : 1);
    if (m->method == 0) {
        if (m->csize != m->usize) {
            fprintf(stderr, "unzip: %s: sizes do not agree\n", m->name);
            free(dst);
            return NULL;
        }
        memcpy(dst, src, m->usize);
    } else if (m->method == 8) {
        z_stream z;
        memset(&z, 0, sizeof z);
        inflateInit2(&z, -15);
        z.next_in = (unsigned char *)src;
        z.avail_in = m->csize;
        z.next_out = dst;
        z.avail_out = m->usize;
        int rc = inflate(&z, Z_FINISH);
        int ok = (rc == Z_STREAM_END || (rc == Z_BUF_ERROR && m->usize == 0)) && z.total_out == m->usize;
        inflateEnd(&z);
        if (!ok) {
            fprintf(stderr, "unzip: %s: the compressed data is damaged\n", m->name);
            free(dst);
            return NULL;
        }
    } else {
        fprintf(stderr, "unzip: %s: compression method %u is not supported\n", m->name, m->method);
        free(dst);
        return NULL;
    }
    if ((uint32_t)crc32(0, dst, m->usize) != m->crc) {
        fprintf(stderr, "unzip: %s: bad CRC\n", m->name);
        free(dst);
        return NULL;
    }
    return dst;
}

static int safe(char *name)
{
    char *p = name;
    while (*p == '/')
        p++;
    memmove(name, p, strlen(p) + 1);
    for (char *s = name; *s;) {
        char *e = strchr(s, '/');
        size_t len = e ? (size_t)(e - s) : strlen(s);
        if (len == 2 && s[0] == '.' && s[1] == '.')
            return 0;
        if (!e)
            break;
        s = e + 1;
    }
    return 1;
}

static void parents(const char *path)
{
    char buf[2048];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *s = buf + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        mkdir(buf, 0755);
        *s = '/';
    }
}

/* Directories get their times at the end: putting files in changes them.
   What else took the name since then (a link the archive made) is left. */
static struct made_dir { char *name; time_t when; } *made;
static size_t nmade;

static void set_time(const char *name, time_t when)
{
    struct timeval tv[2] = { { when, 0 }, { when, 0 } };
    if (utimes(name, tv) != 0) {
        fprintf(stderr, "unzip: %s: cannot set its time: %s\n", name, strerror(errno));
        status = 1;
    }
}

static void made_dir(const char *name, time_t when)
{
    made = tool_grow(made, (nmade + 1) * sizeof *made);
    made[nmade].name = strdup(name);
    made[nmade].when = when;
    if (!made[nmade++].name)
        die("out of memory");
}

static void dir_times(void)
{
    struct stat st;
    while (nmade--) {
        size_t n = strlen(made[nmade].name);
        while (n > 1 && made[nmade].name[n - 1] == '/')     /* "a/" would follow a link a */
            made[nmade].name[--n] = '\0';
        if (lstat(made[nmade].name, &st) == 0 && S_ISDIR(st.st_mode))
            set_time(made[nmade].name, made[nmade].when);
    }
}

/* A member's time: DOS's, local, to two seconds. 0: none (or not a date). */
static time_t when_of(const struct member *m)
{
    struct tm tm = { .tm_year = 80 + (m->date >> 9), .tm_mon = ((m->date >> 5) & 15) - 1,
                     .tm_mday = m->date & 31, .tm_hour = m->time >> 11,
                     .tm_min = (m->time >> 5) & 63, .tm_sec = (m->time & 31) * 2, .tm_isdst = -1 };
    if (!(m->time | (m->date ^ 0x21)) || tm.tm_mon < 0 || tm.tm_mon > 11 || !tm.tm_mday)
        return 0;                       /* 0x21: 1980-01-01, zip's zero */
    time_t t = mktime(&tm);
    return t == (time_t)-1 ? 0 : t;
}

static char *found;                    /* of the names asked for: which are there */

static int chosen(const char *name, char **only, int nonly)
{
    if (!nonly)
        return 1;
    int yes = 0;
    for (int i = 0; i < nonly; i++)
        if (fnmatch(only[i], name, 0) == 0 || !strcmp(only[i], name))
            yes = found[i] = 1;
    return yes;
}

int main(int argc, char **argv)
{
    tool_name = "unzip";
    int list = 0, test = 0, pipe = 0, c;
    const char *dir = NULL;
    while ((c = getopt(argc, argv, "ltpd:onq")) != -1) {
        switch (c) {
        case 'l': list = 1; break;
        case 't': test = 1; break;
        case 'p': pipe = 1; quiet = 1; break;
        case 'd': dir = optarg; break;
        case 'o': overwrite = 1; break;
        case 'n': never = 1; break;
        case 'q': quiet = 1; break;
        default: goto usage;
        }
    }
    if (optind >= argc) {
    usage:
        fprintf(stderr, "usage: unzip [-l | -t | -p] [-d dir] [-o | -n] [-q] archive.zip [name...]\n");
        return 10;
    }
    const char *archive = argv[optind];
    FILE *f = fopen(archive, "rb");
    if (!f) {
        fprintf(stderr, "unzip: %s: %s\n", archive, strerror(errno));
        return 9;
    }
    size_t cap = 65536;
    zip = tool_alloc(cap);
    size_t got;
    while ((got = fread(zip + zsize, 1, cap - zsize, f)) > 0) {
        zsize += got;
        if (zsize == cap)
            zip = tool_grow(zip, cap *= 2);
    }
    fclose(f);

    /* the end of central directory record: within the last 64 KiB + 22 */
    long eocd = -1;
    for (long i = (long)zsize - 22; i >= 0 && i >= (long)zsize - 65557; i--)
        if (rd32(zip + i) == 0x06054b50) {
            eocd = i;
            break;
        }
    if (eocd < 0)
        die("not a zip archive (no central directory)");
    uint16_t count = rd16(zip + eocd + 10);
    uint32_t cd = rd32(zip + eocd + 16);
    if (cd == 0xFFFFFFFFu || count == 0xFFFF)
        die("zip64 archives are not supported");

    if (dir) {
        mkdir(dir, 0755);
        if (chdir(dir) != 0) {
            fprintf(stderr, "unzip: %s: %s\n", dir, strerror(errno));
            return 9;
        }
    }
    if (!quiet && !pipe)
        printf("Archive:  %s\n", archive);
    if (list)
        printf("  Length      Date    Time    Name\n---------  ---------- -----   ----\n");
    unsigned long long total = 0;
    int files = 0, errors = 0;
    size_t at = cd;
    int nonly = argc - optind - 1;
    found = tool_alloc((size_t)nonly + 1);
    memset(found, 0, (size_t)nonly + 1);
    for (unsigned i = 0; i < count; i++) {
        if (at + 46 > zsize || rd32(zip + at) != 0x02014b50)
            die("the central directory is damaged");
        struct member m;
        m.method = rd16(zip + at + 10);
        m.time = rd16(zip + at + 12);
        m.date = rd16(zip + at + 14);
        m.crc = rd32(zip + at + 16);
        m.csize = rd32(zip + at + 20);
        m.usize = rd32(zip + at + 24);
        uint16_t nl = rd16(zip + at + 28), xl = rd16(zip + at + 30), cl = rd16(zip + at + 32);
        m.attr = rd32(zip + at + 38);
        m.offset = rd32(zip + at + 42);
        uint16_t flags = rd16(zip + at + 8);
        if (at + 46 + nl > zsize)
            die("the central directory is damaged");
        snprintf(m.name, sizeof m.name, "%.*s", (int)nl, (const char *)zip + at + 46);
        at += 46u + nl + xl + cl;
        if (!chosen(m.name, argv + optind + 1, nonly))
            continue;
        if (flags & 1) {
            fprintf(stderr, "unzip: %s: encrypted: skipped\n", m.name);
            status = 1;
            continue;
        }
        size_t len = strlen(m.name);
        int is_dir = len && m.name[len - 1] == '/';
        if (list) {
            printf("%9u  %04d-%02d-%02d %02d:%02d   %s\n", m.usize, 1980 + (m.date >> 9), (m.date >> 5) & 15,
                   m.date & 31, m.time >> 11, (m.time >> 5) & 63, m.name);
            total += m.usize;
            files++;
            continue;
        }
        if (test) {
            if (is_dir)
                continue;
            unsigned char *d = unpack(&m);
            if (!quiet)
                printf("    testing: %-40s %s\n", m.name, d ? "OK" : "FAILED");
            errors += !d;
            free(d);
            continue;
        }
        if (pipe) {
            if (is_dir)
                continue;
            unsigned char *d = unpack(&m);
            if (!d) {
                status = 1;
                continue;
            }
            fwrite(d, 1, m.usize, stdout);
            free(d);
            continue;
        }
        if (!safe(m.name)) {
            fprintf(stderr, "unzip: %s: a name with \"..\": skipped\n", m.name);
            status = 1;
            continue;
        }
        if (!*m.name)
            continue;
        parents(m.name);
        time_t when = when_of(&m);
        if (is_dir) {
            if ((mkdir(m.name, 0755) == 0 || errno == EEXIST) && when)
                made_dir(m.name, when);
            if (!quiet)
                printf("   creating: %s\n", m.name);
            continue;
        }
        struct stat st;
        if (lstat(m.name, &st) == 0 && !overwrite) {
            if (!never) {
                fprintf(stderr, "unzip: %s: there already: kept (-o replaces)\n", m.name);
                status = 1;
            }
            continue;
        }
        unsigned char *d = unpack(&m);
        if (!d) {
            status = 2;
            continue;
        }
        mode_t mode = (m.attr >> 16) & 0777;
        if (!mode)
            mode = 0644;
        unlink(m.name);
        int fd = open(m.name, O_WRONLY | O_CREAT | O_TRUNC, mode);
        if (fd < 0 || write(fd, d, m.usize) != (ssize_t)m.usize) {
            fprintf(stderr, "unzip: %s: %s\n", m.name, strerror(errno));
            status = 2;
        } else if (!quiet) {
            printf("  %s: %s\n", m.method == 8 ? "inflating" : " extracting", m.name);
        }
        if (fd >= 0) {
            close(fd);
            if (when)
                set_time(m.name, when);
        }
        free(d);
    }
    dir_times();
    for (int i = 0; i < nonly; i++)
        if (!found[i]) {
            fprintf(stderr, "unzip: %s: not in the archive\n", argv[optind + 1 + i]);
            status = 11;                /* (as Info-ZIP's) */
        }
    if (list)
        printf("---------                     -------\n%9llu                     %d file%s\n", total, files,
               files == 1 ? "" : "s");
    if (test) {
        if (errors) {
            printf("At least one error was detected in %s.\n", archive);
            return 2;
        }
        printf("No errors detected in compressed data of %s.\n", archive);    /* also with -q, as Info-ZIP's */
    }
    return status;
}
