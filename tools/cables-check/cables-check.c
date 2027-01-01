/*
 * cables-check - the patch window's cables (src/user/apps/patchbay/cables.c),
 * on the build machine: make cables-check.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "../../src/user/apps/patchbay/cables.c"

static int checks, failed;

static void is(const char *what, int got, int want)
{
    checks++;
    if (got != want) {
        failed++;
        printf("FAIL %s: got %d, want %d\n", what, got, want);
    }
}

/* A cable of one straight line, its points evenly along it. */
static struct cable straight(int x0, int y0, int x1, int y1)
{
    struct cable c;
    for (int i = 0; i < CABLE_POINTS; i++) {
        c.x[i] = x0 + (x1 - x0) * i / (CABLE_POINTS - 1);
        c.y[i] = y0 + (y1 - y0) * i / (CABLE_POINTS - 1);
    }
    return c;
}

/* The slow way, to compare with: walk along every piece in small steps. */
static double walk(const struct cable *c, int x, int y)
{
    double best = 1e18;
    for (int i = 0; i + 1 < CABLE_POINTS; i++)
        for (int s = 0; s <= 200; s++) {
            double px = c->x[i] + (c->x[i + 1] - c->x[i]) * s / 200.0;
            double py = c->y[i] + (c->y[i + 1] - c->y[i]) * s / 200.0;
            double d = hypot(px - x, py - y);
            if (d < best)
                best = d;
        }
    return best;
}

int main(void)
{
    struct cable c;
    cable_shape(&c, 10, 20, 300, 90);
    is("shape: starts at the output, x", c.x[0], 10);
    is("shape: ... y", c.y[0], 20);
    is("shape: ends at the input, x", c.x[CABLE_POINTS - 1], 300);
    is("shape: ... y", c.y[CABLE_POINTS - 1], 90);
    is("shape: leaves to the right", c.x[1] > 10 && c.y[1] - 20 <= 3, 1);

    struct cable flat = straight(0, 100, 240, 100);
    is("no cables", cable_under(&flat, 0, 100, 100), -1);
    is("on the line", cable_under(&flat, 1, 120, 100), 0);
    is("between two points", cable_under(&flat, 1, 125, 100), 0);
    is("just near enough", cable_under(&flat, 1, 125, 100 + CABLE_NEAR), 0);
    is("just too far", cable_under(&flat, 1, 125, 101 + CABLE_NEAR), -1);
    is("before its start, near", cable_under(&flat, 1, -CABLE_NEAR, 100), 0);
    is("before its start, far", cable_under(&flat, 1, -CABLE_NEAR - 1, 100), -1);
    is("past its end, near", cable_under(&flat, 1, 240 + CABLE_NEAR, 100), 0);
    is("past its end, far", cable_under(&flat, 1, 241 + CABLE_NEAR, 100), -1);

    /* Few points far apart: near a piece, but far from both its ends. */
    struct cable coarse = straight(0, 0, 2400, 2400);
    is("in the middle of a long piece", cable_under(&coarse, 1, 1250, 1250), 0);
    is("beside a long piece", cable_under(&coarse, 1, 1253, 1247), 0);
    is("too far beside it", cable_under(&coarse, 1, 1260, 1240), -1);

    struct cable dot = straight(50, 50, 50, 50);
    is("a cable of no length", cable_under(&dot, 1, 52, 52), 0);
    is("... far from it", cable_under(&dot, 1, 60, 60), -1);

    struct cable three[3] = { straight(0, 10, 240, 10), straight(0, 18, 240, 18), straight(0, 10, 240, 10) };
    is("the nearer one, not the first", cable_under(three, 2, 100, 15), 1);
    is("the nearer one, not the last", cable_under(three, 2, 100, 13), 0);
    is("just as near: the one on top", cable_under(three, 3, 100, 10), 2);
    is("half way between two: the later", cable_under(three, 2, 100, 14), 1);
    struct cable far = straight(20000, 20000, 30000, 30000);
    is("far away, large numbers", cable_under(&far, 1, 0, 0), -1);

    /* Round cables at random, against the slow way. */
    srand(7);
    int wrong = 0, hits = 0;
    for (int k = 0; k < 3000; k++) {
        struct cable many[4];
        double d[4], best = 1e18;
        for (int i = 0; i < 4; i++)
            cable_shape(&many[i], rand() % 400, rand() % 300, rand() % 400, rand() % 300);
        int x = rand() % 400, y = rand() % 300;
        int got = cable_under(many, 4, x, y);
        for (int i = 0; i < 4; i++)
            if ((d[i] = walk(&many[i], x, y)) < best)
                best = d[i];
        hits += got >= 0;
        if (got < -1 || got > 3)
            wrong++;
        else if (got >= 0 ? d[got] > CABLE_NEAR + 0.1 || d[got] > best + 0.1 : best < CABLE_NEAR - 0.1)
            wrong++;
    }
    is("round cables: wrong answers", wrong, 0);
    is("round cables: found often enough to mean something", hits > 100, 1);

    printf("cables-check: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
