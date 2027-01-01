/*
 * mgf_hit.c - hit testing: which widget is at a point. Every mouse event
 * starts here (mgf_window.c: mouse), and so does the hover highlight.
 *
 * Co-op piece (MGF W1): yours to write.
 */
#include "mgf_internal.h"

/*
 * mgf_widget_at - the deepest visible widget at (x, y).
 *
 *   w       the widget to search from (a window's root, or any widget)
 *   x, y    the point, in w's own coordinates: (0, 0) is w's top-left
 *   lx, ly  out: the point in the found widget's own coordinates. Either
 *           may be NULL; set them only when a widget is found.
 *
 * Returns:
 *   NULL    if w is hidden (MGF_S_VISIBLE not in w->state), or the point
 *           is outside w (0 <= x < w->r.w, 0 <= y < w->r.h is inside);
 *   else    the deepest descendant of w that is visible and contains the
 *           point, or w itself when no child of it does.
 *
 * What you have (mgf_internal.h):
 *   w->state & MGF_S_VISIBLE     shown or hidden
 *   w->r.x, w->r.y               a widget's top-left, in its PARENT's
 *                                coordinates; w->r.w, w->r.h its size
 *   w->first, w->last            its first and last child (NULL: none)
 *   c->next, c->prev             a child's siblings
 *
 * The rules:
 *   - Children are drawn in list order, so a later child covers an earlier
 *     one where they overlap: the LAST child containing the point wins.
 *   - A child is drawn only inside its parent (mgf_paint.c clips it), so a
 *     point outside w can never hit one of w's children, even if a child's
 *     rectangle reaches out there.
 *   - A child's coordinates are its parent's minus the child's r.x, r.y.
 *
 * Done when mgftest's hit-test checks pass (a hidden child, overlapping
 * siblings, a grandchild, a child reaching outside its parent, the lx/ly
 * it reports).
 */
MgfWidget *mgf_widget_at(MgfWidget *w, int x, int y, int *lx, int *ly)
{
    if ((w->state & MGF_S_VISIBLE) == 0) {
        // Widget is hidden
        return NULL;
    }

    if (x < 0 || y < 0 || x >= w->r.w || y >= w->r.h) {
        // x or y is outside of the widget
        return NULL;
    }
    
    for (MgfWidget *child = w->last; child != NULL; child = child->prev) {
        if ((child->state & MGF_S_VISIBLE) == 0) {
            continue;
        }

        MgfWidget* hit_widget = mgf_widget_at(child, x - child->r.x, y - child->r.y, lx, ly);
        if (hit_widget == NULL)
            continue;
        
        return hit_widget;
    }

    // No child
    if (lx != NULL)
        *lx = x;
    if (ly != NULL)
        *ly = y;
    return w;
}
