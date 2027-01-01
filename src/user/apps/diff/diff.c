/*
 * diff - how two files (or directories) differ, line by line.
 *
 *   diff [-u | -U N] [-q] [-r] [-N] [-i] [-b] [-w] a b
 *
 *   (none)   the classic form: 3c3, < old, ---, > new
 *   -u -U N  unified, with 3 (N) lines of context: what patch and git read
 *   -q       only whether they differ
 *   -r       directories: the files in both are compared, in their
 *            subdirectories too; "Only in" for the others
 *   -N       with -r: a file missing on one side is taken as empty
 *   -i  case does not matter   -b  changes in the amount of blanks do not
 *   -w  blanks do not matter at all
 *
 * a or b may be "-" (standard input); a file and a directory: the file of
 * that name in the directory. Exit status: 0 the same, 1 different, 2 trouble.
 *
 * The comparison is Myers's O(ND) algorithm in its linear-space form (the
 * "middle snake", divide and conquer), after the lines are hashed: the
 * shortest edit script, in memory proportional to the files.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "tool.h"

static int opt_u = -1, opt_q, opt_r, opt_N, opt_i, opt_b, opt_w;
static const char *opt_text;  /* the options as given, for "diff -r" headers */

struct line {
    const char *s;          /* in the file's text */
    size_t len;             /* without the '\n' */
    int nl;                 /* it ends with one */
    uint64_t key;           /* hash of the line as compared */
};

struct file {
    const char *name;
    char *text;
    size_t size;
    struct line *v;
    long n;
    struct stat st;
    int binary;
    int missing;            /* -N: not there, taken as empty */
};

/* ---- reading ---------------------------------------------------------- */

static uint64_t hash(const char *s, size_t n)
{
    uint64_t h = 1469598103934665603ULL;
    int in_blank = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((opt_w || opt_b) && (c == ' ' || c == '\t')) {
            if (opt_b && !in_blank) {
                h = (h ^ ' ') * 1099511628211ULL;
            }
            in_blank = 1;
            continue;
        }
        in_blank = 0;
        if (opt_i)
            c = (unsigned char)tolower(c);
        h = (h ^ c) * 1099511628211ULL;
    }
    return h;
}

/* -b: blanks at the end of a line do not count either. */
static size_t compared_len(const char *s, size_t n)
{
    if (opt_b || opt_w)
        while (n && (s[n - 1] == ' ' || s[n - 1] == '\t'))
            n--;
    return n;
}

static int load(struct file *f, const char *name)
{
    memset(f, 0, sizeof *f);
    f->name = name;
    FILE *in = tool_open(name);
    if (!in)
        return -1;
    if (in != stdin)
        fstat(fileno(in), &f->st);
    size_t cap = 0;
    char buf[8192];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, in)) > 0) {
        if (f->size + got + 1 > cap) {
            cap = (f->size + got + 1) * 2;
            f->text = tool_grow(f->text, cap);
        }
        memcpy(f->text + f->size, buf, got);
        f->size += got;
    }
    tool_close(in);
    if (!f->text)
        f->text = tool_alloc(1);
    f->text[f->size] = '\0';
    f->binary = memchr(f->text, '\0', f->size < 8192 ? f->size : 8192) != NULL;
    long cap_lines = 0;
    for (size_t i = 0; i < f->size;) {
        char *nl = memchr(f->text + i, '\n', f->size - i);
        size_t end = nl ? (size_t)(nl - f->text) : f->size;
        if (f->n == cap_lines) {
            cap_lines = cap_lines ? cap_lines * 2 : 256;
            f->v = tool_grow(f->v, (size_t)cap_lines * sizeof *f->v);
        }
        struct line *l = &f->v[f->n++];
        l->s = f->text + i;
        l->len = end - i;
        l->nl = nl != NULL;
        l->key = hash(l->s, compared_len(l->s, l->len)) ^ (uint64_t)l->nl * 0x9E3779B97F4A7C15ULL;
        i = end + 1;
    }
    return 0;
}

static void unload(struct file *f)
{
    free(f->text);
    free(f->v);
}

/* ---- Myers --------------------------------------------------------------- */

static struct line *A, *B;
static char *keepA, *keepB;     /* 1: the line is common to both */
static long *vf, *vb;           /* indexed by diagonal + offset */
static long voff;

static int same(long i, long j)
{
    return A[i].key == B[j].key;
}

/* The middle snake of A[a0..a1) against B[b0..b1): its start (x, y) and
   end (u, v), in the files' line numbers. */
static void middle_snake(long a0, long a1, long b0, long b1, long *x, long *y, long *u, long *v)
{
    long N = a1 - a0, M = b1 - b0, delta = N - M, max = (N + M + 1) / 2;
    int odd = delta & 1;
    vf[voff + 1] = 0;
    vb[voff + 1] = 0;
    for (long d = 0; d <= max; d++) {
        for (long k = -d; k <= d; k += 2) {
            long px = (k == -d || (k != d && vf[voff + k - 1] < vf[voff + k + 1])) ? vf[voff + k + 1]
                                                                                    : vf[voff + k - 1] + 1;
            long py = px - k, sx = px;
            while (px < N && py < M && same(a0 + px, b0 + py))
                px++, py++;
            vf[voff + k] = px;
            long kb = delta - k;
            if (odd && kb >= -(d - 1) && kb <= d - 1 && vf[voff + k] + vb[voff + kb] >= N) {
                *x = a0 + sx;
                *y = b0 + sx - k;
                *u = a0 + px;
                *v = b0 + py;
                return;
            }
        }
        for (long k = -d; k <= d; k += 2) {
            long px = (k == -d || (k != d && vb[voff + k - 1] < vb[voff + k + 1])) ? vb[voff + k + 1]
                                                                                    : vb[voff + k - 1] + 1;
            long py = px - k, sx = px;
            while (px < N && py < M && same(a1 - 1 - px, b1 - 1 - py))
                px++, py++;
            vb[voff + k] = px;
            long kf = delta - k;
            if (!odd && kf >= -d && kf <= d && vf[voff + kf] + vb[voff + k] >= N) {
                *x = a0 + N - px;
                *y = b0 + M - py;
                *u = a0 + N - sx;
                *v = b0 + M - (sx - k);
                return;
            }
        }
    }
    /* not reached: the snakes always meet */
    *x = *u = a0;
    *y = *v = b0;
}

static void compare(long a0, long a1, long b0, long b1)
{
    while (a0 < a1 && b0 < b1 && same(a0, b0)) {
        keepA[a0++] = 1;
        keepB[b0++] = 1;
    }
    while (a1 > a0 && b1 > b0 && same(a1 - 1, b1 - 1)) {
        keepA[--a1] = 1;
        keepB[--b1] = 1;
    }
    if (a0 == a1 || b0 == b1)
        return;                 /* only deletions, or only insertions */
    long x, y, u, v;
    middle_snake(a0, a1, b0, b1, &x, &y, &u, &v);
    if ((x == a0 && y == b0 && u == a1 && v == b1) || (u - x == 0 && x == a0 && y == b0 && u == a0))
        return;                 /* no progress (cannot happen): all of it differs */
    for (long i = x, j = y; i < u; i++, j++) {
        keepA[i] = 1;
        keepB[j] = 1;
    }
    compare(a0, x, b0, y);
    compare(u, a1, v, b1);
}

/* ---- output ---------------------------------------------------------------- */

static void put_line(const char *mark, const struct line *l)
{
    fputs(mark, stdout);
    fwrite(l->s, 1, l->len, stdout);
    putchar('\n');
    if (!l->nl)
        puts("\\ No newline at end of file");
}

static void range(long from, long to)     /* lines from..to, 1-based */
{
    if (to <= from)
        printf("%ld", from);
    else
        printf("%ld,%ld", from, to);
}

static void when(const struct file *f, char *buf, size_t n)
{
    buf[0] = '\0';
    if (f->missing) {           /* GNU's way to say so: patch removes (or makes) the file */
        snprintf(buf, n, "\t1970-01-01 00:00:00.000000000 +0000");
        return;
    }
    if (!f->st.st_mtime)        /* not known */
        return;
    time_t t = f->st.st_mtime;
    struct tm *tm = localtime(&t);
    char a[40], z[8];
    if (tm && strftime(a, sizeof a, "%Y-%m-%d %H:%M:%S", tm) && strftime(z, sizeof z, "%z", tm))
        snprintf(buf, n, "\t%s.000000000 %s", a, z);
}

/* The edit script as runs: for each change, [i0,i1) of A replaced by [j0,j1) of B. */
struct change {
    long i0, i1, j0, j1;
};

static struct change *changes(long na, long nb, long *count)
{
    struct change *c = NULL;
    long n = 0, i = 0, j = 0;
    while (i < na || j < nb) {
        if (i < na && j < nb && keepA[i] && keepB[j]) {
            i++, j++;
            continue;
        }
        struct change ch = { i, i, j, j };
        while (i < na && !keepA[i])
            i++;
        while (j < nb && !keepB[j])
            j++;
        ch.i1 = i;
        ch.j1 = j;
        c = tool_grow(c, (size_t)(n + 1) * sizeof *c);
        c[n++] = ch;
    }
    *count = n;
    return c;
}

static void normal(struct file *a, struct file *b, struct change *c, long n)
{
    for (long k = 0; k < n; k++) {
        struct change *ch = &c[k];
        if (ch->j0 == ch->j1) {
            range(ch->i0 + 1, ch->i1);
            printf("d%ld\n", ch->j0);
        } else if (ch->i0 == ch->i1) {
            printf("%lda", ch->i0);
            range(ch->j0 + 1, ch->j1);
            putchar('\n');
        } else {
            range(ch->i0 + 1, ch->i1);
            putchar('c');
            range(ch->j0 + 1, ch->j1);
            putchar('\n');
        }
        for (long i = ch->i0; i < ch->i1; i++)
            put_line("< ", &a->v[i]);
        if (ch->i0 != ch->i1 && ch->j0 != ch->j1)
            puts("---");
        for (long j = ch->j0; j < ch->j1; j++)
            put_line("> ", &b->v[j]);
    }
}

static void unified(struct file *a, struct file *b, struct change *c, long n, const char *la, const char *lb)
{
    char ta[64], tb[64];
    when(a, ta, sizeof ta);
    when(b, tb, sizeof tb);
    printf("--- %s%s\n+++ %s%s\n", la, ta, lb, tb);
    long ctx = opt_u;
    for (long k = 0; k < n;) {
        /* changes whose context touches go in one hunk */
        long e = k;
        while (e + 1 < n && c[e + 1].i0 - c[e].i1 <= 2 * ctx)
            e++;
        long i0 = c[k].i0 - ctx < 0 ? 0 : c[k].i0 - ctx;
        long j0 = c[k].j0 - (c[k].i0 - i0);
        long i1 = c[e].i1 + ctx > a->n ? a->n : c[e].i1 + ctx;
        long j1 = c[e].j1 + (i1 - c[e].i1);
        long sa = i1 - i0, sb = j1 - j0;
        printf("@@ -%ld", sa ? i0 + 1 : i0);
        if (sa != 1)
            printf(",%ld", sa);
        printf(" +%ld", sb ? j0 + 1 : j0);
        if (sb != 1)
            printf(",%ld", sb);
        printf(" @@\n");
        long i = i0;
        for (long m = k; m <= e; m++) {
            for (; i < c[m].i0; i++)
                put_line(" ", &a->v[i]);
            for (long x = c[m].i0; x < c[m].i1; x++)
                put_line("-", &a->v[x]);
            for (long y = c[m].j0; y < c[m].j1; y++)
                put_line("+", &b->v[y]);
            i = c[m].i1;
        }
        for (; i < i1; i++)
            put_line(" ", &a->v[i]);
        k = e + 1;
    }
}

/* Two files; 0 same, 1 differ, 2 trouble. */
static int diff_files(const char *na, const char *nb, int header)
{
    struct file a, b;
    int missing_a = 0, missing_b = 0;
    struct stat st;
    if (opt_N && strcmp(na, "-") && stat(na, &st) != 0)
        missing_a = 1;
    if (opt_N && strcmp(nb, "-") && stat(nb, &st) != 0)
        missing_b = 1;
    if (missing_a) {
        memset(&a, 0, sizeof a);
        a.missing = 1;
        a.name = na;
        a.text = tool_alloc(1);
    } else if (load(&a, na) < 0) {
        return 2;
    }
    if (missing_b) {
        memset(&b, 0, sizeof b);
        b.missing = 1;
        b.name = nb;
        b.text = tool_alloc(1);
    } else if (load(&b, nb) < 0) {
        unload(&a);
        return 2;
    }
    int differ = a.size != b.size || memcmp(a.text, b.text, a.size) != 0;
    if (differ && (opt_i || opt_b || opt_w)) {
        /* equal as compared? */
        differ = a.n != b.n;
        for (long i = 0; !differ && i < a.n; i++)
            differ = a.v[i].key != b.v[i].key;
    }
    if (!differ) {
        unload(&a);
        unload(&b);
        return 0;
    }
    if (opt_q || a.binary || b.binary) {
        printf(opt_q ? "Files %s and %s differ\n" : "Binary files %s and %s differ\n", na, nb);
        unload(&a);
        unload(&b);
        return 1;
    }
    A = a.v;
    B = b.v;
    keepA = tool_alloc((size_t)a.n + 1);
    keepB = tool_alloc((size_t)b.n + 1);
    memset(keepA, 0, (size_t)a.n + 1);
    memset(keepB, 0, (size_t)b.n + 1);
    voff = a.n + b.n + 2;
    vf = tool_alloc(sizeof *vf * (size_t)(2 * voff + 2));
    vb = tool_alloc(sizeof *vb * (size_t)(2 * voff + 2));
    compare(0, a.n, 0, b.n);
    long n;
    struct change *c = changes(a.n, b.n, &n);
    if (n) {
        if (header)
            printf("diff%s%s %s %s\n", *opt_text ? " " : "", opt_text, na, nb);
        if (opt_u >= 0)
            unified(&a, &b, c, n, na, nb);
        else
            normal(&a, &b, c, n);
    }
    free(c);
    free(keepA);
    free(keepB);
    free(vf);
    free(vb);
    unload(&a);
    unload(&b);
    return n ? 1 : 0;
}

static int by_name(const void *x, const void *y)
{
    return strcmp(*(char *const *)x, *(char *const *)y);
}

static char **names(const char *dir, size_t *n)
{
    *n = 0;
    DIR *d = opendir(dir);
    if (!d) {
        if (!opt_N || errno != ENOENT) {        /* -N: against nothing */
            fprintf(stderr, "diff: %s: %s\n", dir, strerror(errno));
            tool_failed = 1;
        }
        return NULL;
    }
    char **v = NULL;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
            continue;
        v = tool_grow(v, (*n + 1) * sizeof *v);
        v[(*n)++] = strdup(de->d_name);
    }
    closedir(d);
    if (*n)
        qsort(v, *n, sizeof *v, by_name);
    return v;
}

static char *join(const char *a, const char *b)
{
    size_t n = strlen(a) + strlen(b) + 2;
    char *p = tool_alloc(n);
    snprintf(p, n, "%s%s%s", a, a[strlen(a) - 1] == '/' ? "" : "/", b);
    return p;
}

static int diff_dirs(const char *da, const char *db)
{
    size_t na, nb;
    char **va = names(da, &na), **vb2 = names(db, &nb);
    int rc = 0;
    size_t i = 0, j = 0;
    while (i < na || j < nb) {
        int c = i >= na ? 1 : j >= nb ? -1 : strcmp(va[i], vb2[j]);
        const char *name = c <= 0 ? va[i] : vb2[j];
        char *pa = join(da, name), *pb = join(db, name);
        if (c != 0 && !opt_N) {
            printf("Only in %s: %s\n", c < 0 ? da : db, name);
            rc |= 1;
        } else {
            struct stat sa, sb;
            int ha = stat(pa, &sa) == 0, hb = stat(pb, &sb) == 0;
            int dir_a = ha && S_ISDIR(sa.st_mode), dir_b = hb && S_ISDIR(sb.st_mode);
            if (dir_a && dir_b) {
                if (opt_r)
                    rc |= diff_dirs(pa, pb);
                else
                    printf("Common subdirectories: %s and %s\n", pa, pb);
            } else if ((dir_a && hb) || (dir_b && ha)) {
                printf("File %s is a %s while file %s is a %s\n", pa, dir_a ? "directory" : "regular file",
                       pb, dir_b ? "directory" : "regular file");
                rc |= 1;
            } else if ((dir_a && !hb) || (dir_b && !ha)) {
                if (opt_N && opt_r) {
                    rc |= diff_dirs(pa, pb);    /* against an empty directory */
                } else {
                    printf("Only in %s: %s\n", dir_a ? da : db, name);
                    rc |= 1;
                }
            } else {
                rc |= diff_files(pa, pb, 1);
            }
        }
        free(pa);
        free(pb);
        if (c <= 0)
            free(va[i++]);
        if (c >= 0)
            free(vb2[j++]);
    }
    free(va);
    free(vb2);
    return rc;
}

int main(int argc, char **argv)
{
    tool_name = "diff";
    int c;
    static char text[256];
    size_t tl = 0;
    while ((c = getopt(argc, argv, "uU:qrNibwa")) != -1) {
        switch (c) {
        case 'u': opt_u = 3; break;
        case 'U': opt_u = (int)tool_count(optarg, "context length"); break;
        case 'q': opt_q = 1; break;
        case 'r': opt_r = 1; break;
        case 'N': opt_N = 1; break;
        case 'i': opt_i = 1; break;
        case 'b': opt_b = 1; break;
        case 'w': opt_w = 1; break;
        case 'a': break;
        default:
            fprintf(stderr, "usage: diff [-u | -U N] [-q] [-r] [-N] [-i] [-b] [-w] a b\n");
            return 2;
        }
    }
    for (int i = 1; i < optind && tl < sizeof text - 32; i++)
        tl += (size_t)snprintf(text + tl, sizeof text - tl, "%s%s", tl ? " " : "", argv[i]);
    opt_text = text;
    if (argc - optind != 2) {
        fprintf(stderr, "usage: diff [-u | -U N] [-q] [-r] [-N] [-i] [-b] [-w] a b\n");
        return 2;
    }
    const char *a = argv[optind], *b = argv[optind + 1];
    struct stat sa, sb;
    int dir_a = strcmp(a, "-") && stat(a, &sa) == 0 && S_ISDIR(sa.st_mode);
    int dir_b = strcmp(b, "-") && stat(b, &sb) == 0 && S_ISDIR(sb.st_mode);
    int rc;
    if (dir_a && dir_b) {
        rc = diff_dirs(a, b);
    } else if (dir_a || dir_b) {
        /* a file against a directory: the file of that name in it */
        const char *file = dir_a ? b : a, *base = strrchr(file, '/');
        base = base ? base + 1 : file;
        char *p = join(dir_a ? a : b, base);
        rc = dir_a ? diff_files(p, b, 0) : diff_files(a, p, 0);
        free(p);
    } else {
        rc = diff_files(a, b, 0);
    }
    return tool_end(rc & 2 ? 2 : rc, 2);
}
