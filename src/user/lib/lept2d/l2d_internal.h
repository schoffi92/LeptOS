/*
 * l2d_internal.h - liblept2d's own (lept2d.h is the library's interface).
 *
 *   path.c    transforms, paths, their curves cut into lines
 *   stroke.c  a stroke as the area to fill
 *   raster.c  areas to coverage: how much of each pixel is inside
 *   canvas.c  the canvas: state, clipping, colours, images, blending
 *   font.c    fonts (FreeType), the cache of small glyphs
 *   pool.c    the threads
 */
#pragma once

#include "lept2d.h"

#define L2D_PRIVATE __attribute__((visibility("hidden")))

/* Lines in device space, in 1/256 pixels: what the rasterizer takes. */
struct l2d_edge { int32_t x0, y0, x1, y1; };
struct l2d_edges {
    struct l2d_edge *v;
    int n, cap, failed;
    int32_t minx, miny, maxx, maxy;     /* of all of them; n > 0 */
};
L2D_PRIVATE void l2d_edges_add(struct l2d_edges *e, double x0, double y0, double x1, double y1);
L2D_PRIVATE void l2d_edges_free(struct l2d_edges *e);

/* A curve becomes lines this near to it, in pixels. */
#define L2D_FLAT 0.025
/* The path through m as closed figures of lines. */
L2D_PRIVATE void l2d_path_edges(const L2dPath *p, L2dMatrix m, struct l2d_edges *out);
/* The path's curves as lines no further than `tolerance` from them.
   smooth: the point is inside a curve, not a corner. */
L2D_PRIVATE void l2d_path_flatten(const L2dPath *p, const L2dMatrix *m, double tolerance,
                                  void (*point)(void *data, int op, double x, double y, int smooth), void *data);
L2D_PRIVATE void l2d_stroke_edges(const L2dPath *p, const L2dStroke *how, L2dMatrix m, struct l2d_edges *out);
/* How much m enlarges, on average. */
L2D_PRIVATE double l2d_scale_of(L2dMatrix m);

/* A box of pixels, x1 and y1 outside it. */
struct l2d_box { int x0, y0, x1, y1; };
L2D_PRIVATE struct l2d_box l2d_edges_box(const struct l2d_edges *e, struct l2d_box in);
/* The coverage (0 to 255) of box's pixels, into out (a row every `stride`
   bytes). acc: (width + 2) * height zeroes; zeroes again afterwards. */
L2D_PRIVATE void l2d_coverage(const struct l2d_edges *e, int rule, struct l2d_box box, int32_t *acc, uint8_t *out,
                              int stride);

/* work(data, i) for i below n, on several threads if `large`. */
L2D_PRIVATE void l2d_parallel(int n, int large, void (*work)(void *data, int i), void *data);

/* A small glyph's coverage, from the cache; l2d_glyph_lock holds it still. */
struct l2d_mask { int x, y, w, h; const uint8_t *a; };     /* x, y: from the baseline's start */
L2D_PRIVATE void l2d_glyph_lock(void);
L2D_PRIVATE void l2d_glyph_unlock(void);
L2D_PRIVATE int  l2d_glyph_mask(L2dFont *f, int glyph, double px, int quarter, struct l2d_mask *out);

static inline uint32_t l2d_mul(uint32_t a, uint32_t b)     /* of 255ths, rounded */
{
    uint32_t t = a * b + 128;
    return (t + (t >> 8)) >> 8;
}
