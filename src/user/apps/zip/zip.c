/*
 * zip - pack files into a .zip archive.
 *
 *   zip [-r] [-q] [-0..-9] archive.zip path...
 *
 *   -r  directories with what is in them (without it, only their entry)
 *   -q  quiet        -0 stored (no compression) ... -9 smallest
 *
 * A new archive each time (an existing one is replaced, not added to).
 * Each file is deflated, or stored when that is not smaller. Names lose
 * a leading '/'. The date is the file's where the filesystem keeps one,
 * else 1980-01-01. No zip64: files and the archive up to 4 GiB.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

#include "tool.h"

static int recurse, quiet, level = 6;
static FILE *out;
static int status;

struct entry {
    char *name;
    uint32_t crc, csize, usize, offset;
    uint16_t method, time, date;
    uint32_t attr;          /* Unix mode in the high 16 bits */
};
static struct entry *entries;
static size_t nentries;

static void le16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void le32(unsigned char *p, uint32_t v)
{
    le16(p, (uint16_t)v);
    le16(p + 2, (uint16_t)(v >> 16));
}

static void dos_time(time_t t, uint16_t *time_out, uint16_t *date_out)
{
    struct tm *tm = t ? localtime(&t) : NULL;
    if (!tm || tm->tm_year < 80) {
        *time_out = 0;
        *date_out = (1 << 5) | 1;       /* 1980-01-01 */
        return;
    }
    *time_out = (uint16_t)(tm->tm_hour << 11 | tm->tm_min << 5 | tm->tm_sec / 2);
    *date_out = (uint16_t)((tm->tm_year - 80) << 9 | (tm->tm_mon + 1) << 5 | tm->tm_mday);
}

static void put(const void *p, size_t n)
{
    if (fwrite(p, 1, n, out) != n) {
        fprintf(stderr, "zip: write error: %s\n", strerror(errno));
        exit(2);
    }
}

static void local_header(const struct entry *e)
{
    unsigned char h[30];
    le32(h, 0x04034b50);
    le16(h + 4, 20);
    le16(h + 6, 0x0800);                /* UTF-8 names */
    le16(h + 8, e->method);
    le16(h + 10, e->time);
    le16(h + 12, e->date);
    le32(h + 14, e->crc);
    le32(h + 18, e->csize);
    le32(h + 22, e->usize);
    le16(h + 26, (uint16_t)strlen(e->name));
    le16(h + 28, 0);
    put(h, sizeof h);
    put(e->name, strlen(e->name));
}

/* All of a file, deflated (or stored if that is no smaller). */
static int add_file(const char *path, const char *name, const struct stat *st)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "zip: %s: %s\n", path, strerror(errno));
        return -1;
    }
    size_t cap = (size_t)st->st_size + 1, len = 0;
    unsigned char *data = tool_alloc(cap);
    ssize_t got;
    while ((got = read(fd, data + len, cap - len)) > 0) {
        len += (size_t)got;
        if (len == cap)
            data = tool_grow(data, cap *= 2);
    }
    close(fd);
    if (got < 0 || len > 0xFFFFFFFFu) {
        fprintf(stderr, "zip: %s: %s\n", path, got < 0 ? strerror(errno) : "too big (no zip64 here)");
        free(data);
        return -1;
    }
    struct entry e = { 0 };
    e.name = strdup(name);
    e.crc = (uint32_t)crc32(0, data, (uInt)len);
    e.usize = (uint32_t)len;
    e.attr = (uint32_t)(st->st_mode & 0xFFFF) << 16;
    dos_time(st->st_mtime, &e.time, &e.date);
    unsigned char *packed = NULL;
    size_t plen = 0;
    if (level > 0 && len > 0) {
        z_stream z;
        memset(&z, 0, sizeof z);
        if (deflateInit2(&z, level, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
            size_t bound = deflateBound(&z, (uLong)len);
            packed = tool_alloc(bound);
            z.next_in = data;
            z.avail_in = (uInt)len;
            z.next_out = packed;
            z.avail_out = (uInt)bound;
            if (deflate(&z, Z_FINISH) == Z_STREAM_END)
                plen = bound - z.avail_out;
            deflateEnd(&z);
        }
    }
    const unsigned char *body = data;
    size_t blen = len;
    if (packed && plen && plen < len) {
        e.method = 8;
        body = packed;
        blen = plen;
    }
    e.csize = (uint32_t)blen;
    long at = ftell(out);
    e.offset = (uint32_t)at;
    local_header(&e);
    put(body, blen);
    if (!quiet)
        printf("  adding: %s (%s %d%%)\n", name, e.method == 8 ? "deflated" : "stored",
               len ? (int)(100 - (100 * blen + len / 2) / len) : 0);
    entries = tool_grow(entries, (nentries + 1) * sizeof *entries);
    entries[nentries++] = e;
    free(data);
    free(packed);
    return 0;
}

static void add_dir_entry(const char *name, const struct stat *st)
{
    struct entry e = { 0 };
    size_t n = strlen(name);
    e.name = tool_alloc(n + 2);
    snprintf(e.name, n + 2, "%s%s", name, n && name[n - 1] == '/' ? "" : "/");
    e.attr = (uint32_t)(st->st_mode & 0xFFFF) << 16 | 0x10;     /* and MS-DOS's directory bit */
    dos_time(st->st_mtime, &e.time, &e.date);
    e.offset = (uint32_t)ftell(out);
    local_header(&e);
    if (!quiet)
        printf("  adding: %s (stored 0%%)\n", e.name);
    entries = tool_grow(entries, (nentries + 1) * sizeof *entries);
    entries[nentries++] = e;
}

static struct stat own[2];              /* the archive: the new one, and the old one if any */

static void add(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        fprintf(stderr, "zip: %s: %s\n", path, strerror(errno));
        status = 18;
        return;
    }
    for (int i = 0; i < 2; i++)
        if (S_ISREG(st.st_mode) && own[i].st_ino && st.st_dev == own[i].st_dev && st.st_ino == own[i].st_ino)
            return;                     /* zip -r a.zip . : not itself */
    const char *name = path;
    while (*name == '/')
        name++;
    while (name[0] == '.' && name[1] == '/')
        name += 2;
    if (S_ISDIR(st.st_mode)) {
        if (*name && strcmp(name, "."))
            add_dir_entry(name, &st);
        if (!recurse)
            return;
        DIR *d = opendir(path);
        if (!d) {
            fprintf(stderr, "zip: %s: %s\n", path, strerror(errno));
            status = 18;
            return;
        }
        char **names = NULL;
        size_t n = 0;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            names = tool_grow(names, (n + 1) * sizeof *names);
            names[n++] = strdup(de->d_name);
        }
        closedir(d);
        for (size_t i = 1; i < n; i++)
            for (size_t j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
                char *t = names[j];
                names[j] = names[j - 1];
                names[j - 1] = t;
            }
        for (size_t i = 0; i < n; i++) {
            size_t len = strlen(path) + strlen(names[i]) + 2;
            char *sub = tool_alloc(len);
            snprintf(sub, len, "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", names[i]);
            add(sub);
            free(sub);
            free(names[i]);
        }
        free(names);
        return;
    }
    if (!S_ISREG(st.st_mode))
        return;
    if (add_file(path, name, &st) < 0)
        status = 18;
}

int main(int argc, char **argv)
{
    tool_name = "zip";
    int c;
    while ((c = getopt(argc, argv, "rq0123456789")) != -1) {
        if (c == 'r')
            recurse = 1;
        else if (c == 'q')
            quiet = 1;
        else if (c >= '0' && c <= '9')
            level = c - '0';
        else
            goto usage;
    }
    if (argc - optind < 2) {
    usage:
        fprintf(stderr, "usage: zip [-r] [-q] [-0..-9] archive.zip path...\n");
        return 16;
    }
    char archive[1024];
    snprintf(archive, sizeof archive, "%s", argv[optind]);
    if (!strchr(strrchr(archive, '/') ? strrchr(archive, '/') : archive, '.'))
        strncat(archive, ".zip", sizeof archive - strlen(archive) - 1);
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.tmp%d", archive, (int)getpid());
    out = fopen(tmp, "wb");
    if (!out) {
        fprintf(stderr, "zip: %s: %s\n", tmp, strerror(errno));
        return 15;
    }
    fstat(fileno(out), &own[0]);
    if (stat(archive, &own[1]) != 0)
        memset(&own[1], 0, sizeof own[1]);
    for (int i = optind + 1; i < argc; i++)
        add(argv[i]);
    if (!nentries) {
        fprintf(stderr, "zip: nothing to do\n");
        fclose(out);
        unlink(tmp);
        return 12;
    }
    /* the central directory, then its end */
    uint32_t cd_start = (uint32_t)ftell(out);
    for (size_t i = 0; i < nentries; i++) {
        struct entry *e = &entries[i];
        unsigned char h[46];
        le32(h, 0x02014b50);
        le16(h + 4, 3 << 8 | 20);           /* made by: Unix, version 2.0 */
        le16(h + 6, 20);
        le16(h + 8, 0x0800);
        le16(h + 10, e->method);
        le16(h + 12, e->time);
        le16(h + 14, e->date);
        le32(h + 16, e->crc);
        le32(h + 20, e->csize);
        le32(h + 24, e->usize);
        le16(h + 28, (uint16_t)strlen(e->name));
        le16(h + 30, 0);
        le16(h + 32, 0);
        le16(h + 34, 0);
        le16(h + 36, 0);
        le32(h + 38, e->attr);
        le32(h + 42, e->offset);
        put(h, sizeof h);
        put(e->name, strlen(e->name));
    }
    uint32_t cd_size = (uint32_t)ftell(out) - cd_start;
    unsigned char end[22];
    le32(end, 0x06054b50);
    le16(end + 4, 0);
    le16(end + 6, 0);
    le16(end + 8, (uint16_t)nentries);
    le16(end + 10, (uint16_t)nentries);
    le32(end + 12, cd_size);
    le32(end + 16, cd_start);
    le16(end + 20, 0);
    put(end, sizeof end);
    if (fclose(out) != 0) {
        fprintf(stderr, "zip: write error\n");
        unlink(tmp);
        return 14;
    }
    if (rename(tmp, archive) != 0) {
        fprintf(stderr, "zip: %s: %s\n", archive, strerror(errno));
        unlink(tmp);
        return 15;
    }
    return status;
}
