/*
 * objfile.h - reading object files, shared libraries and archives: the
 * symbols of one, the members of the other (ar, leptos-cc).
 *
 * Header only, on files already in memory; every offset in them is
 * checked, a damaged file reads as one with fewer symbols. x86-64 ELF
 * files only, the ones LeptOS has.
 */

#ifndef OBJFILE_H
#define OBJFILE_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum obj_kind { OBJ_DEFINED, OBJ_UNDEFINED, OBJ_WEAK_UNDEFINED };
typedef void obj_symbol_fn(void *ctx, const char *name, enum obj_kind kind);

static inline uint64_t obj_le(const uint8_t *p, int n)
{
    uint64_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

/* An x86-64 ELF file? Its type: 1 an object, 2 a program, 3 a shared
   object; else 0. */
static inline int obj_type(const uint8_t *d, size_t n)
{
    if (n < 64 || memcmp(d, "\177ELF\2\1", 6) || obj_le(d + 18, 2) != 62)
        return 0;
    return (int)obj_le(d + 16, 2);
}

/* Calls fn for each global or weak symbol: of an object file its symbol
   table's (dynamic 0), of a shared library what it exports and asks for
   (dynamic 1). */
static inline void obj_symbols(const uint8_t *d, size_t n, int dynamic, obj_symbol_fn *fn, void *ctx)
{
    if (!obj_type(d, n))
        return;
    uint64_t shoff = obj_le(d + 40, 8), shnum = obj_le(d + 60, 2);
    if (obj_le(d + 58, 2) != 64 || shoff > n || shnum > (n - shoff) / 64)
        return;
    for (uint64_t i = 0; i < shnum; i++) {
        const uint8_t *sh = d + shoff + i * 64;
        if (obj_le(sh + 4, 4) != (dynamic ? 11u : 2u))      /* SHT_DYNSYM, SHT_SYMTAB */
            continue;
        uint64_t off = obj_le(sh + 24, 8), size = obj_le(sh + 32, 8), link = obj_le(sh + 40, 4);
        if (off > n || size > n - off || link >= shnum)
            continue;
        const uint8_t *st = d + shoff + link * 64;
        uint64_t soff = obj_le(st + 24, 8), ssize = obj_le(st + 32, 8);
        if (soff > n || ssize > n - soff || !ssize || d[soff + ssize - 1])
            continue;                                       /* (names must end inside it) */
        for (uint64_t k = 1; k < size / 24; k++) {
            const uint8_t *sym = d + off + k * 24;
            uint64_t name = obj_le(sym, 4);
            int bind = sym[4] >> 4, shndx = (int)obj_le(sym + 6, 2);
            if ((bind != 1 && bind != 2 && bind != 10) || name >= ssize || !d[soff + name])
                continue;                                   /* global, weak, unique */
            fn(ctx, (const char *)d + soff + name,
               shndx ? OBJ_DEFINED : bind == 2 ? OBJ_WEAK_UNDEFINED : OBJ_UNDEFINED);
        }
    }
}

/* ---- archives (.a) ---- */

struct ar_member {
    char *name;                 /* malloc'ed */
    const uint8_t *data;
    size_t size;
    unsigned mode;
};

struct ar_reader {
    const uint8_t *d;
    size_t n, at;
    const uint8_t *names;       /* the "//" member: GNU's long names */
    size_t names_n;
};

/* Is it an archive? Then r is ready for ar_next. */
static inline int ar_begin(struct ar_reader *r, const uint8_t *d, size_t n)
{
    memset(r, 0, sizeof *r);
    r->d = d;
    r->n = n;
    r->at = 8;
    return n >= 8 && !memcmp(d, "!<arch>\n", 8);
}

static inline size_t ar_number(const uint8_t *p, int len, int base)
{
    size_t v = 0;
    for (; len && *p >= '0' && *p < '0' + base; p++, len--)
        v = v * (size_t)base + (size_t)(*p - '0');
    return v;
}

/* The next member that is a file (not the index, nor the long names):
   1, 0 at the end, -1 when the archive is damaged. */
static inline int ar_next(struct ar_reader *r, struct ar_member *m)
{
    for (;;) {
        if (r->at >= r->n)
            return 0;
        if (r->n - r->at < 60)
            return -1;
        const uint8_t *h = r->d + r->at;
        size_t size = ar_number(h + 48, 10, 10), at = r->at + 60;
        if (h[58] != '`' || h[59] != '\n' || size > r->n - at)
            return -1;
        r->at = at + size + (size & 1);

        if (!memcmp(h, "// ", 3)) {
            r->names = r->d + at;
            r->names_n = size;
            continue;
        }
        if (!memcmp(h, "/ ", 2) || !memcmp(h, "/SYM64/ ", 8) || !memcmp(h, "__.SYMDEF", 9))
            continue;

        const uint8_t *name = h;
        size_t len = 0;
        if (h[0] == '/' && h[1] >= '0' && h[1] <= '9') {        /* GNU: at an offset in "//" */
            size_t off = ar_number(h + 1, 15, 10);
            if (off >= r->names_n)
                return -1;
            name = r->names + off;
            while (off + len < r->names_n && name[len] != '\n')
                len++;
            if (len && name[len - 1] == '/')
                len--;
        } else if (!memcmp(h, "#1/", 3)) {                      /* BSD: before the data */
            len = ar_number(h + 3, 13, 10);
            if (len > size)
                return -1;
            name = r->d + at;
            at += len;
            size -= len;
            while (len && !name[len - 1])
                len--;
        } else {
            for (len = 16; len && h[len - 1] == ' '; len--)
                ;
            if (len && h[len - 1] == '/')
                len--;
        }
        if (!len || memchr(name, 0, len) || !(m->name = malloc(len + 1)))
            return -1;
        memcpy(m->name, name, len);
        m->name[len] = 0;
        m->data = r->d + at;
        m->size = size;
        m->mode = (unsigned)ar_number(h + 40, 8, 8);
        return 1;
    }
}

#endif
