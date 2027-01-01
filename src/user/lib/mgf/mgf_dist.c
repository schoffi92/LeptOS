/*
 * mgf_dist.c - sharing out space along one line: how a box sizes its
 * children, and a grid its columns and rows (mgf_layout.c).
 *
 * Co-op piece (MGF W2): written by Claude at Istvan's request, for him
 * to check.
 */
#include "mgf_internal.h"

/*
 * mgf_distribute - split `avail` pixels among n items placed in a row.
 *
 *   n        how many items (0 or more)
 *   pref     each item's preferred size (>= 0)
 *   stretch  each item's stretch factor (>= 0; 0: it does not grow)
 *   spacing  pixels between neighbouring items (none before the first or
 *            after the last)
 *   avail    the pixels there are, spacing included (>= 0)
 *   pos      out: each item's start, from 0
 *   size     out: each item's size
 *
 * The rules:
 *
 * 1. Room to spare (avail >= the preferred sizes plus the spacing):
 *    every item gets its preferred size, and the extra goes to the items
 *    whose stretch is above 0, in proportion to it: with stretches 1 and
 *    2, the second gets twice as many extra pixels as the first. The
 *    shares must add up to all of the extra: integer division leaves a
 *    few pixels over; give those to the LAST item with a stretch above 0.
 *    If no item stretches, each keeps its preferred size and the rest of
 *    the row stays empty, after the last item.
 *
 * 2. Too little room: no item grows; each shrinks in proportion to its
 *    preferred size, so that the sizes plus the spacing fill avail
 *    exactly (the pixels integer division leaves over go to the LAST
 *    item). The spacing never shrinks: if avail cannot even hold the
 *    spacing, every size is 0. Never a negative size.
 *
 * 3. Positions: the first item starts at 0, each next one at the end of
 *    the one before plus spacing.
 *
 * Example: pref {50, 30, 20}, stretch {0, 1, 1}, spacing 5, avail 150:
 *   preferred + spacing = 110, extra 40, split 20 and 20 (stretch 1:1):
 *   sizes {50, 50, 40}, positions {0, 55, 110}.
 * The same items with avail 60: the spacing takes 10, the sizes share
 *   50 of a preferred 100: {25, 15, 10}, positions {0, 30, 50}.
 *
 * Done when mgftest's "distribute:" checks pass, and the layouts after
 * them (a box with a spacer, a grid, a form) come out right.
 */
void mgf_distribute(int n, const int *pref, const int *stretch, int spacing, int avail,
                    int *pos, int *size)
{
    if (n <= 0) return;

    int gaps = spacing * (n - 1);
    int total_pref = 0, total_stretch = 0, last_stretch = -1;
    for (int i = 0; i < n; i++) {
        total_pref += pref[i];
        total_stretch += stretch[i];
        if (stretch[i] > 0) last_stretch = i;
    }

    int room = avail - gaps;            /* what the items themselves may have */
    if (room >= total_pref) {
        /* 1. Room to spare: the extra, by stretch. */
        int extra = room - total_pref, given = 0;
        for (int i = 0; i < n; i++) {
            int share = total_stretch > 0 ? extra * stretch[i] / total_stretch : 0;
            size[i] = pref[i] + share;
            given += share;
        }
        if (last_stretch >= 0)
            size[last_stretch] += extra - given;    /* what division left over */
    } else if (room <= 0 || total_pref <= 0) {
        /* 2b. Not even the spacing fits (or nothing wants room): all 0. */
        for (int i = 0; i < n; i++) size[i] = 0;
    } else {
        /* 2. Too little: each in proportion to its preferred size. */
        int given = 0;
        for (int i = 0; i < n; i++) {
            size[i] = (int)((long long)pref[i] * room / total_pref);
            given += size[i];
        }
        size[n - 1] += room - given;
    }

    /* 3. Positions. */
    int at = 0;
    for (int i = 0; i < n; i++) {
        pos[i] = at;
        at += size[i] + spacing;
    }
}
