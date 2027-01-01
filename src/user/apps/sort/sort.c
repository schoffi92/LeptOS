/*
 * sort - sort lines.
 *
 *   sort [-nrufbs] [-t c] [-k key]... [-o file] [file...]
 *
 *   -n  by the number at the start (of the line or the key)
 *   -r  reverse         -u  each equal line once     -f  case does not matter
 *   -b  leading blanks do not count                   -s  equal lines keep their order
 *   -t c  fields are separated by c (else a field is its blanks and the text after)
 *   -k F[.C][nrfb][,F[.C][nrfb]]   sort by fields F (to the end, or to the second F)
 *   -o file   write there (may be one of the inputs)
 *
 * Equal keys fall back to the whole line (as plain bytes), unless -s or -u.
 * All of the input is read into memory first.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

#define F_NUM 1
#define F_REV 2
#define F_FOLD 4
#define F_BLANK 8

struct key {
    int f1, c1, f2, c2;     /* fields and characters from 1; f2 0: to the end */
    int flags;
};

static struct key *keys;
static int nkeys;
static int gflags;          /* the options for the whole line / every key without its own */
static int opt_u, opt_s;
static int tab = -1;

struct line {
    char *s;
    size_t len;
    size_t at;              /* its place in the input: equal lines keep their order */
};

static void parse_flags(const char **p, int *flags)
{
    for (;; (*p)++) {
        if (**p == 'n') *flags |= F_NUM;
        else if (**p == 'r') *flags |= F_REV;
        else if (**p == 'f') *flags |= F_FOLD;
        else if (**p == 'b') *flags |= F_BLANK;
        else return;
    }
}

static int parse_int(const char **p)
{
    int n = 0;
    if (!isdigit((unsigned char)**p)) {
        fprintf(stderr, "sort: invalid key\n");
        exit(2);
    }
    for (; isdigit((unsigned char)**p); (*p)++)
        n = n < 100000000 ? n * 10 + (**p - '0') : 999999999;   /* past any line's end */
    return n;
}

static void add_key(const char *spec)
{
    struct key k = { 0 };
    const char *p = spec;
    k.f1 = parse_int(&p);
    if (*p == '.') {
        p++;
        k.c1 = parse_int(&p);
    }
    parse_flags(&p, &k.flags);
    if (*p == ',') {
        p++;
        k.f2 = parse_int(&p);
        if (*p == '.') {
            p++;
            k.c2 = parse_int(&p);
        }
        parse_flags(&p, &k.flags);
    }
    if (*p || k.f1 < 1) {
        fprintf(stderr, "sort: %s: invalid key\n", spec);
        exit(2);
    }
    keys = tool_grow(keys, (size_t)(nkeys + 1) * sizeof *keys);
    keys[nkeys++] = k;
}

static int blank(char c)
{
    return c == ' ' || c == '\t';
}

/* Where field f (from 1) starts in s, or len. */
static size_t field_start(const char *s, size_t len, int f)
{
    size_t i = 0;
    for (int n = 1; n < f && i < len; n++) {
        if (tab >= 0) {
            while (i < len && s[i] != tab)
                i++;
            if (i < len)
                i++;
        } else {
            while (i < len && blank(s[i]))
                i++;
            while (i < len && !blank(s[i]))
                i++;
        }
    }
    return i;
}

static size_t field_end(const char *s, size_t len, size_t from)
{
    size_t i = from;
    if (tab >= 0) {
        while (i < len && s[i] != tab)
            i++;
    } else {
        while (i < len && blank(s[i]))
            i++;
        while (i < len && !blank(s[i]))
            i++;
    }
    return i;
}

/* The part of a line a key looks at. */
static void key_span(const struct key *k, int flags, const struct line *l, size_t *b, size_t *e)
{
    size_t s = field_start(l->s, l->len, k->f1);
    if (flags & F_BLANK)
        while (s < l->len && blank(l->s[s]))
            s++;
    if (k->c1 > 1)
        s = s + (size_t)(k->c1 - 1) < l->len ? s + (size_t)(k->c1 - 1) : l->len;
    size_t end = l->len;
    if (k->f2) {
        size_t fs = field_start(l->s, l->len, k->f2);
        if (k->c2) {
            if (flags & F_BLANK)
                while (fs < l->len && blank(l->s[fs]))
                    fs++;
            end = fs + (size_t)k->c2 < l->len ? fs + (size_t)k->c2 : l->len;
        } else {
            end = field_end(l->s, l->len, fs);
        }
    }
    if (end < s)
        end = s;
    *b = s;
    *e = end;
}

/* A number at the start: blanks, a sign, digits, a decimal part. */
static int numcmp(const char *a, size_t al, const char *b, size_t bl)
{
    char ba[64], bb[64];
    size_t i = 0;
    while (i < al && blank(a[i]))
        i++;
    size_t n = 0;
    while (i < al && n < sizeof ba - 1 && (isdigit((unsigned char)a[i]) || a[i] == '.' || (n == 0 && a[i] == '-')))
        ba[n++] = a[i++];
    ba[n] = '\0';
    i = 0;
    while (i < bl && blank(b[i]))
        i++;
    n = 0;
    while (i < bl && n < sizeof bb - 1 && (isdigit((unsigned char)b[i]) || b[i] == '.' || (n == 0 && b[i] == '-')))
        bb[n++] = b[i++];
    bb[n] = '\0';
    double x = strtod(ba, NULL), y = strtod(bb, NULL);
    return x < y ? -1 : x > y;
}

static int textcmp(const char *a, size_t al, const char *b, size_t bl, int fold)
{
    size_t n = al < bl ? al : bl;
    for (size_t i = 0; i < n; i++) {
        int x = (unsigned char)a[i], y = (unsigned char)b[i];
        if (fold)
            x = toupper(x), y = toupper(y);
        if (x != y)
            return x < y ? -1 : 1;
    }
    return al < bl ? -1 : al > bl;
}

static int compare_part(const char *a, size_t al, const char *b, size_t bl, int flags)
{
    if (flags & F_BLANK) {
        while (al && blank(*a))
            a++, al--;
        while (bl && blank(*b))
            b++, bl--;
    }
    int r = flags & F_NUM ? numcmp(a, al, b, bl) : textcmp(a, al, b, bl, flags & F_FOLD);
    return flags & F_REV ? -r : r;
}

/* The comparison without the last resort; 0: equal keys. */
static int compare_keys(const struct line *x, const struct line *y)
{
    if (!nkeys)
        return compare_part(x->s, x->len, y->s, y->len, gflags);
    for (int i = 0; i < nkeys; i++) {
        const struct key *k = &keys[i];
        int flags = k->flags ? k->flags : gflags;
        size_t xb, xe, yb, ye;
        key_span(k, flags, x, &xb, &xe);
        key_span(k, flags, y, &yb, &ye);
        int r = compare_part(x->s + xb, xe - xb, y->s + yb, ye - yb, flags & ~F_BLANK);
        if (r)
            return r;
    }
    return 0;
}

static int compare(const void *pa, const void *pb)
{
    const struct line *x = pa, *y = pb;
    int r = compare_keys(x, y);
    if (r || opt_u || opt_s) {
        if (r)
            return r;
        return x->at < y->at ? -1 : x->at > y->at;  /* -s: the input order */
    }
    r = textcmp(x->s, x->len, y->s, y->len, 0);
    if (gflags & F_REV)
        r = -r;
    return r ? r : (x->at < y->at ? -1 : x->at > y->at);
}

int main(int argc, char **argv)
{
    tool_name = "sort";
    const char *outname = NULL;
    int c;
    while ((c = getopt(argc, argv, "nrufbst:k:o:")) != -1) {
        switch (c) {
        case 'n': gflags |= F_NUM; break;
        case 'r': gflags |= F_REV; break;
        case 'f': gflags |= F_FOLD; break;
        case 'b': gflags |= F_BLANK; break;
        case 'u': opt_u = 1; break;
        case 's': opt_s = 1; break;
        case 't':
            if (strlen(optarg) != 1 && strcmp(optarg, "\\t")) {
                fprintf(stderr, "sort: the separator must be one character\n");
                return 2;
            }
            tab = optarg[0] == '\\' ? '\t' : (unsigned char)optarg[0];
            break;
        case 'k': add_key(optarg); break;
        case 'o': outname = optarg; break;
        default:
            fprintf(stderr, "usage: sort [-nrufbs] [-t c] [-k key]... [-o file] [file...]\n");
            return 2;
        }
    }

    struct line *lines = NULL;
    size_t n = 0, cap = 0;
    int status = 0;
    static char *dash[] = { "-" };
    char **files = optind < argc ? argv + optind : dash;
    int nfiles = optind < argc ? argc - optind : 1;
    for (int i = 0; i < nfiles; i++) {
        FILE *f = tool_open(files[i]);
        if (!f) {
            status = 2;
            continue;
        }
        char *buf = NULL;
        size_t bcap = 0;
        ssize_t r;
        while ((r = tool_getline(&buf, &bcap, f)) >= 0) {
            if (r && buf[r - 1] == '\n')
                r--;
            if (n == cap) {
                cap = cap ? cap * 2 : 1024;
                lines = tool_grow(lines, cap * sizeof *lines);
            }
            lines[n].s = tool_alloc((size_t)r + 1);
            memcpy(lines[n].s, buf, (size_t)r);
            lines[n].s[r] = '\0';
            lines[n].at = n;
            lines[n++].len = (size_t)r;
        }
        free(buf);
        tool_close(f);
    }
    if (status || tool_failed)
        return 2;                       /* half a sorted file looks like a whole one */
    if (n)
        qsort(lines, n, sizeof *lines, compare);

    /* -o: a file that is there is replaced once all is written, so that it
       is not lost if the disk is full (it may be the input) */
    FILE *out = stdout;
    char *tmp = NULL;
    struct stat old;
    if (outname && lstat(outname, &old) == 0 && S_ISREG(old.st_mode) && old.st_nlink == 1) {
        if (access(outname, W_OK) != 0) {
            fprintf(stderr, "sort: %s: %s\n", outname, strerror(errno));
            return 2;
        }
        out = tool_rewrite(outname, &tmp);
        if (!out)
            return 2;
    } else if (outname && !(out = fopen(outname, "w"))) {
        fprintf(stderr, "sort: %s: %s\n", outname, strerror(errno));
        return 2;
    }
    for (size_t i = 0; i < n; i++) {
        if (opt_u && i && !compare_keys(&lines[i - 1], &lines[i]))
            continue;
        fwrite(lines[i].s, 1, lines[i].len, out);
        fputc('\n', out);
    }
    if (tmp)
        return tool_replace(out, tmp, outname, &old, NULL) ? 2 : 0;
    if (out != stdout) {
        int bad = ferror(out);
        if (fclose(out) != 0 || bad) {
            fprintf(stderr, "sort: %s: write error\n", outname);
            return 2;
        }
        return 0;
    }
    return tool_end(0, 2);
}
