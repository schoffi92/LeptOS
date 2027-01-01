/*
 * hyphen.c - where a word may be divided: Liang's method, as in TeX.
 *
 * A pattern is a piece of a word with numbers between its letters: "hy3ph"
 * says 3 for the place before the p. Every pattern found in the word gives
 * its numbers; at each place the highest counts, and an odd one allows the
 * hyphen. The patterns are hyph-utf8's text files, a pattern a line, read
 * once a language and kept (as they are, with a table to find them by
 * their letters).
 */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tl_internal.h"

#define DIR_DEFAULT "/usr/share/hyph"
#define WORD_MAX    64                  /* characters */

/* By a language's first two letters; the least letters before and after a
   hyphen, as TeX sets them. */
static const struct { char lang[3]; const char *file; int left, right; } languages[] = {
    { "en", "hyph-en-us", 2, 3 }, { "hu", "hyph-hu", 2, 2 }, { "de", "hyph-de-1996", 2, 2 },
};
#define NLANG (sizeof languages / sizeof *languages)

struct table {
    int tried;
    char *text, *extra;                 /* the patterns, the exceptions */
    uint32_t *slot;                     /* where a pattern begins in text, plus 1 */
    uint32_t mask;
    size_t longest;                     /* letters, in bytes */
};
static struct table tables[NLANG];
static char *dir;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int is_digit(char c) { return c >= '0' && c <= '9'; }

static uint32_t hash_more(uint32_t h, char c) { return (h ^ (uint8_t)c) * 16777619u; }
#define HASH_START 2166136261u

static char *read_text(const char *name, const char *suffix)
{
    char path[512];
    if (snprintf(path, sizeof path, "%s/%s%s", dir ? dir : DIR_DEFAULT, name, suffix) >= (int)sizeof path)
        return NULL;
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    long n = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    char *s = n >= 0 && n < 8 * 1024 * 1024 ? malloc((size_t)n + 1) : NULL;
    if (s) {
        rewind(f);
        s[fread(s, 1, (size_t)n, f)] = '\0';
    }
    fclose(f);
    return s;
}

static void load(struct table *t, const char *name)
{
    t->tried = 1;
    t->text = read_text(name, ".pat.txt");
    t->extra = read_text(name, ".hyp.txt");
    if (!t->text)
        return;
    size_t lines = 1, size = 1024;
    for (const char *p = t->text; *p; p++)
        lines += *p == '\n';
    while (size < lines * 2)
        size *= 2;
    t->slot = calloc(size, sizeof *t->slot);
    t->mask = (uint32_t)size - 1;
    if (!t->slot) {
        free(t->text);
        t->text = NULL;
        return;
    }
    for (const char *p = t->text; *p;) {
        const char *start = p;
        uint32_t h = HASH_START;
        size_t len = 0;
        for (; *p && *p != '\n' && *p != '\r'; p++)
            if (!is_digit(*p)) {
                h = hash_more(h, *p);
                len++;
            }
        while (*p == '\n' || *p == '\r')
            p++;
        if (!len)
            continue;
        t->longest = len > t->longest ? len : t->longest;
        while (t->slot[h & t->mask])
            h++;
        t->slot[h & t->mask] = (uint32_t)(start - t->text) + 1;
    }
}

/* The pattern whose letters are s[0..n), or NULL. */
static const char *find(const struct table *t, uint32_t h, const char *s, size_t n)
{
    for (; t->slot[h & t->mask]; h++) {
        const char *p = t->text + t->slot[h & t->mask] - 1, *q = p;
        size_t i = 0;
        for (; *q && *q != '\n' && *q != '\r'; q++) {
            if (is_digit(*q))
                continue;
            if (i == n || *q != s[i])
                break;
            i++;
        }
        if (i == n && (!*q || *q == '\n' || *q == '\r'))
            return p;
    }
    return NULL;
}

/* The word among the exceptions ("as-so-ciate"): its hyphens. */
static int exception(const struct table *t, const char *w, size_t n, uint8_t *at)
{
    for (const char *p = t->extra; p && *p;) {
        size_t i = 0;
        memset(at, 0, n + 1);
        for (; *p && *p != '\n' && *p != '\r'; p++) {
            if (*p == '-')
                at[i <= n ? i : n] = 1;
            else if (i <= n)
                i = i < n && w[i] == *p ? i + 1 : n + 1;
        }
        if (i == n)
            return 1;
        while (*p == '\n' || *p == '\r')
            p++;
    }
    return 0;
}

void tl_hyphen_dir(const char *path)
{
    pthread_mutex_lock(&lock);
    free(dir);
    dir = path ? strdup(path) : NULL;
    for (size_t i = 0; i < NLANG; i++) {
        free(tables[i].text);
        free(tables[i].extra);
        free(tables[i].slot);
        memset(&tables[i], 0, sizeof tables[i]);
    }
    pthread_mutex_unlock(&lock);
}

/* Lower case, for the letters the patterns have: not by the locale, which
   may be "C" (its towlower knows ASCII only). */
static uint32_t lower(uint32_t c)
{
    if ((c >= 'A' && c <= 'Z') || (c >= 0xC0 && c <= 0xDE && c != 0xD7))
        return c + 32;
    if (c >= 0x100 && c <= 0x17F && !(c >= 0x130 && c <= 0x138) && c != 0x149 && c != 0x178 && c != 0x17F)
        return (c >= 0x139 && c <= 0x148) || (c >= 0x179 && c <= 0x17E) ? c + (c & 1) : c | 1;
    return c;
}

static size_t encode(uint32_t c, char *o)
{
    if (c < 0x80) {
        o[0] = (char)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (char)(0xC0 | c >> 6);
        o[1] = (char)(0x80 | (c & 63));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (char)(0xE0 | c >> 12);
        o[1] = (char)(0x80 | (c >> 6 & 63));
        o[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    o[0] = (char)(0xF0 | c >> 18);
    o[1] = (char)(0x80 | (c >> 12 & 63));
    o[2] = (char)(0x80 | (c >> 6 & 63));
    o[3] = (char)(0x80 | (c & 63));
    return 4;
}

int tl_hyphenate(const char *lang, const char *word, size_t length, uint8_t *out)
{
    size_t k = 0;
    memset(out, 0, length);
    while (lang && k < NLANG && strncmp(lang, languages[k].lang, 2) != 0)
        k++;
    if (!lang || k == NLANG || (lang[0] && lang[1] && lang[2] >= 'a' && lang[2] <= 'z'))
        return -1;
    pthread_mutex_lock(&lock);
    struct table *t = &tables[k];
    if (!t->tried)
        load(t, languages[k].file);
    if (!t->text) {
        pthread_mutex_unlock(&lock);
        return -1;
    }
    /* ".word." in lower case; from[i]: the byte of the word a character of
       w comes from. */
    char w[WORD_MAX * 4 + 3];
    uint8_t level[WORD_MAX * 4 + 4] = { 0 };
    size_t start[WORD_MAX + 1], from[WORD_MAX + 1], n = 0, len = 1;
    w[0] = '.';
    int step;
    for (size_t i = 0; i < length; i += (size_t)step) {
        uint32_t c = tl_decode(word + i, word + length, &step);
        if (n == WORD_MAX) {
            pthread_mutex_unlock(&lock);
            return 0;
        }
        from[n] = i;
        start[n++] = len;
        len += encode(c == 0x2019 ? '\'' : lower(c), w + len);
    }
    w[len] = '.';
    if (!exception(t, w + 1, len - 1, level + 1)) {
        memset(level, 0, sizeof level);
        for (size_t i = 0; i <= len; i++) {
            uint32_t h = HASH_START;
            if ((w[i] & 0xC0) == 0x80)
                continue;
            for (size_t j = i; j <= len && j - i < t->longest; j++) {
                h = hash_more(h, w[j]);
                if (j < len && (w[j + 1] & 0xC0) == 0x80)
                    continue;
                const char *p = find(t, h, w + i, j - i + 1);
                size_t at = i;
                for (; p && *p && *p != '\n' && *p != '\r'; p++) {
                    if (is_digit(*p))
                        level[at] = (uint8_t)(*p - '0') > level[at] ? (uint8_t)(*p - '0') : level[at];
                    else
                        at++;
                }
            }
        }
    }
    for (size_t i = (size_t)languages[k].left; i + (size_t)languages[k].right <= n; i++)
        out[from[i]] = level[start[i]] & 1;
    pthread_mutex_unlock(&lock);
    return 0;
}
