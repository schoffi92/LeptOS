/*
 * cables.c - the patch window's cables (see cables.h).
 */

#include "cables.h"

/* A cubic Bezier curve: point t (0..1) of it is
       (1-t)^3 a  +  3 (1-t)^2 t b  +  3 (1-t) t^2 c  +  t^3 d
   a and d are the ends, b and c the handles that pull it to the sides. Here
   t = i / n, all multiplied by n^3, so whole numbers do. */
static int curve(int i, int a, int b, int c, int d)
{
    long long n = CABLE_POINTS - 1, t = i, u = n - t, nnn = n * n * n;
    long long v = u * u * u * a + 3 * u * u * t * b + 3 * u * t * t * c + t * t * t * d;
    return (int)((v >= 0 ? v + nnn / 2 : v - nnn / 2) / nnn);
}

void cable_shape(struct cable *c, int x0, int y0, int x1, int y1)
{
    int dx = x1 - x0, pull = (dx < 0 ? -dx : dx) / 2;
    if (pull < 30)
        pull = 30;
    if (pull > 120)
        pull = 120;
    for (int i = 0; i < CABLE_POINTS; i++) {
        c->x[i] = curve(i, x0, x0 + pull, x1 - pull, x1);
        c->y[i] = curve(i, y0, y0, y1, y1);
    }
}

/* The distance, squared, from x, y to the straight piece from a to b. */
static double piece_distance(double ax, double ay, double bx, double by, double x, double y)
{
    double dx = bx - ax, dy = by - ay, length = dx * dx + dy * dy;

    /* How far along the piece the nearest place is: 0 at a, 1 at b. A piece
       of no length is just the point a. */
    double t = length > 0 ? ((x - ax) * dx + (y - ay) * dy) / length : 0;
    if (t < 0)
        t = 0;                          /* before its start: the start */
    if (t > 1)
        t = 1;                          /* past its end: the end */

    double px = ax + t * dx - x, py = ay + t * dy - y;
    return px * px + py * py;
}

/* Squares compare as distances do, so there is no square root. */
int cable_under(const struct cable *cables, int n, int x, int y)
{
    int best = -1;
    double nearest = CABLE_NEAR * CABLE_NEAR;
    for (int k = 0; k < n; k++) {
        const struct cable *c = &cables[k];
        for (int i = 0; i + 1 < CABLE_POINTS; i++) {
            double d = piece_distance(c->x[i], c->y[i], c->x[i + 1], c->y[i + 1], x, y);
            if (d <= nearest) {         /* as near as the best: this one is on top */
                nearest = d;
                best = k;
            }
        }
    }
    return best;
}
