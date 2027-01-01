/*
 * cpio - copy files into and out of an archive (POSIX.1-1990, 10.1.2).
 *
 *   find dir | cpio -o > a.cpio      write the files named on standard
 *                                    input into an archive on standard output
 *   cpio -i [-d] [-u] [-m] < a.cpio  read one, making its files
 *                                    (d: the directories they need,
 *                                    u: replace files that are there,
 *                                    m: keep the modification times)
 *   cpio -it < a.cpio                list the names (v: with mode, size)
 *   cpio -i pattern... < a.cpio      only names matching a pattern (fnmatch)
 *   -v                               name each file on standard error (-o, -i)
 *
 * The format is POSIX's "odc": a 76-byte header of octal numbers in ASCII
 * (magic 070707), the name with its terminating 0, then the file's bytes,
 * with no padding; the entry "TRAILER!!!" ends the archive. Files,
 * directories, symbolic links (their target is the data) and FIFOs.
 * Owners are kept only when root unpacks. A leading '/' is taken off and
 * names with ".." in them are refused, so an archive cannot write outside
 * the directory it is unpacked in.
 */

#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define MAGIC   "070707"
#define TRAILER "TRAILER!!!"
#define HEADER  76
#define NAME_MAX_LEN 4096

/* POSIX's c_mode file types (10.1.2, Table 10-4). */
#define C_ISDIR  0040000
#define C_ISFIFO 0010000
#define C_ISREG  0100000
#define C_ISLNK  0120000
#define C_ISCHR  0020000
#define C_ISBLK  0060000

static int verbose, make_dirs, unconditional, keep_mtime;
static int status;

/* ---- the header ---------------------------------------------------------- */

struct entry {
    unsigned long dev, ino, mode, uid, gid, nlink, rdev, mtime, namesize;
    unsigned long long filesize;
    char name[NAME_MAX_LEN];
};

/* Put `v` in `width` octal digits at p (zeros in front). 0 if it does not fit. */
static int put_octal(char *p, int width, unsigned long long v)
{
    for (int i = width - 1; i >= 0; i--) {
        p[i] = (char)('0' + (v & 7));
        v >>= 3;
    }
    return v == 0;
}

static int get_octal(const char *p, int width, unsigned long long *v)
{
    *v = 0;
    for (int i = 0; i < width; i++) {
        if (p[i] < '0' || p[i] > '7')
            return 0;
        *v = *v << 3 | (unsigned)(p[i] - '0');
    }
    return 1;
}

/* The 76 header bytes for e: magic, dev, ino, mode, uid, gid, nlink,
   rdev (6 digits each), mtime (11), namesize (6), filesize (11). Values
   too big for their field: dev and ino are cut (they only pair hard links),
   the others make it fail. */
static int write_header(FILE *out, const struct entry *e)
{
    char h[HEADER + 1];
    memcpy(h, MAGIC, 6);
    put_octal(h + 6, 6, e->dev & 0777777);
    put_octal(h + 12, 6, e->ino & 0777777);
    int ok = put_octal(h + 18, 6, e->mode) && put_octal(h + 24, 6, e->uid) &&
             put_octal(h + 30, 6, e->gid) && put_octal(h + 36, 6, e->nlink) &&
             put_octal(h + 42, 6, e->rdev) && put_octal(h + 48, 11, e->mtime) &&
             put_octal(h + 59, 6, e->namesize) && put_octal(h + 65, 11, e->filesize);
    if (!ok)
        return 0;
    return fwrite(h, 1, HEADER, out) == HEADER &&
           fwrite(e->name, 1, e->namesize, out) == e->namesize;
}

/* 1: an entry read, 0: the end (or nothing), -1: not an archive. */
static int read_header(FILE *in, struct entry *e)
{
    char h[HEADER];
    size_t n = fread(h, 1, HEADER, in);
    if (n == 0)
        return 0;
    if (n != HEADER || memcmp(h, MAGIC, 6) != 0)
        return -1;
    unsigned long long v[10];
    static const int off[10] = { 6, 12, 18, 24, 30, 36, 42, 48, 59, 65 };
    static const int width[10] = { 6, 6, 6, 6, 6, 6, 6, 11, 6, 11 };
    for (int i = 0; i < 10; i++)
        if (!get_octal(h + off[i], width[i], &v[i]))
            return -1;
    e->dev = v[0], e->ino = v[1], e->mode = v[2], e->uid = v[3], e->gid = v[4];
    e->nlink = v[5], e->rdev = v[6], e->mtime = v[7], e->namesize = v[8];
    e->filesize = v[9];
    if (e->namesize == 0 || e->namesize > sizeof(e->name) ||
        fread(e->name, 1, e->namesize, in) != e->namesize || e->name[e->namesize - 1] != '\0')
        return -1;
    return strcmp(e->name, TRAILER) == 0 ? 0 : 1;
}

/* ---- -o: writing --------------------------------------------------------- */

static unsigned long type_bits(mode_t m)
{
    return S_ISDIR(m) ? C_ISDIR : S_ISLNK(m) ? C_ISLNK : S_ISFIFO(m) ? C_ISFIFO
         : S_ISCHR(m) ? C_ISCHR : S_ISBLK(m) ? C_ISBLK : C_ISREG;
}

static void copy_out_one(FILE *out, const char *name)
{
    struct stat st;
    if (lstat(name, &st) != 0) {
        fprintf(stderr, "cpio: %s: %s\n", name, strerror(errno));
        status = 1;
        return;
    }
    struct entry e = { .dev = (unsigned long)st.st_dev, .ino = (unsigned long)st.st_ino,
                       .mode = type_bits(st.st_mode) | (st.st_mode & 07777),
                       .uid = st.st_uid, .gid = st.st_gid, .nlink = st.st_nlink,
                       .mtime = (unsigned long)st.st_mtime };
    e.namesize = strlen(name) + 1;
    if (e.namesize > sizeof(e.name)) {
        fprintf(stderr, "cpio: %s: name too long\n", name);
        status = 1;
        return;
    }
    memcpy(e.name, name, e.namesize);

    char target[NAME_MAX_LEN];
    FILE *data = NULL;
    if (S_ISLNK(st.st_mode)) {
        ssize_t n = readlink(name, target, sizeof target);
        if (n < 0) {
            fprintf(stderr, "cpio: %s: %s\n", name, strerror(errno));
            status = 1;
            return;
        }
        e.filesize = (unsigned long long)n;
    } else if (S_ISREG(st.st_mode)) {
        data = fopen(name, "rb");
        if (!data) {
            fprintf(stderr, "cpio: %s: %s\n", name, strerror(errno));
            status = 1;
            return;
        }
        e.filesize = (unsigned long long)st.st_size;
    }
    if (!write_header(out, &e)) {
        fprintf(stderr, "cpio: %s: does not fit the header\n", name);
        status = 1;
        if (data)
            fclose(data);
        return;
    }
    if (S_ISLNK(st.st_mode)) {
        fwrite(target, 1, e.filesize, out);
    } else if (data) {
        /* Exactly filesize bytes, whatever the file does meanwhile: the
           header said so. */
        char buf[8192];
        unsigned long long left = e.filesize;
        while (left) {
            size_t want = left < sizeof buf ? (size_t)left : sizeof buf;
            size_t got = fread(buf, 1, want, data);
            if (got < want)
                memset(buf + got, 0, want - got);
            fwrite(buf, 1, want, out);
            left -= want;
        }
        fclose(data);
    }
    if (verbose)
        fprintf(stderr, "%s\n", name);
}

static int copy_out(void)
{
    char line[NAME_MAX_LEN];
    while (fgets(line, sizeof line, stdin)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r'))
            line[--len] = '\0';
        if (len)
            copy_out_one(stdout, line);
    }
    struct entry t = { .nlink = 1, .namesize = sizeof TRAILER };
    memcpy(t.name, TRAILER, sizeof TRAILER);
    write_header(stdout, &t);
    return fflush(stdout) == 0 ? status : 1;
}

/* ---- -i: reading --------------------------------------------------------- */

/* The name to make on this system: no leading '/', no ".." part. NULL to
   refuse it. */
static const char *safe_name(const char *name)
{
    while (*name == '/')
        name++;
    for (const char *p = name; *p;) {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.')
            return NULL;
        p += len;
        while (*p == '/')
            p++;
    }
    return *name ? name : NULL;
}

/* Links the archive made, or has and were there already. A later name that
   goes through one ("x -> /etc", then "x/passwd") would be written where the
   link points. */
static char **links;
static size_t nlinks;

static void made_link(const char *name)
{
    char **l = realloc(links, (nlinks + 1) * sizeof *l), *c = strdup(name);
    if (!l || !c) {
        fprintf(stderr, "cpio: out of memory\n");
        exit(1);
    }
    links = l;
    links[nlinks++] = c;
}

/* The next part of a path, past "/" and "."; its length in *n. */
static const char *part(const char *p, size_t *n)
{
    while (*p == '/' || (p[0] == '.' && (p[1] == '/' || !p[1])))
        p++;
    *n = strcspn(p, "/");
    return p;
}

static int through_link(const char *path)
{
    for (size_t i = 0; i < nlinks; i++) {
        size_t a, b;
        const char *p = part(path, &a), *l = part(links[i], &b);
        while (a && a == b && !memcmp(p, l, a)) {
            p = part(p + a, &a);
            l = part(l + b, &b);
        }
        if (!b && a)
            return 1;
    }
    return 0;
}

/* -d: the directories leading to name. */
static void make_parents(const char *name)
{
    char path[NAME_MAX_LEN];
    snprintf(path, sizeof path, "%s", name);
    for (char *s = path + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        mkdir(path, 0777);
        *s = '/';
    }
}

/* Skip (or, with out, copy) n bytes of the archive. */
static int pass_data(FILE *in, unsigned long long n, FILE *out)
{
    char buf[8192];
    while (n) {
        size_t want = n < sizeof buf ? (size_t)n : sizeof buf;
        if (fread(buf, 1, want, in) != want)
            return 0;
        if (out && fwrite(buf, 1, want, out) != want)
            out = NULL, status = 1;
        n -= want;
    }
    return 1;
}

static int wanted(const char *name, char **patterns, int count)
{
    if (count == 0)
        return 1;
    for (int i = 0; i < count; i++)
        if (fnmatch(patterns[i], name, 0) == 0)
            return 1;
    return 0;
}

static void list_one(const struct entry *e)
{
    if (!verbose) {
        printf("%s\n", e->name);
        return;
    }
    unsigned long t = e->mode & 0170000;
    char m[11] = "----------";
    m[0] = t == C_ISDIR ? 'd' : t == C_ISLNK ? 'l' : t == C_ISFIFO ? 'p' : t == C_ISCHR ? 'c'
         : t == C_ISBLK ? 'b' : '-';
    static const char rwx[] = "rwxrwxrwx";
    for (int i = 0; i < 9; i++)
        if (e->mode & (0400u >> i))
            m[i + 1] = rwx[i];
    if (e->mode & 04000) m[3] = (e->mode & 0100) ? 's' : 'S';
    if (e->mode & 02000) m[6] = (e->mode & 010) ? 's' : 'S';
    if (e->mode & 01000) m[9] = (e->mode & 01) ? 't' : 'T';
    time_t when = (time_t)e->mtime;
    char date[32];
    strftime(date, sizeof date, "%Y-%m-%d %H:%M", localtime(&when));
    printf("%s %5lu %5lu %10llu %s %s\n", m, e->uid, e->gid, e->filesize, date, e->name);
}

/* Make e's file; its data follows in `in`. 0 if the archive broke. */
static int extract_one(FILE *in, const struct entry *e, const char *name)
{
    unsigned long t = e->mode & 0170000;
    mode_t perm = (mode_t)(e->mode & 07777);
    struct stat st;
    int there = lstat(name, &st) == 0;
    if (make_dirs)
        make_parents(name);

    if (t == C_ISDIR) {
        if (!(there && S_ISDIR(st.st_mode)) && mkdir(name, perm) != 0) {
            fprintf(stderr, "cpio: %s: %s\n", name, strerror(errno));
            status = 1;
        }
        return pass_data(in, e->filesize, NULL);
    }
    if (there && !unconditional) {
        fprintf(stderr, "cpio: %s: not replaced (it is there; -u replaces it)\n", name);
        if (t == C_ISLNK && S_ISLNK(st.st_mode))
            made_link(name);
        return pass_data(in, e->filesize, NULL);
    }
    if (there)
        unlink(name);
    int made = 0;
    if (t == C_ISLNK) {
        char target[NAME_MAX_LEN];
        if (e->filesize >= sizeof target || fread(target, 1, (size_t)e->filesize, in) != e->filesize)
            return 0;
        target[e->filesize] = '\0';
        made = symlink(target, name) == 0;
        if (made)
            made_link(name);
    } else if (t == C_ISFIFO) {
        made = mkfifo(name, perm) == 0;
        if (!pass_data(in, e->filesize, NULL))
            return 0;
    } else if (t == C_ISREG) {
        FILE *out = fopen(name, "wb");
        made = out != NULL;
        if (!pass_data(in, e->filesize, out)) {
            if (out)
                fclose(out);
            return 0;
        }
        if (out && fclose(out) != 0)
            made = 0;
    } else {
        fprintf(stderr, "cpio: %s: devices are not made here\n", name);
        return pass_data(in, e->filesize, NULL);
    }
    if (!made) {
        fprintf(stderr, "cpio: %s: %s\n", name, strerror(errno));
        status = 1;
        return 1;
    }
    if (t != C_ISLNK) {
        if (geteuid() == 0)
            chown(name, (uid_t)e->uid, (gid_t)e->gid);
        chmod(name, perm);              /* after chown, which clears set-ID */
        if (keep_mtime) {
            struct timeval tv[2] = { { (time_t)e->mtime, 0 }, { (time_t)e->mtime, 0 } };
            utimes(name, tv);
        }
    }
    if (verbose)
        fprintf(stderr, "%s\n", name);
    return 1;
}

static int copy_in(int list, char **patterns, int count)
{
    static struct entry e;
    int r;
    while ((r = read_header(stdin, &e)) == 1) {
        int ok = 1;
        if (!wanted(e.name, patterns, count)) {
            ok = pass_data(stdin, e.filesize, NULL);
        } else if (list) {
            list_one(&e);
            ok = pass_data(stdin, e.filesize, NULL);
        } else {
            const char *name = safe_name(e.name);
            if (!name) {
                fprintf(stderr, "cpio: %s: refused (outside this directory)\n", e.name);
                status = 1;
                ok = pass_data(stdin, e.filesize, NULL);
            } else if (through_link(name)) {
                fprintf(stderr, "cpio: %s: refused (it goes through a link in the archive)\n", e.name);
                status = 1;
                ok = pass_data(stdin, e.filesize, NULL);
            } else {
                ok = extract_one(stdin, &e, name);
            }
        }
        if (!ok) {
            fprintf(stderr, "cpio: the archive ends early\n");
            return 1;
        }
    }
    if (r < 0) {
        fprintf(stderr, "cpio: not a cpio archive (odc, 070707)\n");
        return 1;
    }
    return status;
}

static int usage(void)
{
    fprintf(stderr, "usage: cpio -o [-v] < names > archive\n"
                    "       cpio -i [-dmuv] [pattern...] < archive\n"
                    "       cpio -it [-v] [pattern...] < archive\n");
    return 2;
}

int main(int argc, char **argv)
{
    int out = 0, in = 0, list = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        for (const char *f = argv[i] + 1; *f; f++) {
            switch (*f) {
            case 'o': out = 1; break;
            case 'i': in = 1; break;
            case 't': list = 1; break;
            case 'v': verbose = 1; break;
            case 'd': make_dirs = 1; break;
            case 'u': unconditional = 1; break;
            case 'm': keep_mtime = 1; break;
            default: return usage();
            }
        }
    }
    if (list)
        in = 1;
    if (out == in || (out && i < argc))
        return usage();
    return out ? copy_out() : copy_in(list, argv + i, argc - i);
}
