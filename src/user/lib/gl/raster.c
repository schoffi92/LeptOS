/*
 * Rasterization: which pixels a point, a line or a triangle covers, and
 * the depth, colour and texture coordinates of each (a "fragment"), which
 * fragment.c then puts through the per-fragment operations.
 *
 * Triangles. A pixel is covered when its centre (x + 0.5, y + 0.5) is
 * inside the triangle. Inside is decided by three edge functions,
 *
 *     E_ab(p) = (b.x - a.x) (p.y - a.y) - (b.y - a.y) (p.x - a.x)
 *
 * twice the signed area of the triangle a, b, p: positive when p is left
 * of the edge a -> b. For a counter-clockwise triangle the inside is left
 * of all three edges. They are computed exactly, in integers, on window
 * coordinates with 8 bits of sub-pixel precision, so two triangles that
 * share an edge see the same numbers on it. A centre exactly on an edge
 * (E = 0) belongs to one of the two triangles only: the one for which the
 * edge "owns" its boundary (owner()), a rule that always says yes for an
 * edge in one direction and no for the same edge reversed. So a mesh
 * draws every pixel once, with no gaps and no doubles (which blending
 * would show).
 *
 * The edge functions also give the barycentric weights of the pixel
 * centre, and from them its attributes. Depth is interpolated linearly in
 * the window; colours and texture coordinates "perspective-correct":
 * linear in the window are a/w and 1/w, so those are interpolated and
 * divided per pixel (otherwise a texture on a floor bends). Their rate of
 * change per pixel picks the mipmap level (texture.c): for s = S / Q, with
 * S and Q linear in the window, ds/dx = (dS/dx - s dQ/dx) / Q.
 *
 * A triangle is set up once (gl_raster_triangle: a struct gl_tri), then
 * drawn row by row (gl_raster_rows, raster_span). bands.c may give its
 * rows to several threads, each drawing the rows of its own bands.
 *
 * Lines are walked one pixel per column (or row, if steep): the "diamond
 * exit" rule of the spec, approximated as GL allows: each column the
 * line crosses at its pixel centre gets the pixel the line passes
 * through there, the last one left out (so a strip draws each joint
 * once). glLineStipple's pattern counts those steps. Points are squares
 * of glPointSize pixels.
 */
#include <math.h>
#include <string.h>

#include "gl_internal.h"

#define SUB 256                 /* sub-pixel steps per pixel */

/* ---- triangles --------------------------------------------------------- */

/* Does an edge with this direction own the pixels exactly on it? For any
   direction, exactly one of (dx, dy) and (-dx, -dy) says yes. */
static int owner(int64_t dx, int64_t dy)
{
    return dy < 0 || (dy == 0 && dx > 0);
}

/* One row y of a triangle: its pixels from x0 to x1 whose centres are
   inside. e: the three edge values at (x0, y)'s centre. */
static void raster_span(gl_context *c, const struct gl_tri *t, int y, const int64_t e[3],
                        struct gl_frag_info *fi)
{
    int64_t e0 = e[0], e1 = e[1], e2 = e[2];
    int na = t->na;
    fi->polygon = t->polygon;
    unsigned textured = t->textured;
    for (int x = t->x0; x <= t->x1; x++) {
        if (e0 + t->bias[0] >= 0 && e1 + t->bias[1] >= 0 && e2 + t->bias[2] >= 0) {
            float l0 = (float)e0 * t->inv_area, l1 = (float)e1 * t->inv_area,
                  l2 = (float)e2 * t->inv_area;
            /* From vertex 0: a flat polygon gets exactly its depth. */
            float zz = t->z[0] + l1 * (t->z[1] - t->z[0]) + l2 * (t->z[2] - t->z[0]);
            float w = l0 * t->iw[0] + l1 * t->iw[1] + l2 * t->iw[2];
            float rw = w != 0.0f ? 1.0f / w : 0.0f;
            float attr[A_COUNT];
            for (int k = 0; k < na; k++)
                attr[k] = (l0 * t->pa[0][k] + l1 * t->pa[1][k] + l2 * t->pa[2][k]) * rw;
            if (t->has_flat)
                memcpy(&attr[A_R], t->flat, 4 * sizeof(float));
            for (int u = 0; textured >> u; u++) {
                if (!(textured & (1u << u)))
                    continue;
                float s = attr[A_TEX(u)], tt = attr[A_TEX(u) + 1];
                fi->dsdx[u] = (t->dSx[u] - s * t->dQx) * rw;
                fi->dsdy[u] = (t->dSy[u] - s * t->dQy) * rw;
                fi->dtdx[u] = (t->dTx[u] - tt * t->dQx) * rw;
                fi->dtdy[u] = (t->dTy[u] - tt * t->dQy) * rw;
            }
            gl_fragment(c, x, y, zz, attr, fi);
        }
        /* One pixel right: p.x grows by SUB. */
        e0 -= t->ey[0] * SUB;
        e1 -= t->ey[1] * SUB;
        e2 -= t->ey[2] * SUB;
    }
}

void gl_raster_rows(gl_context *c, const struct gl_tri *t, int ylo, int yhi,
                    struct gl_frag_info *fi)
{
    if (ylo < t->y0) ylo = t->y0;
    if (yhi > t->y1) yhi = t->y1;
    if (ylo > yhi)
        return;
    /* The edge values at (x0, ylo): from row y0, ylo - y0 rows up. */
    int64_t up = (int64_t)(ylo - t->y0) * SUB, e[3];
    for (int i = 0; i < 3; i++)
        e[i] = t->e_row[i] + t->ex[i] * up;
    for (int y = ylo; y <= yhi; y++) {
        raster_span(c, t, y, e, fi);
        /* One row up: p.y grows by SUB. */
        for (int i = 0; i < 3; i++)
            e[i] += t->ex[i] * SUB;
    }
}

void gl_raster_triangle(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                        const struct gl_vertex *d, const float *flat)
{
    const struct gl_vertex *v[3] = { a, b, d };
    int64_t X[3], Y[3];
    for (int i = 0; i < 3; i++) {
        X[i] = (int64_t)lrintf(v[i]->win[0] * SUB);
        Y[i] = (int64_t)lrintf(v[i]->win[1] * SUB);
    }
    int64_t area = (X[1] - X[0]) * (Y[2] - Y[0]) - (Y[1] - Y[0]) * (X[2] - X[0]);
    if (area == 0)
        return;
    if (area < 0) {             /* make it counter-clockwise */
        const struct gl_vertex *tv = v[1]; v[1] = v[2]; v[2] = tv;
        int64_t t = X[1]; X[1] = X[2]; X[2] = t;
        t = Y[1]; Y[1] = Y[2]; Y[2] = t;
        area = -area;
    }

    /* The pixels to look at: the bounding box, inside the scissor box. */
    int64_t minx = X[0], maxx = X[0], miny = Y[0], maxy = Y[0];
    for (int i = 1; i < 3; i++) {
        if (X[i] < minx) minx = X[i];
        if (X[i] > maxx) maxx = X[i];
        if (Y[i] < miny) miny = Y[i];
        if (Y[i] > maxy) maxy = Y[i];
    }
    int bx0, by0, bx1, by1;
    if (!gl_scissor_box(c, &bx0, &by0, &bx1, &by1))
        return;
    int x0 = (int)(minx / SUB) - 1, x1 = (int)(maxx / SUB) + 1;
    int y0 = (int)(miny / SUB) - 1, y1 = (int)(maxy / SUB) + 1;
    if (x0 < bx0) x0 = bx0;
    if (y0 < by0) y0 = by0;
    if (x1 > bx1) x1 = bx1;
    if (y1 > by1) y1 = by1;
    if (x0 > x1 || y0 > y1)
        return;

    struct gl_tri t;
    t.x0 = x0; t.x1 = x1; t.y0 = y0; t.y1 = y1;

    /* Edge i runs from vertex i+1 to i+2 (opposite vertex i): its value is
       vertex i's barycentric weight (times the area). */
    for (int i = 0; i < 3; i++) {
        int j = (i + 1) % 3, k = (i + 2) % 3;
        t.ex[i] = X[k] - X[j];
        t.ey[i] = Y[k] - Y[j];
        int64_t px = (int64_t)x0 * SUB + SUB / 2, py = (int64_t)y0 * SUB + SUB / 2;
        t.e_row[i] = t.ex[i] * (py - Y[j]) - t.ey[i] * (px - X[j]);
        t.bias[i] = owner(t.ex[i], t.ey[i]) ? 0 : -1;
    }

    /* Attributes, pre-divided by w (only the na worth it: up to the last
       texture unit in use); depth as it is. */
    int na = gl_attr_count(c), units = (na - A_S) / 4;
    t.na = na;
    for (int i = 0; i < 3; i++) {
        t.iw[i] = v[i]->inv_w;
        t.z[i] = v[i]->win[2] + c->cur_zoffset;
        for (int k = 0; k < na; k++)
            t.pa[i][k] = v[i]->attr[k] * t.iw[i];
    }
    t.inv_area = 1.0f / (float)area;

    /* How each textured unit's S = s/w, T = t/w, and Q = 1/w change per
       pixel in x and y: a barycentric weight changes by -ey SUB / area
       per x, ex SUB / area per y. */
    t.textured = 0;
    for (int u = 0; u < LGL_MAX_TEXTURE_UNITS; u++)
        t.dSx[u] = t.dSy[u] = t.dTx[u] = t.dTy[u] = 0.0f;
    t.dQx = t.dQy = 0.0f;
    for (int u = 0; u < units; u++)
        if (gl_unit_texture(c, u))
            t.textured |= 1u << u;
    if (t.textured) {
        for (int i = 0; i < 3; i++) {
            float gx = -(float)(t.ey[i] * SUB) * t.inv_area, gy = (float)(t.ex[i] * SUB) * t.inv_area;
            for (int u = 0; u < units; u++) {
                if (!(t.textured & (1u << u)))
                    continue;
                const float *p = &t.pa[i][A_TEX(u)];
                t.dSx[u] += p[0] * gx; t.dSy[u] += p[0] * gy;
                t.dTx[u] += p[1] * gx; t.dTy[u] += p[1] * gy;
            }
            t.dQx += t.iw[i] * gx; t.dQy += t.iw[i] * gy;
        }
    }
    t.polygon = c->drawing_polygon;
    t.has_flat = flat != NULL;
    if (flat)
        memcpy(t.flat, flat, sizeof t.flat);
    gl_bands_add(c, &t);
}

/* ---- lines ------------------------------------------------------------- */

void gl_raster_line(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                    const float *flat)
{
    if (c->ntris)
        gl_bands_flush(c);              /* the triangles before it first */
    if (c->render_mode != GL_RENDER) {
        gl_feedback_line(c, a, b, flat);
        return;
    }
    float x0 = a->win[0], y0 = a->win[1], x1 = b->win[0], y1 = b->win[1];
    /* (Written so that a NaN is refused too: it would never end.) */
    if (!(fabsf(x0) < 1e6f && fabsf(y0) < 1e6f && fabsf(x1) < 1e6f && fabsf(y1) < 1e6f))
        return;
    float dx = x1 - x0, dy = y1 - y0;
    int xmajor = fabsf(dx) >= fabsf(dy);
    float len = xmajor ? dx : dy;
    if (len == 0.0f)
        return;
    int width = (int)(c->line_width + 0.5f);
    if (width < 1)
        width = 1;

    /* Walk the major axis from a to b; t runs 0..1. */
    float start = xmajor ? x0 : y0, end = xmajor ? x1 : y1;
    int step = end > start ? 1 : -1;
    /* The pixel columns whose centres the line passes, the last left out. */
    int i0, i1;
    if (step > 0) {
        i0 = (int)ceilf(start - 0.5f);
        i1 = (int)ceilf(end - 0.5f) - 1;
    } else {
        i0 = (int)floorf(start - 0.5f);
        i1 = (int)floorf(end - 0.5f) + 1;
    }

    int na = gl_attr_count(c), units = (na - A_S) / 4;
    float pa[2][A_COUNT];
    for (int k = 0; k < na; k++) {
        pa[0][k] = a->attr[k] * a->inv_w;
        pa[1][k] = b->attr[k] * b->inv_w;
    }
    /* Texture coordinates change along the line only: per pixel step. */
    struct gl_frag_info fi = { .polygon = c->drawing_polygon };
    float alen = fabsf(len);
    for (int u = 0; u < units; u++) {
        float ds = (b->attr[A_TEX(u)] - a->attr[A_TEX(u)]) / alen;
        float dt = (b->attr[A_TEX(u) + 1] - a->attr[A_TEX(u) + 1]) / alen;
        if (xmajor) { fi.dsdx[u] = ds; fi.dtdx[u] = dt; }
        else        { fi.dsdy[u] = ds; fi.dtdy[u] = dt; }
    }

    for (int i = i0; step > 0 ? i <= i1 : i >= i1; i += step) {
        if (c->line_stipple) {
            int bit = (c->stipple_counter++ / c->stipple_factor) & 15;
            if (!((c->stipple_pattern >> bit) & 1))
                continue;
        }
        float t = ((float)i + 0.5f - start) / len;
        if (t < 0.0f) t = 0.0f;
        if (t > 1.0f) t = 1.0f;
        float minor = xmajor ? y0 + t * dy : x0 + t * dx;
        float z = a->win[2] + t * (b->win[2] - a->win[2]) + c->cur_zoffset;
        float w = a->inv_w + t * (b->inv_w - a->inv_w);
        float rw = w != 0.0f ? 1.0f / w : 0.0f;
        int m0 = (int)floorf(minor - (float)(width - 1) * 0.5f);
        for (int m = m0; m < m0 + width; m++) {
            int x = xmajor ? i : m, y = xmajor ? m : i;
            if (x < 0 || y < 0 || x >= c->width || y >= c->height)
                continue;
            float attr[A_COUNT];
            for (int k = 0; k < na; k++)
                attr[k] = (pa[0][k] + t * (pa[1][k] - pa[0][k])) * rw;
            if (flat)
                memcpy(&attr[A_R], flat, 4 * sizeof(float));
            gl_fragment(c, x, y, z, attr, &fi);
        }
    }
}

/* ---- points ------------------------------------------------------------ */

void gl_raster_point(gl_context *c, const struct gl_vertex *v)
{
    if (c->ntris)
        gl_bands_flush(c);              /* the triangles before it first */
    if (c->render_mode != GL_RENDER) {
        gl_feedback_point(c, v);
        return;
    }
    /* GL_ARB_point_parameters: the size by the distance from the eye,
       within min..max. (The fade threshold only works with multisampling,
       which there is none of: kept, never used.) */
    float want = c->point_size;
    if (c->point_atten[0] != 1.0f || c->point_atten[1] != 0.0f || c->point_atten[2] != 0.0f) {
        float d = sqrtf(v->eye[0] * v->eye[0] + v->eye[1] * v->eye[1] + v->eye[2] * v->eye[2]);
        float k = c->point_atten[0] + c->point_atten[1] * d + c->point_atten[2] * d * d;
        want = k > 0.0f ? want * sqrtf(1.0f / k) : GL_MAX_POINT_SIZE;
    }
    if (want < c->point_min) want = c->point_min;
    if (want > c->point_max) want = c->point_max;
    if (want > GL_MAX_POINT_SIZE) want = GL_MAX_POINT_SIZE;
    int size = (int)(want + 0.5f);
    if (size < 1)
        size = 1;
    /* An odd size centres on the pixel the point is in; an even one on
       the pixel corner nearest to it. */
    int x0, y0;
    if (size & 1) {
        x0 = (int)floorf(v->win[0]) - (size - 1) / 2;
        y0 = (int)floorf(v->win[1]) - (size - 1) / 2;
    } else {
        x0 = (int)floorf(v->win[0] + 0.5f) - size / 2;
        y0 = (int)floorf(v->win[1] + 0.5f) - size / 2;
    }
    struct gl_frag_info fi = { .polygon = c->drawing_polygon };
    for (int y = y0; y < y0 + size; y++)
        for (int x = x0; x < x0 + size; x++)
            if (x >= 0 && y >= 0 && x < c->width && y < c->height) {
                float attr[A_COUNT];
                memcpy(attr, v->attr, sizeof attr);
                gl_fragment(c, x, y, v->win[2] + c->cur_zoffset, attr, &fi);
            }
}
