/*
 * Clipping, and from clip coordinates to the window.
 *
 * A vertex is inside the view volume when -w <= x, y, z <= w in clip
 * coordinates (after the projection, before dividing by w). Clipping
 * happens there, before the divide, so a vertex behind the eye (w < 0)
 * never gets divided: its triangle is cut at the near plane first.
 *
 *   points     kept or dropped whole
 *   lines      cut to the part inside (Liang-Barsky: the line as
 *              a + t (b - a), t narrowed plane by plane)
 *   triangles  cut plane by plane (Sutherland-Hodgman): the inside part
 *              of a triangle is a convex polygon of up to 9 vertices
 *
 * Then the divide by w (normalized device coordinates, -1..1) and the
 * viewport and depth range transform give window coordinates: x and y in
 * pixels, z from the near value (0) to the far one (1).
 */
#include <math.h>
#include <string.h>

#include "gl_internal.h"

/* Planes 0-5: the view volume; 6-11: glClipPlane, in eye coordinates. */
#define N_PLANES (6 + LGL_MAX_CLIP_PLANES)

/* The signed distance of v from plane p (>= 0: inside). */
static float plane_dist(const gl_context *ctx, const struct gl_vertex *v, int p)
{
    if (p >= 6) {
        const float *q = ctx->user_plane[p - 6], *e = v->eye;
        return q[0] * e[0] + q[1] * e[1] + q[2] * e[2] + q[3] * e[3];
    }
    const float *c = v->clip;
    switch (p) {
    case 0: return c[3] + c[0];     /* x >= -w */
    case 1: return c[3] - c[0];     /* x <=  w */
    case 2: return c[3] + c[1];
    case 3: return c[3] - c[1];
    case 4: return c[3] + c[2];
    default: return c[3] - c[2];
    }
}

/* out = a + t (b - a), every coordinate and attribute. */
static void lerp_vertex(struct gl_vertex *out, const struct gl_vertex *a,
                        const struct gl_vertex *b, float t)
{
    for (int i = 0; i < 4; i++) {
        out->clip[i] = a->clip[i] + t * (b->clip[i] - a->clip[i]);
        out->eye[i] = a->eye[i] + t * (b->eye[i] - a->eye[i]);
        out->back[i] = a->back[i] + t * (b->back[i] - a->back[i]);
    }
    int na = gl_attr_count(gl_current);    /* the texture units not in use: never set */
    for (int i = 0; i < na; i++)
        out->attr[i] = a->attr[i] + t * (b->attr[i] - a->attr[i]);
    out->clipmask = 0;
    out->edge = a->edge;
}

/* Divide by w, then the viewport: window coordinates. */
void gl_viewport_transform(gl_context *c, struct gl_vertex *v)
{
    float w = v->clip[3];
    if (fabsf(w) < 1e-30f)
        w = 1e-30f;
    float iw = 1.0f / w;
    float nx = v->clip[0] * iw, ny = v->clip[1] * iw, nz = v->clip[2] * iw;
    v->win[0] = (float)c->vp_x + (nx + 1.0f) * 0.5f * (float)c->vp_w;
    v->win[1] = (float)c->vp_y + (ny + 1.0f) * 0.5f * (float)c->vp_h;
    v->win[2] = c->near_val + (nz + 1.0f) * 0.5f * (c->far_val - c->near_val);
    v->inv_w = iw;
}

/* ---- points ------------------------------------------------------------ */

void gl_clip_point(gl_context *c, const struct gl_vertex *v)
{
    if (v->clipmask)
        return;
    struct gl_vertex p = *v;
    gl_viewport_transform(c, &p);
    gl_raster_point(c, &p);
}

/* ---- lines ------------------------------------------------------------- */

void gl_clip_line(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                  const struct gl_vertex *provoking)
{
    if (a->clipmask & b->clipmask)
        return;                     /* both outside the same plane */
    float t0 = 0.0f, t1 = 1.0f;
    unsigned crossed = a->clipmask | b->clipmask;
    for (int p = 0; p < N_PLANES; p++) {
        if (!(crossed & (1u << p)))
            continue;
        float da = plane_dist(c, a, p), db = plane_dist(c, b, p);
        if (da < 0 && db < 0)
            return;
        if (da < 0) {
            float t = da / (da - db);
            if (t > t0) t0 = t;
        } else if (db < 0) {
            float t = da / (da - db);
            if (t < t1) t1 = t;
        }
        if (t0 > t1)
            return;
    }
    struct gl_vertex va, vb;
    if (t0 > 0.0f) lerp_vertex(&va, a, b, t0); else va = *a;
    if (t1 < 1.0f) lerp_vertex(&vb, a, b, t1); else vb = *b;
    gl_viewport_transform(c, &va);
    gl_viewport_transform(c, &vb);
    float flat[4];
    const float *f = NULL;
    if (c->shade_model == GL_FLAT) {
        memcpy(flat, &provoking->attr[A_R], sizeof flat);
        f = flat;
    }
    gl_raster_line(c, &va, &vb, f);
}

/* ---- triangles --------------------------------------------------------- */

/* Clip polygon in[0..n) against plane p into out; returns the new count.
   A vertex's edge flag belongs to the edge that starts at it: the part
   of an original edge that survives keeps its flag, an edge running along
   the clipping plane is not a boundary of the polygon. */
static int clip_plane(const gl_context *c, struct gl_vertex *out, const struct gl_vertex *in,
                      int n, int p)
{
    int m = 0;
    for (int i = 0; i < n; i++) {
        const struct gl_vertex *cur = &in[i], *next = &in[(i + 1) % n];
        float dc = plane_dist(c, cur, p), dn = plane_dist(c, next, p);
        if (dc >= 0)
            out[m++] = *cur;
        if ((dc >= 0) != (dn >= 0)) {
            /* Always interpolate from the inside vertex, so a shared edge
               is cut at exactly the same point from both sides. */
            if (dc >= 0) {
                lerp_vertex(&out[m], cur, next, dc / (dc - dn));
                out[m].edge = 0;            /* leaving: along the plane */
            } else {
                lerp_vertex(&out[m], next, cur, dn / (dn - dc));
                out[m].edge = cur->edge;    /* entering: the rest of cur's edge */
            }
            m++;
        }
    }
    return m;
}

/* Which way a window-space polygon winds: > 0 counter-clockwise. From its
   first vertex and in double: a triangle of a pixel far from the origin is
   the small difference of large products, which a float does not have. */
static double signed_area(const struct gl_vertex *v, int n)
{
    double a = 0.0, x0 = v[0].win[0], y0 = v[0].win[1];
    for (int i = 1; i + 1 < n; i++) {
        const float *p = v[i].win, *q = v[i + 1].win;
        a += (p[0] - x0) * (q[1] - y0) - (q[0] - x0) * (p[1] - y0);
    }
    return a * 0.5;
}

void gl_clip_triangle(gl_context *c, const struct gl_vertex *a, const struct gl_vertex *b,
                      const struct gl_vertex *d, const struct gl_vertex *provoking,
                      unsigned edges)
{
    if (a->clipmask & b->clipmask & d->clipmask)
        return;                     /* wholly outside one plane */

    struct gl_vertex buf[2][GL_MAX_CLIP_VERTS];
    struct gl_vertex *v = buf[0];
    int n = 3;
    v[0] = *a; v[0].edge = (edges & 1) != 0;
    v[1] = *b; v[1].edge = (edges & 2) != 0;
    v[2] = *d; v[2].edge = (edges & 4) != 0;

    unsigned crossed = a->clipmask | b->clipmask | d->clipmask;
    for (int p = 0; p < N_PLANES && n >= 3; p++) {
        if (!(crossed & (1u << p)))
            continue;
        struct gl_vertex *out = (v == buf[0]) ? buf[1] : buf[0];
        n = clip_plane(c, out, v, n, p);
        v = out;
    }
    if (n < 3)
        return;

    for (int i = 0; i < n; i++)
        gl_viewport_transform(c, &v[i]);

    /* Front or back: the winding in the window, as glFrontFace says. */
    double area = signed_area(v, n);
    if (area == 0.0)
        return;                     /* seen edge-on: covers no pixel */
    int front = (area > 0.0) == (c->front_face == GL_CCW);
    if (c->cull) {
        if (c->cull_face == GL_FRONT_AND_BACK)
            return;
        if ((c->cull_face == GL_FRONT) == front)
            return;
    }

    /* A back face shows its back colours (two-sided lighting; the same as
       the front ones otherwise). */
    if (!front)
        for (int i = 0; i < n; i++)
            memcpy(&v[i].attr[A_R], v[i].back, 4 * sizeof(float));

    float flat[4];
    const float *f = NULL;
    if (c->shade_model == GL_FLAT) {
        memcpy(flat, front ? &provoking->attr[A_R] : provoking->back, sizeof flat);
        f = flat;
    }

    GLenum mode = c->poly_mode[front ? 0 : 1];

    /* glPolygonOffset: move the polygon's depth by factor times its
       steepest depth slope in the window, plus units times the smallest
       depth step (2^-24, as for a 24-bit depth buffer). */
    c->cur_zoffset = 0.0f;
    if ((mode == GL_FILL && c->offset_fill) || (mode == GL_LINE && c->offset_line) ||
        (mode == GL_POINT && c->offset_point)) {
        float ax = v[1].win[0] - v[0].win[0], ay = v[1].win[1] - v[0].win[1], az = v[1].win[2] - v[0].win[2];
        float bx = v[2].win[0] - v[0].win[0], by = v[2].win[1] - v[0].win[1], bz = v[2].win[2] - v[0].win[2];
        float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
        float slope = 0.0f;
        if (nz != 0.0f)
            slope = fmaxf(fabsf(nx / nz), fabsf(ny / nz));
        c->cur_zoffset = c->offset_factor * slope + c->offset_units * (1.0f / 16777216.0f);
    }
    c->drawing_polygon = 1;
    c->stipple_counter = 0;

    switch (mode) {
    case GL_POINT:
        for (int i = 0; i < n; i++)
            if (v[i].edge) {
                if (f) {
                    struct gl_vertex p = v[i];
                    memcpy(&p.attr[A_R], f, sizeof flat);
                    gl_raster_point(c, &p);
                } else {
                    gl_raster_point(c, &v[i]);
                }
            }
        break;
    case GL_LINE:
        for (int i = 0; i < n; i++)
            if (v[i].edge)
                gl_raster_line(c, &v[i], &v[(i + 1) % n], f);
        break;
    default:
        if (c->render_mode != GL_RENDER) {
            gl_feedback_polygon(c, v, n, f);
            break;
        }
        for (int i = 1; i + 1 < n; i++)
            gl_raster_triangle(c, &v[0], &v[i], &v[i + 1], f);
        break;
    }
    c->cur_zoffset = 0.0f;
    c->drawing_polygon = 0;
}
