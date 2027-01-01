/*
 * intl.c - message translation, gettext-compatible: see libintl.h.
 *
 * Catalogs are GNU .mo files, as msgfmt writes them:
 *
 *   offset 0   magic 0x950412de (in the writer's byte order; we take both)
 *          4   revision (major 0 or 1: the same layout for what we read)
 *          8   N, the number of strings
 *         12   O, where the table of original strings is
 *         16   T, where the table of translations is
 *         20   S, the size of the hash table (0: none)
 *         24   H, where the hash table is
 *
 * Each table holds N (length, offset) pairs of 32-bit numbers; a string is
 * that many bytes and a NUL. The originals are sorted (strcmp), so a key
 * can be found by binary search; the hash table, if there is one, finds it
 * faster (hashpjw, double hashing, as GNU's libintl does). A plural entry's
 * original is "msgid\0msgid_plural" and its translation is the forms one
 * after another, NUL between. A context is "ctx\004msgid". The translation
 * of "" is the header; its Plural-Forms line says how many forms there are
 * and which one a number takes: a C expression of n.
 *
 * A catalog is read whole into memory the first time its domain is used,
 * and kept. Built three ways: for native programs (lib/), for POSIX apps
 * (-DINTL_POSIX: libintl.so), and on the build machine (-DINTL_HOST:
 * tools/intl-check compares it with another reader of the same files).
 */

#ifdef INTL_HOST
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#else
#include "rat.h"
#include "fs.h"
#include "userdir.h"
#ifdef INTL_POSIX
#include <stdlib.h>
#endif
#endif
#include "libintl.h"

/* Shared with lib/intlfmt.c, not part of the library's interface. */
#define INTL_HIDDEN __attribute__((visibility("hidden")))

#define MAX_DOMAINS  16
#define NAME_MAX_LEN 40
#define DIR_MAX_LEN  160
#define CODE_MAX_LEN 24
#define MO_MAX_SIZE  (16u << 20)

/* ---- small helpers (native programs have no full C library) ---- */

static size_t slen(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static int scmp(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}

static void scopy(char *out, const char *in, size_t size)
{
    size_t i = 0;
    for (; in[i] && i + 1 < size; i++)
        out[i] = in[i];
    out[i] = '\0';
}

/* What follows prefix at the start of s, or NULL if s does not start so. */
static const char *starts(const char *s, const char *prefix)
{
    while (*prefix)
        if (*s++ != *prefix++)
            return NULL;
    return s;
}

static const char *env(const char *name)
{
#if defined(INTL_HOST) || defined(INTL_POSIX)
    return getenv(name);
#else
    return rat_getenv(name);
#endif
}

/* For intlfmt.c (the locale file's HOURS). */
INTL_HIDDEN const char *intl_env(const char *name)
{
    return env(name);
}

/* ---- reading a catalog file ---- */

/* The whole file in memory, or NULL. */
static uint8_t *read_file(const char *path, uint32_t *size)
{
#ifdef INTL_HOST
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *data = n > 0 && (unsigned long)n <= MO_MAX_SIZE ? malloc((size_t)n) : NULL;
    if (data && fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        data = NULL;
    }
    fclose(f);
    *size = (uint32_t)n;
    return data;
#else
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return NULL;
    uint8_t *data = NULL;
    if (st.size > 0 && st.size <= MO_MAX_SIZE) {
        int64_t m = sys_mmap(0, (st.size + 4095) & ~4095ull);
        if (m > 0) {
            data = (uint8_t *)m;
            uint64_t got = 0;
            while (got < st.size) {
                int64_t n = fs_read((uint32_t)h, got, data + got, st.size - got);
                if (n <= 0)
                    break;
                got += (uint64_t)n;
            }
            if (got != st.size) {
                sys_munmap((uint64_t)m, (st.size + 4095) & ~4095ull);
                data = NULL;
            }
        }
    }
    fs_close((uint32_t)h);
    *size = (uint32_t)st.size;
    return data;
#endif
}

static void free_file(uint8_t *data, uint32_t size)
{
#ifdef INTL_HOST
    (void)size;
    free(data);
#else
    sys_munmap((uint64_t)data, (size + 4095) & ~4095ull);
#endif
}

/* ---- catalogs ---- */

struct catalog {
    const uint8_t *data;
    uint32_t size;
    int swapped;                        /* written on a machine of the other byte order */
    uint32_t n, orig, trans, hsize, hoff;
    const char *plural;                 /* the plural= expression, or NULL: n != 1 */
    unsigned long nplurals;
};

static uint32_t u32(const struct catalog *c, uint32_t off)
{
    if (off > c->size - 4)
        return 0;
    const uint8_t *p = c->data + off;
    uint32_t v = p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
    if (c->swapped)
        v = v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24;
    return v;
}

/* String i of a table (orig or trans): its start, and *len its length. NULL
   if the file says something impossible. */
static const char *table_str(const struct catalog *c, uint32_t table, uint32_t i, uint32_t *len)
{
    if (i >= c->n)
        return NULL;
    uint32_t l = u32(c, table + i * 8), off = u32(c, table + i * 8 + 4);
    if (off >= c->size || l >= c->size - off || c->data[off + l] != '\0')
        return NULL;
    if (len)
        *len = l;
    return (const char *)c->data + off;
}

/* GNU's hashpjw. */
static uint32_t hash_string(const char *s)
{
    uint32_t h = 0;
    while (*s) {
        h = (h << 4) + (unsigned char)*s++;
        uint32_t g = h & 0xF0000000u;
        if (g) {
            h ^= g >> 24;
            h ^= g;
        }
    }
    return h;
}

/* The index of key among the originals, or -1. */
static int64_t find(const struct catalog *c, const char *key)
{
    if (c->hsize > 2) {
        uint32_t h = hash_string(key);
        uint32_t idx = h % c->hsize, incr = 1 + h % (c->hsize - 2);
        for (uint32_t tries = 0; tries < c->hsize; tries++) {
            uint32_t e = u32(c, c->hoff + idx * 4);
            if (e == 0)
                return -1;
            const char *s = table_str(c, c->orig, e - 1, NULL);
            if (s && scmp(s, key) == 0)
                return e - 1;
            idx = idx >= c->hsize - incr ? idx - (c->hsize - incr) : idx + incr;
        }
        return -1;
    }
    uint32_t lo = 0, hi = c->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const char *s = table_str(c, c->orig, mid, NULL);
        if (!s)
            return -1;
        int d = scmp(key, s);
        if (d == 0)
            return mid;
        if (d < 0)
            hi = mid;
        else
            lo = mid + 1;
    }
    return -1;
}

/* ---- the plural expression ---- */

/* A recursive-descent evaluator of the C subset Plural-Forms uses: n,
   numbers, ( ), ! * / % + - < > <= >= == != && || ?:. It evaluates as it
   parses (the expressions are short and have no side effects). */
struct pexpr {
    const char *p;
    unsigned long n;
    int bad;
};

static void skip_space(struct pexpr *e)
{
    while (*e->p == ' ' || *e->p == '\t')
        e->p++;
}

static int accept(struct pexpr *e, const char *tok)
{
    skip_space(e);
    size_t i = 0;
    while (tok[i] && e->p[i] == tok[i])
        i++;
    if (tok[i])
        return 0;
    /* "<" must not take the "<" of "<=", nor "!" the "!" of "!=". */
    if (!tok[1] && (tok[0] == '<' || tok[0] == '>' || tok[0] == '!' || tok[0] == '=') &&
        e->p[1] == '=')
        return 0;
    e->p += i;
    return 1;
}

static unsigned long p_cond(struct pexpr *e);

static unsigned long p_primary(struct pexpr *e)
{
    skip_space(e);
    if (accept(e, "(")) {
        unsigned long v = p_cond(e);
        if (!accept(e, ")"))
            e->bad = 1;
        return v;
    }
    if (*e->p == 'n') {
        e->p++;
        return e->n;
    }
    if (*e->p >= '0' && *e->p <= '9') {
        unsigned long v = 0;
        while (*e->p >= '0' && *e->p <= '9')
            v = v * 10 + (unsigned long)(*e->p++ - '0');
        return v;
    }
    e->bad = 1;
    return 0;
}

static unsigned long p_unary(struct pexpr *e)
{
    if (accept(e, "!"))
        return !p_unary(e);
    return p_primary(e);
}

static unsigned long p_mul(struct pexpr *e)
{
    unsigned long v = p_unary(e);
    for (;;) {
        if (accept(e, "*")) {
            v *= p_unary(e);
        } else if (accept(e, "/")) {
            unsigned long d = p_unary(e);
            v = d ? v / d : 0;
        } else if (accept(e, "%")) {
            unsigned long d = p_unary(e);
            v = d ? v % d : 0;
        } else {
            return v;
        }
    }
}

static unsigned long p_add(struct pexpr *e)
{
    unsigned long v = p_mul(e);
    for (;;) {
        if (accept(e, "+"))
            v += p_mul(e);
        else if (accept(e, "-"))
            v -= p_mul(e);
        else
            return v;
    }
}

static unsigned long p_rel(struct pexpr *e)
{
    unsigned long v = p_add(e);
    for (;;) {
        if (accept(e, "<="))
            v = v <= p_add(e);
        else if (accept(e, ">="))
            v = v >= p_add(e);
        else if (accept(e, "<"))
            v = v < p_add(e);
        else if (accept(e, ">"))
            v = v > p_add(e);
        else
            return v;
    }
}

static unsigned long p_eq(struct pexpr *e)
{
    unsigned long v = p_rel(e);
    for (;;) {
        if (accept(e, "=="))
            v = v == p_rel(e);
        else if (accept(e, "!="))
            v = v != p_rel(e);
        else
            return v;
    }
}

static unsigned long p_and(struct pexpr *e)
{
    unsigned long v = p_eq(e);
    while (accept(e, "&&")) {
        unsigned long w = p_eq(e);
        v = v && w;
    }
    return v;
}

static unsigned long p_or(struct pexpr *e)
{
    unsigned long v = p_and(e);
    while (accept(e, "||")) {
        unsigned long w = p_and(e);
        v = v || w;
    }
    return v;
}

static unsigned long p_cond(struct pexpr *e)
{
    unsigned long c = p_or(e);
    if (!accept(e, "?"))
        return c;
    unsigned long a = p_cond(e);
    if (!accept(e, ":"))
        e->bad = 1;
    unsigned long b = p_cond(e);
    return c ? a : b;
}

/* Which plural form n takes in catalog c. */
static unsigned long plural_index(const struct catalog *c, unsigned long n)
{
    if (!c->plural)
        return n != 1;
    struct pexpr e = { c->plural, n, 0 };
    unsigned long v = p_cond(&e);
    skip_space(&e);
    if (e.bad || (*e.p && *e.p != ';' && *e.p != '\n' && *e.p != '\r'))
        return n != 1;
    return c->nplurals && v >= c->nplurals ? 0 : v;     /* as GNU's libintl */
}

/* The header's Plural-Forms: "nplurals=3; plural=(n==1 ? 0 : ...);". */
static void read_header(struct catalog *c)
{
    int64_t i = find(c, "");
    const char *h = i >= 0 ? table_str(c, c->trans, (uint32_t)i, NULL) : NULL;
    while (h && *h) {
        const char *v = starts(h, "Plural-Forms:");
        if (v) {
            for (const char *p = v; *p && *p != '\n'; p++) {
                if (p != v && p[-1] != ' ' && p[-1] != '\t' && p[-1] != ';')
                    continue;                   /* only at the start of a word */
                const char *q;
                if ((q = starts(p, "nplurals="))) {
                    unsigned long n = 0;
                    for (; *q >= '0' && *q <= '9'; q++)
                        n = n * 10 + (unsigned long)(*q - '0');
                    c->nplurals = n;
                } else if ((q = starts(p, "plural="))) {
                    c->plural = q;              /* ends at ';' or the line's end */
                }
            }
            return;
        }
        while (*h && *h != '\n')
            h++;
        if (*h)
            h++;
    }
}

static int open_catalog(struct catalog *c, const char *path)
{
    uint32_t size = 0;
    uint8_t *data = read_file(path, &size);
    if (!data)
        return 0;
    struct catalog k = { .data = data, .size = size };
    uint32_t magic = size >= 28 ? u32(&k, 0) : 0;
    if (magic == 0xde120495u)
        k.swapped = 1;
    else if (magic != 0x950412deu)
        goto bad;
    if (u32(&k, 4) >> 16 > 1)
        goto bad;                       /* a major revision we do not know */
    k.n = u32(&k, 8);
    k.orig = u32(&k, 12);
    k.trans = u32(&k, 16);
    k.hsize = u32(&k, 20);
    k.hoff = u32(&k, 24);
    if (k.n > size / 16 || k.orig > size - k.n * 8 || k.trans > size - k.n * 8 ||
        k.hsize > size / 4 || (k.hsize && k.hoff > size - k.hsize * 4))
        goto bad;
    *c = k;
    read_header(c);
    return 1;
bad:
    free_file(data, size);
    return 0;
}

/* ---- domains, directories, the language ---- */

struct domain {
    char name[NAME_MAX_LEN];
    char dir[DIR_MAX_LEN];              /* bindtextdomain's, or "" */
    int tried;                          /* looked for its catalog (with this language) */
    int have;                           /* and found it */
    struct catalog cat;
};

static struct domain domains[MAX_DOMAINS];
static int ndomains;
static char current[NAME_MAX_LEN] = "messages";
static char language[CODE_MAX_LEN];     /* "" until worked out */
static int language_set;                /* intl_set_language's */
/* Raised when the language changes: lib/intlfmt.c reloads its rules. */
INTL_HIDDEN unsigned intl_generation;

static struct domain *domain_of(const char *name, int make)
{
    for (int i = 0; i < ndomains; i++)
        if (scmp(domains[i].name, name) == 0)
            return &domains[i];
    if (!make || slen(name) >= NAME_MAX_LEN || !name[0])
        return NULL;
    struct domain *d = &domains[ndomains < MAX_DOMAINS ? ndomains++ : MAX_DOMAINS - 1];
    scopy(d->name, name, sizeof d->name);
    d->dir[0] = '\0';
    d->tried = d->have = 0;
    return d;
}

/* "de_DE.UTF-8", "de_DE:fr" -> "de_DE"; 0 if it is not a language. */
static int code_from(const char *s, char *out, size_t size)
{
    size_t k = 0;
    for (; s[k] && s[k] != ':' && s[k] != '.' && s[k] != '@' && k + 1 < size; k++) {
        char c = s[k];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return 0;
        out[k] = c;
    }
    out[k] = '\0';
    return k > 0 && scmp(out, "C") != 0 && scmp(out, "POSIX") != 0;
}

const char *intl_language(void)
{
    if (language[0])
        return language;
    const char *l = env("LANGUAGE");
    if (l && code_from(l, language, sizeof language))
        return language;
#ifdef INTL_HOST
    l = env("LANG");
    if (!l || !code_from(l, language, sizeof language))
        scopy(language, "en_US", sizeof language);
#else
    user_lang(env("LOCALAPPDATA"), env("LANG"), language, sizeof language);
#endif
    return language;
}

void intl_set_language(const char *code)
{
    language[0] = '\0';
    language_set = code && code_from(code, language, sizeof language);
    if (!language_set)
        language[0] = '\0';
    for (int i = 0; i < ndomains; i++)
        domains[i].tried = domains[i].have = 0;     /* (their memory is not given back) */
    intl_generation++;
}

/* <dir>/<code>/LC_MESSAGES/<domain>.mo */
static int try_load(struct domain *d, const char *code)
{
    char path[DIR_MAX_LEN + CODE_MAX_LEN + NAME_MAX_LEN + 24];
    const char *parts[] = { d->dir[0] ? d->dir : INTL_DEFAULT_DIR, "/", code, "/LC_MESSAGES/",
                            d->name, ".mo" };
    size_t k = 0;
    for (size_t i = 0; i < sizeof parts / sizeof parts[0]; i++)
        for (const char *s = parts[i]; *s && k + 1 < sizeof path; s++)
            path[k++] = *s;
    path[k] = '\0';
    return open_catalog(&d->cat, path);
}

static const struct catalog *catalog_of(const char *name)
{
    struct domain *d = domain_of(name ? name : current, 1);
    if (!d)
        return NULL;
    if (!d->tried) {
        d->tried = 1;
        const char *lang = intl_language();
        char base[CODE_MAX_LEN];
        size_t k = 0;
        while (lang[k] && lang[k] != '_' && k + 1 < sizeof base) {
            base[k] = lang[k];
            k++;
        }
        base[k] = '\0';
        d->have = try_load(d, lang) || (lang[k] == '_' && try_load(d, base));
    }
    return d->have ? &d->cat : NULL;
}

/* ---- the API ---- */

/* The translation of key in domain (NULL: the current one), or NULL; *len
   its length (all the plural forms, for a plural entry). */
static const char *lookup(const char *domain, const char *key, uint32_t *len)
{
    const struct catalog *c = catalog_of(domain);
    if (!c)
        return NULL;
    int64_t i = find(c, key);
    if (i < 0)
        return NULL;
    const char *t = table_str(c, c->trans, (uint32_t)i, len);
    return t && t[0] ? t : NULL;
}

char *dcgettext(const char *domain, const char *msgid, int category)
{
    (void)category;
    const char *t = lookup(domain, msgid, NULL);
    return (char *)(t ? t : msgid);
}

char *dgettext(const char *domain, const char *msgid)
{
    return dcgettext(domain, msgid, LC_MESSAGES);
}

char *gettext(const char *msgid)
{
    return dcgettext(NULL, msgid, LC_MESSAGES);
}

static const char *plural_of(const char *domain, const char *key, const char *msgid,
                             const char *msgid_plural, unsigned long n)
{
    uint32_t len;
    const char *t = lookup(domain, key, &len);
    if (t) {
        const struct catalog *c = catalog_of(domain);
        unsigned long k = plural_index(c, n);
        const char *p = t, *end = t + len;
        for (; k > 0 && p < end; k--)
            p += slen(p) + 1;
        if (p < end)
            return p;
    }
    return n == 1 ? msgid : msgid_plural;
}

char *dcngettext(const char *domain, const char *msgid, const char *msgid_plural,
                 unsigned long n, int category)
{
    (void)category;
    if (!msgid || !msgid_plural)
        return (char *)(n == 1 ? msgid : msgid_plural);
    return (char *)plural_of(domain, msgid, msgid, msgid_plural, n);
}

char *dngettext(const char *domain, const char *msgid, const char *msgid_plural, unsigned long n)
{
    return dcngettext(domain, msgid, msgid_plural, n, LC_MESSAGES);
}

char *ngettext(const char *msgid, const char *msgid_plural, unsigned long n)
{
    return dcngettext(NULL, msgid, msgid_plural, n, LC_MESSAGES);
}

const char *intl_pgettext(const char *domain, const char *key, const char *msgid)
{
    const char *t = lookup(domain, key, NULL);
    return t ? t : msgid;
}

const char *intl_npgettext(const char *domain, const char *key, const char *msgid,
                           const char *msgid_plural, unsigned long n)
{
    return plural_of(domain, key, msgid, msgid_plural, n);
}

char *textdomain(const char *domain)
{
    if (domain) {
        if (!domain[0])
            scopy(current, "messages", sizeof current);
        else if (slen(domain) < NAME_MAX_LEN)
            scopy(current, domain, sizeof current);
    }
    return current;
}

char *bindtextdomain(const char *domain, const char *dirname)
{
    struct domain *d = domain ? domain_of(domain, dirname != NULL) : NULL;
    if (!d)
        return (char *)INTL_DEFAULT_DIR;
    if (dirname && slen(dirname) < DIR_MAX_LEN && scmp(d->dir, dirname) != 0) {
        scopy(d->dir, dirname, sizeof d->dir);
        d->tried = d->have = 0;
    }
    return d->dir[0] ? d->dir : (char *)INTL_DEFAULT_DIR;
}

char *bind_textdomain_codeset(const char *domain, const char *codeset)
{
    (void)domain;
    (void)codeset;
    return (char *)"UTF-8";
}
