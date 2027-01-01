#pragma once

/*
 * The cables of the patch window: their shape, and which one is under the
 * mouse. Pixels only, nothing of windows or sound: tested on the build
 * machine (make cables-check).
 */

/* A cable is drawn as CABLE_POINTS points with straight lines between them,
   so many that it looks round. */
#define CABLE_POINTS 25

/* How near the mouse must come, in pixels. */
#define CABLE_NEAR 6

struct cable {
    int x[CABLE_POINTS], y[CABLE_POINTS];
};

/* The cable from an output at x0, y0 to an input at x1, y1: it leaves to the
   right and arrives from the left. */
void cable_shape(struct cable *c, int x0, int y0, int x1, int y1);

/* Which of the n cables is under the mouse at x, y: the nearest one that is at
   most CABLE_NEAR pixels away; of two just as near the later one, which is
   drawn on top. -1: none. */
int cable_under(const struct cable *cables, int n, int x, int y);
