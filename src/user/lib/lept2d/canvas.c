/*
 * canvas.c - the canvas (lept2d.h): state, clipping, colours, blending.
 *
 * Everything drawn is an area (edges), a source of colours and the clip.
 * The area's box is cut into bands of rows. For each band the coverage is
 * worked out, multiplied by the clip's, and the colours are blended in with
 * it. Bands do not touch each other's pixels, so several threads can work
 * at once (pool.c); their size does not depend on the number of threads,
 * so neither does the picture.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "l2d_internal.h"

#define BAND       64                   /* rows */
#define LARGE      40000                /* pixels: worth several threads */
#define MAX_PIXELS (64 * 1024 * 1024)
#define GLYPH_PX   64                   /* glyphs up to this size are cached */

/* ---- Surfaces ------------------------------------------------------------ */

L2dSurface *l2d_surface_wrap(uint32_t *pixels, int width, int height, int stride)
{
    if (!pixels || width <= 0 || height <= 0 || stride < width)
        return NULL;
    L2dSurface *s = calloc(1, sizeof *s);
    if (s)
        *s = (L2dSurface){ width, height, stride, pixels, 0 };
    return s;
}

L2dSurface *l2d_surface_new(int width, int height)
{
    if (width <= 0 || height <= 0 || (int64_t)width * height > MAX_PIXELS)
        return NULL;
    uint32_t *px = calloc((size_t)width * (size_t)height, 4);
    L2dSurface *s = l2d_surface_wrap(px, width, height, width);
    if (s)
        s->owned = 1;
    else
        free(px);
    return s;
}

void l2d_surface_free(L2dSurface *s)
{
    if (s && s->owned)
        free(s->pixels);
    free(s);
}

static uint32_t premultiply(uint32_t argb)
{
    uint32_t a = argb >> 24;
    return a << 24 | l2d_mul(argb >> 16 & 255, a) << 16 | l2d_mul(argb >> 8 & 255, a) << 8 | l2d_mul(argb & 255, a);
}

L2dSurface *l2d_surface_from_rgba(const uint8_t *rgba, int width, int height)
{
    L2dSurface *s = l2d_surface_new(width, height);
    if (s)
        for (size_t i = 0, n = (size_t)width * (size_t)height; i < n; i++, rgba += 4)
            s->pixels[i] = premultiply((uint32_t)rgba[3] << 24 | (uint32_t)rgba[0] << 16 | (uint32_t)rgba[1] << 8 |
                                       rgba[2]);
    return s;
}

void l2d_surface_to_rgba(const L2dSurface *s, uint8_t *out)
{
    for (int y = 0; y < s->height; y++)
        for (int x = 0; x < s->width; x++, out += 4) {
            uint32_t p = s->pixels[(size_t)y * (size_t)s->stride + (size_t)x], a = p >> 24;
            for (int i = 0; i < 3; i++) {
                uint32_t v = p >> (16 - 8 * i) & 255;
                v = a ? (v * 255 + a / 2) / a : 0;
                out[i] = (uint8_t)(v > 255 ? 255 : v);
            }
            out[3] = (uint8_t)a;
        }
}

void l2d_surface_fill(L2dSurface *s, uint32_t argb)
{
    uint32_t p = premultiply(argb);
    for (int y = 0; y < s->height; y++)
        for (int x = 0; x < s->width; x++)
            s->pixels[(size_t)y * (size_t)s->stride + (size_t)x] = p;
}

L2dPaint l2d_color(uint32_t argb)
{
    return (L2dPaint){ .kind = L2D_COLOR, .argb = argb };
}

/* ---- The canvas and its state -------------------------------------------- */

struct mask {                           /* a clip that is not a plain box */
    int refs;
    struct l2d_box box;                 /* what `a` has, a byte a pixel */
    uint8_t a[];
};

struct state {
    L2dState s;
    struct l2d_box box;                 /* nothing is drawn outside it */
    struct mask *clip;                  /* NULL: all of the box */
};

struct L2dCanvas {
    L2dSurface *to;                     /* NULL: a device */
    L2dDevice dev;
    void *dev_data;
    struct state now, *saved;
    int nsaved, capsaved;
    int lost;                           /* saves there was no memory for */
};

static L2dCanvas *canvas_new(void)
{
    L2dCanvas *c = calloc(1, sizeof *c);
    if (c)
        c->now.s = (L2dState){ l2d_identity(), 1, L2D_NORMAL };
    return c;
}

L2dCanvas *l2d_canvas_new(L2dSurface *s)
{
    L2dCanvas *c = s ? canvas_new() : NULL;
    if (c) {
        c->to = s;
        c->now.box = (struct l2d_box){ 0, 0, s->width, s->height };
    }
    return c;
}

L2dCanvas *l2d_canvas_device(const L2dDevice *dev, void *data)
{
    L2dCanvas *c = canvas_new();
    if (c) {
        c->dev = *dev;
        c->dev_data = data;
    }
    return c;
}

static void drop(struct mask *m)
{
    if (m && --m->refs == 0)
        free(m);
}

void l2d_canvas_free(L2dCanvas *c)
{
    if (!c)
        return;
    while (c->nsaved)
        drop(c->saved[--c->nsaved].clip);
    drop(c->now.clip);
    free(c->saved);
    if (!c->to && c->dev.free)
        c->dev.free(c->dev_data);
    free(c);
}

void l2d_save(L2dCanvas *c)
{
    if (c->nsaved == c->capsaved) {
        int cap = c->capsaved ? c->capsaved * 2 : 8;
        struct state *v = c->lost ? NULL : realloc(c->saved, (size_t)cap * sizeof *v);
        if (!v) {
            c->lost++;
            return;
        }
        c->saved = v;
        c->capsaved = cap;
    }
    c->saved[c->nsaved++] = c->now;
    if (c->now.clip)
        c->now.clip->refs++;
    if (!c->to && c->dev.save)
        c->dev.save(c->dev_data);
}

void l2d_restore(L2dCanvas *c)
{
    if (c->lost) {
        c->lost--;
        return;
    }
    if (!c->nsaved)
        return;
    drop(c->now.clip);
    c->now = c->saved[--c->nsaved];
    if (!c->to && c->dev.restore)
        c->dev.restore(c->dev_data);
}

void l2d_transform(L2dCanvas *c, L2dMatrix m) { c->now.s.matrix = l2d_multiply(m, c->now.s.matrix); }
void l2d_translate(L2dCanvas *c, double x, double y) { l2d_transform(c, l2d_translation(x, y)); }
void l2d_scale(L2dCanvas *c, double x, double y) { l2d_transform(c, l2d_scaling(x, y)); }
void l2d_rotate(L2dCanvas *c, double r) { l2d_transform(c, l2d_rotation(r)); }
L2dMatrix l2d_matrix(const L2dCanvas *c) { return c->now.s.matrix; }
void l2d_set_alpha(L2dCanvas *c, double a) { c->now.s.alpha = a > 0 ? a < 1 ? a : 1 : 0; }
void l2d_set_blend(L2dCanvas *c, int mode) { c->now.s.blend = mode; }

/* ---- Colours ------------------------------------------------------------- */

/* Where the colours come from: row() gives n of them, premultiplied, for
   the pixels from x, y on. */
struct source {
    void (*row)(const struct source *s, int x, int y, int n, uint32_t *out);
    uint32_t color;                     /* row NULL: this one */
    L2dMatrix inv;                      /* from pixels to the paint's or image's coordinates */
    const L2dPaint *paint;
    uint32_t ramp[256];
    const L2dSurface *image;
    uint32_t alpha;                     /* of an image: 0 to 255 */
};

static uint32_t faded(uint32_t argb, double alpha)
{
    uint32_t a = (uint32_t)((argb >> 24) * alpha + 0.5);
    return premultiply((argb & 0xFFFFFF) | a << 24);
}

static uint32_t mixed(uint32_t p, uint32_t q, double t)
{
    uint32_t r = 0;
    for (int i = 0; i < 32; i += 8) {
        double a = p >> i & 255, b = q >> i & 255;
        r |= (uint32_t)(a + (b - a) * t + 0.5) << i;
    }
    return r;
}

static void ramp_row(const struct source *s, int x, int y, int n, uint32_t *out)
{
    const L2dPaint *p = s->paint;
    double u = x + 0.5, v = y + 0.5, dx = p->x1 - p->x0, dy = p->y1 - p->y0, len = dx * dx + dy * dy;
    l2d_apply(s->inv, &u, &v);
    for (int i = 0; i < n; i++, u += s->inv.a, v += s->inv.b) {
        double t = p->kind == L2D_LINEAR ? len > 0 ? ((u - p->x0) * dx + (v - p->y0) * dy) / len : 1
                                         : p->radius > 0 ? hypot(u - p->x0, v - p->y0) / p->radius : 1;
        out[i] = s->ramp[t <= 0 ? 0 : t >= 1 ? 255 : (int)(t * 255 + 0.5)];
    }
}

/* 0, or -1: nothing would be seen. */
static int source_of(struct source *s, const L2dPaint *p, const L2dState *st)
{
    s->row = NULL;
    if (p->kind == L2D_COLOR || p->nstops < 1) {
        s->color = faded(p->argb, st->alpha);
        return s->color >> 24 ? 0 : -1;
    }
    if (l2d_invert(st->matrix, &s->inv) != 0)
        return -1;
    s->paint = p;
    s->row = ramp_row;
    for (int i = 0, k = 0; i < 256; i++) {
        double t = i / 255.0;
        while (k < p->nstops && p->stops[k].at <= t)
            k++;
        uint32_t c;
        if (k == 0 || k == p->nstops)
            c = p->stops[k ? k - 1 : 0].argb;
        else
            c = mixed(p->stops[k - 1].argb, p->stops[k].argb,
                      (t - p->stops[k - 1].at) / (p->stops[k].at - p->stops[k - 1].at));
        s->ramp[i] = faded(c, st->alpha);
    }
    return 0;
}

/* ---- Blending ------------------------------------------------------------ */

static uint32_t blend_pixel(uint32_t s, uint32_t d, int mode)
{
    uint32_t sa = s >> 24, da = d >> 24, r = (sa + da - l2d_mul(sa, da)) << 24;
    for (int i = 0; i < 24; i += 8) {
        uint32_t cs = s >> i & 255, cd = d >> i & 255, both;
        uint32_t x = l2d_mul(cs, da), y = l2d_mul(cd, sa);
        switch (mode) {
        case L2D_MULTIPLY: both = l2d_mul(cs, cd); break;
        case L2D_SCREEN:   both = x + y - l2d_mul(cs, cd); break;
        case L2D_DARKEN:   both = x < y ? x : y; break;
        case L2D_LIGHTEN:  both = x > y ? x : y; break;
        default:           both = x; break;
        }
        int32_t v = (int32_t)(cs - x + cd - y + both);
        r |= (uint32_t)(v < 0 ? 0 : v > 255 ? 255 : v) << i;
    }
    return r;
}

/* n pixels: src (each its own, or the first for all) as strongly as cov. */
static void blend_row(uint32_t *d, const uint32_t *src, int each, const uint8_t *cov, int n, int mode)
{
    for (int i = 0; i < n; i++) {
        uint32_t a = cov[i], s = src[each ? i : 0];
        if (!a)
            continue;
        if (a < 255) {
            /* two of the four parts at a time */
            uint32_t rb = (s & 0xFF00FF) * a + 0x800080, ag = (s >> 8 & 0xFF00FF) * a + 0x800080;
            rb = (rb + (rb >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
            ag = (ag + (ag >> 8 & 0xFF00FF)) & 0xFF00FF00;
            s = rb | ag;
        }
        if (mode != L2D_NORMAL) {
            d[i] = blend_pixel(s, d[i], mode);
            continue;
        }
        uint32_t k = 255 - (s >> 24);
        if (k) {
            uint32_t p = d[i];
            uint32_t rb = (p & 0xFF00FF) * k + 0x800080, ag = (p >> 8 & 0xFF00FF) * k + 0x800080;
            rb = (rb + (rb >> 8 & 0xFF00FF)) >> 8 & 0xFF00FF;
            ag = (ag + (ag >> 8 & 0xFF00FF)) & 0xFF00FF00;
            s += rb | ag;
        }
        d[i] = s;
    }
}

/* One row of coverage, from pixel x, y: the clip, the colours, the pixels. */
static void draw_row(L2dCanvas *c, const struct source *src, int x, int y, int n, uint8_t *cov, uint32_t *colors)
{
    const struct mask *m = c->now.clip;
    if (m) {
        const uint8_t *k = m->a + (size_t)(y - m->box.y0) * (size_t)(m->box.x1 - m->box.x0) + (x - m->box.x0);
        for (int i = 0; i < n; i++)
            cov[i] = (uint8_t)l2d_mul(cov[i], k[i]);
    }
    while (n && !cov[n - 1])
        n--;
    int skip = 0;
    while (skip < n && !cov[skip])
        skip++;
    if (skip == n)
        return;
    x += skip;
    cov += skip;
    n -= skip;
    if (src->row)
        src->row(src, x, y, n, colors);
    blend_row(c->to->pixels + (size_t)y * (size_t)c->to->stride + x, src->row ? colors : &src->color, src->row != NULL,
              cov, n, c->now.s.blend);
}

/* ---- Areas ---------------------------------------------------------------- */

struct area {
    L2dCanvas *c;
    const struct l2d_edges *e;
    int rule;
    struct l2d_box box;
    const struct source *src;           /* what to draw it with, or */
    uint8_t *mask;                      /* where its coverage goes */
    int failed;
};

static void area_band(void *data, int i)
{
    struct area *a = data;
    struct l2d_box b = a->box;
    b.y0 += i * BAND;
    if (b.y1 > b.y0 + BAND)
        b.y1 = b.y0 + BAND;
    size_t w = (size_t)(b.x1 - b.x0), h = (size_t)(b.y1 - b.y0);
    int32_t *acc = calloc((w + 2) * h, sizeof *acc);
    uint8_t *cov = a->mask ? a->mask + (size_t)i * BAND * w : malloc(w * h);
    uint32_t *colors = a->src && a->src->row ? malloc(w * 4) : NULL;
    if (acc && cov && (colors || !a->src || !a->src->row)) {
        l2d_coverage(a->e, a->rule, b, acc, cov, (int)w);
        for (size_t y = 0; a->src && y < h; y++)
            draw_row(a->c, a->src, b.x0, b.y0 + (int)y, (int)w, cov + y * w, colors);
    } else {
        __atomic_store_n(&a->failed, 1, __ATOMIC_RELAXED);
    }
    free(acc);
    if (!a->mask)
        free(cov);
    free(colors);
}

static void area(struct area *a)
{
    int w = a->box.x1 - a->box.x0, h = a->box.y1 - a->box.y0;
    l2d_parallel((h + BAND - 1) / BAND, (int64_t)w * h >= LARGE, area_band, a);
}

/* Fill the edges (and free them). */
static void draw_edges(L2dCanvas *c, struct l2d_edges *e, int rule, const struct source *src)
{
    struct area a = { .c = c, .e = e, .rule = rule, .src = src, .box = l2d_edges_box(e, c->now.box) };
    if (!e->failed && a.box.x0 < a.box.x1)
        area(&a);
    l2d_edges_free(e);
}

void l2d_clip(L2dCanvas *c, const L2dPath *p, int rule)
{
    if (!c->to) {
        if (c->dev.clip)
            c->dev.clip(c->dev_data, &c->now.s, p, rule);
        return;
    }
    struct l2d_edges e = { 0 };
    l2d_path_edges(p, c->now.s.matrix, &e);
    struct area a = { .c = c, .e = &e, .rule = rule, .box = l2d_edges_box(&e, c->now.box) };
    size_t w = (size_t)(a.box.x1 - a.box.x0), h = (size_t)(a.box.y1 - a.box.y0);
    struct mask *m = w && h && !e.failed ? malloc(sizeof *m + w * h) : NULL, *old = c->now.clip;
    c->now.box = a.box;
    c->now.clip = NULL;
    if (m) {
        m->refs = 1;
        m->box = a.box;
        a.mask = m->a;
        area(&a);
        int whole = 1;
        for (size_t y = 0; y < h; y++) {
            uint8_t *row = m->a + y * w;
            if (old) {
                const uint8_t *k = old->a + ((size_t)a.box.y0 + y - (size_t)old->box.y0) *
                                   (size_t)(old->box.x1 - old->box.x0) + (a.box.x0 - old->box.x0);
                for (size_t x = 0; x < w; x++)
                    row[x] = (uint8_t)l2d_mul(row[x], k[x]);
            }
            for (size_t x = 0; whole && x < w; x++)
                whole = row[x] == 255;
        }
        if (whole && !a.failed)
            free(m);                    /* a box on whole pixels */
        else
            c->now.clip = m;
    }
    if (!m || a.failed)                 /* no memory: rather nothing than too much */
        c->now.box = (struct l2d_box){ 0, 0, 0, 0 };
    drop(old);
    l2d_edges_free(&e);
}

void l2d_clip_rect(L2dCanvas *c, double x, double y, double w, double h)
{
    L2dPath *p = l2d_path_new();
    l2d_path_rect(p, x, y, w, h);
    l2d_clip(c, p, L2D_NONZERO);
    l2d_path_free(p);
}

void l2d_fill(L2dCanvas *c, const L2dPath *p, int rule, const L2dPaint *paint)
{
    if (!c->to) {
        if (c->dev.fill)
            c->dev.fill(c->dev_data, &c->now.s, p, rule, paint);
        return;
    }
    struct source src;
    struct l2d_edges e = { 0 };
    if (source_of(&src, paint, &c->now.s) != 0)
        return;
    l2d_path_edges(p, c->now.s.matrix, &e);
    draw_edges(c, &e, rule, &src);
}

void l2d_stroke(L2dCanvas *c, const L2dPath *p, const L2dStroke *how, const L2dPaint *paint)
{
    if (!c->to) {
        if (c->dev.stroke)
            c->dev.stroke(c->dev_data, &c->now.s, p, how, paint);
        return;
    }
    struct source src;
    struct l2d_edges e = { 0 };
    if (source_of(&src, paint, &c->now.s) != 0)
        return;
    l2d_stroke_edges(p, how, c->now.s.matrix, &e);
    draw_edges(c, &e, L2D_NONZERO, &src);
}

void l2d_fill_rect(L2dCanvas *c, double x, double y, double w, double h, uint32_t argb)
{
    L2dPath *p = l2d_path_new();
    L2dPaint paint = l2d_color(argb);
    l2d_path_rect(p, x, y, w, h);
    l2d_fill(c, p, L2D_NONZERO, &paint);
    l2d_path_free(p);
}

void l2d_line(L2dCanvas *c, double x0, double y0, double x1, double y1, double width, uint32_t argb)
{
    L2dPath *p = l2d_path_new();
    L2dPaint paint = l2d_color(argb);
    L2dStroke how = { .width = width };
    l2d_path_move(p, x0, y0);
    l2d_path_line(p, x1, y1);
    l2d_stroke(c, p, &how, &paint);
    l2d_path_free(p);
}

void l2d_link(L2dCanvas *c, double x, double y, double w, double h, const char *uri)
{
    if (!c->to && c->dev.link)
        c->dev.link(c->dev_data, &c->now.s, x, y, w, h, uri);
}

/* ---- Images --------------------------------------------------------------- */

/* The colour between the four pixels around a point. */
static void image_row(const struct source *s, int x, int y, int n, uint32_t *out)
{
    const L2dSurface *m = s->image;
    double u = x + 0.5, v = y + 0.5;
    l2d_apply(s->inv, &u, &v);
    for (int i = 0; i < n; i++, u += s->inv.a, v += s->inv.b) {
        double px = u - 0.5, py = v - 0.5;
        px = px < 0 ? 0 : px > m->width - 1 ? m->width - 1 : px;
        py = py < 0 ? 0 : py > m->height - 1 ? m->height - 1 : py;
        uint32_t fx = (uint32_t)(px * 256 + 0.5), fy = (uint32_t)(py * 256 + 0.5);
        uint32_t ix = fx >> 8, iy = fy >> 8;
        fx &= 255;
        fy &= 255;
        const uint32_t *p = m->pixels + (size_t)iy * (size_t)m->stride + ix;
        const uint32_t *q = iy + 1 < (uint32_t)m->height ? p + m->stride : p;
        uint32_t r = ix + 1 < (uint32_t)m->width, c = 0;
        if (!(fx | fy)) {
            c = *p;
        } else {
            for (int k = 0; k < 32; k += 8) {
                uint32_t a = (p[0] >> k & 255) * (256 - fx) + (p[r] >> k & 255) * fx;
                uint32_t b = (q[0] >> k & 255) * (256 - fx) + (q[r] >> k & 255) * fx;
                c |= ((a * (256 - fy) + b * fy + 32768) >> 16) << k;
            }
        }
        if (s->alpha < 255)
            c = l2d_mul(c >> 24, s->alpha) << 24 | l2d_mul(c >> 16 & 255, s->alpha) << 16 |
                l2d_mul(c >> 8 & 255, s->alpha) << 8 | l2d_mul(c & 255, s->alpha);
        out[i] = c;
    }
}

/* The picture nx times narrower and ny times lower: means of its pixels. */
static L2dSurface *shrunk(const L2dSurface *s, int nx, int ny)
{
    int w = (s->width + nx - 1) / nx, h = (s->height + ny - 1) / ny;
    L2dSurface *d = l2d_surface_new(w, h);
    for (int y = 0; d && y < h; y++)
        for (int x = 0; x < w; x++) {
            uint64_t sum[4] = { 0 };
            uint32_t n = 0, c = 0;
            for (int v = y * ny; v < (y + 1) * ny && v < s->height; v++)
                for (int u = x * nx; u < (x + 1) * nx && u < s->width; u++, n++) {
                    uint32_t p = s->pixels[(size_t)v * (size_t)s->stride + (size_t)u];
                    for (int k = 0; k < 4; k++)
                        sum[k] += p >> (8 * k) & 255;
                }
            for (int k = 0; k < 4; k++)
                c |= (uint32_t)((sum[k] + n / 2) / n) << (8 * k);
            d->pixels[(size_t)y * (size_t)w + (size_t)x] = c;
        }
    return d;
}

void l2d_image(L2dCanvas *c, const L2dSurface *s, double x, double y, double w, double h)
{
    if (!s || !(w > 0) || !(h > 0))
        return;
    if (!c->to) {
        if (c->dev.image)
            c->dev.image(c->dev_data, &c->now.s, s, x, y, w, h);
        return;
    }
    /* From the picture's pixels to the surface's. */
    L2dMatrix m = l2d_multiply((L2dMatrix){ w / s->width, 0, 0, h / s->height, x, y }, c->now.s.matrix);
    double sx = hypot(m.a, m.b), sy = hypot(m.c, m.d);
    int nx = sx > 0 && sx < 0.6 ? (int)fmin(1 / sx + 0.5, s->width) : 1;
    int ny = sy > 0 && sy < 0.6 ? (int)fmin(1 / sy + 0.5, s->height) : 1;
    L2dSurface *small = NULL;
    struct source src = { .row = image_row, .image = s, .alpha = (uint32_t)(c->now.s.alpha * 255 + 0.5) };
    struct l2d_edges e = { 0 };
    L2dPath *p = l2d_path_new();
    l2d_path_rect(p, 0, 0, s->width, s->height);
    l2d_path_edges(p, m, &e);
    l2d_path_free(p);
    struct l2d_box seen = l2d_edges_box(&e, c->now.box);
    if (seen.x0 < seen.x1 && (nx > 1 || ny > 1) && (small = shrunk(s, nx, ny)) != NULL) {
        m = l2d_multiply(l2d_scaling(nx, ny), m);
        src.image = small;
    }
    if (src.alpha && l2d_invert(m, &src.inv) == 0)
        draw_edges(c, &e, L2D_NONZERO, &src);
    l2d_edges_free(&e);
    l2d_surface_free(small);
}

/* ---- Text ------------------------------------------------------------------ */

/* A glyph from the cache; 0, or -1: draw its outline instead. */
static int small_glyph(L2dCanvas *c, L2dFont *f, double px, const L2dGlyph *g, const struct source *src)
{
    double x = g->x, y = g->y;
    l2d_apply(c->now.s.matrix, &x, &y);
    if (!(fabs(x) < 1e6 && fabs(y) < 1e6))
        return 0;
    /* Upright letters stand on whole rows, and on quarters of a column. */
    int col = (int)floor(x * 4 + 0.5), row = (int)floor(y + 0.5);
    struct l2d_mask m;
    if (l2d_glyph_mask(f, g->glyph, px, col & 3, &m) != 0)
        return -1;
    int left = (col >> 2) + m.x, top = row + m.y;
    struct l2d_box b = c->now.box;
    int x0 = left > b.x0 ? left : b.x0, x1 = left + m.w < b.x1 ? left + m.w : b.x1;
    int y0 = top > b.y0 ? top : b.y0, y1 = top + m.h < b.y1 ? top + m.h : b.y1;
    uint8_t cov[GLYPH_PX * 8];
    uint32_t colors[GLYPH_PX * 8];
    if (x1 - x0 > GLYPH_PX * 8)
        return -1;
    for (int v = y0; v < y1 && x0 < x1; v++) {
        memcpy(cov, m.a + (size_t)(v - top) * (size_t)m.w + (x0 - left), (size_t)(x1 - x0));
        draw_row(c, src, x0, v, x1 - x0, cov, colors);
    }
    return 0;
}

void l2d_glyphs(L2dCanvas *c, L2dFont *f, double size, const L2dGlyph *g, int n, const L2dPaint *paint)
{
    if (!f || n <= 0 || !(size > 0) || !isfinite(size))
        return;
    for (int i = 0; i < n; i++)
        if (!isfinite(g[i].x) || !isfinite(g[i].y))
            return;
    if (!c->to) {
        if (c->dev.glyphs)
            c->dev.glyphs(c->dev_data, &c->now.s, f, size, g, n, paint);
        return;
    }
    struct source src;
    if (source_of(&src, paint, &c->now.s) != 0)
        return;
    L2dMatrix m = c->now.s.matrix;
    double px = size * m.a;
    int cached = m.b == 0 && m.c == 0 && m.a > 0 && fabs(m.a - m.d) < 1e-6 * m.a && px <= GLYPH_PX;
    for (int i = 0; i < n; i++) {
        if (cached) {
            l2d_glyph_lock();
            int r = small_glyph(c, f, px, &g[i], &src);
            l2d_glyph_unlock();
            if (r == 0)
                continue;
        }
        L2dPath *p = l2d_path_new();
        struct l2d_edges e = { 0 };
        if (l2d_font_outline(f, g[i].glyph, p) == 0) {
            l2d_path_edges(p, l2d_multiply((L2dMatrix){ size, 0, 0, size, g[i].x, g[i].y }, m), &e);
            draw_edges(c, &e, L2D_NONZERO, &src);
        }
        l2d_path_free(p);
    }
}
