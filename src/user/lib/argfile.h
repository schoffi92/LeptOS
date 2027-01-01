/*
 * argfile.h - "@file" on a command line: the arguments in that file, as
 * build systems pass long lists of objects (leptos-cc, ar).
 *
 * Words are separated by white space; quotes and backslashes work as in
 * GNU's tools. A file that cannot be read leaves the word as it is.
 */

#ifndef ARGFILE_H
#define ARGFILE_H

#include "tool.h"

static inline void argfile_add(char ***v, int *n, char *s)
{
    if (!(*n & (*n + 1)))
        *v = tool_grow(*v, (size_t)(*n + 1) * 2 * sizeof **v);
    (*v)[(*n)++] = s;
    (*v)[*n] = NULL;
}

static inline void argfile_expand1(char ***v, int *n, char *arg, int depth)
{
    FILE *f = arg[0] == '@' && arg[1] && depth < 8 ? fopen(arg + 1, "r") : NULL;
    if (!f) {
        argfile_add(v, n, arg);
        return;
    }
    char *w = NULL;
    size_t len = 0;
    int c, quote = 0, in = 0;
    do {
        c = getc(f);
        if (c == EOF || (!quote && strchr(" \t\r\n\f\v", c))) {
            if (in) {
                w[len] = 0;
                argfile_expand1(v, n, w, depth + 1);
            }
            w = NULL;
            len = 0;
            in = 0;
            continue;
        }
        if (!(len & (len + 1)))
            w = tool_grow(w, (len + 1) * 2);
        in = 1;
        if (c == '\\') {
            if ((c = getc(f)) != EOF)
                w[len++] = (char)c;
        } else if (quote ? c == quote : c == '"' || c == '\'') {
            quote = quote ? 0 : c;
        } else {
            w[len++] = (char)c;
        }
    } while (c != EOF);
    if (in && w) {
        w[len] = 0;
        argfile_add(v, n, w);
    }
    fclose(f);
}

static inline void argfile_expand(int *argc, char ***argv)
{
    char **v = NULL;
    int n = 0;
    for (int i = 0; i < *argc; i++)
        argfile_expand1(&v, &n, (*argv)[i], i ? 0 : 8);
    *argc = n;
    *argv = v;
}

#endif
