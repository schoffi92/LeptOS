/*
 * raster.c - how much of each pixel an area covers.
 *
 * Every edge adds, to each pixel it goes through, how much of the pixel's
 * height it crosses and how much of that lies to its right; summed along
 * the row from the left, that is the part of each pixel inside the area,
 * exactly (in 1/256 pixels, whole numbers: the same on every machine).
 * Edges going up count against those going down, so the sum also says how
 * many times the area goes round the pixel, which the fill rules look at.
 */
#include <string.h>

#include "l2d_internal.h"

#define FULL (256 * 512)                /* a whole pixel */

static inline int32_t between(int32_t a, int32_t b, int64_t part, int64_t whole)
{
    return a + (int32_t)(((int64_t)(b - a) * part) / whole);
}

/* The part of an edge inside one row: it crosses dy (with its sign) of it,
   between xa and xb. */
static void row_part(int32_t *row, int32_t xa, int32_t xb, int32_t dy)
{
    if (xa > xb) {
        int32_t t = xa;
        xa = xb;
        xb = t;
    }
    int c0 = xa >> 8, c1 = xb >> 8;
    if (c0 == c1 || xa == xb) {
        int32_t mean = (xa & 255) + (xb - (c0 << 8));
        row[c0] += dy * (512 - mean);
        row[c0 + 1] += dy * mean;
        return;
    }
    int32_t done = 0, x = xa;
    for (int c = c0; c <= c1; c++) {
        int32_t nx = c == c1 ? xb : (c + 1) << 8;
        int32_t upto = (int32_t)((int64_t)dy * (nx - xa) / (xb - xa)), d = upto - done;
        int32_t mean = (x - (c << 8)) + (nx - (c << 8));
        row[c] += d * (512 - mean);
        row[c + 1] += d * mean;
        done = upto;
        x = nx;
    }
}

/* An edge with x inside [0, w * 256] and y inside the box. */
static void inside(int32_t *acc, int w, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int dir)
{
    if (y0 == y1)
        return;
    int64_t h = y1 - y0;
    for (int r = y0 >> 8; r <= (y1 - 1) >> 8; r++) {
        int32_t ya = r << 8 > y0 ? r << 8 : y0, yb = (r + 1) << 8 < y1 ? (r + 1) << 8 : y1;
        row_part(acc + (size_t)r * (size_t)(w + 2), between(x0, x1, ya - y0, h), between(x0, x1, yb - y0, h),
                 (yb - ya) * dir);
    }
}

static void edge(int32_t *acc, int w, int hgt, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    int dir = 1;
    int32_t W = w * 256, H = hgt * 256;
    if (y0 == y1)
        return;
    if (y0 > y1) {
        int32_t t = x0; x0 = x1; x1 = t;
        t = y0; y0 = y1; y1 = t;
        dir = -1;
    }
    if (y1 <= 0 || y0 >= H)
        return;
    int32_t ox = x0, oy = y0;
    int64_t h = (int64_t)y1 - y0;
    if (y1 > H) {
        x1 = between(ox, x1, H - oy, h);
        y1 = H;
        h = (int64_t)y1 - oy;
    }
    if (y0 < 0) {
        x0 = between(ox, x1, -oy, h);
        y0 = 0;
        h = y1;
    }
    if (h <= 0)
        return;
    /* Left of the box it counts as if along its left side; right of it, it
       changes nothing. Cut where it crosses the sides. */
    int32_t ys[4] = { y0, y0, y1, y1 }, xs[4] = { x0, x0, x1, x1 };
    int32_t first = x0 < x1 ? 0 : W, second = x0 < x1 ? W : 0;
    int32_t lo = x0 < x1 ? x0 : x1, hi = x0 < x1 ? x1 : x0;
    if (lo < first && first < hi) {
        ys[1] = between(y0, y1, (int64_t)first - x0, (int64_t)x1 - x0);
        xs[1] = first;
    }
    if (lo < second && second < hi) {
        ys[2] = between(y0, y1, (int64_t)second - x0, (int64_t)x1 - x0);
        xs[2] = second;
    }
    for (int i = 0; i < 3; i++) {
        int32_t a = xs[i], b = xs[i + 1];
        a = a < 0 ? 0 : a > W ? W : a;
        b = b < 0 ? 0 : b > W ? W : b;
        if (ys[i] < ys[i + 1])
            inside(acc, w, a, ys[i], b, ys[i + 1], dir);
    }
}

struct l2d_box l2d_edges_box(const struct l2d_edges *e, struct l2d_box in)
{
    if (!e->n)
        return (struct l2d_box){ 0, 0, 0, 0 };
    struct l2d_box b = { e->minx >> 8, e->miny >> 8, (e->maxx + 255) >> 8, (e->maxy + 255) >> 8 };
    if (b.x0 < in.x0) b.x0 = in.x0;
    if (b.y0 < in.y0) b.y0 = in.y0;
    if (b.x1 > in.x1) b.x1 = in.x1;
    if (b.y1 > in.y1) b.y1 = in.y1;
    if (b.x0 >= b.x1 || b.y0 >= b.y1)
        return (struct l2d_box){ 0, 0, 0, 0 };
    return b;
}

void l2d_coverage(const struct l2d_edges *e, int rule, struct l2d_box b, int32_t *acc, uint8_t *out, int stride)
{
    int w = b.x1 - b.x0, h = b.y1 - b.y0;
    for (int i = 0; i < e->n; i++) {
        const struct l2d_edge *v = &e->v[i];
        edge(acc, w, h, v->x0 - b.x0 * 256, v->y0 - b.y0 * 256, v->x1 - b.x0 * 256, v->y1 - b.y0 * 256);
    }
    for (int y = 0; y < h; y++, out += stride) {
        int32_t *row = acc + (size_t)y * (size_t)(w + 2);
        int32_t sum = 0;
        for (int x = 0; x < w; x++) {
            sum += row[x];
            int64_t s = sum < 0 ? -(int64_t)sum : sum;
            if (rule == L2D_EVENODD) {
                s %= 2 * FULL;
                if (s > FULL)
                    s = 2 * FULL - s;
            } else if (s > FULL) {
                s = FULL;
            }
            out[x] = (uint8_t)((s * 255 + FULL / 2) / FULL);
        }
        memset(row, 0, (size_t)(w + 2) * sizeof *row);
    }
}
