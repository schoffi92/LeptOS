/* doc.c - a document: opening it, its memory, what both readers use. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "image.h"
#include "model.h"

/* ---- Memory ------------------------------------------------------------------- */

/* A file of a few KB can say it has millions of cells. */
#define MODEL_MAX ((size_t)192 << 20)
#define SPARE     ((size_t)256 << 10)

static void count(OfDoc *d, size_t n)
{
    d->used += n + 32;
    if (d->reading && d->used > MODEL_MAX)
        d->failed = d->too_large = 1;
}

void *doc_new(OfDoc *d, size_t n)
{
    struct mem *m = calloc(1, sizeof(struct mem) + 8 + n);
    count(d, n);
    if (!m) {
        size_t k = (n + 15) & ~(size_t)15;
        if (d->spare && k <= d->nspare) {
            d->failed = 1;
            d->nspare -= k;
            return d->spare + d->nspare;
        }
        static union { long double align; char space[4096]; } spare;    /* larger than any one struct of the model */
        d->failed = 1;
        if (n > sizeof spare)
            abort();
        memset(&spare, 0, sizeof spare);
        return &spare;
    }
    m->next = d->mem;
    d->mem = m;
    return (char *)m + sizeof(struct mem) + 8;
}

char *doc_strn(OfDoc *d, const char *s, size_t n)
{
    char *p;
    if (!s)
        return NULL;
    if (n > 4000) {                     /* (too large for the spare block) */
        struct mem *m = malloc(sizeof(struct mem) + 8 + n + 1);
        if (!m) {
            d->failed = 1;
            return doc_new(d, 1);
        }
        m->next = d->mem;
        d->mem = m;
        count(d, n);
        p = (char *)m + sizeof(struct mem) + 8;
    } else {
        p = doc_new(d, n + 1);
    }
    memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

char *doc_str(OfDoc *d, const char *s) { return s ? doc_strn(d, s, strlen(s)) : NULL; }

int doc_room(OfDoc *d, void **v, int n, int *cap, size_t size)
{
    if (n < *cap)
        return 0;
    int c = *cap ? *cap * 2 : 16;
    void *p = realloc(*v, (size_t)c * size);
    if (!p) {
        d->failed = 1;
        return -1;
    }
    *v = p;
    *cap = c;
    return 0;
}

/* ---- Building ------------------------------------------------------------------------ */

static struct block *add_block(OfDoc *d, struct blocks *to, int kind)
{
    struct block *b = doc_new(d, sizeof *b);
    b->kind = kind;
    if (to->last)
        to->last->next = b;
    else
        to->first = b;
    to->last = b;
    return b;
}

struct para *doc_add_para(OfDoc *d, struct blocks *to)
{
    return add_block(d, to, B_PARA)->para = doc_new(d, sizeof(struct para));
}

struct table *doc_add_table(OfDoc *d, struct blocks *to)
{
    return add_block(d, to, B_TABLE)->table = doc_new(d, sizeof(struct table));
}

struct run *doc_add_run(OfDoc *d, struct para *p, int kind, const struct cprops *c)
{
    struct run *r = doc_new(d, sizeof *r);
    r->kind = kind;
    if (c)
        r->c = *c;
    if (p->last)
        p->last->next = r;
    else
        p->runs = r;
    p->last = r;
    return r;
}

void doc_add_text(OfDoc *d, struct para *p, const struct cprops *c, const char *link, const char *s)
{
    if (!*s)
        return;
    struct run *r = doc_add_run(d, p, R_TEXT, c);
    r->text = doc_str(d, s);
    r->link = link;
}

double doc_sane(double v) { return !(v > -20000) ? (v < 0 ? -20000 : 0) : v > 20000 ? 20000 : v; }

void doc_sane_pads(double pad[4])
{
    for (int i = 0; i < 4; i++)
        pad[i] = !(pad[i] > 0) ? 0 : pad[i] > 144 ? 144 : pad[i];
}

double doc_font_size(double v, double otherwise) { return !(v > 0) ? otherwise : v < 0.5 ? 0.5 : v > 1638 ? 1638 : v; }

/* ---- Numbers and symbols ---------------------------------------------------------------- */

void doc_number(int n, const char *format, char *out, size_t size)
{
    int upper = format && !strncmp(format, "upper", 5);
    if (format && !strcmp(format, "none")) {
        *out = '\0';
    } else if (format && strstr(format, "Roman") && n > 0 && n < 4000) {
        static const struct { int v; const char *s; } k[] = {
            { 1000, "m" }, { 900, "cm" }, { 500, "d" }, { 400, "cd" }, { 100, "c" }, { 90, "xc" }, { 50, "l" },
            { 40, "xl" }, { 10, "x" }, { 9, "ix" }, { 5, "v" }, { 4, "iv" }, { 1, "i" },
        };
        size_t at = 0;
        for (size_t i = 0; i < sizeof k / sizeof *k; i++)
            for (; n >= k[i].v; n -= k[i].v)
                for (const char *s = k[i].s; *s && at + 1 < size; s++)
                    out[at++] = (char)(upper ? *s - 32 : *s);
        out[at] = '\0';
    } else if (format && strstr(format, "Letter") && n > 0) {
        size_t at = 0;                  /* a..z, aa..zz, aaa... */
        for (int i = 0; i <= (n - 1) / 26 && at + 1 < size; i++)
            out[at++] = (char)((upper ? 'A' : 'a') + (n - 1) % 26);
        out[at] = '\0';
    } else {
        snprintf(out, size, format && !strcmp(format, "decimalZero") ? "%02d" : "%d", n);
    }
}

uint32_t doc_symbol(uint32_t c, const char *family)
{
    static const struct { uint8_t from; uint16_t to; } wing[] = {
        { 0x6C, 0x25CF }, { 0x6E, 0x25A0 }, { 0x6F, 0x25A1 }, { 0x71, 0x2751 }, { 0x75, 0x25C6 }, { 0x76, 0x2756 },
        { 0x9F, 0x2022 }, { 0xA7, 0x25AA }, { 0xA8, 0x25FB }, { 0xD8, 0x27A2 }, { 0xE0, 0x2192 }, { 0xE8, 0x2794 },
        { 0xF0, 0x21E8 }, { 0xFB, 0x2717 }, { 0xFC, 0x2713 }, { 0xFD, 0x2612 }, { 0xFE, 0x2611 },
    }, symbol[] = {
        { 0xB7, 0x2022 }, { 0xA3, 0x2264 }, { 0xB3, 0x2265 }, { 0xB1, 0x00B1 }, { 0xB4, 0x00D7 }, { 0xB9, 0x2260 },
        { 0xBB, 0x2248 }, { 0xAE, 0x2192 }, { 0xAC, 0x2190 }, { 0xA5, 0x221E }, { 0xD6, 0x221A }, { 0xE5, 0x2211 },
        { 0x61, 0x03B1 }, { 0x62, 0x03B2 }, { 0x67, 0x03B3 }, { 0x64, 0x03B4 }, { 0x65, 0x03B5 }, { 0x6C, 0x03BB },
        { 0x6D, 0x03BC }, { 0x70, 0x03C0 }, { 0x73, 0x03C3 }, { 0x77, 0x03C9 }, { 0x57, 0x03A9 }, { 0x44, 0x0394 },
        { 0xB0, 0x00B0 }, { 0xD7, 0x22C5 }, { 0xCE, 0x2208 },
    };
    int is_wing = family && !strncasecmp(family, "wingdings", 9), is_symbol = family && !strncasecmp(family, "symbol", 6);
    if (c >= 0xF000 && c <= 0xF0FF)
        c -= 0xF000;
    else if (!is_wing && !is_symbol)
        return c;
    if (is_wing) {
        for (size_t i = 0; i < sizeof wing / sizeof *wing; i++)
            if (wing[i].from == c)
                return wing[i].to;
        return c < 0x21 ? c : 0x25AA;
    }
    for (size_t i = 0; i < sizeof symbol / sizeof *symbol; i++)
        if (symbol[i].from == c)
            return symbol[i].to;
    return c;
}

int doc_encode(uint32_t c, char *o)
{
    int n = 0;
    if (c < 0x80) {
        o[n++] = (char)c;
    } else if (c < 0x800) {
        o[n++] = (char)(0xC0 | c >> 6);
        o[n++] = (char)(0x80 | (c & 63));
    } else if (c < 0x10000) {
        o[n++] = (char)(0xE0 | c >> 12);
        o[n++] = (char)(0x80 | (c >> 6 & 63));
        o[n++] = (char)(0x80 | (c & 63));
    } else {
        o[n++] = (char)(0xF0 | (c >> 18 & 7));
        o[n++] = (char)(0x80 | (c >> 12 & 63));
        o[n++] = (char)(0x80 | (c >> 6 & 63));
        o[n++] = (char)(0x80 | (c & 63));
    }
    o[n] = '\0';
    return n;
}

/* A picture file's pixels; NULL: a kind libimage does not know (EMF, SVG). */
L2dSurface *doc_decode(const void *data, size_t n)
{
    struct image *m = image_load_memory(data, n, NULL);
    L2dSurface *s = m ? l2d_surface_from_rgba(m->pixels, m->width, m->height) : NULL;
    if (m)
        image_free(m);
    return s;
}

/* ---- Opening ------------------------------------------------------------------------------ */

OfDoc *doc_open(const char *path, char *why, size_t n)
{
    char own[8];
    if (!why || !n) {
        why = own;
        n = sizeof own;
    }
    OfDoc *d = calloc(1, sizeof *d);
    if (!d) {
        snprintf(why, n, "out of memory");
        return NULL;
    }
    d->tab_every = 36;
    d->spare = calloc(1, SPARE);
    d->nspare = d->spare ? SPARE : 0;
    d->zip = of_zip_open(path);
    if (!d->zip) {
        FILE *f = fopen(path, "rb");
        unsigned char head[8] = { 0 };
        if (f && fread(head, 1, 8, f) == 8 && !memcmp(head, "\xD0\xCF\x11\xE0", 4))
            snprintf(why, n, "an old Word document (.doc) or one with a password: save it as .docx or .odt");
        else
            snprintf(why, n, f ? "not a DOCX or ODT document" : errno == ENOENT ? "no such file" : errno == EACCES ? "you may not read it" : "it cannot be read");
        if (f)
            fclose(f);
        doc_close(d);
        return NULL;
    }
    char *kind = (char *)of_zip_read(d->zip, "mimetype", NULL);
    int r;
    d->reading = 1;
    if (kind && !strncmp(kind, "application/vnd.oasis.opendocument.text", 39)) {
        d->format = "ODT";
        r = odt_read(d, why, n);
    } else if (kind && !strncmp(kind, "application/vnd.oasis.opendocument", 34)) {
        snprintf(why, n, "an OpenDocument file, but not a text");
        r = -1;
    } else {
        d->format = "DOCX";
        r = docx_read(d, why, n);
    }
    free(kind);
    d->reading = 0;
    if (r == 0 && d->failed) {
        snprintf(why, n, d->too_large ? "too large to be shown" : "out of memory");
        r = -1;
    }
    if (r != 0) {
        doc_close(d);
        return NULL;
    }
    return d;
}

const char *doc_info(const OfDoc *d, const char *what)
{
    const char *s = !strcmp(what, "title") ? d->title : !strcmp(what, "author") ? d->author
                  : !strcmp(what, "subject") ? d->subject : !strcmp(what, "lang") ? d->lang
                  : !strcmp(what, "format") ? d->format : NULL;
    return s ? s : "";
}
