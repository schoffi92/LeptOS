/*
 * toolre.h - the escapes people write in regular expressions that POSIX
 * does not have, for grep, sed and less.
 *
 * libc's regcomp takes an unknown \x as a plain x, so that \t would
 * match the letter t. tool_regex writes such a pattern in what regcomp
 * knows: \t \n \r \f \v \a, \w \W \s \S, \< \> \b, and in a basic
 * expression \+ \? \| (one with \| is rewritten as an extended one).
 */

#ifndef TOOLRE_H
#define TOOLRE_H

#include <ctype.h>
#include <regex.h>
#include <string.h>

#include "tool.h"

/* The two ends of a word: regcomp's own way, which glibc (the simulator
   on Linux) does not have. */
#ifdef __GLIBC__
#define RE_WORD_START "\\<"
#define RE_WORD_END   "\\>"
#else
#define RE_WORD_START "[[:<:]]"
#define RE_WORD_END   "[[:>:]]"
#endif

struct re_out {
    char *s;
    size_t len, cap;
};

static inline void re_add(struct re_out *o, const char *s, size_t n)
{
    if (o->len + n + 1 > o->cap)
        o->s = tool_grow(o->s, o->cap = (o->len + n + 1) * 2);
    memcpy(o->s + o->len, s, n);
    o->len += n;
    o->s[o->len] = '\0';
}

static inline void re_adds(struct re_out *o, const char *s)
{
    re_add(o, s, strlen(s));
}

/* The character \c stands for, or -1. */
static inline int re_char(char c)
{
    static const char from[] = "tnrfva", to[] = "\t\n\r\f\v\a";
    const char *p = c ? strchr(from, c) : NULL;
    return p ? to[p - from] : -1;
}

/* A [...] at p, copied; what follows it. escapes: \t and \n in it are a
   tab and a newline (sed), else a \ is a \. */
static inline const char *re_bracket(struct re_out *o, const char *p, int escapes)
{
    const char *start = p++;
    if (*p == '^')
        p++;
    if (*p == ']')
        p++;
    re_add(o, start, (size_t)(p - start));
    while (*p && *p != ']') {
        if (*p == '[' && (p[1] == ':' || p[1] == '.' || p[1] == '=')) {
            const char *q = p + 2;
            while (*q && !(*q == p[1] && q[1] == ']'))
                q++;
            q += *q ? 2 : 0;
            re_add(o, p, (size_t)(q - p));
            p = q;
        } else if (escapes && *p == '\\' && (p[1] == 't' || p[1] == 'n')) {
            re_adds(o, p[1] == 't' ? "\t" : "\n");
            p += 2;
        } else {
            re_add(o, p++, 1);
        }
    }
    if (*p)
        re_add(o, p++, 1);
    return p;
}

/* pat (extended if *ere) as regcomp takes it, malloc'd; *ere may become 1.
   NULL and *why if it cannot be written so. */
static inline char *tool_regex(const char *pat, int *ere, int escapes, const char **why)
{
    int alt = 0, back = 0;
    struct re_out o = { 0 };
    for (const char *p = pat; *p;) {
        if (*p == '[') {
            p = re_bracket(&o, p, 0);
        } else if (*p == '\\' && p[1]) {
            alt |= p[1] == '|';
            back |= p[1] >= '1' && p[1] <= '9';
            p += 2;
        } else {
            p++;
        }
    }
    o.len = 0;
    re_adds(&o, "");
    int conv = !*ere && alt;            /* basic, but to be written as extended */
    if (back && (*ere || conv)) {
        *why = "\\1 does not work together with -E or \\|";
        free(o.s);
        return NULL;
    }
    int first = 1, word = 0;            /* at the start of an expression; after a word's character */
    for (const char *p = pat; *p;) {
        int was_first = first, was_word = word;
        first = word = 0;
        if (*p == '[') {
            p = re_bracket(&o, p, escapes);
            word = 1;
            continue;
        }
        if (*p != '\\' || !p[1]) {
            char c = *p++;
            word = isalnum((unsigned char)c) || c == '_' || (strchr("*+?)}", c) && was_word);
            if (*ere) {
                first = c == '(' || c == '|' || (c == '^' && was_first);
            } else if (conv) {
                if (c == '^' && was_first)
                    first = 1;
                else if (strchr("(){}|+?^", c) || (c == '*' && was_first) ||
                         (c == '$' && *p && !(*p == '\\' && (p[1] == ')' || p[1] == '|'))))
                    re_adds(&o, "\\");
            } else {
                first = c == '^' && was_first;
            }
            re_add(&o, &c, 1);
            continue;
        }
        char d = p[1];
        const char *rest = p + 2;
        int c = re_char(d);
        if (c >= 0) {
            char ch = (char)c;
            re_add(&o, &ch, 1);
        } else if (strchr("wWsS", d)) {
            re_adds(&o, d == 'w' ? "[[:alnum:]_]" : d == 'W' ? "[^[:alnum:]_]"
                        : d == 's' ? "[[:space:]]" : "[^[:space:]]");
            word = d == 'w';
        } else if (d == '<' || d == '>') {
            re_adds(&o, d == '<' ? RE_WORD_START : RE_WORD_END);
            word = was_word;
        } else if (d == 'b') {
            /* regcomp knows the two ends of a word apart: which one it is
               can be told where a word begins or ends in the pattern */
            const char *close = *ere ? ")|" : "", *n = rest;
            int end = !*n || (*ere ? strchr(close, *n) != NULL
                                   : *n == '\\' && (n[1] == ')' || n[1] == '|'));
            int next_word = isalnum((unsigned char)*n) || *n == '_' || *n == '[' ||
                            (*ere ? *n == '(' : *n == '\\' && n[1] == '(') ||
                            (*n == '\\' && n[1] == 'w');
            if (!was_first && !end && next_word == was_word) {
                *why = "\\b is not understood here: write \\< or \\>";
                free(o.s);
                return NULL;
            }
            re_adds(&o, was_first || (!end && next_word) ? RE_WORD_START : RE_WORD_END);
            word = was_word;
        } else if (d == 'B') {
            *why = "\\B is not supported";
            free(o.s);
            return NULL;
        } else if (!*ere && (d == '+' || d == '?')) {
            if (was_first)
                re_add(&o, conv ? p : &d, conv ? 2 : 1);        /* nothing to repeat: itself */
            else
                re_adds(&o, conv ? (d == '+' ? "+" : "?") : d == '+' ? "\\{1,\\}" : "\\{0,1\\}");
            word = was_word;
        } else if (conv && strchr("(){}|", d)) {
            re_add(&o, &d, 1);
            first = d == '(' || d == '|';
            word = was_word && !first;
        } else {
            re_add(&o, p, 2);
            first = !*ere && d == '(';
            word = was_word && !first && strchr(")}", d) != NULL;
        }
        p = rest;
    }
    if (conv)
        *ere = 1;
    return o.s;
}

/* regcomp for pat as people write it: 0, or -1 and the reason in msg. */
static inline int tool_regcomp(regex_t *re, const char *pat, int ere, int escapes, int flags,
                               char *msg, size_t size)
{
    const char *why = NULL;
    char *p = tool_regex(pat, &ere, escapes, &why);
    if (!p) {
        snprintf(msg, size, "%s", why);
        return -1;
    }
    int rc = regcomp(re, p, (ere ? REG_EXTENDED : 0) | flags);
    if (rc)
        regerror(rc, re, msg, size);
    free(p);
    return rc ? -1 : 0;
}

#endif
