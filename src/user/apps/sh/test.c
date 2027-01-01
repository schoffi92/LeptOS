/*
 * sh: test and [ (see sh.h). 0 true, 1 false, 2 an error.
 *
 *   -e -f -d -r -w -x -s -L -h -p -b -c -S FILE    files
 *   -z -n STRING, STRING                           strings
 *   A = B, A != B, A < B, A > B                    strings
 *   A -eq -ne -lt -le -gt -ge B                    integers
 *   FILE -nt -ot FILE                              modification times
 *   ! EXPR, EXPR -a EXPR, EXPR -o EXPR, ( EXPR )
 *
 * With four arguments or fewer the POSIX rules decide by count, so that
 * "[ "$x" = ! ]" means what it says whatever $x holds; longer
 * expressions are parsed (! before -a before -o).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "sh.h"

struct test {
    char **a;
    int n, i;
    int error;
};

static int is_unary(const char *s)
{
    return s[0] == '-' && s[1] && !s[2] && strchr("efdrwxsLhpbcSznt", s[1]);
}

static int is_binary(const char *s)
{
    static const char *const ops[] = { "=", "==", "!=", "<", ">", "-eq", "-ne", "-lt", "-le",
                                       "-gt", "-ge", "-nt", "-ot" };
    for (size_t i = 0; i < sizeof ops / sizeof ops[0]; i++)
        if (!strcmp(s, ops[i]))
            return 1;
    return 0;
}

static int unary(struct test *t, const char *op, const char *arg)
{
    struct stat st;
    switch (op[1]) {
    case 'z': return arg[0] == '\0';
    case 'n': return arg[0] != '\0';
    case 't': return isatty(atoi(arg));
    case 'r': return access(arg, R_OK) == 0;
    case 'w': return access(arg, W_OK) == 0;
    case 'x': return access(arg, X_OK) == 0;
    case 'L':
    case 'h': return lstat(arg, &st) == 0 && S_ISLNK(st.st_mode);
    }
    if (stat(arg, &st) != 0)
        return 0;
    switch (op[1]) {
    case 'e': return 1;
    case 'f': return S_ISREG(st.st_mode);
    case 'd': return S_ISDIR(st.st_mode);
    case 's': return st.st_size > 0;
    case 'p': return S_ISFIFO(st.st_mode);
    case 'b': return S_ISBLK(st.st_mode);
    case 'c': return S_ISCHR(st.st_mode);
    case 'S': return S_ISSOCK(st.st_mode);
    }
    (void)t;
    return 0;
}

static long integer(struct test *t, const char *s)
{
    char *end;
    while (*s == ' ' || *s == '\t')
        s++;
    long v = strtol(s, &end, 10);
    while (*end == ' ' || *end == '\t')
        end++;
    if (end == s || *end) {
        fprintf(stderr, "test: %s: an integer is needed\n", s);
        t->error = 1;
    }
    return v;
}

static int binary(struct test *t, const char *x, const char *op, const char *y)
{
    if (!strcmp(op, "=") || !strcmp(op, "=="))
        return strcmp(x, y) == 0;
    if (!strcmp(op, "!="))
        return strcmp(x, y) != 0;
    if (!strcmp(op, "<"))
        return strcmp(x, y) < 0;
    if (!strcmp(op, ">"))
        return strcmp(x, y) > 0;
    if (!strcmp(op, "-nt") || !strcmp(op, "-ot")) {
        struct stat a, b;
        int ha = stat(x, &a) == 0, hb = stat(y, &b) == 0;
        if (op[1] == 'n')
            return ha && (!hb || a.st_mtime > b.st_mtime);
        return hb && (!ha || a.st_mtime < b.st_mtime);
    }
    long a = integer(t, x), b = integer(t, y);
    if (!strcmp(op, "-eq")) return a == b;
    if (!strcmp(op, "-ne")) return a != b;
    if (!strcmp(op, "-lt")) return a < b;
    if (!strcmp(op, "-le")) return a <= b;
    if (!strcmp(op, "-gt")) return a > b;
    return a >= b;
}

/* ---- the long form ---------------------------------------------------- */

static int expr_or(struct test *t);

static const char *next(struct test *t)
{
    if (t->i >= t->n) {
        if (!t->error)
            fprintf(stderr, "test: an argument is missing\n");
        t->error = 1;
        return "";
    }
    return t->a[t->i++];
}

static int primary(struct test *t)
{
    const char *s = next(t);
    if (!strcmp(s, "!"))
        return !primary(t);
    if (!strcmp(s, "(")) {
        int v = expr_or(t);
        if (strcmp(next(t), ")")) {
            if (!t->error)
                fprintf(stderr, "test: ) is missing\n");
            t->error = 1;
        }
        return v;
    }
    if (t->i < t->n && is_binary(t->a[t->i])) {
        const char *op = next(t);
        return binary(t, s, op, next(t));
    }
    if (is_unary(s) && t->i < t->n)
        return unary(t, s, next(t));
    return s[0] != '\0';
}

static int expr_and(struct test *t)
{
    int v = primary(t);
    while (t->i < t->n && !strcmp(t->a[t->i], "-a")) {
        t->i++;
        int r = primary(t);
        v = v && r;
    }
    return v;
}

static int expr_or(struct test *t)
{
    int v = expr_and(t);
    while (t->i < t->n && !strcmp(t->a[t->i], "-o")) {
        t->i++;
        int r = expr_and(t);
        v = v || r;
    }
    return v;
}

/* ---- by count ------------------------------------------------------------ */

static int eval(struct test *t, char **a, int n)
{
    switch (n) {
    case 0:
        return 0;
    case 1:
        return a[0][0] != '\0';
    case 2:
        if (!strcmp(a[0], "!"))
            return a[1][0] == '\0';
        if (is_unary(a[0]))
            return unary(t, a[0], a[1]);
        break;
    case 3:
        if (is_binary(a[1]))
            return binary(t, a[0], a[1], a[2]);
        if (!strcmp(a[1], "-a"))
            return a[0][0] && a[2][0];
        if (!strcmp(a[1], "-o"))
            return a[0][0] || a[2][0];
        if (!strcmp(a[0], "!"))
            return !eval(t, a + 1, 2);
        if (!strcmp(a[0], "(") && !strcmp(a[2], ")"))
            return a[1][0] != '\0';
        break;
    case 4:
        if (!strcmp(a[0], "!"))
            return !eval(t, a + 1, 3);
        if (!strcmp(a[0], "(") && !strcmp(a[3], ")"))
            return eval(t, a + 1, 2);
        break;
    }
    t->a = a;
    t->n = n;
    t->i = 0;
    int v = expr_or(t);
    if (t->i < t->n && !t->error) {
        fprintf(stderr, "test: %s: unexpected\n", t->a[t->i]);
        t->error = 1;
    }
    return v;
}

int test_main(int argc, char **argv)
{
    if (!strcmp(argv[0], "[")) {
        if (strcmp(argv[argc - 1], "]")) {
            fprintf(stderr, "[: ] is missing\n");
            return 2;
        }
        argc--;
    }
    struct test t = { 0 };
    int v = eval(&t, argv + 1, argc - 1);
    return t.error ? 2 : !v;
}
