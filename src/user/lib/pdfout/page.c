/*
 * page.c - a page of the PDF as a liblept2d device (pdf_page).
 *
 * A PDF's y goes up, a canvas's down: the page begins with a transform
 * that turns it over, and letters and pictures are turned back. What is
 * drawn comes with the canvas's transform; points are written already
 * transformed, so the file's own transform hardly ever changes.
 */
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

#include "pdf_internal.h"

struct look {                           /* what the page's drawing state is now */
    uint32_t fill, line;                /* colours, 0x01RRGGBB; 0: not set */
    int state;                          /* index into o->states; -1: as at the start */
    double width;
    int cap, join;
};

struct page {
    PdfOut *o;
    int object;
    double width, height;
    struct buf b, links;
    struct look look, *saved;
    int nsaved, capsaved;
    uint8_t *used;                      /* bits: 1 font i, 2 image i, 4 state i of this page */
    int nused;
    int *shades, nshades, capshades;    /* objects */
};

static void use(struct page *p, int i, uint8_t bit)
{
    if (i >= p->nused) {
        int n = i + 64;
        uint8_t *u = realloc(p->used, (size_t)n);
        if (!u) {
            p->o->failed = 1;
            return;
        }
        memset(u + p->nused, 0, (size_t)(n - p->nused));
        p->used = u;
        p->nused = n;
    }
    p->used[i] |= bit;
}

static void op(struct page *p, const char *name)
{
    buf_add(&p->b, name, strlen(name));
    buf_add(&p->b, "\n", 1);
}

static void nums(struct page *p, const double *v, int n)
{
    for (int i = 0; i < n; i++)
        buf_num(&p->b, v[i]);
}

/* ---- State ------------------------------------------------------------------------ */

static void on_save(void *data)
{
    struct page *p = data;
    if (pdf_room(p->o, (void **)&p->saved, p->nsaved, &p->capsaved, sizeof *p->saved) != 0)
        return;
    p->saved[p->nsaved++] = p->look;
    op(p, "q");
}

static void on_restore(void *data)
{
    struct page *p = data;
    if (!p->nsaved)
        return;
    p->look = p->saved[--p->nsaved];
    op(p, "Q");
}

static void set_color(struct page *p, uint32_t argb, int line)
{
    uint32_t c = (argb & 0xFFFFFF) | 1u << 24, *now = line ? &p->look.line : &p->look.fill;
    if (*now == c)
        return;
    *now = c;
    for (int i = 16; i >= 0; i -= 8)
        buf_num(&p->b, (argb >> i & 255) / 255.0);
    op(p, line ? "RG" : "rg");
}

/* The transparency (0 to 255, of both filling and lines) and blend mode. */
static void set_state(struct page *p, double alpha, int blend)
{
    PdfOut *o = p->o;
    int i;
    alpha = round(alpha * 255) / 255;
    if (p->look.state < 0 && alpha == 1 && blend == L2D_NORMAL)
        return;
    for (i = 0; i < o->nstates && !(o->states[i].alpha == alpha && o->states[i].blend == blend); i++)
        ;
    if (i == o->nstates) {
        static const char *const names[] = { "Normal", "Multiply", "Screen", "Darken", "Lighten" };
        if (pdf_room(o, (void **)&o->states, i, &o->capstates, sizeof *o->states) != 0)
            return;
        struct buf b = { 0 };
        buf_num(&b, alpha);
        o->states[o->nstates++] = (struct pdf_state){ alpha, blend, pdf_object(o) };
        pdf_begin(o, o->states[i].object);
        fprintf(o->f, "<</Type/ExtGState/ca %s/CA %s/BM/%s>>", b.p ? b.p : "1", b.p ? b.p : "1",
                names[blend >= 0 && blend < 5 ? blend : 0]);
        pdf_end(o);
        buf_free(&b);
    }
    use(p, i, 4);
    if (p->look.state == i)
        return;
    p->look.state = i;
    buf_f(&p->b, "/G%d gs\n", i);
}

/* ---- Paths ------------------------------------------------------------------------- */

struct walking { struct page *p; L2dMatrix m; double x, y; int any; };

static void part(void *data, int what, const double *v)
{
    struct walking *w = data;
    static const int points[] = { 1, 1, 2, 3, 0 };
    double q[6];
    for (int i = 0; i < points[what]; i++) {
        q[2 * i] = v[2 * i];
        q[2 * i + 1] = v[2 * i + 1];
        l2d_apply(w->m, &q[2 * i], &q[2 * i + 1]);
    }
    w->any = 1;
    if (what == L2D_QUAD) {             /* PDF has cubic curves only */
        double c[6] = { w->x + (q[0] - w->x) * 2 / 3, w->y + (q[1] - w->y) * 2 / 3,
                        q[2] + (q[0] - q[2]) * 2 / 3, q[3] + (q[1] - q[3]) * 2 / 3, q[2], q[3] };
        nums(w->p, c, 6);
    } else {
        nums(w->p, q, points[what] * 2);
    }
    if (points[what]) {
        w->x = q[points[what] * 2 - 2];
        w->y = q[points[what] * 2 - 1];
    }
    op(w->p, what == L2D_MOVE ? "m" : what == L2D_LINE ? "l" : what == L2D_CLOSE ? "h" : "c");
}

static int path(struct page *p, const L2dPath *a, L2dMatrix m)
{
    struct walking w = { .p = p, .m = m };
    l2d_path_walk(a, part, &w);
    return w.any;
}

static void on_clip(void *data, const L2dState *st, const L2dPath *a, int rule)
{
    struct page *p = data;
    if (!path(p, a, st->matrix))
        op(p, "0 0 m");                 /* nothing: a clip to nothing */
    op(p, rule == L2D_EVENODD ? "W* n" : "W n");
}

/* A gradient's object: the colours as straight steps between the stops. */
static int shade(PdfOut *o, const L2dPaint *g)
{
    struct buf b = { 0 };
    int object = pdf_object(o);
    buf_f(&b, "<</ShadingType %d/ColorSpace/DeviceRGB/Extend[true true]/Coords[", g->kind == L2D_LINEAR ? 2 : 3);
    if (g->kind == L2D_LINEAR) {
        const double v[] = { g->x0, g->y0, g->x1, g->y1 };
        for (int i = 0; i < 4; i++)
            buf_num(&b, v[i]);
    } else {
        const double v[] = { g->x0, g->y0, 0, g->x0, g->y0, g->radius };
        for (int i = 0; i < 6; i++)
            buf_num(&b, v[i]);
    }
    buf_f(&b, "]/Function<</FunctionType 3/Domain[0 1]/Functions[");
    int n = g->nstops;
    for (int i = -1; i < n; i++) {      /* from 0 to the first, between them, from the last to 1 */
        uint32_t c0 = g->stops[i < 0 ? 0 : i].argb, c1 = g->stops[i + 1 < n ? i + 1 : n - 1].argb;
        buf_f(&b, "<</FunctionType 2/Domain[0 1]/N 1/C0[");
        for (int k = 16; k >= 0; k -= 8)
            buf_num(&b, (c0 >> k & 255) / 255.0);
        buf_f(&b, "]/C1[");
        for (int k = 16; k >= 0; k -= 8)
            buf_num(&b, (c1 >> k & 255) / 255.0);
        buf_f(&b, "]>>");
    }
    buf_f(&b, "]/Bounds[");
    double at = 0;
    for (int i = 0; i < n; i++) {       /* they may only rise, inside 0 to 1 */
        at = fmin(1, fmax(at, g->stops[i].at));
        buf_num(&b, at);
    }
    buf_f(&b, "]/Encode[");
    for (int i = -1; i < n; i++)
        buf_f(&b, "0 1 ");
    buf_f(&b, "]>>>>");
    pdf_begin(o, object);
    if (b.failed)
        o->failed = 1;
    else
        fwrite(b.p, 1, b.n, o->f);
    pdf_end(o);
    buf_free(&b);
    return object;
}

/* Alpha of a paint; a gradient has one for all of it, the mean. */
static double alpha_of(const L2dPaint *g)
{
    double a = 0;
    if (g->kind == L2D_COLOR || g->nstops < 1)
        return (g->argb >> 24) / 255.0;
    for (int i = 0; i < g->nstops; i++)
        a += (g->stops[i].argb >> 24) / 255.0;
    return a / g->nstops;
}

static uint32_t color_of(const L2dPaint *g)
{
    return g->kind == L2D_COLOR || g->nstops < 1 ? g->argb : g->stops[0].argb;
}

static void on_fill(void *data, const L2dState *st, const L2dPath *a, int rule, const L2dPaint *paint)
{
    struct page *p = data;
    double alpha = alpha_of(paint) * st->alpha, box[4];
    if (alpha <= 0 || !l2d_path_bounds(a, box))
        return;
    set_state(p, alpha, st->blend);
    if (paint->kind == L2D_COLOR || paint->nstops < 1) {
        set_color(p, paint->argb, 0);
        path(p, a, st->matrix);
        op(p, rule == L2D_EVENODD ? "f*" : "f");
        return;
    }
    int k = shade(p->o, paint);
    if (pdf_room(p->o, (void **)&p->shades, p->nshades, &p->capshades, sizeof *p->shades) != 0)
        return;
    p->shades[p->nshades++] = k;
    op(p, "q");
    path(p, a, st->matrix);
    op(p, rule == L2D_EVENODD ? "W* n" : "W n");
    const double m[] = { st->matrix.a, st->matrix.b, st->matrix.c, st->matrix.d, st->matrix.e, st->matrix.f };
    nums(p, m, 6);
    buf_f(&p->b, "cm\n/S%d sh\nQ\n", k);
}

static void on_stroke(void *data, const L2dState *st, const L2dPath *a, const L2dStroke *how, const L2dPaint *paint)
{
    struct page *p = data;
    L2dMatrix m = st->matrix;
    double alpha = alpha_of(paint) * st->alpha, scale = sqrt(fabs(m.a * m.d - m.b * m.c));
    if (alpha <= 0 || !(scale > 0))
        return;
    /* A pen that the transform makes an ellipse is drawn with it set. */
    int round = fabs(m.a * m.c + m.b * m.d) < 1e-6 * scale * scale &&
                fabs(hypot(m.a, m.b) - hypot(m.c, m.d)) < 1e-6 * scale;
    set_state(p, alpha, st->blend);
    set_color(p, color_of(paint), 1);
    double unit = round ? scale : 1, limit = how->miter_limit > 0 ? how->miter_limit : 10;
    int extra = !round || how->ndash > 0 || limit != 10;
    if (extra)
        op(p, "q");
    if (!round) {
        nums(p, (double[]){ m.a, m.b, m.c, m.d, m.e, m.f }, 6);
        op(p, "cm");
        m = l2d_identity();
    }
    double width = how->width * unit;
    if (width != p->look.width || extra) {
        buf_num(&p->b, width);
        op(p, "w");
    }
    if (how->cap != p->look.cap)
        buf_f(&p->b, "%d J\n", how->cap);
    if (how->join != p->look.join)
        buf_f(&p->b, "%d j\n", how->join);
    if (limit != 10) {
        buf_num(&p->b, limit);
        op(p, "M");
    }
    if (!extra) {
        p->look.width = width;
        p->look.cap = how->cap;
        p->look.join = how->join;
    }
    if (how->ndash > 0) {
        buf_f(&p->b, "[");
        for (int i = 0; i < how->ndash && i < 8; i++)
            buf_num(&p->b, fmax(0, how->dash[i]) * unit);
        buf_f(&p->b, "]");
        buf_num(&p->b, fmax(0, how->dash_phase) * unit);
        op(p, "d");
    }
    op(p, path(p, a, m) ? "S" : "n");
    if (extra)
        op(p, "Q");
}

/* ---- Pictures --------------------------------------------------------------------------- */

struct jpeg_fail { struct jpeg_error_mgr m; jmp_buf back; };
static void jpeg_failed(j_common_ptr c) { longjmp(((struct jpeg_fail *)c->err)->back, 1); }
static void jpeg_quiet(j_common_ptr c) { (void)c; }

/* RGB as a JPEG file in memory (free() it); NULL: it could not be made. */
static unsigned char *as_jpeg(const uint8_t *rgb, int w, int h, size_t *size)
{
    struct jpeg_compress_struct c;
    struct jpeg_fail e;
    unsigned char *volatile out = NULL;
    size_t n = 0;
    c.err = jpeg_std_error(&e.m);
    e.m.error_exit = jpeg_failed;
    e.m.output_message = jpeg_quiet;
    unsigned char *where = NULL;
    if (setjmp(e.back)) {
        jpeg_destroy_compress(&c);
        return NULL;
    }
    jpeg_create_compress(&c);
    jpeg_mem_dest(&c, &where, &n);
    c.image_width = (JDIMENSION)w;
    c.image_height = (JDIMENSION)h;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, 90, TRUE);
    jpeg_start_compress(&c, TRUE);
    while (c.next_scanline < c.image_height) {
        JSAMPROW row = (JSAMPROW)(rgb + (size_t)c.next_scanline * (size_t)w * 3);
        jpeg_write_scanlines(&c, &row, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    out = where;
    *size = n;
    return out;
}

/* A photograph: many different colours beside each other. A drawing or a
   screenshot must not become a JPEG, which smears its edges. */
static int is_photo(const uint8_t *rgb, size_t pixels)
{
    size_t same = 0;
    for (size_t i = 1; i < pixels; i++)
        same += !memcmp(rgb + 3 * i, rgb + 3 * i - 3, 3);
    return pixels > 10000 && same < pixels / 4;
}

/* The picture's index, writing it if it is new; -1: no memory. */
static int image_of(PdfOut *o, const L2dSurface *s)
{
    uint32_t h = 2166136261u;
    size_t n = (size_t)s->width * (size_t)s->height;
    int clear = 0;
    for (int y = 0; y < s->height; y++)
        for (int x = 0; x < s->width; x++) {
            uint32_t v = s->pixels[(size_t)y * (size_t)s->stride + (size_t)x];
            h = (h ^ v) * 16777619u;
            h ^= h >> 13;
            clear |= v >> 24 != 255;
        }
    for (int i = 0; i < o->nimages; i++)
        if (o->images[i].hash == h && o->images[i].width == s->width && o->images[i].height == s->height)
            return i;
    uint8_t *rgba = malloc(n * 4), *mask = clear ? malloc(n) : NULL;
    if (!rgba || (clear && !mask) ||
        pdf_room(o, (void **)&o->images, o->nimages, &o->capimages, sizeof *o->images) != 0) {
        free(rgba);
        free(mask);
        o->failed = 1;
        return -1;
    }
    l2d_surface_to_rgba(s, rgba);
    for (size_t i = 0; i < n; i++) {
        if (mask)
            mask[i] = rgba[4 * i + 3];
        memmove(rgba + 3 * i, rgba + 4 * i, 3);
    }
    char dict[256], more[64] = "";
    int object = pdf_object(o);
    if (mask) {
        int k = pdf_object(o);
        snprintf(dict, sizeof dict, "/Type/XObject/Subtype/Image/Width %d/Height %d/ColorSpace/DeviceGray/BitsPerComponent 8",
                 s->width, s->height);
        pdf_stream(o, k, dict, mask, n, 1);
        snprintf(more, sizeof more, "/SMask %d 0 R", k);
    }
    size_t size;
    unsigned char *jpeg = is_photo(rgba, n) ? as_jpeg(rgba, s->width, s->height, &size) : NULL;
    snprintf(dict, sizeof dict,
             "/Type/XObject/Subtype/Image/Width %d/Height %d/ColorSpace/DeviceRGB/BitsPerComponent 8%s%s", s->width,
             s->height, more, jpeg ? "/Filter/DCTDecode" : "");
    pdf_stream(o, object, dict, jpeg ? jpeg : rgba, jpeg ? size : n * 3, !jpeg);
    free(jpeg);
    free(rgba);
    free(mask);
    o->images[o->nimages] = (struct pdf_image){ h, s->width, s->height, object };
    return o->nimages++;
}

static void on_image(void *data, const L2dState *st, const L2dSurface *s, double x, double y, double w, double h)
{
    struct page *p = data;
    int i = st->alpha > 0 ? image_of(p->o, s) : -1;
    if (i < 0)
        return;
    use(p, i, 2);
    set_state(p, st->alpha, st->blend);
    /* A PDF's picture is 1 by 1, its first row at the top, y going up. */
    L2dMatrix m = l2d_multiply((L2dMatrix){ w, 0, 0, -h, x, y + h }, st->matrix);
    op(p, "q");
    nums(p, (double[]){ m.a, m.b, m.c, m.d, m.e, m.f }, 6);
    buf_f(&p->b, "cm\n/I%d Do\nQ\n", i);
}

/* ---- Text --------------------------------------------------------------------------------- */

static void as_areas(struct page *p, const L2dState *st, L2dFont *f, double size, const L2dGlyph *g, int n,
                     const L2dPaint *paint)
{
    for (int i = 0; i < n; i++) {
        L2dPath *a = l2d_path_new(), *b = l2d_path_new();
        L2dMatrix m = { size, 0, 0, size, g[i].x, g[i].y };
        if (l2d_font_outline(f, g[i].glyph, a) == 0) {
            l2d_path_add(b, a, &m);
            on_fill(p, st, b, L2D_NONZERO, paint);
        }
        l2d_path_free(a);
        l2d_path_free(b);
    }
}

static void on_glyphs(void *data, const L2dState *st, L2dFont *f, double size, const L2dGlyph *g, int n,
                      const L2dPaint *paint)
{
    struct page *p = data;
    double alpha = alpha_of(paint) * st->alpha;
    struct pdf_font *font = pdf_font_of(p->o, f);
    if (alpha <= 0 || !font)
        return;
    if (!font->kind) {
        as_areas(p, st, f, size, g, n, paint);
        return;
    }
    int number = (int)(font - p->o->fonts);
    use(p, number, 1);
    set_state(p, alpha, st->blend);
    set_color(p, color_of(paint), 0);
    buf_f(&p->b, "BT\n/F%d 1 Tf\n", number);
    for (int i = 0; i < n;) {
        /* Letters that stand for nothing in the text (a hyphen at a line's
           end, the second print of a made-up bold) say so, or copying the
           text would bring them along. */
        int silent = g[i].ch == 0 || g[i].ch == 0xAD;
        L2dMatrix m = l2d_multiply((L2dMatrix){ size, 0, 0, -size, g[i].x, g[i].y }, st->matrix);
        if (silent)
            buf_f(&p->b, "/Span<</ActualText%s>>BDC\n", g[i].ch ? "<FEFF00AD>" : "()");
        nums(p, (double[]){ m.a, m.b, m.c, m.d, m.e, m.f }, 6);
        op(p, "Tm");
        buf_f(&p->b, "[<");
        double pen = g[i].x;            /* where the PDF's reader is by the widths alone */
        int first = i;
        for (; i < n && g[i].y == g[first].y && (g[i].ch == 0 || g[i].ch == 0xAD) == silent; i++) {
            int k = g[i].glyph;
            if (k < 0 || k >= font->glyphs)
                k = 0;
            long off = lround((pen - g[i].x) / size * 1000);
            if (labs(off) > 1000000)
                break;
            if (off) {
                buf_f(&p->b, ">%ld<", off);
                pen -= off * size / 1000;
            }
            buf_f(&p->b, "%04X", (unsigned)k);
            if (font->ch[k] <= 1)
                font->ch[k] = silent ? 1 : g[i].ch + 1;
            pen += round(l2d_font_advance(f, k) * 1000) / 1000 * size;
        }
        buf_f(&p->b, ">]TJ\n");
        if (silent)
            op(p, "EMC");
    }
    op(p, "ET");
}

/* ---- Links ------------------------------------------------------------------------------------ */

static void on_link(void *data, const L2dState *st, double x, double y, double w, double h, const char *uri)
{
    struct page *p = data;
    double box[4] = { INFINITY, INFINITY, -INFINITY, -INFINITY };
    for (int i = 0; i < 4; i++) {
        double u = x + (i & 1 ? w : 0), v = y + (i & 2 ? h : 0);
        l2d_apply(st->matrix, &u, &v);
        box[0] = fmin(box[0], u);
        box[1] = fmin(box[1], p->height - v);
        box[2] = fmax(box[2], u);
        box[3] = fmax(box[3], p->height - v);
    }
    buf_f(&p->links, "<</Type/Annot/Subtype/Link/Border[0 0 0]/Rect[");
    for (int i = 0; i < 4; i++)
        buf_num(&p->links, box[i]);
    buf_f(&p->links, "]");
    if (!strncmp(uri, "#page=", 6)) {
        int to = atoi(uri + 6);         /* by its number: the page may not be there yet */
        buf_f(&p->links, "/Dest[%d/Fit]", to > 0 ? to - 1 : 0);
    } else if (*uri == '#') {
        buf_f(&p->links, "/Dest");
        buf_hex(&p->links, uri + 1);    /* pdf_anchor says where */
    } else {
        buf_f(&p->links, "/A<</S/URI/URI(");
        for (const char *s = uri; *s; s++) {
            if (strchr("()\\", *s))
                buf_add(&p->links, "\\", 1);
            if ((unsigned char)*s > ' ' && (unsigned char)*s < 127)
                buf_add(&p->links, s, 1);
            else
                buf_f(&p->links, "%%%02X", (unsigned char)*s);
        }
        buf_f(&p->links, ")>>");
    }
    buf_f(&p->links, ">>\n");
}

/* ---- The page ------------------------------------------------------------------------------------ */

L2dCanvas *pdf_page(PdfOut *o, double width, double height)
{
    static const L2dDevice device = { on_save, on_restore, on_clip, on_fill, on_stroke, on_image, on_glyphs, on_link, NULL };
    pdf_page_end(o);
    int cap = o->cappages;
    if (pdf_room(o, (void **)&o->page, o->npages, &o->cappages, sizeof *o->page) != 0)
        return NULL;
    if (cap != o->cappages) {
        double *h = realloc(o->page_height, (size_t)o->cappages * sizeof *h);
        if (!h) {
            o->cappages = cap;
            o->failed = 1;
            return NULL;
        }
        o->page_height = h;
    }
    struct page *p = calloc(1, sizeof *p);
    o->canvas = p ? l2d_canvas_device(&device, p) : NULL;
    if (!o->canvas) {
        free(p);
        o->failed = 1;
        return NULL;
    }
    *p = (struct page){ .o = o, .object = pdf_object(o), .width = width, .height = height,
                        .look = { .state = -1, .width = 1 } };
    o->page[o->npages] = p->object;
    o->page_height[o->npages++] = height;
    o->now = p;
    buf_f(&p->b, "1 0 0 -1 0 ");
    buf_num(&p->b, height);
    op(p, "cm");
    return o->canvas;
}

void pdf_page_end(PdfOut *o)
{
    struct page *p = o->now;
    struct buf b = { 0 };
    if (!p)
        return;
    while (p->nsaved)
        on_restore(p);
    int contents = pdf_object(o);
    if (p->b.failed || p->links.failed)
        o->failed = 1;
    else
        pdf_stream(o, contents, "", p->b.p, p->b.n, 1);
    buf_f(&b, "<</Type/Page/Parent %d 0 R/MediaBox[0 0 ", o->pages);
    buf_num(&b, p->width);
    buf_num(&b, p->height);
    buf_f(&b, "]/Contents %d 0 R/Resources<<", contents);
    static const struct { const char *name; char letter; uint8_t bit; } kinds[] = {
        { "Font", 'F', 1 }, { "XObject", 'I', 2 }, { "ExtGState", 'G', 4 },
    };
    for (int k = 0; k < 3; k++) {
        int any = 0;
        for (int i = 0; i < p->nused; i++) {
            if (!(p->used[i] & kinds[k].bit))
                continue;
            if (!any++)
                buf_f(&b, "/%s<<", kinds[k].name);
            buf_f(&b, "/%c%d %d 0 R", kinds[k].letter, i,
                  k == 0 ? o->fonts[i].object : k == 1 ? o->images[i].object : o->states[i].object);
        }
        if (any)
            buf_f(&b, ">>");
    }
    if (p->nshades) {
        buf_f(&b, "/Shading<<");
        for (int i = 0; i < p->nshades; i++)
            buf_f(&b, "/S%d %d 0 R", p->shades[i], p->shades[i]);
        buf_f(&b, ">>");
    }
    buf_f(&b, ">>");
    if (p->links.n) {
        buf_f(&b, "/Annots[");
        buf_add(&b, p->links.p, p->links.n);
        buf_f(&b, "]");
    }
    buf_f(&b, ">>");
    pdf_begin(o, p->object);
    if (b.failed)
        o->failed = 1;
    else
        fwrite(b.p, 1, b.n, o->f);
    pdf_end(o);
    buf_free(&b);
    buf_free(&p->b);
    buf_free(&p->links);
    free(p->saved);
    free(p->used);
    free(p->shades);
    free(p);
    o->now = NULL;
    l2d_canvas_free(o->canvas);
    o->canvas = NULL;
}
