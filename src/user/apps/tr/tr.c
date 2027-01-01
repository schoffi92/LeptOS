/*
 * tr - change or delete characters.
 *
 *   tr [-cs] set1 set2     each character of set1 becomes the one at the
 *                          same place in set2 (its last one repeats)
 *   tr -d [-c] set1        delete the characters of set1
 *   tr -s set1             runs of one character of set1 become one
 *   tr -ds set1 set2       delete set1, then squeeze set2
 *
 *   -c  the complement of set1: every byte not in it
 *
 * Sets: characters, ranges a-z, \n \t \\ \NNN (octal), classes
 * [:alpha:] [:digit:] [:alnum:] [:upper:] [:lower:] [:space:] [:blank:]
 * [:punct:] [:print:] [:graph:] [:cntrl:] [:xdigit:], and [c*N] (c N
 * times; [c*] in set2: as many as set1 needs). Bytes, not UTF-8.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

struct set {
    unsigned char c[4096];
    int n;
    int fill_at;            /* [c*] in set2: where it goes, or -1 */
};

static void add(struct set *s, int c)
{
    if (s->n < (int)sizeof s->c)
        s->c[s->n++] = (unsigned char)c;
}

static int escape(const char **p)
{
    const char *s = *p;
    if (*s != '\\' || !s[1]) {
        *p = s + 1;
        return (unsigned char)*s;
    }
    s++;
    int c;
    if (*s >= '0' && *s <= '7') {
        c = 0;
        for (int k = 0; k < 3 && *s >= '0' && *s <= '7'; k++)
            c = c * 8 + (*s++ - '0');
        *p = s;
        return c & 0xFF;
    }
    switch (*s) {
    case 'n': c = '\n'; break;
    case 't': c = '\t'; break;
    case 'r': c = '\r'; break;
    case 'a': c = '\a'; break;
    case 'b': c = '\b'; break;
    case 'f': c = '\f'; break;
    case 'v': c = '\v'; break;
    default: c = (unsigned char)*s; break;
    }
    *p = s + 1;
    return c;
}

static int class_has(const char *name, int c)
{
    if (!strcmp(name, "alpha")) return isalpha(c);
    if (!strcmp(name, "digit")) return isdigit(c);
    if (!strcmp(name, "alnum")) return isalnum(c);
    if (!strcmp(name, "upper")) return isupper(c);
    if (!strcmp(name, "lower")) return islower(c);
    if (!strcmp(name, "space")) return isspace(c);
    if (!strcmp(name, "blank")) return c == ' ' || c == '\t';
    if (!strcmp(name, "punct")) return ispunct(c);
    if (!strcmp(name, "print")) return isprint(c);
    if (!strcmp(name, "graph")) return isgraph(c);
    if (!strcmp(name, "cntrl")) return iscntrl(c);
    if (!strcmp(name, "xdigit")) return isxdigit(c);
    return -1;
}

static void parse(const char *p, struct set *s, int is_set2)
{
    s->n = 0;
    s->fill_at = -1;
    while (*p) {
        if (p[0] == '[' && p[1] == ':') {
            const char *end = strstr(p + 2, ":]");
            if (end) {
                char name[16] = { 0 };
                size_t len = (size_t)(end - p - 2);
                if (len < sizeof name) {
                    memcpy(name, p + 2, len);
                    if (class_has(name, 'a') >= 0) {
                        for (int c = 0; c < 256; c++)
                            if (class_has(name, c))
                                add(s, c);
                        p = end + 2;
                        continue;
                    }
                }
                fprintf(stderr, "tr: invalid character class '%s'\n", name);
                exit(1);
            }
        }
        if (p[0] == '[' && p[1] && (p[1] == '\\' || p[2] == '*')) {
            /* [c*N] or [c*] */
            const char *q = p + 1;
            int c = escape(&q);
            if (*q == '*') {
                q++;
                char *end;
                long times = strtol(q, &end, *q == '0' ? 8 : 10);
                if (*end == ']') {
                    if (end == q) {
                        if (is_set2)
                            s->fill_at = s->n;
                        add(s, c);
                    } else {
                        for (long k = 0; k < times; k++)
                            add(s, c);
                    }
                    p = end + 1;
                    continue;
                }
            }
        }
        int c = escape(&p);
        if (p[0] == '-' && p[1]) {
            p++;
            int hi = escape(&p);
            if (hi < c) {
                fprintf(stderr, "tr: range-endpoints of '%c-%c' are in reverse order\n", c, hi);
                exit(1);
            }
            for (int k = c; k <= hi; k++)
                add(s, k);
            continue;
        }
        add(s, c);
    }
}

int main(int argc, char **argv)
{
    tool_name = "tr";
    int opt_c = 0, opt_d = 0, opt_s = 0;
    int c;
    while ((c = getopt(argc, argv, "cCds")) != -1) {
        switch (c) {
        case 'c': case 'C': opt_c = 1; break;
        case 'd': opt_d = 1; break;
        case 's': opt_s = 1; break;
        default: goto usage;
        }
    }
    int nsets = argc - optind;
    if (nsets < 1 || nsets > 2 || (opt_d && !opt_s && nsets != 1) || (!opt_d && !opt_s && nsets != 2)
        || (opt_d && opt_s && nsets != 2)) {
    usage:
        fprintf(stderr, "usage: tr [-cs] set1 set2 | tr -d [-c] set1 | tr -s set1 | tr -ds set1 set2\n");
        return 1;
    }

    static struct set s1, s2;
    parse(argv[optind], &s1, 0);
    if (nsets == 2)
        parse(argv[optind + 1], &s2, 1);

    /* set1 as the list of bytes it stands for, in order */
    unsigned char in1[256];
    int n1 = 0;
    unsigned char member[256] = { 0 };
    for (int i = 0; i < s1.n; i++)
        member[s1.c[i]] = 1;
    if (opt_c) {
        for (int k = 0; k < 256; k++)
            if (!member[k])
                in1[n1++] = (unsigned char)k;
        memset(member, 0, sizeof member);
        for (int i = 0; i < n1; i++)
            member[in1[i]] = 1;
    } else {
        for (int i = 0; i < s1.n && n1 < 256; i++)
            in1[n1++] = s1.c[i];
    }

    int map[256];
    for (int k = 0; k < 256; k++)
        map[k] = k;
    unsigned char squeeze[256] = { 0 };
    if (!opt_d && nsets == 2) {
        /* [c*]: as many as make set2 as long as set1 */
        if (s2.fill_at >= 0 && s2.n < n1) {
            int extra = n1 - s2.n;
            memmove(s2.c + s2.fill_at + extra, s2.c + s2.fill_at, (size_t)(s2.n - s2.fill_at));
            memset(s2.c + s2.fill_at, s2.c[s2.fill_at + extra], (size_t)extra);
            s2.n += extra;
        }
        if (!s2.n) {
            fprintf(stderr, "tr: when not truncating set1, string2 must be non-empty\n");
            return 1;
        }
        for (int i = 0; i < n1; i++)
            map[in1[i]] = s2.c[i < s2.n ? i : s2.n - 1];
        for (int i = 0; i < s2.n; i++)
            squeeze[s2.c[i]] = 1;
    } else if (opt_s && !opt_d) {
        memcpy(squeeze, member, sizeof squeeze);
    } else if (opt_d && opt_s) {
        for (int i = 0; i < s2.n; i++)
            squeeze[s2.c[i]] = 1;
    }

    char inbuf[8192], outbuf[8192];
    ssize_t got;
    int last = -1;
    while ((got = read(STDIN_FILENO, inbuf, sizeof inbuf)) > 0) {
        size_t o = 0;
        for (ssize_t i = 0; i < got; i++) {
            int ch = (unsigned char)inbuf[i];
            if (opt_d && member[ch])
                continue;
            ch = map[ch];
            if (opt_s && squeeze[ch] && ch == last)
                continue;
            last = ch;
            outbuf[o++] = (char)ch;
        }
        for (size_t w = 0; w < o;) {
            ssize_t r = write(STDOUT_FILENO, outbuf + w, o - w);
            if (r <= 0)
                return 1;
            w += (size_t)r;
        }
    }
    return 0;
}
