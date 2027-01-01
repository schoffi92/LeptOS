/*
 * grep - print the lines that match a pattern.
 *
 *   grep [-EFivnclLoqwxhHrs] [-e pattern]... [pattern] [file...]
 *
 *   -E  extended regular expressions (| + ? {} () without backslashes)
 *   -F  the patterns are plain strings
 *   -i  case does not matter      -v  the lines that do not match
 *   -n  line numbers              -c  only a count per file
 *   -l  only the names of files with a match, -L without one
 *   -o  only the matching parts, one per line
 *   -q  nothing printed: the exit status says it
 *   -w  whole words only          -x  whole lines only
 *   -h / -H  never / always the file name before a line
 *   -r  directories are searched through (with no file: the current one)
 *   -s  no messages about files that cannot be read
 *   -e  a pattern (more than one: any of them); also several lines of one
 *
 * Exit status: 0 a line was selected (-L: a file was listed), 1 none, 2 an
 * error (unless -q found one). The regular expressions are libc's (regcomp, POSIX).
 */

#include <ctype.h>
#include <dirent.h>
#include <sys/types.h>     /* before regex.h, which uses off_t (newlib) */
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tool.h"
#include "toolre.h"

static int opt_E, opt_F, opt_i, opt_v, opt_n, opt_c, opt_l, opt_L, opt_o, opt_q, opt_w, opt_x,
    opt_h, opt_H, opt_r, opt_s;
static int show_names;
static int errors;

static char **pats;
static int npats;
static regex_t *res;

static void add_pattern(const char *p)
{
    /* one pattern per line of the argument, as grep does */
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        pats = tool_grow(pats, (size_t)(npats + 1) * sizeof *pats);
        pats[npats] = tool_alloc(len + 1);
        memcpy(pats[npats], p, len);
        pats[npats++][len] = '\0';
        if (!nl)
            break;
        p = nl + 1;
    }
}

static int is_word(int c)
{
    return isalnum((unsigned char)c) || c == '_';
}

/* A plain string from 'from' on: where it starts, or -1. */
static long find_fixed(const char *line, size_t len, size_t from, const char *pat)
{
    size_t plen = strlen(pat);
    for (size_t i = from; i + plen <= len; i++) {
        size_t k = 0;
        if (opt_i)
            while (k < plen && tolower((unsigned char)line[i + k]) == tolower((unsigned char)pat[k]))
                k++;
        else
            while (k < plen && line[i + k] == pat[k])
                k++;
        if (k == plen)
            return (long)i;
    }
    return -1;
}

/* One pattern's first match at or after 'from', where -w and -x accept it. */
static int find_one(int p, const char *line, size_t len, size_t from, size_t *so, size_t *eo)
{
    for (size_t at = from; at <= len;) {
        size_t s, e;
        if (opt_F) {
            long i = find_fixed(line, len, at, pats[p]);
            if (i < 0)
                return 0;
            s = (size_t)i;
            e = s + strlen(pats[p]);
        } else {
            regmatch_t m = { .rm_so = (regoff_t)at, .rm_eo = (regoff_t)len };
            if (regexec(&res[p], line, 1, &m, REG_STARTEND | (at ? REG_NOTBOL : 0)) != 0)
                return 0;
            s = (size_t)m.rm_so;
            e = (size_t)m.rm_eo;
        }
        int ok = 1;
        if (opt_x)
            ok = s == 0 && e == len;
        else if (opt_w)
            ok = (s == 0 || !is_word(line[s - 1])) && (e == len || !is_word(line[e])) && e > s;
        if (ok) {
            *so = s;
            *eo = e;
            return 1;
        }
        if (opt_x)
            return 0;           /* a regex finds its leftmost match: no other start */
        at = s + 1;
    }
    return 0;
}

/* The earliest (then longest) match among all the patterns. */
static int find(const char *line, size_t len, size_t from, size_t *so, size_t *eo)
{
    int found = 0;
    for (int p = 0; p < npats; p++) {
        size_t s, e;
        if (find_one(p, line, len, from, &s, &e) && (!found || s < *so || (s == *so && e > *eo))) {
            *so = s;
            *eo = e;
            found = 1;
        }
    }
    return found;
}

static void prefix(const char *name, long lineno, char sep)
{
    if (show_names)
        printf("%s%c", name, sep);
    if (opt_n)
        printf("%ld%c", lineno, sep);
}

/* Search one open file; 1 if a line was selected. */
static int grep_file(FILE *f, const char *name)
{
    if (!opt_q && !opt_l && !opt_L && !opt_c) {
        fflush(stdout);
        if (tool_is_output(fileno(f))) {        /* it would find what it finds */
            fprintf(stderr, "grep: %s: the input is also the output\n", name);
            errors = 1;
            return 0;
        }
    }
    char *line = NULL;
    size_t cap = 0;
    ssize_t r;
    long lineno = 0, count = 0;
    while ((r = tool_getline(&line, &cap, f)) >= 0) {
        size_t len = (size_t)r;
        if (len && line[len - 1] == '\n')
            line[--len] = '\0';
        lineno++;
        size_t so = 0, eo = 0;
        int hit = find(line, len, 0, &so, &eo);
        if (hit == opt_v)
            continue;
        count++;
        if (opt_q || opt_l || opt_L)
            break;              /* one is enough to know */
        if (opt_c)
            continue;
        if (opt_o) {
            if (opt_v)
                continue;       /* -v -o: nothing to show */
            size_t from = 0;
            while (from <= len && find(line, len, from, &so, &eo)) {
                if (eo > so) {
                    prefix(name, lineno, ':');
                    fwrite(line + so, 1, eo - so, stdout);
                    putchar('\n');
                    from = eo;
                } else {
                    from = so + 1;  /* an empty match: not shown, step on */
                }
            }
            continue;
        }
        prefix(name, lineno, ':');
        fwrite(line, 1, len, stdout);
        putchar('\n');
    }
    free(line);
    if (opt_c && !opt_q && !opt_l && !opt_L) {
        if (show_names)
            printf("%s:", name);
        printf("%ld\n", count);
    }
    if (opt_l && count && !opt_q)
        printf("%s\n", name);
    if (opt_L && !count && !opt_q)
        printf("%s\n", name);
    return opt_L ? count == 0 : count > 0;     /* -L: a name was listed */
}

static int grep_path(const char *path, int top);

/* path "": the current directory, its files named without "./". */
static int grep_dir(const char *path)
{
    DIR *d = opendir(*path ? path : ".");
    if (!d) {
        if (!opt_s)
            fprintf(stderr, "grep: %s: %s\n", path, strerror(errno));
        errors = 1;
        return 0;
    }
    /* sorted, so that the output does not depend on the directory's order */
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
    int any = 0;
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(path) + strlen(names[i]) + 2;
        char *sub = tool_alloc(len);
        if (!*path || path[strlen(path) - 1] == '/')
            snprintf(sub, len, "%s%s", path, names[i]);
        else
            snprintf(sub, len, "%s/%s", path, names[i]);
        any |= grep_path(sub, 0);
        free(sub);
        free(names[i]);
        if (any && opt_q)
            break;
    }
    free(names);
    return any;
}

static int grep_path(const char *path, int top)
{
    struct stat st;
    /* on the way down only files and directories: no links (they may lead
       back up), no devices or FIFOs (their end may never come) */
    if (!top && (lstat(path, &st) != 0 || !(S_ISREG(st.st_mode) || S_ISDIR(st.st_mode))))
        return 0;
    if (strcmp(path, "-") && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (opt_r)
            return grep_dir(path);
        if (!opt_s)
            fprintf(stderr, "grep: %s: is a directory\n", path);
        if (top)
            errors = 1;
        return 0;
    }
    FILE *f = opt_s ? tool_open_quiet(path) : tool_open(path);
    if (!f) {
        errors = 1;
        return 0;
    }
    int r = grep_file(f, strcmp(path, "-") ? path : "(standard input)");
    tool_close(f);
    return r;
}

static void usage(void)
{
    fprintf(stderr, "usage: grep [-EFivnclLoqwxhHrs] [-e pattern]... [pattern] [file...]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    tool_name = "grep";
    int c;
    while ((c = getopt(argc, argv, "EFGivnclLoqwxhHrRse:")) != -1) {
        switch (c) {
        case 'E': opt_E = 1; break;
        case 'F': opt_F = 1; break;
        case 'G': opt_E = opt_F = 0; break;
        case 'i': opt_i = 1; break;
        case 'v': opt_v = 1; break;
        case 'n': opt_n = 1; break;
        case 'c': opt_c = 1; break;
        case 'l': opt_l = 1; break;
        case 'L': opt_L = 1; break;
        case 'o': opt_o = 1; break;
        case 'q': opt_q = 1; break;
        case 'w': opt_w = 1; break;
        case 'x': opt_x = 1; break;
        case 'h': opt_h = 1, opt_H = 0; break;
        case 'H': opt_H = 1, opt_h = 0; break;
        case 'r': case 'R': opt_r = 1; break;
        case 's': opt_s = 1; break;
        case 'e': add_pattern(optarg); break;
        default: usage();
        }
    }
    if (!npats) {
        if (optind >= argc)
            usage();
        add_pattern(argv[optind++]);
    }
    if (!opt_F) {
        res = tool_alloc((size_t)npats * sizeof *res);
        for (int p = 0; p < npats; p++) {
            /* An empty pattern matches every line; regcomp calls it an error. */
            const char *re = pats[p][0] ? pats[p] : opt_E ? "()" : "\\(\\)";
            char msg[128];
            if (tool_regcomp(&res[p], re, opt_E, 0, opt_i ? REG_ICASE : 0, msg, sizeof msg) != 0) {
                fprintf(stderr, "grep: %s: %s\n", pats[p], msg);
                return 2;
            }
        }
    }

    int nfiles = argc - optind;
    show_names = !opt_h && (opt_H || nfiles > 1 || opt_r);
    int any = 0;
    if (nfiles == 0) {
        if (opt_r) {
            any = grep_dir("");
        } else {
            any = grep_file(stdin, "(standard input)");
        }
    } else {
        for (int i = optind; i < argc; i++) {
            any |= grep_path(argv[i], 1);
            if (any && opt_q)
                break;
        }
    }
    if (opt_q && any)
        return 0;
    return tool_end(errors ? 2 : any ? 0 : 1, 2);
}
