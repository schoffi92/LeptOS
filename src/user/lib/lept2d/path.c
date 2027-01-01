/* path.c - transforms and paths (lept2d.h). */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "l2d_internal.h"

/* ---- Transforms --------------------------------------------------------- */

L2dMatrix l2d_identity(void) { return (L2dMatrix){ 1, 0, 0, 1, 0, 0 }; }
L2dMatrix l2d_translation(double x, double y) { return (L2dMatrix){ 1, 0, 0, 1, x, y }; }
L2dMatrix l2d_scaling(double x, double y) { return (L2dMatrix){ x, 0, 0, y, 0, 0 }; }

L2dMatrix l2d_rotation(double r)
{
    double s = sin(r), c = cos(r);
    return (L2dMatrix){ c, s, -s, c, 0, 0 };
}

L2dMatrix l2d_multiply(L2dMatrix m, L2dMatrix n)
{
    return (L2dMatrix){ m.a * n.a + m.b * n.c, m.a * n.b + m.b * n.d,
                        m.c * n.a + m.d * n.c, m.c * n.b + m.d * n.d,
                        m.e * n.a + m.f * n.c + n.e, m.e * n.b + m.f * n.d + n.f };
}

int l2d_invert(L2dMatrix m, L2dMatrix *out)
{
    double det = m.a * m.d - m.b * m.c;
    if (!isfinite(det) || fabs(det) < 1e-12)
        return -1;
    *out = (L2dMatrix){ m.d / det, -m.b / det, -m.c / det, m.a / det,
                        (m.c * m.f - m.d * m.e) / det, (m.b * m.e - m.a * m.f) / det };
    return 0;
}

void l2d_apply(L2dMatrix m, double *x, double *y)
{
    double u = *x, v = *y;
    *x = m.a * u + m.c * v + m.e;
    *y = m.b * u + m.d * v + m.f;
}

double l2d_scale_of(L2dMatrix m)
{
    return sqrt(fabs(m.a * m.d - m.b * m.c));
}

/* ---- Paths -------------------------------------------------------------- */

struct L2dPath {
    uint8_t *op;
    double *pt;                         /* x, y after each other */
    int nop, capop, npt, cappt;         /* npt: numbers, not points */
    double sx, sy, x, y;                /* the figure's start, where we are */
    int open;                           /* a figure is begun */
    int failed;
};

static const int points_of[] = { 1, 1, 2, 3, 0 };

L2dPath *l2d_path_new(void) { return calloc(1, sizeof(L2dPath)); }

void l2d_path_free(L2dPath *p)
{
    if (!p)
        return;
    free(p->op);
    free(p->pt);
    free(p);
}

void l2d_path_reset(L2dPath *p)
{
    p->nop = p->npt = p->open = p->failed = 0;
}

int l2d_path_error(const L2dPath *p) { return !p || p->failed; }

static void put(L2dPath *p, int op, const double *v)
{
    if (!p)
        return;
    int n = points_of[op] * 2;
    for (int i = 0; i < n; i++)
        if (!isfinite(v[i]))
            return;
    if (p->nop == p->capop) {
        int cap = p->capop ? p->capop * 2 : 16;
        uint8_t *o = realloc(p->op, (size_t)cap);
        if (!o) {
            p->failed = 1;
            return;
        }
        p->op = o;
        p->capop = cap;
    }
    if (p->npt + n > p->cappt) {
        int cap = p->cappt ? p->cappt * 2 : 32;
        double *d = realloc(p->pt, (size_t)cap * sizeof *d);
        if (!d) {
            p->failed = 1;
            return;
        }
        p->pt = d;
        p->cappt = cap;
    }
    p->op[p->nop++] = (uint8_t)op;
    if (n) {
        memcpy(p->pt + p->npt, v, (size_t)n * sizeof *v);
        p->npt += n;
        p->x = v[n - 2];
        p->y = v[n - 1];
    }
}

void l2d_path_move(L2dPath *p, double x, double y)
{
    put(p, L2D_MOVE, (double[]){ x, y });
    if (p)
        p->sx = x, p->sy = y, p->open = 1;
}

/* A line or curve with no move before it begins where the last figure did. */
static void begin(L2dPath *p)
{
    if (p && !p->open)
        l2d_path_move(p, p->nop ? p->sx : 0, p->nop ? p->sy : 0);
}

void l2d_path_line(L2dPath *p, double x, double y)
{
    begin(p);
    put(p, L2D_LINE, (double[]){ x, y });
}

void l2d_path_quad(L2dPath *p, double x1, double y1, double x, double y)
{
    begin(p);
    put(p, L2D_QUAD, (double[]){ x1, y1, x, y });
}

void l2d_path_cubic(L2dPath *p, double x1, double y1, double x2, double y2, double x, double y)
{
    begin(p);
    put(p, L2D_CUBIC, (double[]){ x1, y1, x2, y2, x, y });
}

void l2d_path_close(L2dPath *p)
{
    if (!p || !p->open)
        return;
    put(p, L2D_CLOSE, NULL);
    p->x = p->sx;
    p->y = p->sy;
    p->open = 0;
}

void l2d_path_rect(L2dPath *p, double x, double y, double w, double h)
{
    l2d_path_move(p, x, y);
    l2d_path_line(p, x + w, y);
    l2d_path_line(p, x + w, y + h);
    l2d_path_line(p, x, y + h);
    l2d_path_close(p);
}

void l2d_path_ellipse(L2dPath *p, double cx, double cy, double rx, double ry)
{
    const double k = 0.5522847498307936;        /* a quarter circle as a cubic */
    l2d_path_move(p, cx + rx, cy);
    l2d_path_cubic(p, cx + rx, cy + ry * k, cx + rx * k, cy + ry, cx, cy + ry);
    l2d_path_cubic(p, cx - rx * k, cy + ry, cx - rx, cy + ry * k, cx - rx, cy);
    l2d_path_cubic(p, cx - rx, cy - ry * k, cx - rx * k, cy - ry, cx, cy - ry);
    l2d_path_cubic(p, cx + rx * k, cy - ry, cx + rx, cy - ry * k, cx + rx, cy);
    l2d_path_close(p);
}

void l2d_path_walk(const L2dPath *p, void (*part)(void *data, int op, const double *points), void *data)
{
    const double *v = p ? p->pt : NULL;
    for (int i = 0; p && i < p->nop; i++) {
        part(data, p->op[i], v);
        v += points_of[p->op[i]] * 2;
    }
}

struct adding { L2dPath *to; const L2dMatrix *m; };

static void add_part(void *data, int op, const double *v)
{
    struct adding *a = data;
    double w[6];
    for (int i = 0; i < points_of[op]; i++) {
        w[i * 2] = v[i * 2];
        w[i * 2 + 1] = v[i * 2 + 1];
        if (a->m)
            l2d_apply(*a->m, &w[i * 2], &w[i * 2 + 1]);
    }
    if (op == L2D_MOVE)
        l2d_path_move(a->to, w[0], w[1]);
    else if (op == L2D_CLOSE)
        l2d_path_close(a->to);
    else
        put(a->to, op, w);
}

void l2d_path_add(L2dPath *p, const L2dPath *other, const L2dMatrix *m)
{
    struct adding a = { p, m };
    if (p && other != p)
        l2d_path_walk(other, add_part, &a);
}

int l2d_path_bounds(const L2dPath *p, double box[4])
{
    if (!p || !p->npt)
        return 0;
    box[0] = box[2] = p->pt[0];
    box[1] = box[3] = p->pt[1];
    for (int i = 0; i < p->npt; i += 2) {
        box[0] = fmin(box[0], p->pt[i]);
        box[1] = fmin(box[1], p->pt[i + 1]);
        box[2] = fmax(box[2], p->pt[i]);
        box[3] = fmax(box[3], p->pt[i + 1]);
    }
    return 1;
}

/* ---- Curves into lines ---------------------------------------------------- */

/* The steps for a curve whose second difference is at most d: the line
   between two points of it is off by d / (8 steps^2). */
static int steps_for(double d, double tolerance)
{
    double n = ceil(sqrt(d / (8 * tolerance)));
    return n < 1 ? 1 : n > 200 ? 200 : (int)n;
}

void l2d_path_flatten(const L2dPath *p, const L2dMatrix *m, double tol,
                      void (*point)(void *data, int op, double x, double y, int smooth), void *data)
{
    const double *v = p ? p->pt : NULL;
    double x = 0, y = 0;
    for (int i = 0; p && i < p->nop; i++) {
        int op = p->op[i], k = points_of[op];
        double w[6];
        for (int j = 0; j < k; j++) {
            w[j * 2] = v[j * 2];
            w[j * 2 + 1] = v[j * 2 + 1];
            if (m)
                l2d_apply(*m, &w[j * 2], &w[j * 2 + 1]);
        }
        v += k * 2;
        if (op == L2D_QUAD) {
            int n = steps_for(2 * hypot(x - 2 * w[0] + w[2], y - 2 * w[1] + w[3]), tol);
            for (int s = 1; s < n; s++) {
                double t = (double)s / n, u = 1 - t;
                point(data, L2D_LINE, u * u * x + 2 * u * t * w[0] + t * t * w[2],
                      u * u * y + 2 * u * t * w[1] + t * t * w[3], 1);
            }
        } else if (op == L2D_CUBIC) {
            double d = fmax(hypot(x - 2 * w[0] + w[2], y - 2 * w[1] + w[3]),
                            hypot(w[0] - 2 * w[2] + w[4], w[1] - 2 * w[3] + w[5]));
            int n = steps_for(6 * d, tol);
            for (int s = 1; s < n; s++) {
                double t = (double)s / n, u = 1 - t;
                double b0 = u * u * u, b1 = 3 * u * u * t, b2 = 3 * u * t * t, b3 = t * t * t;
                point(data, L2D_LINE, b0 * x + b1 * w[0] + b2 * w[2] + b3 * w[4],
                      b0 * y + b1 * w[1] + b2 * w[3] + b3 * w[5], 1);
            }
        }
        if (op == L2D_CLOSE) {
            point(data, L2D_CLOSE, 0, 0, 0);
        } else {
            x = w[k * 2 - 2];
            y = w[k * 2 - 1];
            point(data, op == L2D_MOVE ? L2D_MOVE : L2D_LINE, x, y, 0);
        }
    }
}

void l2d_edges_add(struct l2d_edges *e, double x0, double y0, double x1, double y1)
{
    if (e->n == e->cap) {
        int cap = e->cap ? e->cap * 2 : 64;
        struct l2d_edge *v = realloc(e->v, (size_t)cap * sizeof *v);
        if (!v) {
            e->failed = 1;
            return;
        }
        e->v = v;
        e->cap = cap;
    }
    /* Far outside any surface it is all the same; the sums stay in range. */
    const double far = 1 << 20;
    double in[4] = { x0, y0, x1, y1 };
    int32_t q[4];
    for (int i = 0; i < 4; i++)
        q[i] = (int32_t)floor((!(in[i] > -far) ? -far : in[i] > far ? far : in[i]) * 256 + 0.5);
    struct l2d_edge *v = &e->v[e->n];
    *v = (struct l2d_edge){ q[0], q[1], q[2], q[3] };
    int32_t lx = q[0] < q[2] ? q[0] : q[2], hx = q[0] < q[2] ? q[2] : q[0];
    int32_t ly = q[1] < q[3] ? q[1] : q[3], hy = q[1] < q[3] ? q[3] : q[1];
    if (!e->n || lx < e->minx) e->minx = lx;
    if (!e->n || ly < e->miny) e->miny = ly;
    if (!e->n || hx > e->maxx) e->maxx = hx;
    if (!e->n || hy > e->maxy) e->maxy = hy;
    e->n++;
}

void l2d_edges_free(struct l2d_edges *e)
{
    free(e->v);
    memset(e, 0, sizeof *e);
}

struct filling { struct l2d_edges *out; double sx, sy, x, y; int any; };

static void fill_point(void *data, int op, double x, double y, int smooth)
{
    struct filling *f = data;
    (void)smooth;
    if (op == L2D_LINE) {
        l2d_edges_add(f->out, f->x, f->y, x, y);
    } else {                            /* a figure ends: an area is always closed */
        if (f->any && (f->x != f->sx || f->y != f->sy))
            l2d_edges_add(f->out, f->x, f->y, f->sx, f->sy);
        if (op == L2D_CLOSE) {
            f->x = f->sx;
            f->y = f->sy;
            return;
        }
        f->sx = x;
        f->sy = y;
        f->any = 1;
    }
    f->x = x;
    f->y = y;
}

void l2d_path_edges(const L2dPath *p, L2dMatrix m, struct l2d_edges *out)
{
    struct filling f = { .out = out };
    l2d_path_flatten(p, &m, L2D_FLAT, fill_point, &f);
    fill_point(&f, L2D_CLOSE, 0, 0, 0);
}
