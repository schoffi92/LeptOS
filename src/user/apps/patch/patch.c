/*
 * patch - apply what "diff -u" or git wrote to files.
 *
 *   patch [options] [file [patchfile]]
 *   patch -p1 < fix.patch      the usual: names without their first part
 *
 *   -pN  take N leading parts off the names (none given: all but the last)
 *   -i F the patch (else standard input)     -d DIR  go there first
 *   -R   undo the patch                      -N  skip what is applied already
 *   -F N at most N context lines may differ (2)      -l  blanks may differ
 *   -b   keep each file as it was, as file.orig (-z SUF: another suffix)
 *   -o F the result into F                   -r F    rejected hunks into F
 *   -E   remove files that become empty      -s  say only what goes wrong
 *   -f, -t  -f: do not look whether it is applied already; -t undoes a reversed patch
 *   --dry-run  only say what would happen
 *
 * Unified diffs, with git's extra lines: new, deleted and renamed files and
 * the x bit. Each hunk is looked for where the patch says, then further and
 * further from there, then with less of its context (fuzz), by GNU patch's
 * rules, so a hunk lands where GNU's would. One that fits nowhere goes to
 * file.rej. A name that is absolute or has ".." in it is refused, unless it
 * is the file on the command line.
 *
 * Exit status: 0 all applied, 1 some hunks were not, 2 trouble.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tool.h"

static int strip = -1, reverse, forward, batch, silent, dry, backup, remove_empty, blanks;
static int max_fuzz = 2, no_mismatch_backup;
static const char *suffix = ".orig", *out_file, *rej_file;
static int status;

static void die(const char *what)
{
    fprintf(stderr, "patch: **** %s\n", what);
    exit(2);
}

static void note(int st)
{
    if (st > status)
        status = st;
}

/* ---- lines --------------------------------------------------------------- */

struct line {
    const char *s;
    size_t len;                 /* without the '\n' */
    int nl;
};

struct text {
    char *data;
    size_t size;
    struct line *v;
    long n;
};

static void split(struct text *t)
{
    size_t cap = 0;
    t->v = NULL;
    t->n = 0;
    for (size_t at = 0; at < t->size;) {
        char *e = memchr(t->data + at, '\n', t->size - at);
        size_t len = e ? (size_t)(e - (t->data + at)) : t->size - at;
        if ((size_t)t->n == cap) {
            cap = cap ? cap * 2 : 256;
            t->v = tool_grow(t->v, cap * sizeof *t->v);
        }
        t->v[t->n++] = (struct line){ t->data + at, len, e != NULL };
        at += len + (e != NULL);
    }
}

static int slurp(int fd, struct text *t)
{
    size_t cap = 65536;
    t->data = tool_alloc(cap);
    t->size = 0;
    for (;;) {
        if (t->size == cap)
            t->data = tool_grow(t->data, cap *= 2);
        ssize_t r = read(fd, t->data + t->size, cap - t->size);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return -1;
        if (r == 0)
            break;
        t->size += (size_t)r;
    }
    split(t);
    return 0;
}

static void drop(struct text *t)
{
    free(t->data);
    free(t->v);
    memset(t, 0, sizeof *t);
}

/* ---- the patch ------------------------------------------------------------- */

struct hline {
    char op;                    /* ' ', '-', '+' */
    struct line l;
};

struct hunk {
    long old_at, old_n, new_at, new_n;
    struct hline *v;
    long n;
    const char *tail;           /* after the second @@ */
    size_t tail_len;
};

struct change {                 /* what the patch does to one file */
    char *old_name, *new_name, *index_name;     /* as written; NULL: not given */
    int old_null, new_null;     /* /dev/null */
    int old_epoch, new_epoch;   /* dated 1970: the file was not there */
    int git, creates, isnew, deletes, renames, copies, binary;
    int old_mode, new_mode;     /* -1: not given */
    struct hunk *v;
    long n;
};

static struct text ptext;
static long pat;                /* the patch line being read */

static int starts(const struct line *l, const char *s)
{
    size_t n = strlen(s);
    return l->len >= n && !memcmp(l->s, s, n);
}

/* A name in a header: "quoted" with C's escapes (git), or up to a tab, or
   without a tab, up to a blank (a date may follow). */
static char *header_name(const struct line *l, size_t at, int whole)
{
    const char *s = l->s + at, *e = l->s + l->len;
    while (s < e && (*s == ' ' || *s == '\t'))
        s++;
    char *out = tool_alloc((size_t)(e - s) + 1), *o = out;
    if (s < e && *s == '"') {
        for (s++; s < e && *s != '"'; s++) {
            if (*s != '\\' || s + 1 == e) {
                *o++ = *s;
                continue;
            }
            s++;
            if (*s >= '0' && *s <= '7') {
                int v = 0;
                for (int i = 0; i < 3 && s < e && *s >= '0' && *s <= '7'; i++)
                    v = v * 8 + *s++ - '0';
                s--;
                *o++ = (char)v;
            } else {
                static const char from[] = "abfnrtv", to[] = "\a\b\f\n\r\t\v";
                const char *f = strchr(from, *s);
                *o++ = f ? to[f - from] : *s;
            }
        }
    } else {
        const char *tab = memchr(s, '\t', (size_t)(e - s));
        for (; s < e && s != tab && (tab || whole || *s != ' '); s++)
            *o++ = *s;
        while (o > out && (o[-1] == '\r' || o[-1] == ' '))
            o--;
    }
    *o = '\0';
    return out;
}

static int is_epoch(const struct line *l)
{
    const char *tab = memchr(l->s, '\t', l->len);
    if (!tab)
        return 0;
    size_t n = l->len - (size_t)(tab + 1 - l->s);
    return n >= 10 && (!memcmp(tab + 1, "1970-01-01", 10) || !memcmp(tab + 1, "1969-12-31", 10));
}

static int parse_range(const char **s, const char *e, long *at, long *n)
{
    char num[2][24];
    for (int k = 0; k < 2; k++) {
        size_t i = 0;
        while (*s < e && **s >= '0' && **s <= '9' && i < 18)
            num[k][i++] = *(*s)++;
        num[k][i] = '\0';
        if (!i)
            return 0;
        if (k == 0 && (*s == e || **s != ',')) {
            strcpy(num[1], "1");
            break;
        }
        if (k == 0)
            (*s)++;
    }
    *at = atol(num[0]);
    *n = atol(num[1]);
    return 1;
}

static int parse_at(const struct line *l, struct hunk *h)
{
    const char *s = l->s + 4, *e = l->s + l->len;
    if (!starts(l, "@@ -") || !parse_range(&s, e, &h->old_at, &h->old_n) || e - s < 2 || memcmp(s, " +", 2))
        return 0;
    s += 2;
    if (!parse_range(&s, e, &h->new_at, &h->new_n) || e - s < 3 || memcmp(s, " @@", 3))
        return 0;
    h->tail = s + 3;
    h->tail_len = (size_t)(e - h->tail);
    return 1;
}

static void malformed(void)
{
    char what[80];
    snprintf(what, sizeof what, "malformed patch at line %ld", pat + 1);
    die(what);
}

static void read_hunk(struct change *c)
{
    struct hunk h = { 0 };
    if (!parse_at(&ptext.v[pat], &h))
        malformed();
    pat++;
    long o = 0, n = 0;
    size_t cap = 0;
    while (o < h.old_n || n < h.new_n) {
        if (pat >= ptext.n)
            die("unexpected end of the patch in the middle of a hunk");
        struct line l = ptext.v[pat];
        char op = l.len ? l.s[0] : ' ';         /* a mailer took the blank off */
        if (l.len) {
            l.s++;
            l.len--;
        }
        if (op == '\t') {                       /* ... or only the first one */
            l.s--;
            l.len++;
            op = ' ';
        }
        if (op == '\\') {                       /* "\ No newline at end of file" */
            if (!h.n)
                malformed();
            h.v[h.n - 1].l.nl = 0;
            pat++;
            continue;
        }
        if ((op != ' ' && op != '-' && op != '+') || (op != '+' && o == h.old_n) || (op != '-' && n == h.new_n))
            malformed();
        o += op != '+';
        n += op != '-';
        l.nl = 1;
        if ((size_t)h.n == cap) {
            cap = cap ? cap * 2 : 16;
            h.v = tool_grow(h.v, cap * sizeof *h.v);
        }
        h.v[h.n++] = (struct hline){ op, l };
        pat++;
    }
    if (pat < ptext.n && ptext.v[pat].len && ptext.v[pat].s[0] == '\\' && h.n) {
        h.v[h.n - 1].l.nl = 0;
        pat++;
    }
    if (reverse) {
        long t = h.old_at; h.old_at = h.new_at; h.new_at = t;
        t = h.old_n; h.old_n = h.new_n; h.new_n = t;
        for (long i = 0; i < h.n; i++)
            h.v[i].op = h.v[i].op == '-' ? '+' : h.v[i].op == '+' ? '-' : ' ';
        /* and '-' lines before '+' ones again, in each run of changes */
        struct hline *tmp = tool_alloc((size_t)h.n * sizeof *tmp);
        for (long i = 0; i < h.n;) {
            if (h.v[i].op == ' ') {
                i++;
                continue;
            }
            long e = i, k = 0;
            while (e < h.n && h.v[e].op != ' ')
                e++;
            for (long j = i; j < e; j++)
                if (h.v[j].op == '-')
                    tmp[k++] = h.v[j];
            for (long j = i; j < e; j++)
                if (h.v[j].op == '+')
                    tmp[k++] = h.v[j];
            memcpy(h.v + i, tmp, (size_t)k * sizeof *tmp);
            i = e;
        }
        free(tmp);
    }
    c->v = tool_grow(c->v, (size_t)(c->n + 1) * sizeof *c->v);
    c->v[c->n++] = h;
}

static int octal_at(const struct line *l, size_t at)
{
    int v = 0;
    for (; at < l->len && l->s[at] >= '0' && l->s[at] <= '7'; at++)
        v = v * 8 + l->s[at] - '0';
    return v;
}

static void swap_names(struct change *c)
{
#define SWAP(a, b) do { __typeof__(a) t_ = a; a = b; b = t_; } while (0)
    SWAP(c->old_name, c->new_name);
    SWAP(c->old_null, c->new_null);
    SWAP(c->old_epoch, c->new_epoch);
    SWAP(c->creates, c->deletes);
    SWAP(c->old_mode, c->new_mode);
}

/* The next file's change; 0 when the patch is over. */
static int next_change(struct change *c)
{
    memset(c, 0, sizeof *c);
    c->old_mode = c->new_mode = -1;
    for (; pat < ptext.n; pat++) {
        struct line *l = &ptext.v[pat];
        if (starts(l, "diff --git ")) {
            if (c->git)
                break;                          /* the one before had no hunks */
            c->git = 1;
            free(c->index_name);
            c->index_name = NULL;
            /* "a/NAME b/NAME": the same name twice, for changes without --- */
            size_t rest = l->len - 11;
            const char *s = l->s + 11;
            if (*s != '"' && rest % 2 == 1 && s[rest / 2] == ' ') {
                struct line a = { s, rest / 2, 1 }, b = { s + rest / 2 + 1, rest / 2, 1 };
                c->old_name = header_name(&a, 0, 1);
                c->new_name = header_name(&b, 0, 1);
            }
        } else if (c->git && starts(l, "old mode ")) {
            c->old_mode = octal_at(l, 9);
        } else if (c->git && starts(l, "new mode ")) {
            c->new_mode = octal_at(l, 9);
        } else if (c->git && starts(l, "new file mode ")) {
            c->creates = 1;
            c->new_mode = octal_at(l, 14);
        } else if (c->git && starts(l, "deleted file mode ")) {
            c->deletes = 1;
            c->old_mode = octal_at(l, 18);
        } else if (c->git && (starts(l, "rename from ") || starts(l, "copy from "))) {
            /* these names have no a/: give them one, for -p to take off */
            size_t k = l->s[0] == 'r' ? 12 : 10;
            char *n = header_name(l, k, 1);
            free(c->old_name);
            c->old_name = tool_alloc(strlen(n) + 3);
            sprintf(c->old_name, "a/%s", n);
            free(n);
            if (k == 12) c->renames = 1; else c->copies = 1;
        } else if (c->git && (starts(l, "rename to ") || starts(l, "copy to "))) {
            char *n = header_name(l, l->s[0] == 'r' ? 10 : 8, 1);
            free(c->new_name);
            c->new_name = tool_alloc(strlen(n) + 3);
            sprintf(c->new_name, "b/%s", n);
            free(n);
        } else if (c->git && (starts(l, "GIT binary patch") || starts(l, "Binary files "))) {
            c->binary = 1;
        } else if (starts(l, "Index: ") && !c->git) {
            free(c->index_name);
            c->index_name = header_name(l, 7, 0);
        } else if (starts(l, "*** ") && pat + 2 < ptext.n && starts(&ptext.v[pat + 1], "--- ") &&
                   starts(&ptext.v[pat + 2], "***************")) {
            die("this is a context diff: only unified ones (diff -u) are read here");
        } else if (starts(l, "--- ") && pat + 2 < ptext.n && starts(&ptext.v[pat + 1], "+++ ") &&
                   starts(&ptext.v[pat + 2], "@@ -")) {
            free(c->old_name);
            free(c->new_name);
            c->old_name = header_name(l, 4, 0);
            c->new_name = header_name(l + 1, 4, 0);
            c->old_epoch = is_epoch(l);
            c->new_epoch = is_epoch(l + 1);
            pat += 2;
            while (pat < ptext.n && starts(&ptext.v[pat], "@@ -"))
                read_hunk(c);
            goto found;
        }
    }
    if (!c->git)
        return 0;
found:
    c->old_null = c->old_name && !strcmp(c->old_name, "/dev/null");
    c->new_null = c->new_name && !strcmp(c->new_name, "/dev/null");
    if (reverse)
        swap_names(c);                          /* (read_hunk turned the hunks round) */
    if (c->old_null || (c->n && c->v[0].old_n == 0 && c->v[0].old_at == 0))
        c->creates = 1;
    /* said to be new, not just an empty file's first lines */
    c->isnew = c->old_null || c->old_epoch || (c->git && c->creates);
    if (c->new_null)
        c->deletes = 1;
    return 1;
}

static void free_change(struct change *c)
{
    for (long i = 0; i < c->n; i++)
        free(c->v[i].v);
    free(c->v);
    free(c->old_name);
    free(c->new_name);
    free(c->index_name);
}

/* ---- which file --------------------------------------------------------------- */

/* A header's name less -p's parts; NULL when none is left. */
static const char *stripped(const char *name)
{
    if (!name || !strcmp(name, "/dev/null"))
        return NULL;
    if (strip < 0) {
        const char *b = strrchr(name, '/');
        name = b ? b + 1 : name;
    } else {
        for (int i = 0; i < strip; i++) {
            const char *b = strchr(name, '/');
            if (!b)
                return NULL;
            while (*b == '/')
                b++;
            name = b;
        }
    }
    return *name ? name : NULL;
}

static int safe(const char *p)
{
    if (*p == '/')
        return 0;
    for (;;) {
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || !p[2]))
            return 0;
        p = strchr(p, '/');
        if (!p)
            return 1;
        p++;
    }
}

static int there(const char *p)
{
    struct stat st;
    return p && lstat(p, &st) == 0;
}

/* GNU's choice among names that exist: the fewest parts, then the shortest
   last part (so f.c, not f.c.orig), then the shortest, then the first. */
static const char *better(const char *a, const char *b)
{
    if (!a || !b)
        return a ? a : b;
    size_t pa = 0, pb = 0;
    for (const char *s = a; *s; s++) pa += *s == '/';
    for (const char *s = b; *s; s++) pb += *s == '/';
    if (pa != pb)
        return pa < pb ? a : b;
    const char *ba = strrchr(a, '/'), *bb = strrchr(b, '/');
    size_t la = strlen(ba ? ba : a), lb = strlen(bb ? bb : b);
    if (la != lb)
        return la < lb ? a : b;
    return strlen(b) < strlen(a) ? b : a;
}

static void parents(const char *path)
{
    char *p = strdup(path);
    if (!p)
        die("out of memory");
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = '\0';
            mkdir(p, 0777);
            *s = '/';
        }
    free(p);
}

/* ---- placing the hunks ---------------------------------------------------------- */

static int same_line(const struct line *a, const struct line *b)
{
    if (!blanks)
        return a->len == b->len && a->nl == b->nl && !memcmp(a->s, b->s, a->len);
    const char *s = a->s, *se = s + a->len, *t = b->s, *te = t + b->len;
#define BLANK(c) ((c) == ' ' || (c) == '\t' || (c) == '\r')
    while (se > s && BLANK(se[-1])) se--;
    while (te > t && BLANK(te[-1])) te--;
    while (s < se && t < te) {
        if (BLANK(*s) && BLANK(*t)) {
            while (s < se && BLANK(*s)) s++;
            while (t < te && BLANK(*t)) t++;
        } else if (*s++ != *t++) {
            return 0;
        }
    }
    return s == se && t == te;
}

struct pattern {                /* the lines a hunk expects */
    const struct line **v;
    long n, prefix, suffix;     /* how many first and last are context */
};

static void make_pattern(const struct hunk *h, struct pattern *p)
{
    p->v = tool_alloc((size_t)h->n * sizeof *p->v);
    p->n = p->prefix = p->suffix = 0;
    for (long i = 0; i < h->n; i++)
        if (h->v[i].op != '+')
            p->v[p->n++] = &h->v[i].l;
    while (p->prefix < h->n && h->v[p->prefix].op == ' ')
        p->prefix++;
    while (p->suffix < h->n && h->v[h->n - 1 - p->suffix].op == ' ')
        p->suffix++;
}

static int fits(const struct text *f, const struct pattern *p, long at, long pre, long suf)
{
    for (long i = pre; i < p->n - suf; i++)
        if (at + i < 1 || at + i > f->n || !same_line(&f->v[at + i - 1], p->v[i]))
            return 0;
    return 1;
}

/* Where the hunk goes (its first line, from 1), or 0: GNU patch's search.
   A hunk with less context before than after was at the start of its file
   (or with less after, at the end), and must be there again, until the
   fuzz makes up for the difference. */
static long locate(const struct text *f, const struct hunk *h, const struct pattern *p, long fuzz, long frozen,
                   long *offset)
{
    long first = h->old_at + (p->n == 0);
    long guess = first + *offset;
    long context = p->prefix > p->suffix ? p->prefix : p->suffix;
    long pre = fuzz + p->prefix - context, suf = fuzz + p->suffix - context;
    long max_pos = f->n - (p->n - (suf > 0 ? suf : 0)) + 1 - guess;
    long max_neg = guess - (frozen + 1);
    if (p->n == 0)                              /* only adds lines */
        return guess > f->n + 1 ? f->n + 1 : guess > frozen ? guess : frozen + 1;
    if (max_neg > guess - 1)
        max_neg = guess - 1;
    if (pre < 0 && first <= 1) {
        if (suf < 0 && (p->n != f->n || frozen > p->prefix))
            return 0;
        long off = 1 - guess;
        if (frozen <= p->prefix && off <= max_pos && fits(f, p, 1, 0, suf > 0 ? suf : 0)) {
            *offset += off;
            return 1;
        }
        return 0;
    }
    if (pre < 0)
        pre = 0;
    if (suf < 0) {
        long at = f->n - p->n + 1;
        if (guess - at <= max_neg && at >= 1 && fits(f, p, at, pre, 0)) {
            *offset += at - guess;
            return at;
        }
        return 0;
    }
    long far = max_pos > max_neg ? max_pos : max_neg;
    for (long off = 0; off <= far; off++) {
        if (off <= max_pos && guess + off > frozen && fits(f, p, guess + off, pre, suf)) {
            *offset += off;
            return guess + off;
        }
        if (off && off <= max_neg && fits(f, p, guess - off, pre, suf)) {
            *offset -= off;
            return guess - off;
        }
    }
    return 0;
}

/* ---- one file ---------------------------------------------------------------------- */

struct out {
    struct line *v;
    long n;
    size_t cap;
};

static void emit(struct out *o, struct line l)
{
    if ((size_t)o->n == o->cap) {
        o->cap = o->cap ? o->cap * 2 : 256;
        o->v = tool_grow(o->v, o->cap * sizeof *o->v);
    }
    o->v[o->n++] = l;
}

static int write_lines(const char *path, const struct line *v, long n, int mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode & 0777);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "w");
    if (!f) {
        fprintf(stderr, "patch: %s: %s\n", path, strerror(errno));
        if (fd >= 0)
            close(fd);
        return -1;
    }
    for (long i = 0; i < n; i++) {
        fwrite(v[i].s, 1, v[i].len, f);
        if (v[i].nl || i + 1 < n)
            putc('\n', f);
    }
    int bad = ferror(f);
    if (fclose(f) != 0 || bad) {
        fprintf(stderr, "patch: %s: write error\n", path);
        return -1;
    }
    return 0;
}

static void keep_original(const char *name, const struct text *f, int mode)
{
    char b[PATH_MAX];
    if (snprintf(b, sizeof b, "%s%s", name, suffix) >= (int)sizeof b || write_lines(b, f->v, f->n, mode) < 0)
        note(2);
}

static void reject(FILE *f, const struct hunk *h)
{
    char a[48] = "", b[48] = "";
    if (h->old_n != 1)
        snprintf(a, sizeof a, ",%ld", h->old_n);
    if (h->new_n != 1)
        snprintf(b, sizeof b, ",%ld", h->new_n);
    fprintf(f, "@@ -%ld%s +%ld%s @@%.*s\n", h->old_at, a, h->new_at, b, (int)h->tail_len, h->tail);
    for (long i = 0; i < h->n; i++) {
        putc(h->v[i].op, f);
        fwrite(h->v[i].l.s, 1, h->v[i].l.len, f);
        putc('\n', f);
        if (!h->v[i].l.nl)
            fputs("\\ No newline at end of file\n", f);
    }
}

/* Would the patch fit undone? Then it is in the file already. */
static int applied_already(const struct text *f, const struct change *c)
{
    if (!c->n)
        return 0;
    struct hunk h = c->v[0];
    struct hline *v = tool_alloc((size_t)(h.n ? h.n : 1) * sizeof *v);
    for (long i = 0; i < h.n; i++) {
        v[i] = h.v[i];
        v[i].op = v[i].op == '-' ? '+' : v[i].op == '+' ? '-' : ' ';
    }
    h.v = v;
    long t = h.old_at; h.old_at = h.new_at; h.new_at = t;
    t = h.old_n; h.old_n = h.new_n; h.new_n = t;
    struct pattern p;
    make_pattern(&h, &p);
    long off = 0;
    int yes = p.n > 0 && locate(f, &h, &p, 0, 0, &off) != 0;
    free(p.v);
    free(v);
    return yes;
}

static void turn_round(struct change *c)
{
    swap_names(c);
    for (long i = 0; i < c->n; i++) {
        struct hunk *h = &c->v[i];
        long t = h->old_at; h->old_at = h->new_at; h->new_at = t;
        t = h->old_n; h->old_n = h->new_n; h->new_n = t;
        for (long k = 0; k < h->n; k++)
            h->v[k].op = h->v[k].op == '-' ? '+' : h->v[k].op == '+' ? '-' : ' ';
    }
}

static void complain(const char *name, const char *what)
{
    fprintf(stderr, "patch: %s: %s\n", name, what);
    note(1);
}

static void apply(struct change *c, const char *given)
{
    const char *old = stripped(c->old_name), *new = stripped(c->new_name), *idx = stripped(c->index_name);
    const char *in = given, *out;
    if (!in) {
        const char *cand[3] = { old, new, idx };
        for (int i = 0; i < 3; i++)
            if (cand[i] && !safe(cand[i])) {
                complain(cand[i], "a name outside this directory: skipped");
                return;
            }
        if (c->renames || c->copies)
            in = old;
        else if (there(old) || there(new) || there(idx))
            in = better(better(there(old) ? old : NULL, there(new) ? new : NULL), there(idx) ? idx : NULL);
        else if (c->creates)
            in = new ? new : old ? old : idx;
        if (!in || (!there(in) && !c->creates)) {
            const char *n = in ? in : old ? old : new ? new : idx;
            if (n && (c->deletes || c->new_epoch)) {    /* applied already, most likely */
                printf("The next patch would delete the file %s, which does not exist!  Skipping patch.\n", n);
                note(1);
                return;
            }
            if (!n)
                complain(c->new_name ? c->new_name : "the patch", "no file name is left of this (see -p): skipped");
            else
                complain(n, "there is no such file to patch (is -p right?): skipped");
            return;
        }
    }
    out = out_file ? out_file : (c->renames || c->copies) && !given ? new : in;
    if (!out) {
        complain(in, "no name to give it: skipped");
        return;
    }
    if (c->binary) {
        complain(in, "a binary change: git applies those, not patch: skipped");
        return;
    }
    if ((c->new_mode >= 0 && (c->new_mode & 0170000) == 0120000) ||
        (c->old_mode >= 0 && (c->old_mode & 0170000) == 0120000)) {
        complain(in, "a symbolic link's change: skipped");
        return;
    }

    struct stat st;
    struct text f = { 0 };
    int exists = lstat(in, &st) == 0;
    if (exists) {
        if (S_ISLNK(st.st_mode) && !given) {
            complain(in, "is a symbolic link: skipped");
            return;
        }
        int fd = open(in, O_RDONLY);
        if (fd < 0 || fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || slurp(fd, &f) < 0) {
            complain(in, fd < 0 ? strerror(errno) : "not a file that can be patched");
            if (fd >= 0)
                close(fd);
            return;
        }
        close(fd);
    }
    if (!silent) {
        if (out != in && !out_file)
            printf("%s file %s (%s from %s)\n", dry ? "checking" : "patching", out,
                   c->renames ? "renamed" : "copied", in);
        else
            printf("%s file %s\n", dry ? "checking" : "patching", out);
    }

    int skip = 0;
    struct out o = { 0 };
    long frozen = 0, offset = 0, made = 0, failed = 0;
    int mismatch = 0;
    char *is_bad = tool_alloc((size_t)c->n + 1);
    memset(is_bad, 0, (size_t)c->n + 1);
    for (long i = 0; i < c->n; i++) {
        struct hunk *h = &c->v[i];
        struct pattern p;
        long where = 0, fuzz = 0;
        make_pattern(h, &p);
        long context = p.prefix > p.suffix ? p.prefix : p.suffix;
        long most = context < max_fuzz ? context : max_fuzz;
        int over = c->isnew && i == 0 && f.n > 0 && p.n == 0;     /* a new file, and one is there */
        if (!skip && !over)
            for (fuzz = 0; fuzz <= most && !where; fuzz++)
                where = locate(&f, h, &p, fuzz, frozen, &offset);
        fuzz--;
        free(p.v);
        if (i == 0 && !where && batch != 'f' && applied_already(&f, c)) {
            if (batch == 't' && !forward) {
                printf("Reversed (or previously applied) patch detected!  Assuming -R.\n");
                turn_round(c);
                batch = 'u';                    /* once: it may not fit that way either */
                i = -1;
                continue;
            }
            printf("Reversed (or previously applied) patch detected!  Skipping patch.\n");
            skip = 1;
        }
        if (!where) {
            is_bad[i] = 1;
            failed++;
            if (!skip)
                printf("Hunk #%ld FAILED at %ld.\n", i + 1, h->old_at + (h->old_n == 0) + offset);
            continue;
        }
        if (batch == 'u')
            batch = 't';
        /* the lines up to it as they are, then the hunk's: context stays as
           the file has it, and what follows the last change is left for
           the next hunk, which may overlap it */
        while (frozen < where - 1)
            emit(&o, f.v[frozen++]);
        for (long k = 0; k < h->n - p.suffix; k++) {
            if (h->v[k].op == '+')
                emit(&o, h->v[k].l);
            else if (frozen == f.n)
                ;                       /* context the fuzz let go, past the end */
            else if (h->v[k].op == '-')
                frozen++;
            else
                emit(&o, f.v[frozen++]);
        }
        long off = p.n ? where - h->old_at : offset;
        if (fuzz > 0 || off) {
            mismatch = 1;
            if (!silent || fuzz > 0) {
                printf("Hunk #%ld succeeded at %ld", i + 1, where + made);
                if (fuzz > 0)
                    printf(" with fuzz %ld", fuzz);
                if (off)
                    printf(" (offset %ld line%s)", off, off == 1 || off == -1 ? "" : "s");
                printf(".\n");
            }
        }
        made += h->new_n - h->old_n;
    }
    while (frozen < f.n)
        emit(&o, f.v[frozen++]);

    if (failed) {
        note(1);
        char rej[PATH_MAX];
        snprintf(rej, sizeof rej, "%s.rej", out);
        const char *to = rej_file ? rej_file : rej;
        printf("%ld out of %ld hunk%s %s", failed, c->n, c->n == 1 ? "" : "s", skip ? "ignored" : "FAILED");
        if (!dry && strcmp(to, "-")) {
            printf(" -- saving rejects to file %s", to);
            FILE *r = fopen(to, "w");
            if (!r) {
                printf("\n");
                fprintf(stderr, "patch: %s: %s\n", to, strerror(errno));
                note(2);
            } else {
                fprintf(r, "--- %s\n+++ %s\n", c->old_name ? c->old_name : in, c->new_name ? c->new_name : in);
                for (long i = 0; i < c->n; i++)
                    if (is_bad[i])
                        reject(r, &c->v[i]);
                fclose(r);
            }
            if (r)
                printf("\n");
        } else {
            printf("\n");
        }
    }
    free(is_bad);
    if (dry)
        goto done;
    if (failed == c->n && c->n) {               /* the file stays, copied all the same */
        if (exists && (backup || !no_mismatch_backup) && !skip && !out_file)
            keep_original(in, &f, (int)st.st_mode);
        goto done;
    }

    int gone = !out_file && o.n == 0 && (c->deletes || remove_empty || c->new_epoch);
    if (c->deletes && o.n && !out_file) {
        printf("Not deleting file %s as content differs from patch\n", out);
        note(1);
    }
    if (exists && !out_file && (backup || (mismatch && !no_mismatch_backup) || (failed && !no_mismatch_backup))) {
        keep_original(in, &f, (int)st.st_mode);
    }
    if (gone) {
        if (unlink(in) != 0 && errno != ENOENT) {
            fprintf(stderr, "patch: %s: %s\n", in, strerror(errno));
            note(2);
        }
        /* and the directories that leaves empty, as GNU's */
        char up[PATH_MAX], *slash;
        snprintf(up, sizeof up, "%s", in);
        while (!given && (slash = strrchr(up, '/')) != NULL && slash != up) {
            *slash = '\0';
            if (rmdir(up) != 0)
                break;
        }
        goto done;
    }
    int mode = exists ? (int)st.st_mode & 07777 : 0666;
    if (c->new_mode >= 0) {
        /* git keeps only whether a file is a program */
        mode = c->new_mode & 0111 ? mode | (exists ? (mode & 0444) >> 2 : 0111) : mode & ~0111;
    }
    /* beside it and renamed over it, so it is never half written */
    parents(out);
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof tmp, "%s.p%ld", out, (long)getpid()) >= (int)sizeof tmp) {
        complain(out, "the name is too long");
        goto done;
    }
    if (write_lines(tmp, o.v, o.n, mode) < 0) {
        unlink(tmp);
        note(2);
        goto done;
    }
    if (exists) {
        chmod(tmp, (mode_t)mode);
        if (geteuid() == 0 && chown(tmp, st.st_uid, st.st_gid) != 0)
            fprintf(stderr, "patch: %s: cannot keep its owner: %s\n", out, strerror(errno));
    }
    if (rename(tmp, out) != 0) {
        fprintf(stderr, "patch: %s: %s\n", out, strerror(errno));
        unlink(tmp);
        note(2);
        goto done;
    }
    if (c->renames && !given && strcmp(in, out))
        unlink(in);
done:
    free(o.v);
    drop(&f);
}

/* ---- the command line --------------------------------------------------------------- */

static void usage(void)
{
    fprintf(stderr, "usage: patch [-pN] [-RNEbfstl] [-F n] [-d dir] [-i patchfile] [-o out] [-r rejects]\n"
                    "             [-z suffix] [--dry-run] [file [patchfile]]\n");
    exit(2);
}

/* GNU's long names, as the letters; '1': --dry-run, '2': nothing to do. */
static const struct { const char *name; char is; int arg; } longs[] = {
    { "strip", 'p', 1 }, { "input", 'i', 1 }, { "directory", 'd', 1 }, { "reverse", 'R', 0 },
    { "forward", 'N', 0 }, { "fuzz", 'F', 1 }, { "ignore-whitespace", 'l', 0 }, { "backup", 'b', 0 },
    { "suffix", 'z', 1 }, { "output", 'o', 1 }, { "reject-file", 'r', 1 }, { "remove-empty-files", 'E', 0 },
    { "quiet", 's', 0 }, { "silent", 's', 0 }, { "force", 'f', 0 }, { "batch", 't', 0 },
    { "dry-run", '1', 0 }, { "unified", '2', 0 }, { "binary", '2', 0 }, { "verbose", '2', 0 },
    { "no-backup-if-mismatch", '3', 0 },
};

int main(int argc, char **argv)
{
    tool_name = "patch";
    const char *input = NULL, *dir = NULL, *args[2] = { 0 };
    int nargs = 0, only_names = 0;
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (only_names || a[0] != '-' || !a[1]) {
            if (nargs == 2)
                usage();
            args[nargs++] = a;
            continue;
        }
        if (!strcmp(a, "--")) {
            only_names = 1;
            continue;
        }
        char longbuf[3] = "-";
        char *val = NULL;
        if (a[1] == '-') {
            char *eq = strchr(a, '=');
            size_t n = eq ? (size_t)(eq - a - 2) : strlen(a + 2), k;
            for (k = 0; k < sizeof longs / sizeof longs[0]; k++)
                if (strlen(longs[k].name) == n && !memcmp(longs[k].name, a + 2, n))
                    break;
            if (k == sizeof longs / sizeof longs[0] || (eq && !longs[k].arg)) {
                fprintf(stderr, "patch: %s: not an option here\n", a);
                usage();
            }
            longbuf[1] = longs[k].is;
            val = eq ? eq + 1 : NULL;
            a = longbuf;
        }
        for (char *s = a + 1; *s; s++) {
            if (strchr("pidFzor", *s)) {
                char o = *s;
                if (!val && s[1])
                    val = s + 1;
                if (!val) {
                    if (++i >= argc)
                        usage();
                    val = argv[i];
                }
                switch (o) {
                case 'p': strip = (int)tool_count(val, "number of parts"); break;
                case 'F': max_fuzz = (int)tool_count(val, "fuzz"); break;
                case 'i': input = val; break;
                case 'd': dir = val; break;
                case 'z': suffix = val; backup = 1; break;
                case 'o': out_file = val; break;
                case 'r': rej_file = val; break;
                }
                break;
            }
            switch (*s) {
            case 'R': reverse = 1; break;
            case 'N': forward = 1; break;
            case 'E': remove_empty = 1; break;
            case 'b': backup = 1; break;
            case 's': silent = 1; break;
            case 'l': blanks = 1; break;
            case 'f': case 't': batch = *s; break;
            case '1': dry = 1; break;
            case '3': no_mismatch_backup = 1; break;
            case 'u': case 'T': case 'Z': case '2': break;
            default: usage();
            }
        }
    }
    if (nargs == 2)
        input = args[1];
    if (dir && chdir(dir) != 0) {
        fprintf(stderr, "patch: %s: %s\n", dir, strerror(errno));
        return 2;
    }
    int fd = input && strcmp(input, "-") ? open(input, O_RDONLY) : STDIN_FILENO;
    if (fd < 0 || slurp(fd, &ptext) < 0) {
        fprintf(stderr, "patch: %s: %s\n", input ? input : "standard input", strerror(errno));
        return 2;
    }
    if (fd != STDIN_FILENO)
        close(fd);

    struct change c;
    int found = 0;
    while (next_change(&c)) {
        found = 1;
        apply(&c, args[0]);
        fflush(stdout);
        free_change(&c);
    }
    if (!found && ptext.n)
        die("only garbage was found in the patch input");
    return status;
}
