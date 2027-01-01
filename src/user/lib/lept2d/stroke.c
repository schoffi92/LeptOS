/*
 * stroke.c - a stroked line as an area (l2d_stroke_edges).
 *
 * Each straight piece of the line is a rectangle, each corner and end a
 * small polygon beside it. All go to the rasterizer turned the same way
 * round, and "non-zero" makes one area of them. Where two of them meet
 * their edges are the same line, once in each direction, and cancel out:
 * no seam is seen. The work is done in the path's own units and only the
 * result goes through the transform, so a scaling that is not the same
 * both ways flattens the pen as it should.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "l2d_internal.h"

#define FAN 256                         /* the most lines an arc becomes */

struct pt { double x, y; int smooth; };

struct stroker {
    const L2dStroke *how;
    L2dMatrix m;
    struct l2d_edges *out;
    double r, miter;                    /* half the width */
    double turn;                        /* the angle between two points of an arc */
    struct pt *v;                       /* the figure */
    int n, cap;
};

/* A polygon without dents, its corners in either order. */
static void polygon(struct stroker *s, const struct pt *in, int n)
{
    double x[FAN + 2], y[FAN + 2], area = 0;
    for (int i = 0; i < n; i++) {
        x[i] = in[i].x;
        y[i] = in[i].y;
        l2d_apply(s->m, &x[i], &y[i]);
    }
    for (int i = 0; i < n; i++)
        area += x[i] * y[(i + 1) % n] - x[(i + 1) % n] * y[i];
    for (int i = 0; i < n; i++) {
        int j = (i + 1) % n;
        if (area >= 0)
            l2d_edges_add(s->out, x[i], y[i], x[j], y[j]);
        else
            l2d_edges_add(s->out, x[j], y[j], x[i], y[i]);
    }
}

/* The piece of the pen's circle around p from angle a, `sweep` far. */
static void fan(struct stroker *s, struct pt p, double a, double sweep)
{
    struct pt v[FAN + 2];
    int k = (int)ceil(fabs(sweep) / s->turn);
    k = k < 1 ? 1 : k > FAN ? FAN : k;
    v[0] = p;
    for (int i = 0; i <= k; i++) {
        double t = a + sweep * i / k;
        v[i + 1] = (struct pt){ p.x + cos(t) * s->r, p.y + sin(t) * s->r, 0 };
    }
    polygon(s, v, k + 2);
}

static void piece(struct stroker *s, struct pt a, struct pt b)
{
    double l = hypot(b.x - a.x, b.y - a.y);
    double nx = -(b.y - a.y) / l * s->r, ny = (b.x - a.x) / l * s->r;
    /* a and b too: the corners' polygons begin there. */
    struct pt v[6] = { { a.x + nx, a.y + ny, 0 }, a, { a.x - nx, a.y - ny, 0 },
                       { b.x - nx, b.y - ny, 0 }, b, { b.x + nx, b.y + ny, 0 } };
    polygon(s, v, 6);
}

static void corner(struct stroker *s, struct pt a, struct pt p, struct pt b)
{
    double l0 = hypot(p.x - a.x, p.y - a.y), l1 = hypot(b.x - p.x, b.y - p.y);
    double ux = (p.x - a.x) / l0, uy = (p.y - a.y) / l0, vx = (b.x - p.x) / l1, vy = (b.y - p.y) / l1;
    double cross = ux * vy - uy * vx, dot = ux * vx + uy * vy;
    if (fabs(cross) < 1e-9 && dot > 0)
        return;                         /* straight on */
    double side = cross > 0 ? -1 : 1;   /* the outer side of the turn */
    struct pt o0 = { p.x - uy * s->r * side, p.y + ux * s->r * side, 0 };
    struct pt o1 = { p.x - vy * s->r * side, p.y + vx * s->r * side, 0 };
    int join = p.smooth ? L2D_ROUND_JOIN : s->how->join;
    if (join == L2D_ROUND_JOIN) {
        fan(s, p, atan2(o0.y - p.y, o0.x - p.x), atan2(cross, dot));
        return;
    }
    /* The tip is r / cos(half the turn) away. */
    double inner = sqrt((1 + dot) / 2);     /* the cosine of half the turn */
    if (join == L2D_MITER && inner > 1e-6 && 1 / inner <= s->miter) {
        double mx = (o0.x + o1.x) / 2 - p.x, my = (o0.y + o1.y) / 2 - p.y;
        struct pt v[4] = { p, o0, { p.x + mx / (inner * inner), p.y + my / (inner * inner), 0 }, o1 };
        polygon(s, v, 4);
        return;
    }
    polygon(s, (struct pt[]){ p, o0, o1 }, 3);
}

/* The end at p of a line that comes from the direction of `from`. */
static void cap_at(struct stroker *s, struct pt from, struct pt p)
{
    double l = hypot(p.x - from.x, p.y - from.y);
    double ux = (p.x - from.x) / l * s->r, uy = (p.y - from.y) / l * s->r;
    if (s->how->cap == L2D_ROUND_CAP) {
        fan(s, p, atan2(-ux, uy), M_PI);
    } else if (s->how->cap == L2D_SQUARE) {
        struct pt v[5] = { p, { p.x - uy, p.y + ux, 0 }, { p.x - uy + ux, p.y + ux + uy, 0 },
                           { p.x + uy + ux, p.y - ux + uy, 0 }, { p.x + uy, p.y - ux, 0 } };
        polygon(s, v, 5);
    }
}

static void line(struct stroker *s, const struct pt *v, int n, int closed)
{
    if (n == 1) {                       /* a point: what its ends make of it */
        if (s->how->cap != L2D_BUTT) {
            struct pt left = { v[0].x - 1, v[0].y, 0 }, right = { v[0].x + 1, v[0].y, 0 };
            cap_at(s, left, v[0]);
            cap_at(s, right, v[0]);
        }
        return;
    }
    for (int i = 0; i + 1 < n; i++)
        piece(s, v[i], v[i + 1]);
    for (int i = 1; i + 1 < n; i++)
        corner(s, v[i - 1], v[i], v[i + 1]);
    if (closed) {
        piece(s, v[n - 1], v[0]);
        if (n > 2) {
            corner(s, v[n - 2], v[n - 1], v[0]);
            corner(s, v[n - 1], v[0], v[1]);
        }
    } else {
        cap_at(s, v[1], v[0]);
        cap_at(s, v[n - 2], v[n - 1]);
    }
}

/* Add a point to a dash, unless it is there already. */
static int push(struct pt *v, int m, struct pt p)
{
    if (m == 0 || v[m - 1].x != p.x || v[m - 1].y != p.y)
        v[m++] = p;
    return m;
}

/* Cut the figure by the dash pattern, and stroke each piece. */
static void dashed(struct stroker *s, int closed)
{
    const L2dStroke *h = s->how;
    double sum = 0, at = h->dash_phase, len = 0;
    int n = h->ndash > 8 ? 8 : h->ndash, k = 0, on = 1, m = 0;
    for (int i = 0; i < n; i++)
        sum += h->dash[i] > 0 ? h->dash[i] : 0;
    for (int i = 0; i + 1 < s->n; i++)
        len += hypot(s->v[i + 1].x - s->v[i].x, s->v[i + 1].y - s->v[i].y);
    if (!(sum > 0) || !isfinite(sum) || !isfinite(at) || len / sum > 100000) {
        line(s, s->v, s->n, closed);
        return;
    }
    at = fmod(at, sum * 2);             /* (an odd pattern repeats after twice its length) */
    if (at < 0)
        at += sum * 2;
    for (;;) {
        double d = h->dash[k] > 0 ? h->dash[k] : 0;
        if (at < d || (at == 0 && d == 0))
            break;                      /* (a dot, of no length, where the line begins) */
        at -= d;
        k = (k + 1) % n;
        on = !on;
    }
    double left = (h->dash[k] > 0 ? h->dash[k] : 0) - at;
    int total = s->n + (closed ? 1 : 0);
    struct pt *out = malloc((size_t)(total + 2) * sizeof *out);
    if (!out)
        return;
    if (on)
        out[m++] = s->v[0];
    for (int i = 0; i + 1 < total; i++) {
        struct pt a = s->v[i], b = s->v[(i + 1) % s->n];
        double l = hypot(b.x - a.x, b.y - a.y), done = 0;
        while (l - done > left) {
            done += left;
            struct pt c = { a.x + (b.x - a.x) * done / l, a.y + (b.y - a.y) * done / l, 0 };
            if (on) {
                m = push(out, m, c);
                line(s, out, m, 0);
            }
            on = !on;
            m = 0;
            if (on)
                out[m++] = c;
            k = (k + 1) % n;
            left = h->dash[k] > 0 ? h->dash[k] : 0;
        }
        left -= l - done;
        if (on)
            m = push(out, m, b);
    }
    if (on && m)
        line(s, out, m, 0);
    free(out);
}

static void figure(struct stroker *s, int closed)
{
    if (closed && s->n > 1 && s->v[0].x == s->v[s->n - 1].x && s->v[0].y == s->v[s->n - 1].y)
        s->n--;
    if (s->n && s->how->ndash > 0 && s->n > 1)
        dashed(s, closed);
    else if (s->n)
        line(s, s->v, s->n, closed && s->n > 1);
    s->n = 0;
}

static void on_point(void *data, int op, double x, double y, int smooth)
{
    struct stroker *s = data;
    if (op == L2D_CLOSE) {
        figure(s, 1);                   /* (what follows begins with a move: path.c) */
        return;
    }
    if (op == L2D_MOVE)
        figure(s, 0);
    if (s->n && s->v[s->n - 1].x == x && s->v[s->n - 1].y == y)
        return;
    if (s->n == s->cap) {
        int cap = s->cap ? s->cap * 2 : 64;
        struct pt *v = realloc(s->v, (size_t)cap * sizeof *v);
        if (!v) {
            s->out->failed = 1;
            return;
        }
        s->v = v;
        s->cap = cap;
    }
    s->v[s->n++] = (struct pt){ x, y, smooth };
}

void l2d_stroke_edges(const L2dPath *p, const L2dStroke *how, L2dMatrix m, struct l2d_edges *out)
{
    double scale = l2d_scale_of(m);
    if (!(scale > 1e-9) || !isfinite(scale))
        return;
    double width = how->width > 0 && isfinite(how->width) ? how->width : 1 / scale;
    struct stroker s = { .how = how, .m = m, .out = out, .r = width / 2,
                         .miter = how->miter_limit > 0 ? how->miter_limit : 10 };
    /* An arc's lines stay as near to it as a curve's. */
    double off = L2D_FLAT / (s.r * scale);
    s.turn = off >= 1 ? M_PI / 2 : 2 * acos(1 - off);
    l2d_path_flatten(p, NULL, L2D_FLAT / scale, on_point, &s);
    figure(&s, 0);
    free(s.v);
}
