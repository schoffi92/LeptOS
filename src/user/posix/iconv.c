/*
 * iconv: converting text between character sets (POSIX). newlib declares
 * it but, built for a new system, has none.
 *
 * A small one: every conversion goes through Unicode code points, read
 * from one of a few sets and written to another --
 *   UTF-8, US-ASCII, ISO-8859-1 (Latin-1), windows-1252 (CP1252),
 *   UTF-16 / UTF-16BE / UTF-16LE, UTF-32 / UCS-4 (BE / LE too).
 * Names are matched ignoring case, '-' and '_' ("utf8" = "UTF-8").
 * UTF-16 and UTF-32 without an order are read big-endian unless a byte
 * order mark says otherwise, and written big-endian, without a mark.
 *
 * A suffix "//TRANSLIT" on the target writes '?' for a character it
 * cannot hold; "//IGNORE" leaves it out. Without either, that character
 * stops the conversion with EILSEQ, as POSIX says. (Programs reading web
 * pages decode them with their own code: NetSurf uses this for form data
 * and its built-in font.)
 */
#include <ctype.h>
#include <errno.h>
#include <iconv.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum cs { CS_UTF8, CS_ASCII, CS_LATIN1, CS_CP1252, CS_UTF16BE, CS_UTF16LE, CS_UTF16,
          CS_UTF32BE, CS_UTF32LE, CS_UTF32 };

struct conv {
    enum cs from, to;
    int bad;                    /* what to do with what `to` cannot hold */
#define BAD_FAIL 0
#define BAD_SUBST 1             /* //TRANSLIT: write '?' */
#define BAD_SKIP 2              /* //IGNORE */
    int little;                 /* reading UTF-16/32: a byte order mark said little-endian */
    int started;                /* reading UTF-16/32: past the first character */
};

/* windows-1252's 0x80..0x9F (0: not a character). The rest is Latin-1. */
static const uint16_t cp1252[32] = {
    0x20AC, 0, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
    0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0, 0x017D, 0,
    0, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
    0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0, 0x017E, 0,
};

/* The set named name; its suffix, if any, in *bad. -1: not one we know. */
static int lookup(const char *name, int *bad)
{
    static const struct { const char *name; enum cs cs; } names[] = {
        { "UTF8", CS_UTF8 }, { "ASCII", CS_ASCII }, { "USASCII", CS_ASCII },
        { "ANSIX3.41968", CS_ASCII }, { "646", CS_ASCII },
        { "ISO88591", CS_LATIN1 }, { "LATIN1", CS_LATIN1 }, { "L1", CS_LATIN1 },
        { "ISO885911987", CS_LATIN1 },
        { "CP1252", CS_CP1252 }, { "WINDOWS1252", CS_CP1252 },
        { "UTF16", CS_UTF16 }, { "UTF16BE", CS_UTF16BE }, { "UTF16LE", CS_UTF16LE },
        { "UCS2", CS_UTF16 }, { "UCS2BE", CS_UTF16BE }, { "UCS2LE", CS_UTF16LE },
        { "UTF32", CS_UTF32 }, { "UTF32BE", CS_UTF32BE }, { "UTF32LE", CS_UTF32LE },
        { "UCS4", CS_UTF32 }, { "UCS4BE", CS_UTF32BE }, { "UCS4LE", CS_UTF32LE },
        { "UCS4INTERNAL", CS_UTF32LE },     /* this machine's order: x86 is little-endian */
    };
    char key[32];
    size_t n = 0;
    *bad = BAD_FAIL;
    for (const char *p = name; *p; p++) {
        if (p[0] == '/' && p[1] == '/') {
            if (!strcasecmp(p + 2, "TRANSLIT")) *bad = BAD_SUBST;
            else if (!strcasecmp(p + 2, "IGNORE")) *bad = BAD_SKIP;
            else if (p[2]) return -1;
            break;
        }
        if (*p == '-' || *p == '_') continue;
        if (n + 1 >= sizeof key) return -1;
        key[n++] = (char)toupper((unsigned char)*p);
    }
    key[n] = 0;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(key, names[i].name))
            return names[i].cs;
    return -1;
}

iconv_t iconv_open(const char *to, const char *from)
{
    int bad_to, bad_from;
    int t = to ? lookup(to, &bad_to) : -1;
    int f = from ? lookup(from, &bad_from) : -1;
    if (t < 0 || f < 0) {
        errno = EINVAL;
        return (iconv_t)-1;
    }
    struct conv *c = calloc(1, sizeof *c);
    if (!c) {
        errno = ENOMEM;
        return (iconv_t)-1;
    }
    c->from = (enum cs)f;
    c->to = (enum cs)t;
    c->bad = bad_to;
    return c;
}

int iconv_close(iconv_t cd)
{
    if (cd == (iconv_t)-1 || !cd) {
        errno = EBADF;
        return -1;
    }
    free(cd);
    return 0;
}

/* Read one character from in[0..len). Returns the bytes it took (and the
   code point in *cp: NOCHAR for a byte order mark, which is no text), 0 if
   the input stops in the middle of one, -1 if the bytes are not a
   character in that set. */
#define NOCHAR 0xFFFFFFFFu
static int get(struct conv *c, const unsigned char *in, size_t len, uint32_t *cp)
{
    switch (c->from) {
    case CS_ASCII:
        if (in[0] > 0x7F) return -1;
        *cp = in[0];
        return 1;
    case CS_LATIN1:
        *cp = in[0];
        return 1;
    case CS_CP1252:
        if (in[0] >= 0x80 && in[0] <= 0x9F) {
            if (!cp1252[in[0] - 0x80]) return -1;
            *cp = cp1252[in[0] - 0x80];
        } else
            *cp = in[0];
        return 1;
    case CS_UTF8: {
        unsigned char b = in[0];
        int n;
        uint32_t v, min;
        if (b < 0x80) { *cp = b; return 1; }
        else if ((b & 0xE0) == 0xC0) { n = 2; v = b & 0x1F; min = 0x80; }
        else if ((b & 0xF0) == 0xE0) { n = 3; v = b & 0x0F; min = 0x800; }
        else if ((b & 0xF8) == 0xF0) { n = 4; v = b & 0x07; min = 0x10000; }
        else return -1;
        for (int i = 1; i < n; i++) {
            if ((size_t)i >= len) return 0;
            if ((in[i] & 0xC0) != 0x80) return -1;
            v = v << 6 | (in[i] & 0x3F);
        }
        if (v < min || v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return -1;
        *cp = v;
        return n;
    }
    case CS_UTF16: case CS_UTF16BE: case CS_UTF16LE: {
        int skip = 0;
        if (len < 2) return 0;
        int little = c->from == CS_UTF16LE || (c->from == CS_UTF16 && c->little);
        if (c->from == CS_UTF16 && !c->started) {
            c->started = 1;
            if (in[0] == 0xFF && in[1] == 0xFE) { c->little = little = 1; skip = 2; }
            else if (in[0] == 0xFE && in[1] == 0xFF) skip = 2;
            if (skip) { *cp = NOCHAR; return skip; }
        }
        uint32_t u = little ? (uint32_t)(in[0] | in[1] << 8) : (uint32_t)(in[0] << 8 | in[1]);
        if (u >= 0xDC00 && u <= 0xDFFF) return -1;
        if (u >= 0xD800 && u <= 0xDBFF) {
            if (len < 4) return 0;
            uint32_t l = little ? (uint32_t)(in[2] | in[3] << 8) : (uint32_t)(in[2] << 8 | in[3]);
            if (l < 0xDC00 || l > 0xDFFF) return -1;
            *cp = 0x10000 + ((u - 0xD800) << 10) + (l - 0xDC00);
            return 4;
        }
        *cp = u;
        return 2;
    }
    case CS_UTF32: case CS_UTF32BE: case CS_UTF32LE: {
        int skip = 0;
        if (len < 4) return 0;
        int little = c->from == CS_UTF32LE || (c->from == CS_UTF32 && c->little);
        if (c->from == CS_UTF32 && !c->started) {
            c->started = 1;
            if (in[0] == 0xFF && in[1] == 0xFE && in[2] == 0 && in[3] == 0) { c->little = little = 1; skip = 4; }
            else if (in[0] == 0 && in[1] == 0 && in[2] == 0xFE && in[3] == 0xFF) skip = 4;
            if (skip) { *cp = NOCHAR; return skip; }
        }
        uint32_t v = little ? (uint32_t)in[0] | (uint32_t)in[1] << 8 | (uint32_t)in[2] << 16 | (uint32_t)in[3] << 24
                            : (uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | in[3];
        if (v > 0x10FFFF || (v >= 0xD800 && v <= 0xDFFF)) return -1;
        *cp = v;
        return 4;
    }
    }
    return -1;
}

/* Write cp into out[0..cap). Returns the bytes written, 0 if they do not
   fit, -1 if the set cannot hold cp. */
static int put(enum cs to, uint32_t cp, unsigned char *out, size_t cap)
{
    switch (to) {
    case CS_ASCII:
    case CS_LATIN1:
        if (cp > (to == CS_ASCII ? 0x7Fu : 0xFFu)) return -1;
        if (cap < 1) return 0;
        out[0] = (unsigned char)cp;
        return 1;
    case CS_CP1252:
        if (cp >= 0x80 && cp <= 0x9F) return -1;
        if (cp > 0xFF) {
            int i;
            for (i = 0; i < 32 && cp1252[i] != cp; i++) ;
            if (i == 32) return -1;
            cp = 0x80 + (uint32_t)i;
        }
        if (cap < 1) return 0;
        out[0] = (unsigned char)cp;
        return 1;
    case CS_UTF8:
        if (cp < 0x80) {
            if (cap < 1) return 0;
            out[0] = (unsigned char)cp;
            return 1;
        } else if (cp < 0x800) {
            if (cap < 2) return 0;
            out[0] = (unsigned char)(0xC0 | cp >> 6);
            out[1] = (unsigned char)(0x80 | (cp & 0x3F));
            return 2;
        } else if (cp < 0x10000) {
            if (cap < 3) return 0;
            out[0] = (unsigned char)(0xE0 | cp >> 12);
            out[1] = (unsigned char)(0x80 | (cp >> 6 & 0x3F));
            out[2] = (unsigned char)(0x80 | (cp & 0x3F));
            return 3;
        }
        if (cap < 4) return 0;
        out[0] = (unsigned char)(0xF0 | cp >> 18);
        out[1] = (unsigned char)(0x80 | (cp >> 12 & 0x3F));
        out[2] = (unsigned char)(0x80 | (cp >> 6 & 0x3F));
        out[3] = (unsigned char)(0x80 | (cp & 0x3F));
        return 4;
    case CS_UTF16: case CS_UTF16BE: case CS_UTF16LE: {
        uint16_t u[2];
        int n = 1;
        if (cp >= 0x10000) {
            u[0] = (uint16_t)(0xD800 + ((cp - 0x10000) >> 10));
            u[1] = (uint16_t)(0xDC00 + ((cp - 0x10000) & 0x3FF));
            n = 2;
        } else
            u[0] = (uint16_t)cp;
        if (cap < (size_t)n * 2) return 0;
        for (int i = 0; i < n; i++) {
            unsigned char hi = (unsigned char)(u[i] >> 8), lo = (unsigned char)u[i];
            out[2 * i] = to == CS_UTF16LE ? lo : hi;
            out[2 * i + 1] = to == CS_UTF16LE ? hi : lo;
        }
        return n * 2;
    }
    case CS_UTF32: case CS_UTF32BE: case CS_UTF32LE:
        if (cap < 4) return 0;
        for (int i = 0; i < 4; i++) {
            unsigned char b = (unsigned char)(cp >> (8 * (3 - i)));
            out[to == CS_UTF32LE ? 3 - i : i] = b;
        }
        return 4;
    }
    return -1;
}

size_t iconv(iconv_t cd, char **__restrict inbuf, size_t *__restrict inleft,
             char **__restrict outbuf, size_t *__restrict outleft)
{
    struct conv *c = cd;
    if (cd == (iconv_t)-1 || !c) {
        errno = EBADF;
        return (size_t)-1;
    }
    if (!inbuf || !*inbuf) {            /* back to the initial state */
        c->started = c->little = 0;
        return 0;
    }
    size_t lossy = 0;
    while (*inleft) {
        uint32_t cp;
        int took = get(c, (const unsigned char *)*inbuf, *inleft, &cp);
        if (took == 0) { errno = EINVAL; return (size_t)-1; }
        if (took < 0) { errno = EILSEQ; return (size_t)-1; }
        int wrote = 0;
        if (cp != NOCHAR) {
            wrote = put(c->to, cp, (unsigned char *)*outbuf, *outleft);
            int lost = wrote < 0;               /* the target cannot hold cp */
            if (lost && c->bad == BAD_FAIL) { errno = EILSEQ; return (size_t)-1; }
            if (lost && c->bad == BAD_SUBST)
                wrote = put(c->to, '?', (unsigned char *)*outbuf, *outleft);
            if (wrote == 0) { errno = E2BIG; return (size_t)-1; }   /* no room: nothing taken */
            if (wrote < 0) wrote = 0;                               /* //IGNORE */
            lossy += (size_t)lost;
        }
        *outbuf += wrote;
        *outleft -= (size_t)wrote;
        *inbuf += took;
        *inleft -= (size_t)took;
    }
    return lossy;
}
