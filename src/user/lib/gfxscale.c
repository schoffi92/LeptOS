/*
 * gfxscale.c - pictures scaled to any size (gfx.h: gfx_scale, gfx_fit): a
 * game's or a film's frame in a bigger window.
 *
 * Smooth scaling is bilinear, in two passes: a row of the source is
 * stretched across once and kept while the rows of the window between it
 * and the next one are mixed from the two. Red and blue are mixed in one
 * multiplication, green in another, 8 bits of fraction each.
 *
 * It works in columns of STRIP pixels, whose rows fit on the stack: no
 * memory to ask for, so nothing can fail.
 */
#include "gfx.h"

#define STRIP 256
#define ONE   65536LL           /* 1 in 16.16 fixed point */

int gfx_fit(int sw, int sh, int w, int h, int mode, int *x, int *y, int *fw, int *fh)
{
    if (sw <= 0 || sh <= 0 || w <= 0 || h <= 0) {
        *x = *y = *fw = *fh = 0;
        return 0;
    }
    if (mode == GFX_FIT_FILL) {
        *fw = w;
        *fh = h;
    } else if (mode == GFX_FIT_KEEP) {
        /* As wide as the box, or as high: whichever fits. */
        if ((int64_t)w * sh <= (int64_t)h * sw) {
            *fw = w;
            *fh = (int)(((int64_t)w * sh + sw / 2) / sw);
        } else {
            *fh = h;
            *fw = (int)(((int64_t)h * sw + sh / 2) / sh);
        }
        if (*fw < 1) *fw = 1;
        if (*fh < 1) *fh = 1;
    } else {
        *fw = sw;
        *fh = sh;
    }
    *x = (w - *fw) / 2;
    *y = (h - *fh) / 2;
    return 1;
}

static inline uint32_t mix(uint32_t a, uint32_t b, uint32_t f)      /* f: 0..256 of b */
{
    uint32_t rb = ((a & 0xFF00FF) * (256 - f) + (b & 0xFF00FF) * f) >> 8;
    uint32_t g = ((a & 0x00FF00) * (256 - f) + (b & 0x00FF00) * f) >> 8;
    return (rb & 0xFF00FF) | (g & 0x00FF00);
}

/* Where the middle of pixel i of n lies among the s pixels it is made of:
   the pixel before it, and how far (0..255) towards the next. */
static inline int between(int i, int n, int s, uint32_t *f)
{
    int64_t at = ((2 * (int64_t)i + 1) * s * ONE) / (2 * (int64_t)n) - ONE / 2;
    int64_t last = (s - 1) * ONE;
    if (at < 0) at = 0;
    if (at > last) at = last;
    *f = (uint32_t)(at & 0xFFFF) >> 8;
    return (int)(at >> 16);
}

static inline int nearest(int i, int n, int s)
{
    return (int)(((2 * (int64_t)i + 1) * s) / (2 * (int64_t)n));
}

/* A row of the source, stretched to the strip's n pixels. */
static void across(uint32_t *out, const uint32_t *row, int sw, const int *col,
                   const uint32_t *frac, int n)
{
    for (int i = 0; i < n; i++) {
        int c = col[i];
        out[i] = mix(row[c], row[c + 1 < sw ? c + 1 : c], frac[i]);
    }
}

static void down(uint32_t *restrict out, const uint32_t *restrict a, const uint32_t *restrict b,
                 uint32_t f, int n)
{
    for (int i = 0; i < n; i++)
        out[i] = mix(a[i], b[i], f);
}

void gfx_scale(struct gfx_window *w, const struct gfx_box *clip, int dx, int dy, int dw, int dh,
               const uint32_t *src, int sw, int sh, int stride, int smooth)
{
    if (!src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0 || stride < sw)
        return;
    int64_t x0 = dx, y0 = dy, x1 = (int64_t)dx + dw, y1 = (int64_t)dy + dh;
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > w->width) x1 = w->width;
    if (y1 > w->height) y1 = w->height;
    if (clip) {
        if (x0 < clip->x) x0 = clip->x;
        if (y0 < clip->y) y0 = clip->y;
        if (x1 > (int64_t)clip->x + clip->w) x1 = (int64_t)clip->x + clip->w;
        if (y1 > (int64_t)clip->y + clip->h) y1 = (int64_t)clip->y + clip->h;
    }
    if (x1 <= x0 || y1 <= y0)
        return;

    if (dw == sw && dh == sh) {                 /* its own size: a copy */
        for (int y = (int)y0; y < y1; y++) {
            const uint32_t *in = src + (size_t)(y - dy) * stride + (x0 - dx);
            uint32_t *out = w->pixels + (size_t)y * w->width + x0;
            for (int i = 0; i < x1 - x0; i++)
                out[i] = in[i] & 0xFFFFFF;
        }
        gfx_damage(w, (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0));
        return;
    }

    for (int sx = (int)x0; sx < x1; sx += STRIP) {
        int n = x1 - sx < STRIP ? (int)(x1 - sx) : STRIP;
        int col[STRIP];
        uint32_t frac[STRIP], rows[2][STRIP];
        int held[2] = { -1, -1 };               /* the source rows in rows[] */
        for (int i = 0; i < n; i++)
            col[i] = smooth ? between(sx + i - dx, dw, sw, &frac[i])
                            : nearest(sx + i - dx, dw, sw);
        for (int y = (int)y0; y < y1; y++) {
            uint32_t *out = w->pixels + (size_t)y * w->width + sx;
            if (!smooth) {
                const uint32_t *in = src + (size_t)nearest(y - dy, dh, sh) * stride;
                for (int i = 0; i < n; i++)
                    out[i] = in[col[i]] & 0xFFFFFF;
                continue;
            }
            uint32_t f;
            int a = between(y - dy, dh, sh, &f), b = a + 1 < sh ? a + 1 : a;
            /* Row r is kept in rows[r & 1]: a and a + 1 never share one. */
            if (held[a & 1] != a) {
                across(rows[a & 1], src + (size_t)a * stride, sw, col, frac, n);
                held[a & 1] = a;
            }
            if (held[b & 1] != b) {
                across(rows[b & 1], src + (size_t)b * stride, sw, col, frac, n);
                held[b & 1] = b;
            }
            down(out, rows[a & 1], rows[b & 1], f, n);
        }
    }
    gfx_damage(w, (int)x0, (int)y0, (int)(x1 - x0), (int)(y1 - y0));
}
