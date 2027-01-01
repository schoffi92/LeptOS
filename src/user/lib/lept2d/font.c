/*
 * font.c - fonts, by FreeType, and the cache of small glyphs.
 *
 * FreeType is asked for outlines in the font's own units only: their
 * drawing is ours (raster.c), the same on the screen as in every size and
 * turn. One lock guards FreeType and the cache, so fonts may be used from
 * several threads.
 */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_ADVANCES_H
#include FT_OUTLINE_H
#include FT_TRUETYPE_TABLES_H

#include "l2d_internal.h"

#define CACHE_SLOTS 2048
#define CACHE_BYTES (2 * 1024 * 1024)
#define FONT_MAX    (64 * 1024 * 1024)

struct L2dFont {
    FT_Face face;
    int refs;
    unsigned id;                        /* never used again: the cache's key */
    double em;
    const uint8_t *data;
    size_t size;
    uint8_t *owned;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static FT_Library library;
static unsigned last_id;

static struct slot { unsigned font; int glyph; uint32_t px; struct l2d_mask m; } slots[CACHE_SLOTS];
static size_t cached;                   /* bytes of masks */
static int nslots;

void l2d_glyph_lock(void) { pthread_mutex_lock(&lock); }
void l2d_glyph_unlock(void) { pthread_mutex_unlock(&lock); }

L2dFont *l2d_font_memory(const void *data, size_t size, int index)
{
    L2dFont *f = calloc(1, sizeof *f);
    if (!f)
        return NULL;
    l2d_glyph_lock();
    int bad = !library && FT_Init_FreeType(&library) != 0;
    if (bad)
        library = NULL;
    else
        bad = FT_New_Memory_Face(library, data, (FT_Long)size, index, &f->face) != 0;
    if (!bad && (!FT_IS_SCALABLE(f->face) || f->face->units_per_EM == 0)) {
        FT_Done_Face(f->face);
        bad = 1;
    }
    if (!bad) {
        f->refs = 1;
        f->id = ++last_id;
        f->em = f->face->units_per_EM;
        f->data = data;
        f->size = size;
    }
    l2d_glyph_unlock();
    if (bad) {
        free(f);
        return NULL;
    }
    return f;
}

L2dFont *l2d_font_open(const char *path, int index)
{
    FILE *in = fopen(path, "rb");
    if (!in)
        return NULL;
    long n = fseek(in, 0, SEEK_END) == 0 ? ftell(in) : -1;
    uint8_t *data = n > 0 && n <= FONT_MAX ? malloc((size_t)n) : NULL;
    L2dFont *f = NULL;
    if (data && fseek(in, 0, SEEK_SET) == 0 && fread(data, 1, (size_t)n, in) == (size_t)n)
        f = l2d_font_memory(data, (size_t)n, index);
    fclose(in);
    if (f)
        f->owned = data;
    else
        free(data);
    return f;
}

L2dFont *l2d_font_ref(L2dFont *f)
{
    if (f)
        __atomic_add_fetch(&f->refs, 1, __ATOMIC_RELAXED);
    return f;
}

void l2d_font_free(L2dFont *f)
{
    if (!f || __atomic_sub_fetch(&f->refs, 1, __ATOMIC_ACQ_REL) > 0)
        return;
    l2d_glyph_lock();
    FT_Done_Face(f->face);
    l2d_glyph_unlock();
    free(f->owned);
    free(f);
}

void l2d_font_metrics(const L2dFont *f, L2dFontMetrics *m)
{
    l2d_glyph_lock();
    FT_Face a = f->face;
    const TT_OS2 *os2 = FT_Get_Sfnt_Table(a, FT_SFNT_OS2);
    m->ascent = a->ascender / f->em;
    m->descent = -a->descender / f->em;
    m->line_gap = fmax(0, a->height / f->em - m->ascent - m->descent);
    m->underline = -a->underline_position / f->em;
    m->underline_width = a->underline_thickness / f->em;
    if (!(m->underline_width > 0)) {
        m->underline = 0.1;
        m->underline_width = 0.05;
    }
    int has = os2 && os2->version != 0xFFFF && os2->version >= 2;
    m->x_height = has ? os2->sxHeight / f->em : 0;
    m->cap_height = has ? os2->sCapHeight / f->em : 0;
    l2d_glyph_unlock();
}

const char *l2d_font_family(const L2dFont *f) { return f->face->family_name ? f->face->family_name : ""; }
int l2d_font_bold(const L2dFont *f) { return (f->face->style_flags & FT_STYLE_FLAG_BOLD) != 0; }
int l2d_font_italic(const L2dFont *f) { return (f->face->style_flags & FT_STYLE_FLAG_ITALIC) != 0; }

const uint8_t *l2d_font_data(L2dFont *f, size_t *size)
{
    *size = f->size;
    return f->data;
}

int l2d_font_glyph(L2dFont *f, uint32_t ch)
{
    l2d_glyph_lock();
    FT_UInt g = FT_Get_Char_Index(f->face, ch);
    /* A symbol font has its characters in a private range. */
    if (!g && ch < 256 && f->face->charmap && f->face->charmap->encoding == FT_ENCODING_MS_SYMBOL)
        g = FT_Get_Char_Index(f->face, 0xF000 + ch);
    l2d_glyph_unlock();
    return (int)g;
}

double l2d_font_advance(L2dFont *f, int glyph)
{
    FT_Fixed v = 0;
    l2d_glyph_lock();
    if (FT_Get_Advance(f->face, (FT_UInt)glyph, FT_LOAD_NO_SCALE, &v) != 0)
        v = 0;
    l2d_glyph_unlock();
    return v / f->em;
}

double l2d_font_kerning(L2dFont *f, int left, int right)
{
    FT_Vector v = { 0, 0 };
    if (!FT_HAS_KERNING(f->face))
        return 0;
    l2d_glyph_lock();
    if (FT_Get_Kerning(f->face, (FT_UInt)left, (FT_UInt)right, FT_KERNING_UNSCALED, &v) != 0)
        v.x = 0;
    l2d_glyph_unlock();
    return v.x / f->em;
}

/* ---- Outlines ------------------------------------------------------------- */

struct tracing { L2dPath *p; double em; };

static int on_move(const FT_Vector *a, void *data)
{
    struct tracing *t = data;
    l2d_path_close(t->p);
    l2d_path_move(t->p, a->x / t->em, -a->y / t->em);
    return 0;
}

static int on_line(const FT_Vector *a, void *data)
{
    struct tracing *t = data;
    l2d_path_line(t->p, a->x / t->em, -a->y / t->em);
    return 0;
}

static int on_quad(const FT_Vector *c, const FT_Vector *a, void *data)
{
    struct tracing *t = data;
    l2d_path_quad(t->p, c->x / t->em, -c->y / t->em, a->x / t->em, -a->y / t->em);
    return 0;
}

static int on_cubic(const FT_Vector *c, const FT_Vector *d, const FT_Vector *a, void *data)
{
    struct tracing *t = data;
    l2d_path_cubic(t->p, c->x / t->em, -c->y / t->em, d->x / t->em, -d->y / t->em, a->x / t->em, -a->y / t->em);
    return 0;
}

static int outline(L2dFont *f, int glyph, L2dPath *out)     /* the lock is held */
{
    static const FT_Outline_Funcs how = { on_move, on_line, on_quad, on_cubic, 0, 0 };
    struct tracing t = { out, f->em };
    if (FT_Load_Glyph(f->face, (FT_UInt)glyph, FT_LOAD_NO_SCALE) != 0 ||
        f->face->glyph->format != FT_GLYPH_FORMAT_OUTLINE ||
        FT_Outline_Decompose(&f->face->glyph->outline, &how, &t) != 0)
        return -1;
    l2d_path_close(out);
    return 0;
}

int l2d_font_outline(L2dFont *f, int glyph, L2dPath *out)
{
    if (!out)
        return -1;
    l2d_glyph_lock();
    int r = outline(f, glyph, out);
    l2d_glyph_unlock();
    return r;
}

/* ---- The cache -------------------------------------------------------------- */

static void empty_cache(void)
{
    for (int i = 0; i < CACHE_SLOTS; i++)
        free((void *)slots[i].m.a);
    memset(slots, 0, sizeof slots);
    cached = 0;
    nslots = 0;
}

int l2d_glyph_mask(L2dFont *f, int glyph, double px, int quarter, struct l2d_mask *out)
{
    /* Sizes in 1/64 pixels; the quarter in the low bits. */
    uint32_t size = (uint32_t)(px * 64 + 0.5), key = size << 2 | (uint32_t)quarter;
    uint32_t h = (f->id * 2654435761u ^ (uint32_t)glyph * 40503u ^ key * 97u);
    h ^= h >> 15;
    if (!size)
        return -1;
    for (;; h++) {
        struct slot *s = &slots[h % CACHE_SLOTS];
        if (!s->font)
            break;
        if (s->font == f->id && s->glyph == glyph && s->px == key) {
            *out = s->m;
            return 0;
        }
    }
    L2dPath *p = l2d_path_new();
    struct l2d_edges e = { 0 };
    int r = -1;
    int32_t *acc = NULL;
    uint8_t *a = NULL;
    if (!p || outline(f, glyph, p) != 0 || l2d_path_error(p))
        goto done;
    double scale = size / 64.0;
    l2d_path_edges(p, (L2dMatrix){ scale, 0, 0, scale, quarter / 4.0, 0 }, &e);
    struct l2d_box b = l2d_edges_box(&e, (struct l2d_box){ -4096, -4096, 4096, 4096 });
    size_t w = (size_t)(b.x1 - b.x0), hgt = (size_t)(b.y1 - b.y0);
    if (e.failed || w * hgt > 256 * 1024)
        goto done;
    if (w) {
        acc = calloc((w + 2) * hgt, sizeof *acc);
        a = malloc(w * hgt);
        if (!acc || !a)
            goto done;
        l2d_coverage(&e, L2D_NONZERO, b, acc, a, (int)w);
    }
    if (cached + w * hgt > CACHE_BYTES || nslots >= CACHE_SLOTS * 3 / 4) {
        empty_cache();
    }
    while (slots[h % CACHE_SLOTS].font)
        h++;
    slots[h % CACHE_SLOTS] = (struct slot){ f->id, glyph, key, { b.x0, b.y0, (int)w, (int)hgt, a } };
    *out = slots[h % CACHE_SLOTS].m;
    a = NULL;
    cached += w * hgt;
    nslots++;
    r = 0;
done:
    free(a);
    free(acc);
    l2d_edges_free(&e);
    l2d_path_free(p);
    return r;
}

/* ---- A line of text ---------------------------------------------------------- */

/* The next character of UTF-8 text; a byte that is none counts as U+FFFD. */
static uint32_t next_char(const char **s)
{
    const uint8_t *p = (const uint8_t *)*s;
    uint32_t c = p[0];
    int n = c < 0x80 ? 0 : c >= 0xC2 && c < 0xE0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : c >= 0xF0 && c < 0xF5 ? 3 : -1;
    *s += 1;
    if (n == 0)
        return c;
    if (n < 0)
        return 0xFFFD;
    c &= 0x3Fu >> n;
    for (int i = 1; i <= n; i++) {
        if ((p[i] & 0xC0) != 0x80)
            return 0xFFFD;
        c = c << 6 | (p[i] & 0x3F);
    }
    if ((n == 2 && c < 0x800) || (n == 3 && (c < 0x10000 || c > 0x10FFFF)) || (c >= 0xD800 && c < 0xE000))
        return 0xFFFD;
    *s += n;
    return c;
}

static double run(L2dCanvas *c, L2dFont *f, double size, double x, double y, const char *s, const L2dPaint *paint)
{
    L2dGlyph g[64];
    int n = 0, last = 0;
    double start = x;
    while (*s) {
        uint32_t ch = next_char(&s);
        int k = l2d_font_glyph(f, ch);
        if (last)
            x += l2d_font_kerning(f, last, k) * size;
        g[n++] = (L2dGlyph){ k, ch, x, y };
        x += l2d_font_advance(f, k) * size;
        last = k;
        if (n == 64 || !*s) {
            if (c)
                l2d_glyphs(c, f, size, g, n, paint);
            n = 0;
        }
    }
    return x - start;
}

double l2d_text_width(L2dFont *f, double size, const char *utf8)
{
    return run(NULL, f, size, 0, 0, utf8, NULL);
}

double l2d_text(L2dCanvas *c, L2dFont *f, double size, double x, double y, const char *utf8, uint32_t argb)
{
    L2dPaint paint = l2d_color(argb);
    return run(c, f, size, x, y, utf8, &paint);
}
