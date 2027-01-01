/*
 * tar - pack files into an archive, list one, unpack one.
 *
 *   tar cf a.tar path...      create (directories with what is in them)
 *   tar czf a.tgz path...     create, gzip-compressed (cjf a.tbz2: bzip2)
 *   tar tvf a.tar             list (v: with mode, owner, size, date)
 *   tar xf a.tgz [-C dir]     extract (into dir); gzip, bzip2 and xz
 *                             archives are recognised without z, j, J
 *   tar xf a.tar name...      only those (and what is under them)
 *
 *   f -  standard input / output    v  name each file    -C dir  go there first
 *   -O   extract to standard output  k  keep files that are there
 *   m    files extracted are of now, not of the time in the archive
 *   --strip-components=N  extract without the names' first N parts
 *   The letters may come with or without a '-': "tar -xzvf a.tgz".
 *
 * The format is POSIX ustar; GNU's long names (././@LongLink) and pax
 * headers (path, linkpath, size) are read, and a long name is written as
 * GNU's. Files, directories and symbolic links; owners are kept for root
 * only. Leading '/' is taken off names, and names with ".." in them are
 * refused, and so is a name that goes through a symbolic link the archive
 * itself made: an archive cannot write outside where it is unpacked.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "tool.h"
#include "unz/unz.h"

static int verbose, keep, to_stdout, strip, now_times;
static enum unz_kind packing;       /* z, j: how to compress when creating */
static int status;

/* ---- the archive as a stream of 512-byte blocks, compressed or not --------- */

static struct zw *aw;       /* creating */
static struct unz *ar;      /* reading */

static int write_all(int fd, const void *p, size_t n)
{
    const unsigned char *s = p;
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        s += w;
        n -= (size_t)w;
    }
    return 0;
}

static void die(const char *what)
{
    fprintf(stderr, "tar: %s\n", what);
    exit(2);
}

static void a_write(const void *p, size_t n)
{
    if (zw_write(aw, p, n) < 0)
        die("write error");
}

/* Read exactly n bytes; 0 at a clean end before any of them. */
static int a_read(void *p, size_t n)
{
    ssize_t got = unz_read(ar, p, n);
    if (got < 0)
        die(unz_error(ar));
    if (got && (size_t)got < n)
        die("unexpected end of the archive");
    return (size_t)got == n;
}

/* ---- headers --------------------------------------------------------------- */

struct hdr {
    char name[100], mode[8], uid[8], gid[8], size[12], mtime[12], chksum[8], typeflag;
    char linkname[100], magic[6], version[2], uname[32], gname[32], devmajor[8], devminor[8];
    char prefix[155], pad[12];
};

/* A number into a field of n bytes: octal digits and a NUL, or - when it
   does not fit (a file over 8 GiB) - GNU's base-256 form, the first byte
   0x80 and the number in the rest, high byte first. */
static void octal(char *f, size_t n, unsigned long long v)
{
    if (n - 1 >= 22 || v < 1ULL << (3 * (n - 1))) {
        f[n - 1] = '\0';
        for (size_t i = n - 1; i-- > 0; v >>= 3)
            f[i] = (char)('0' + (v & 7));
        return;
    }
    for (size_t i = n; i-- > 1; v >>= 8)
        f[i] = (char)(v & 0xFF);
    f[0] = (char)0x80;
}

static unsigned long long get_octal(const char *f, size_t n)
{
    if ((unsigned char)f[0] & 0x80) {           /* GNU base-256 for big numbers */
        unsigned long long v = 0;
        for (size_t i = 1; i < n; i++)
            v = v << 8 | (unsigned char)f[i];
        return v;
    }
    unsigned long long v = 0;
    size_t i = 0;
    while (i < n && (f[i] == ' ' || f[i] == '\0'))
        i++;
    for (; i < n && f[i] >= '0' && f[i] <= '7'; i++)
        v = v * 8 + (unsigned long long)(f[i] - '0');
    return v;
}

static void checksum(struct hdr *h)
{
    memset(h->chksum, ' ', sizeof h->chksum);
    unsigned sum = 0;
    for (size_t i = 0; i < 512; i++)
        sum += ((unsigned char *)h)[i];
    snprintf(h->chksum, sizeof h->chksum, "%06o", sum);
    h->chksum[7] = ' ';
}

/* GNU's record for a name (L) or a link target (K) over 100 bytes: a
   ././@LongLink entry whose data is the whole string, before the header. */
static void put_long(char type, const char *s)
{
    size_t len = strlen(s) + 1;
    struct hdr l;
    memset(&l, 0, sizeof l);
    strcpy(l.name, "././@LongLink");
    octal(l.mode, sizeof l.mode, 0);
    octal(l.uid, sizeof l.uid, 0);
    octal(l.gid, sizeof l.gid, 0);
    octal(l.size, sizeof l.size, len);
    octal(l.mtime, sizeof l.mtime, 0);
    l.typeflag = type;
    memcpy(l.magic, "ustar ", 6);
    memcpy(l.version, " ", 2);
    checksum(&l);
    a_write(&l, 512);
    char block[512];
    for (size_t off = 0; off < len; off += 512) {
        memset(block, 0, sizeof block);
        size_t k = len - off < 512 ? len - off : 512;
        memcpy(block, s + off, k);
        a_write(block, 512);
    }
}

static void put_header(const char *name, const struct stat *st, char type, const char *link)
{
    struct hdr h;
    size_t nl = strlen(name), ll = link ? strlen(link) : 0;
    if (nl > 100)
        put_long('L', name);
    if (ll > 100)
        put_long('K', link);
    memset(&h, 0, sizeof h);
    memcpy(h.name, name, nl < 100 ? nl : 100);
    octal(h.mode, sizeof h.mode, st->st_mode & 07777);
    octal(h.uid, sizeof h.uid, st->st_uid);
    octal(h.gid, sizeof h.gid, st->st_gid);
    octal(h.size, sizeof h.size, type == '0' ? (unsigned long long)st->st_size : 0);
    octal(h.mtime, sizeof h.mtime, (unsigned long long)st->st_mtime);
    h.typeflag = type;
    if (link)
        memcpy(h.linkname, link, ll < sizeof h.linkname ? ll : sizeof h.linkname);
    memcpy(h.magic, "ustar", 6);
    memcpy(h.version, "00", 2);
    struct passwd *pw = getpwuid(st->st_uid);
    struct group *gr = getgrgid(st->st_gid);
    if (pw)
        strncpy(h.uname, pw->pw_name, sizeof h.uname - 1);
    if (gr)
        strncpy(h.gname, gr->gr_name, sizeof h.gname - 1);
    checksum(&h);
    a_write(&h, 512);
}

static void list_line(const char *name, mode_t mode, char type, const char *user, const char *group,
                      unsigned long long size, time_t mtime, const char *link)
{
    if (!verbose) {
        fprintf(to_stdout ? stderr : stdout, "%s\n", name);
        return;
    }
    char m[11] = "----------";
    m[0] = type == '5' ? 'd' : type == '2' ? 'l' : type == '1' ? 'h' : '-';
    static const char bits[] = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        if (mode & (0400 >> i))
            m[1 + i] = bits[i];
    char when[32] = "";
    struct tm *tm = localtime(&mtime);
    if (tm)
        strftime(when, sizeof when, "%Y-%m-%d %H:%M", tm);
    FILE *o = to_stdout ? stderr : stdout;
    fprintf(o, "%s %s/%s %9llu %s %s", m, user, group, size, when, name);
    if (link && *link)
        fprintf(o, " %s %s", type == '1' ? "link to" : "->", link);
    fputc('\n', o);
}

/* ---- create ------------------------------------------------------------------ */

static void add(const char *path, const char *name)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
        status = 2;
        return;
    }
    while (name[0] == '/')
        name++;                 /* stored without the leading / */
    if (!*name)
        name = ".";
    if (S_ISLNK(st.st_mode)) {
        char target[1024];
        ssize_t n = readlink(path, target, sizeof target - 1);
        if (n < 0) {
            fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
            status = 2;
            return;
        }
        target[n] = '\0';
        put_header(name, &st, '2', target);
        if (verbose)
            fprintf(stderr, "%s\n", name);
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        char dname[1100];
        snprintf(dname, sizeof dname, "%s%s", name, name[strlen(name) - 1] == '/' ? "" : "/");
        put_header(dname, &st, '5', NULL);
        if (verbose)
            fprintf(stderr, "%s\n", dname);
        DIR *d = opendir(path);
        if (!d) {
            fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
            status = 2;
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
        for (size_t i = 1; i < n; i++)          /* sorted: the same tree, the same archive */
            for (size_t j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
                char *t = names[j];
                names[j] = names[j - 1];
                names[j - 1] = t;
            }
        for (size_t i = 0; i < n; i++) {
            char sub[1100], subname[1100];
            snprintf(sub, sizeof sub, "%s/%s", path, names[i]);
            snprintf(subname, sizeof subname, "%s%s", dname, names[i]);
            add(sub, subname);
            free(names[i]);
        }
        free(names);
        return;
    }
    if (!S_ISREG(st.st_mode)) {
        fprintf(stderr, "tar: %s: not a file, directory or link: left out\n", path);
        return;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        fprintf(stderr, "tar: %s: %s\n", path, strerror(errno));
        status = 2;
        return;
    }
    put_header(name, &st, '0', NULL);
    if (verbose)
        fprintf(stderr, "%s\n", name);
    unsigned long long left = (unsigned long long)st.st_size;
    static char buf[65536];
    while (left) {
        size_t want = left < sizeof buf ? (size_t)left : sizeof buf;
        ssize_t got = read(fd, buf, want);
        if (got <= 0) {
            /* the file shrank: the size in the header must still hold */
            fprintf(stderr, "tar: %s: file shrank; padded with zeros\n", path);
            memset(buf, 0, want);
            got = (ssize_t)want;
            status = 2;
        }
        a_write(buf, (size_t)got);
        left -= (unsigned long long)got;
    }
    size_t pad = (size_t)((512 - st.st_size % 512) % 512);
    if (pad) {
        memset(buf, 0, pad);
        a_write(buf, pad);
    }
    close(fd);
}

/* ---- read (list or extract) ----------------------------------------------------- */

static int safe_name(char *name)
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

/* Make the directories a path needs. */
static void parents(const char *path)
{
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", path);
    for (char *s = buf + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        mkdir(buf, 0755);
        *s = '/';
    }
}

/* The symbolic links extracted so far. A later name that goes through one
   ("x -> /etc", then "x/passwd") would be written where the link points. */
static char **links;
static size_t nlinks;

static void made_link(const char *name)
{
    links = tool_grow(links, (nlinks + 1) * sizeof *links);
    char *c = strdup(name);
    if (!c)
        die("out of memory");
    links[nlinks++] = c;
}

/* Does the path go through one of them? Names are compared part by part,
   without the "." parts and doubled slashes that would hide one. */
static int through_link(const char *path)
{
    for (size_t i = 0; i < nlinks; i++) {
        const char *p = path, *l = links[i];
        for (;;) {
            while (*p == '/' || (p[0] == '.' && (p[1] == '/' || !p[1])))
                p++;
            while (*l == '/' || (l[0] == '.' && (l[1] == '/' || !l[1])))
                l++;
            if (!*l || !*p)
                break;
            size_t a = strcspn(p, "/"), b = strcspn(l, "/");
            if (a != b || memcmp(p, l, a))
                break;
            p += a;
            l += b;
        }
        if (!*l && *p)
            return 1;
    }
    return 0;
}

/* Directories get their owner, mode and time at the end: files are put in
   before, which changes the time and which the mode may not let us.
   What else took the name since then (a link the archive made) is left. */
static struct made_dir { char *name; time_t when; mode_t mode; uid_t uid; gid_t gid; } *made;
static size_t nmade;

static void set_time(const char *name, time_t when)
{
    struct timeval tv[2] = { { when, 0 }, { when, 0 } };
    if (utimes(name, tv) != 0) {
        fprintf(stderr, "tar: %s: cannot set its time: %s\n", name, strerror(errno));
        status = 2;
    }
}

static void made_dir(const char *name, time_t when, mode_t mode, uid_t uid, gid_t gid)
{
    made = tool_grow(made, (nmade + 1) * sizeof *made);
    made[nmade].name = strdup(name);
    made[nmade].when = when;
    made[nmade].mode = mode;
    made[nmade].uid = uid;
    made[nmade].gid = gid;
    if (!made[nmade++].name)
        die("out of memory");
}

static void owner(const char *name, uid_t uid, gid_t gid)
{
    if (chown(name, uid, gid) != 0)
        fprintf(stderr, "tar: %s: cannot give it its owner: %s\n", name, strerror(errno));
}

static void finish_dirs(void)
{
    struct stat st;
    int root = geteuid() == 0;
    while (nmade--) {
        size_t n = strlen(made[nmade].name);
        while (n > 1 && made[nmade].name[n - 1] == '/')     /* "a/" would follow a link a */
            made[nmade].name[--n] = '\0';
        if (!through_link(made[nmade].name) && lstat(made[nmade].name, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (made[nmade].mode != (mode_t)-1) {
                if (root)
                    owner(made[nmade].name, made[nmade].uid, made[nmade].gid);
                chmod(made[nmade].name, made[nmade].mode);      /* (chown takes set-ID off) */
            }
            if (!now_times)
                set_time(made[nmade].name, made[nmade].when);
        }
    }
}

/* Take the first strip parts off a name; 0 if nothing is left. */
static int strip_parts(char *name)
{
    char *p = name;
    for (int i = 0; i < strip; i++) {
        while (*p == '/')
            p++;
        p += strcspn(p, "/");
        if (!*p)
            return 0;
        while (*p == '/')
            p++;
    }
    memmove(name, p, strlen(p) + 1);
    return *name != '\0';
}

static char *found;                /* of the names asked for: which are there */

static int wanted(const char *name, char **only, int nonly)
{
    if (!nonly)
        return 1;
    int yes = 0;
    if (!found) {
        found = tool_alloc((size_t)nonly);
        memset(found, 0, (size_t)nonly);
    }
    for (int i = 0; i < nonly; i++) {
        size_t l = strlen(only[i]);
        while (l > 1 && only[i][l - 1] == '/')
            l--;
        if (!strncmp(name, only[i], l) && (name[l] == '\0' || name[l] == '/'))
            yes = found[i] = 1;
    }
    return yes;
}

/* To the end of the file, past the archive's own: that is where a
   compressed one's checksum is. */
static void to_the_end(void)
{
    static char rest[65536];
    ssize_t n;
    while ((n = unz_read(ar, rest, sizeof rest)) > 0)
        ;
    if (n < 0) {
        fprintf(stderr, "tar: %s\n", unz_error(ar));
        status = 2;
    }
}

static void skip(unsigned long long n)
{
    char buf[512];
    for (unsigned long long b = (n + 511) / 512; b; b--)
        if (!a_read(buf, 512))
            die("unexpected end of the archive");
}

/* A pax header's records: path=, linkpath=, size=. */
static void pax(const char *data, size_t n, char **path, char **link, long long *size)
{
    size_t i = 0;
    while (i < n) {
        char *end;
        long len = strtol(data + i, &end, 10);
        if (len <= 0 || (size_t)len > n - i || *end != ' ')
            break;
        const char *kv = end + 1, *stop = data + i + len - 1;     /* before the '\n' */
        const char *eq = memchr(kv, '=', (size_t)(stop - kv));
        if (eq) {
            size_t kl = (size_t)(eq - kv), vl = (size_t)(stop - eq - 1);
            char *v = tool_alloc(vl + 1);
            memcpy(v, eq + 1, vl);
            v[vl] = '\0';
            if (kl == 4 && !memcmp(kv, "path", 4)) {
                free(*path);
                *path = v;
            } else if (kl == 8 && !memcmp(kv, "linkpath", 8)) {
                free(*link);
                *link = v;
            } else if (kl == 4 && !memcmp(kv, "size", 4)) {
                *size = atoll(v);
                free(v);
            } else {
                free(v);
            }
        }
        i += (size_t)len;
    }
}

static char *read_data(unsigned long long n)
{
    if (n > 16 * 1024 * 1024)
        die("a header record is too big");
    char *d = tool_alloc((size_t)((n + 511) / 512 * 512) + 1);
    for (unsigned long long off = 0; off < n; off += 512)
        if (!a_read(d + off, 512))
            die("unexpected end of the archive");
    d[n] = '\0';
    return d;
}

static void read_archive(int extract, char **only, int nonly)
{
    char *long_name = NULL, *long_link = NULL;
    long long pax_size = -1;
    int zeros = 0;
    int root = geteuid() == 0;
    mode_t mask = umask(0);
    umask(mask);
    if (root)
        mask = 0;
    for (;;) {
        struct hdr h;
        if (!a_read(&h, 512))
            break;
        int empty = 1;
        for (size_t i = 0; i < 512 && empty; i++)
            empty = ((unsigned char *)&h)[i] == 0;
        if (empty) {
            if (++zeros == 2) {
                to_the_end();
                break;
            }
            continue;
        }
        zeros = 0;
        unsigned sum = 0, want = (unsigned)get_octal(h.chksum, sizeof h.chksum);
        for (size_t i = 0; i < 512; i++)
            sum += i >= 148 && i < 156 ? ' ' : ((unsigned char *)&h)[i];
        if (sum != want)
            die("this does not look like a tar archive (bad header checksum)");
        unsigned long long size = get_octal(h.size, sizeof h.size);
        if (h.typeflag == 'L' || h.typeflag == 'K') {
            char *d = read_data(size);
            if (h.typeflag == 'L') {
                free(long_name);
                long_name = d;
            } else {
                free(long_link);
                long_link = d;
            }
            continue;
        }
        if (h.typeflag == 'x' || h.typeflag == 'g') {
            char *d = read_data(size);
            if (h.typeflag == 'x')
                pax(d, (size_t)size, &long_name, &long_link, &pax_size);
            free(d);
            continue;
        }
        char name[4096], target[4096];
        if (long_name) {
            snprintf(name, sizeof name, "%s", long_name);
        } else if (h.prefix[0] && !memcmp(h.magic, "ustar", 5)) {
            snprintf(name, sizeof name, "%.*s/%.*s", (int)strnlen(h.prefix, 155), h.prefix,
                     (int)strnlen(h.name, 100), h.name);
        } else {
            snprintf(name, sizeof name, "%.*s", (int)strnlen(h.name, 100), h.name);
        }
        if (long_link)
            snprintf(target, sizeof target, "%s", long_link);
        else
            snprintf(target, sizeof target, "%.*s", (int)strnlen(h.linkname, 100), h.linkname);
        if (pax_size >= 0)
            size = (unsigned long long)pax_size;
        free(long_name);
        free(long_link);
        long_name = long_link = NULL;
        pax_size = -1;

        char type = h.typeflag ? h.typeflag : '0';
        if (type == '7')
            type = '0';
        size_t nl = strlen(name);
        if (type == '0' && nl && name[nl - 1] == '/')
            type = '5';
        mode_t mode = (mode_t)get_octal(h.mode, sizeof h.mode);
        unsigned long long data = type == '0' ? size : 0;
        if (type != '0' && type != '5' && type != '2' && type != '1') {
            skip(size);
            continue;           /* devices, fifos: not here */
        }
        if (!wanted(name, only, nonly)) {
            skip(data);
            continue;
        }
        if (!extract) {
            char u[40], g[40];
            snprintf(u, sizeof u, "%.*s", (int)strnlen(h.uname, 32), h.uname);
            snprintf(g, sizeof g, "%.*s", (int)strnlen(h.gname, 32), h.gname);
            if (!*u)
                snprintf(u, sizeof u, "%llu", get_octal(h.uid, sizeof h.uid));
            if (!*g)
                snprintf(g, sizeof g, "%llu", get_octal(h.gid, sizeof h.gid));
            list_line(name, mode, type, u, g, data, (time_t)get_octal(h.mtime, sizeof h.mtime), target);
            skip(data);
            continue;
        }
        if (strip && (!strip_parts(name) || (type == '1' && !strip_parts(target)))) {
            skip(data);
            continue;
        }
        if (!safe_name(name) || (type == '1' && !safe_name(target))) {
            fprintf(stderr, "tar: %s: a name with \"..\": not extracted\n", name);
            status = 2;
            skip(data);
            continue;
        }
        if (!*name) {
            skip(data);
            continue;
        }
        if (!to_stdout && (through_link(name) || (type == '1' && through_link(target)))) {
            fprintf(stderr, "tar: %s: goes through a link in the archive: not extracted\n", name);
            status = 2;
            skip(data);
            continue;
        }
        if (verbose && !to_stdout)
            printf("%s\n", name);
        if (to_stdout) {
            if (type != '0') {
                skip(data);
                continue;
            }
            static char buf[65536];
            for (unsigned long long left = data; left;) {
                size_t blocks = (size_t)((left + 511) / 512) * 512;
                size_t k = blocks < sizeof buf ? blocks : sizeof buf;
                if (!a_read(buf, k))
                    die("unexpected end of the archive");
                size_t use = left < k ? (size_t)left : k;
                write_all(STDOUT_FILENO, buf, use);
                left -= use;
            }
            continue;
        }
        for (nl = strlen(name); type == '5' && nl > 1 && name[nl - 1] == '/'; )
            name[--nl] = '\0';          /* "a/b/": or parents makes b itself */
        parents(name);
        time_t when = (time_t)get_octal(h.mtime, sizeof h.mtime);
        struct stat st;
        if (type == '5') {
            int made_now = mkdir(name, (mode & 07777) | 0700) == 0;
            if (!made_now && errno != EEXIST) {
                fprintf(stderr, "tar: %s: %s\n", name, strerror(errno));
                status = 2;
            } else {                    /* (one that was there keeps its owner and mode) */
                made_dir(name, when, made_now ? mode & 07777 & ~mask : (mode_t)-1, (uid_t)get_octal(h.uid, sizeof h.uid),
                         (gid_t)get_octal(h.gid, sizeof h.gid));
            }
            continue;
        }
        if (keep && lstat(name, &st) == 0) {
            fprintf(stderr, "tar: %s: there already: kept\n", name);
            if (type != '0' && S_ISLNK(st.st_mode))
                made_link(name);        /* as good as the archive's own */
            skip(data);
            continue;
        }
        if (type == '2' || type == '1') {
            /* GNU tar, given a file twice, writes a link to itself: it is there. */
            if (type == '1' && !strcmp(name, target))
                continue;
            unlink(name);
            int r = type == '2' ? symlink(target, name) : link(target, name);
            if (r != 0) {
                fprintf(stderr, "tar: %s: %s\n", name, strerror(errno));
                status = 2;
            } else if (type == '2' || (lstat(name, &st) == 0 && S_ISLNK(st.st_mode))) {
                made_link(name);        /* (also a second name of a link) */
            }
            continue;
        }
        unlink(name);
        int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, mode & 0777);
        if (fd < 0) {
            fprintf(stderr, "tar: %s: %s\n", name, strerror(errno));
            status = 2;
            skip(data);
            continue;
        }
        static char buf[65536];
        for (unsigned long long left = data; left;) {
            size_t blocks = (size_t)((left + 511) / 512) * 512;
            size_t k = blocks < sizeof buf ? blocks : sizeof buf;
            if (!a_read(buf, k))
                die("unexpected end of the archive");
            size_t use = left < k ? (size_t)left : k;
            if (write_all(fd, buf, use) < 0) {
                fprintf(stderr, "tar: %s: %s\n", name, strerror(errno));
                status = 2;
            }
            left -= use;
        }
        close(fd);
        if (root)
            owner(name, (uid_t)get_octal(h.uid, sizeof h.uid), (gid_t)get_octal(h.gid, sizeof h.gid));
        if (mode & 07000)
            chmod(name, mode & 07777);  /* after chown, which takes set-ID off */
        if (!now_times)
            set_time(name, when);
    }
    finish_dirs();
    for (int i = 0; i < nonly; i++)
        if (!found || !found[i]) {
            fprintf(stderr, "tar: %s: not in the archive\n", only[i]);
            status = 2;
        }
    free(long_name);
    free(long_link);
}

static void usage(void)
{
    fprintf(stderr, "usage: tar {c|t|x}[zjJvfkO] [archive] [-C dir] [--strip-components=N] [--] [path...]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    tool_name = "tar";
    if (argc < 2)
        usage();
    char mode = 0;
    const char *archive = NULL, *dir = NULL;
    char **rest = tool_alloc(sizeof *rest * (size_t)argc);
    int nrest = 0;
    /* the first word: letters, with or without '-'; their arguments follow */
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strncmp(a, "--strip-components=", 19)) {
            strip = (int)tool_count(a + 19, "number of parts");
            continue;
        }
        if (i > 1 && !strcmp(a, "--")) {        /* only names from here */
            while (++i < argc)
                rest[nrest++] = argv[i];
            break;
        }
        if (a[0] == '-' && a[1] == '-') {
            fprintf(stderr, "tar: long options are not understood here\n");
            return 2;
        }
        int letters = (i == 1) || (a[0] == '-' && a[1]);
        if (!letters) {
            rest[nrest++] = argv[i];
            continue;
        }
        if (a[0] == '-')
            a++;
        for (; *a; a++) {
            switch (*a) {
            case 'c': case 't': case 'x':
                if (mode && mode != *a)
                    usage();
                mode = *a;
                break;
            case 'z': packing = UNZ_GZIP; break;
            case 'j': packing = UNZ_BZIP2; break;
            case 'J': packing = UNZ_XZ; break;
            case 'v': verbose = 1; break;
            case 'k': keep = 1; break;
            case 'm': now_times = 1; break;
            case 'O': to_stdout = 1; break;
            case 'p': case 'o': break;
            case 'f':
                if (a[1]) {
                    archive = a + 1;
                } else {
                    if (++i >= argc)
                        usage();
                    archive = argv[i];
                }
                goto next_word;         /* the rest of the word was the name */
            case 'C':
                if (a[1]) {
                    dir = a + 1;
                } else {
                    if (++i >= argc)
                        usage();
                    dir = argv[i];
                }
                goto next_word;
            default:
                fprintf(stderr, "tar: unknown letter '%c'\n", *a);
                usage();
            }
        }
    next_word:;
    }
    if (!mode)
        usage();
    if (!archive)
        archive = "-";

    if (mode == 'c') {
        if (packing == UNZ_XZ) {
            fprintf(stderr, "tar: xz archives can be read here, not made (z: gzip, j: bzip2)\n");
            return 2;
        }
        if (!nrest) {
            fprintf(stderr, "tar: nothing to put in the archive\n");
            return 2;
        }
        int afd = strcmp(archive, "-") ? open(archive, O_WRONLY | O_CREAT | O_TRUNC, 0644) : STDOUT_FILENO;
        if (afd < 0) {
            fprintf(stderr, "tar: %s: %s\n", archive, strerror(errno));
            return 2;
        }
        if (afd == STDOUT_FILENO && isatty(afd)) {
            fprintf(stderr, "tar: an archive is not written to a terminal\n");
            return 2;
        }
        aw = zw_open(afd, packing, packing == UNZ_BZIP2 ? 9 : 6);
        if (!aw)
            die(strerror(errno));
        if (dir && chdir(dir) != 0) {
            fprintf(stderr, "tar: %s: %s\n", dir, strerror(errno));
            return 2;
        }
        for (int k = 0; k < nrest; k++)
            add(rest[k], rest[k]);
        static char zero[1024];
        a_write(zero, sizeof zero);     /* the end: two empty blocks */
        if (zw_close(aw) < 0)
            die("write error");
        if (afd != STDOUT_FILENO && close(afd) != 0)
            die("write error");
        return status;
    }

    int afd = strcmp(archive, "-") ? open(archive, O_RDONLY) : STDIN_FILENO;
    if (afd < 0) {
        fprintf(stderr, "tar: %s: %s\n", archive, strerror(errno));
        return 2;
    }
    ar = unz_open(afd);             /* compressed or not: by its first bytes */
    if (!ar)
        die(strerror(errno));
    if (dir && chdir(dir) != 0) {
        fprintf(stderr, "tar: %s: %s\n", dir, strerror(errno));
        return 2;
    }
    read_archive(mode == 'x', rest, nrest);
    unz_close(ar);
    return status;
}
