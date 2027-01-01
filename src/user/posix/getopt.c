/*
 * getopt, getopt_long, getopt_long_only: command-line options.
 *
 * Ours rather than newlib's, which takes a lone "-" for an option (POSIX:
 * it is an operand, standard input, so "gunzip -c x.gz | cmp - x" failed).
 * With ours in libc.so, newlib's member goes (tools/shlib-archives.sh drops
 * a member whose symbols the POSIX layer defines).
 *
 * As glibc's (and newlib's) by default, the arguments are permuted: options
 * may come after operands ("ls dir -l"), and the operands end up after
 * them, from optind on. Not when the option string starts with '+' or
 * POSIXLY_CORRECT is set: then the first operand ends the options. A
 * leading '-' returns each operand as if it were option 1, with optarg.
 * "--" ends the options either way.
 *
 *   "ab:c::"  a takes nothing, b an argument ("-bX" or "-b X"), c an
 *             optional one (only "-cX")
 *   ':' first (after + or -): a missing argument returns ':' and nothing
 *             is printed
 *
 * Long options: --name, --name=value, --name value (required), and any
 * unambiguous prefix of a name. getopt_long_only also takes them with one
 * '-', when they are not a short option.
 *
 * Messages are as glibc's: "prog: invalid option -- 'x'".
 */

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *optarg;
int optind = 1;
int opterr = 1;
int optopt = '?';
int optreset;               /* BSD's: set to 1 (or optind to 0) to start again */

static int pos;             /* where we are in a cluster like "-abc": 0 at its start */
static int last_optopt;     /* optopt as glibc has it: 0 until an error sets it */

static int is_option(const char *s)
{
    return s && s[0] == '-' && s[1] != '\0';
}

/* Swap [a, b) and [b, c) of argv: the elements at b move to a. */
static void rotate(char **argv, int a, int b, int c)
{
    for (int i = a, j = b - 1; i < j; i++, j--) {
        char *t = argv[i];
        argv[i] = argv[j];
        argv[j] = t;
    }
    for (int i = b, j = c - 1; i < j; i++, j--) {
        char *t = argv[i];
        argv[i] = argv[j];
        argv[j] = t;
    }
    for (int i = a, j = c - 1; i < j; i++, j--) {
        char *t = argv[i];
        argv[i] = argv[j];
        argv[j] = t;
    }
}

/* The long option 'name' (namelen bytes, before any '='): its index,
   -1 none, -2 ambiguous. An exact name wins over prefixes. */
static int find_long(const struct option *lo, const char *name, size_t namelen)
{
    int found = -1;
    for (int i = 0; lo && lo[i].name; i++) {
        if (strncmp(lo[i].name, name, namelen))
            continue;
        if (strlen(lo[i].name) == namelen)
            return i;
        if (found < 0)
            found = i;
        else if (lo[found].has_arg != lo[i].has_arg || lo[found].flag != lo[i].flag
                 || lo[found].val != lo[i].val)
            found = -2;     /* two prefixes that mean different things */
    }
    return found;
}

/* How the element is to be taken under long_only: as a long option? */
static int long_only_long(const char *s, const char *shortopts, const struct option *lo)
{
    if (!s[2] && strchr(shortopts, s[1]))
        return 0;               /* "-v" with v a short option: that one */
    const char *name = s + 1;
    size_t n = strcspn(name, "=");
    int i = find_long(lo, name, n);
    if (i >= 0 || i == -2)
        return 1;
    /* not a long one: short, if its first letter is a short option */
    return strchr(shortopts, s[1]) == NULL;
}

/* How many elements the option element s will take (1 or 2). */
static int elements(const char *s, const char *shortopts, const struct option *lo, int long_only)
{
    if (s[1] == '-' || (long_only && long_only_long(s, shortopts, lo))) {
        const char *name = s + (s[1] == '-' ? 2 : 1);
        const char *eq = strchr(name, '=');
        int i = find_long(lo, name, eq ? (size_t)(eq - name) : strlen(name));
        return i >= 0 && lo[i].has_arg == required_argument && !eq ? 2 : 1;
    }
    for (const char *c = s + 1; *c; c++) {
        const char *p = *c != ':' ? strchr(shortopts, *c) : NULL;
        if (p && p[1] == ':' && p[2] != ':')
            return c[1] ? 1 : 2;    /* the rest, or the next element */
    }
    return 1;
}

static int core(int argc, char *const argv_c[], const char *opts, const struct option *lo, int *longindex,
                int long_only)
{
    char **argv = (char **)argv_c;
    if (optind == 0 || optreset) {
        optind = 1;
        pos = 0;
        optreset = 0;
    }
    optarg = NULL;
    optopt = last_optopt;
    int permute = 1, in_order = 0;
    if (*opts == '+') {
        permute = 0;
        opts++;
    } else if (*opts == '-') {
        in_order = 1;
        opts++;
    }
    if (getenv("POSIXLY_CORRECT"))
        permute = 0;
    int colon = *opts == ':';
    if (colon)
        opts++;
    const char *prog = argv[0] ? argv[0] : "?";

    if (pos == 0) {
        if (optind >= argc)
            return -1;
        if (!is_option(argv[optind])) {
            if (in_order) {
                optarg = argv[optind++];
                return 1;
            }
            if (!permute)
                return -1;
            /* the next option element, brought (with its argument) before
               the operands that come first */
            int i = optind;
            while (i < argc && !is_option(argv[i]))
                i++;
            if (i >= argc)
                return -1;
            int k = !strcmp(argv[i], "--") ? 1 : elements(argv[i], opts, lo, long_only);
            if (i + k > argc)
                k = argc - i;
            rotate(argv, optind, i, i + k);
        }
        if (!strcmp(argv[optind], "--")) {
            optind++;
            return -1;
        }
        const char *s = argv[optind];
        /* a long option */
        if ((s[1] == '-' && lo) || (long_only && lo && long_only_long(s, opts, lo))) {
            const char *name = s + (s[1] == '-' ? 2 : 1);
            const char *eq = strchr(name, '=');
            size_t n = eq ? (size_t)(eq - name) : strlen(name);
            int i = find_long(lo, name, n);
            optind++;
            if (i == -2) {
                if (opterr) {
                    fprintf(stderr, "%s: option '%s' is ambiguous; possibilities:", prog, s);
                    for (int k = 0; lo[k].name; k++)
                        if (!strncmp(lo[k].name, name, n))
                            fprintf(stderr, " '%s%s'", s[1] == '-' ? "--" : "-", lo[k].name);
                    fputc('\n', stderr);
                }
                optopt = last_optopt = 0;
                return '?';
            }
            if (i < 0) {
                if (opterr)
                    fprintf(stderr, "%s: unrecognized option '%s'\n", prog, s);
                optopt = last_optopt = 0;
                return '?';
            }
            const struct option *o = &lo[i];
            if (eq) {
                if (o->has_arg == no_argument) {
                    if (opterr)
                        fprintf(stderr, "%s: option '--%s' doesn't allow an argument\n", prog, o->name);
                    optopt = last_optopt = o->flag ? 0 : o->val;
                    return '?';
                }
                optarg = (char *)eq + 1;
            } else if (o->has_arg == required_argument) {
                if (optind >= argc) {
                    if (opterr && !colon)
                        fprintf(stderr, "%s: option '--%s' requires an argument\n", prog, o->name);
                    optopt = last_optopt = o->flag ? 0 : o->val;
                    return colon ? ':' : '?';
                }
                optarg = argv[optind++];
            }
            if (longindex)
                *longindex = i;
            if (o->flag) {
                *o->flag = o->val;
                return 0;
            }
            return o->val;
        }
        pos = 1;                /* past the '-' */
    }

    /* a short option, in a cluster */
    const char *s = argv[optind];
    int c = (unsigned char)s[pos++];
    const char *p = c != ':' ? strchr(opts, c) : NULL;
    int at_end = s[pos] == '\0';
    if (!p) {
        optopt = last_optopt = c;
        if (opterr && !colon)
            fprintf(stderr, "%s: invalid option -- '%c'\n", prog, c);
        if (at_end) {
            optind++;
            pos = 0;
        }
        return '?';
    }
    if (p[1] != ':') {
        if (at_end) {
            optind++;
            pos = 0;
        }
        return c;
    }
    if (p[2] == ':') {          /* optional: only attached */
        optarg = at_end ? NULL : (char *)s + pos;
        optind++;
        pos = 0;
        return c;
    }
    if (!at_end) {
        optarg = (char *)s + pos;
        optind++;
        pos = 0;
        return c;
    }
    optind++;
    pos = 0;
    if (optind >= argc) {
        optopt = last_optopt = c;
        if (opterr && !colon)
            fprintf(stderr, "%s: option requires an argument -- '%c'\n", prog, c);
        return colon ? ':' : '?';
    }
    optarg = argv[optind++];
    return c;
}

int getopt(int argc, char *const argv[], const char *opts)
{
    return core(argc, argv, opts, NULL, NULL, 0);
}

int getopt_long(int argc, char *const argv[], const char *opts, const struct option *lo, int *longindex)
{
    return core(argc, argv, opts, lo, longindex, 0);
}

int getopt_long_only(int argc, char *const argv[], const char *opts, const struct option *lo, int *longindex)
{
    return core(argc, argv, opts, lo, longindex, 1);
}
