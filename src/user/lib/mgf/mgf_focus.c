/*
 * mgf_focus.c - the focus order: which widget Tab moves the keyboard focus
 * to, Shift-Tab back, and which field a label's shortcut goes to
 * (mgf_keys.c, mgf_controls.c).
 *
 * Co-op piece (MGF W3): written by Claude at Istvan's request, for him
 * to check.
 */
#include "mgf_internal.h"

/*
 * mgf_focus_next - the next widget that can take the focus after `from`.
 *
 *   window    a window's root: the tree to search
 *   from      where to start: a widget of that window (it need not be one
 *             that takes the focus itself: a label, a panel), or NULL
 *   backward  0: the next one; 1: the one before
 *
 * The order is the order the widgets are drawn in: depth first, a parent
 * before its children, the children first to last (window, A, A's
 * children..., B, B's children...). Backward is that order reversed.
 *
 * A candidate is a widget that:
 *   - has MGF_FOCUSABLE in w->flags,
 *   - is shown, and so are all its parents (a hidden widget hides its whole
 *     subtree: skip it, children and all),
 *   - is enabled, and so are all its parents (MGF_S_ENABLED in each
 *     w->state; mgf_enabled(w) checks the chain for you).
 *
 * Returns:
 *   - the first candidate after `from` in the order (before it, backward);
 *   - past the end, go round to the start (past the start, to the end), so
 *     with one candidate, Tab from it gives it again;
 *   - from NULL: the first candidate (backward: the last);
 *   - NULL when the window has no candidate at all. `from` itself is
 *     returned only when it is the only one.
 *
 * What you have (mgf_internal.h): w->first, w->last, w->next, w->prev,
 * w->parent; w->state & MGF_S_VISIBLE; w->flags & MGF_FOCUSABLE;
 * mgf_enabled(w).
 *
 * A way to do it (one of several): collect the candidates in tree order
 * into an array (a small recursive walk), find `from`'s place, and step.
 * `from` may not be a candidate: then "after from" means after where it
 * would be in the order, so the walk has to note where from was passed
 * even when it is not collected.
 *
 * Done when mgftest's "focus:" checks pass (Tab and Shift-Tab round a
 * dialog, a hidden group and a disabled button skipped, from a label, an
 * empty window).
 */
/* What one walk of the tree finds: no list is kept, only the candidates
   that can be the answer. */
struct walk {
    MgfWidget *from;
    int passed;             /* from has been reached */
    MgfWidget *first;       /* the first candidate of all */
    MgfWidget *last;        /* the last candidate of all */
    MgfWidget *before;      /* the last candidate before from */
    MgfWidget *after;       /* the first candidate after from */
};

static void walk(MgfWidget *w, struct walk *k)
{
    if (w == k->from) k->passed = 1;    /* even when from is hidden: it has a place */
    if (!(w->state & MGF_S_VISIBLE) || !(w->state & MGF_S_ENABLED))
        return;                         /* nor any of its children */
    if (w->flags & MGF_FOCUSABLE) {
        if (!k->first) k->first = w;
        k->last = w;
        if (w != k->from) {
            if (!k->passed) k->before = w;
            else if (!k->after) k->after = w;
        }
    }
    for (MgfWidget *c = w->first; c; c = c->next)
        walk(c, k);
}

MgfWidget *mgf_focus_next(MgfWidget *window, MgfWidget *from, int backward)
{
    struct walk k = { from, 0, NULL, NULL, NULL, NULL };
    if (!window) return NULL;
    walk(window, &k);
    if (!k.first) return NULL;                          /* nothing takes the focus */
    if (!from || !k.passed)                             /* from nowhere (or elsewhere) */
        return backward ? k.last : k.first;
    if (backward) return k.before ? k.before : k.last;  /* round to the end */
    return k.after ? k.after : k.first;                 /* round to the start */
}
