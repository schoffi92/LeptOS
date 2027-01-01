/*
 * mgf_tree.c - the tree view: items in a hierarchy, each opened or closed.
 *
 * The rows on screen are the items whose parents are all open, in depth
 * first order; they are found by walking the tree each time (fine for
 * the folders and outlines a tree view shows).
 */
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"

#define SC_ENTER 0x1C
#define SC_HOME  0x47
#define SC_UP    0x48
#define SC_PGUP  0x49
#define SC_LEFT  0x4B
#define SC_RIGHT 0x4D
#define SC_END   0x4F
#define SC_DOWN  0x50
#define SC_PGDN  0x51

struct MgfTreeItem {
    char *text;
    MgfTreeItem *parent, *first, *last, *prev, *next;
    void *data;
    const uint8_t *icon;
    int iw, ih;
    uint8_t open, expandable;
    uint8_t gone;               /* removed: in the tree's dead list */
};

struct tree {
    MgfTreeItem top;            /* the invisible root: its children are the top items */
    MgfTreeItem *current;
    MgfTreeItem *event_item;
    int held;                   /* our own code holds items across a signal: */
    MgfTreeItem *dead;          /* what is removed meanwhile, freed after */
    struct mgf_sbar v;
    uint64_t last_press;
    int last_row;
};

/* ---- Walking ------------------------------------------------------------ */

static int has_children(const MgfTreeItem *it) { return it->first != NULL; }
static int can_open(const MgfTreeItem *it) { return it->first || it->expandable; }

/* The row after it on screen (NULL: none). */
static MgfTreeItem *next_row(const struct tree *t, MgfTreeItem *it)
{
    if (it->open && it->first) return it->first;
    while (it && it != &t->top) {
        if (it->next) return it->next;
        it = it->parent;
    }
    return NULL;
}

static MgfTreeItem *prev_row(const struct tree *t, MgfTreeItem *it)
{
    if (it->prev) {
        it = it->prev;
        while (it->open && it->last) it = it->last;
        return it;
    }
    return it->parent == &t->top ? NULL : it->parent;
}

static MgfTreeItem *first_row(const struct tree *t) { return t->top.first; }

static int depth(const struct tree *t, const MgfTreeItem *it)
{
    int d = 0;
    for (it = it->parent; it && it != &t->top; it = it->parent) d++;
    return d;
}

static int row_count(const struct tree *t)
{
    int n = 0;
    for (MgfTreeItem *it = first_row(t); it; it = next_row(t, it)) n++;
    return n;
}

static int row_of(const struct tree *t, const MgfTreeItem *want)
{
    int n = 0;
    for (MgfTreeItem *it = first_row(t); it; it = next_row(t, it), n++)
        if (it == want) return n;
    return -1;
}

static MgfTreeItem *nth_row(const struct tree *t, int n)
{
    if (n < 0) return NULL;
    MgfTreeItem *it = first_row(t);
    while (it && n-- > 0) it = next_row(t, it);
    return it;
}

static int within(const MgfTreeItem *it, const MgfTreeItem *ancestor)
{
    for (; it; it = it->parent)
        if (it == ancestor) return 1;
    return 0;
}

/* ---- Geometry ----------------------------------------------------------- */

static int border(void) { return mgf_theme.outlined ? mgf_theme.line : 1; }
static int row_height(void) { int h = mgf_text_height() + 4; return h < 18 ? 18 : h; }
static int indent(void) { return mgf_text_height() + 2; }

static MgfRect body(const MgfWidget *w, const struct tree *t)
{
    int b = border();
    MgfRect r = { b, b, w->r.w - 2 * b, w->r.h - 2 * b };
    if (mgf_sbar_needed(&t->v)) r.w -= mgf_sbar_thickness();
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

static int visible_rows(const MgfWidget *w, const struct tree *t)
{
    int n = body(w, t).h / row_height();
    return n > 0 ? n : 1;
}

static void fit(MgfWidget *w, struct tree *t)
{
    int b = border(), H = w->r.h - 2 * b;
    int page = H / row_height() > 0 ? H / row_height() : 1;
    mgf_sbar_set(&t->v, row_count(t), page);
    t->v.x = w->r.w - b - mgf_sbar_thickness();
    t->v.y = b;
    t->v.len = H;
}

static void show_item(MgfWidget *w, struct tree *t, MgfTreeItem *it)
{
    fit(w, t);
    int row = row_of(t, it), vis = visible_rows(w, t);
    if (row < 0) return;
    if (row < t->v.pos) mgf_sbar_scroll(&t->v, row);
    else if (row >= t->v.pos + vis) mgf_sbar_scroll(&t->v, row - vis + 1);
}

/* ---- Painting ----------------------------------------------------------- */

/* The open/closed mark: a triangle pointing down (open) or right. */
static void mark(MgfPainter *p, int cx, int cy, int size, int open, uint32_t c)
{
    int h = size / 2 + 1;
    for (int i = 0; i < h; i++) {
        int half = h - 1 - i;
        if (open) mgf_paint_fill(p, cx - half, cy - h / 2 + i, 2 * half + 1, 1, c);
        else mgf_paint_fill(p, cx - h / 2 + i, cy - half, 1, 2 * half + 1, c);
    }
}

static void tree_paint(MgfWidget *w, MgfPainter *p)
{
    struct tree *t = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), b = border(), rh = row_height();
    int th = mgf_text_height(), ind = indent();
    fit(w, t);
    MgfRect bd = body(w, t);
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.field);
    mgf_paint_frame(p, 0, 0, W, H, b, mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule);
    MgfPainter rp = mgf_paint_sub(p, bd.x, bd.y, bd.w, bd.h);
    MgfTreeItem *it = nth_row(t, t->v.pos);
    for (int y = bd.y; it && y < bd.y + bd.h; it = next_row(t, it), y += rh) {
        int sel = it == t->current;
        if (sel) mgf_paint_fill(&rp, bd.x, y, bd.w, rh, mgf_theme.sel);
        uint32_t ink = sel ? mgf_theme.onsel : mgf_theme.text;
        int x = bd.x + 2 + depth(t, it) * ind;
        if (can_open(it)) mark(&rp, x + ind / 2, y + rh / 2, th / 2, it->open, sel ? ink : mgf_theme.dim);
        x += ind;
        if (it->icon) {
            mgf_paint_rgba(&rp, x, y + (rh - it->ih) / 2, it->iw, it->ih, it->icon, it->iw, it->ih);
            x += it->iw + 4;
        }
        mgf_paint_text(&rp, x, y + (rh - th) / 2, it->text ? it->text : "", ink);
        if (sel && mgf_focused(w) && mgf_enabled(w))
            mgf_paint_frame(&rp, bd.x, y, bd.w, rh, 1, mgf_theme.caret);
    }
    if (mgf_sbar_needed(&t->v)) mgf_sbar_paint(&t->v, p);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, W, H);
}

/* ---- Removed items ------------------------------------------------------ */

static void free_items(MgfTreeItem *it)
{
    while (it) {
        MgfTreeItem *next = it->next;
        free_items(it->first);
        free(it->text);
        free(it);
        it = next;
    }
}

static void mark_gone(MgfTreeItem *it)
{
    for (; it; it = it->next) {
        it->gone = 1;
        mark_gone(it->first);
    }
}

/* it and the siblings after it, out of the tree already: free them, or
   once the tree's own code is done with the event. */
static void bury(struct tree *t, MgfTreeItem *it)
{
    if (!it) return;
    if (!t->held) { free_items(it); return; }
    mark_gone(it);
    MgfTreeItem *last = it;
    while (last->next) last = last->next;
    last->next = t->dead;
    t->dead = it;
}

static void hold(struct tree *t) { t->held++; }

static void let_go(struct tree *t)
{
    if (--t->held) return;
    MgfTreeItem *d = t->dead;
    t->dead = NULL;
    free_items(d);
}

/* ---- Doing -------------------------------------------------------------- */

static void set_current(MgfWidget *w, struct tree *t, MgfTreeItem *it)
{
    if (!it || it == t->current) {
        if (it) show_item(w, t, it);
        return;
    }
    t->current = it;
    show_item(w, t, it);
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

static void expand(MgfWidget *w, struct tree *t, MgfTreeItem *it, int open)
{
    if (!it || it == &t->top || (it->open != 0) == (open != 0)) return;
    if (open) {
        if (!can_open(it)) return;
        MgfTreeItem *outer = t->event_item;
        hold(t);
        t->event_item = it;
        mgf_emit(w, MGF_EXPANDING);         /* the program may add children now */
        t->event_item = outer;
        int gone = it->gone;                /* or take the item itself away */
        let_go(t);
        if (gone) return;
        if (!has_children(it)) {            /* nothing there after all */
            it->expandable = 0;
            mgf_update(w);
            return;
        }
        it->open = 1;
    } else {
        it->open = 0;
        if (t->current && t->current != it && within(t->current, it)) {
            t->current = it;                /* the current item went out of sight */
            mgf_emit(w, MGF_CHANGED);
        }
    }
    fit(w, t);
    mgf_update(w);
}

static int tree_key(MgfWidget *w, struct tree *t, const MgfEvent *ev)
{
    if (!ev->pressed) return 0;
    MgfTreeItem *cur = t->current;
    if (ev->scancode == SC_ENTER && !ev->extended) {
        if (cur) mgf_emit(w, MGF_ACTIVATED);
        return 1;
    }
    if (!ev->extended) return 0;
    int vis = visible_rows(w, t), row = cur ? row_of(t, cur) : -1, n = row_count(t);
    switch (ev->scancode) {
    case SC_UP:   set_current(w, t, cur ? (prev_row(t, cur) ? prev_row(t, cur) : cur) : first_row(t)); return 1;
    case SC_DOWN: set_current(w, t, cur ? (next_row(t, cur) ? next_row(t, cur) : cur) : first_row(t)); return 1;
    case SC_PGUP: set_current(w, t, nth_row(t, row - vis + 1 > 0 ? row - vis + 1 : 0)); return 1;
    case SC_PGDN: set_current(w, t, nth_row(t, row + vis - 1 < n ? row + vis - 1 : n - 1)); return 1;
    case SC_HOME: set_current(w, t, first_row(t)); return 1;
    case SC_END:  set_current(w, t, nth_row(t, n - 1)); return 1;
    case SC_RIGHT:
        if (!cur) return 1;
        if (!cur->open && can_open(cur)) expand(w, t, cur, 1);
        else if (cur->open && cur->first) set_current(w, t, cur->first);
        return 1;
    case SC_LEFT:
        if (!cur) return 1;
        if (cur->open) expand(w, t, cur, 0);
        else if (cur->parent != &t->top) set_current(w, t, cur->parent);
        return 1;
    }
    return 0;
}

static int handle(MgfWidget *w, struct tree *t, const MgfEvent *ev)
{
    switch (ev->type) {
    case MGF_EV_KEY:
        return tree_key(w, t, ev);
    case MGF_EV_PRESS: {
        if (ev->button != 1) return 0;
        fit(w, t);
        if (mgf_sbar_needed(&t->v) && mgf_sbar_hit(&t->v, ev->x, ev->y)) {
            if (mgf_sbar_press(&t->v, ev->x, ev->y)) mgf_update(w);
            return 1;
        }
        MgfRect bd = body(w, t);
        if (ev->y < bd.y || ev->y >= bd.y + bd.h) return 1;
        int row = t->v.pos + (ev->y - bd.y) / row_height();
        MgfTreeItem *it = nth_row(t, row);
        if (!it) return 1;
        int dbl = mgf_double_click(&t->last_press, &t->last_row, row);
        int mx = bd.x + 2 + depth(t, it) * indent();
        if (can_open(it) && ev->x >= mx && ev->x < mx + indent()) {
            expand(w, t, it, !it->open);        /* the mark */
            return 1;
        }
        set_current(w, t, it);
        if (dbl && !it->gone) {             /* (the program may have removed it) */
            if (can_open(it)) expand(w, t, it, !it->open);
            else mgf_emit(w, MGF_ACTIVATED);
        }
        return 1;
    }
    case MGF_EV_MOVE:
        if (mgf_sbar_move(&t->v, ev->x, ev->y)) mgf_update(w);
        return 1;
    case MGF_EV_RELEASE:
        mgf_sbar_release(&t->v);
        return 1;
    case MGF_EV_WHEEL:
        fit(w, t);
        if (mgf_sbar_scroll(&t->v, t->v.pos + 3 * ev->wheel)) mgf_update(w);
        return 1;
    case MGF_EV_FOCUS_IN: case MGF_EV_FOCUS_OUT:
        mgf_update(w);
        return 1;
    }
    return 0;
}

static int tree_event(MgfWidget *w, const MgfEvent *ev)
{
    struct tree *t = w->priv;
    hold(t);
    int used = handle(w, t, ev);
    let_go(t);
    return used;
}

/* ---- The class ---------------------------------------------------------- */

static void tree_init(MgfWidget *w)
{
    struct tree *t = w->priv;
    t->top.open = 1;
    t->v.vertical = 1;
    t->last_row = -1;
    w->flags |= MGF_FOCUSABLE;
}

static void tree_destroy(MgfWidget *w)
{
    struct tree *t = w->priv;
    free_items(t->top.first);
    free_items(t->dead);
}

static void tree_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 14 * mgf_text_height();
    *height = 10 * row_height() + 2 * border();
}

static const MgfClass tree_class = { "tree", sizeof(struct tree), tree_init, tree_destroy,
                                     tree_paint, tree_event, tree_hint, NULL, NULL };

static struct tree *T(MgfWidget *w) { return w && w->cls == &tree_class ? w->priv : NULL; }

static char *dup(const char *s)
{
    size_t n = strlen(s ? s : "") + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s ? s : "", n);
    return d;
}

MgfWidget *mgf_tree(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &tree_class) : NULL;
}

MgfTreeItem *mgf_tree_add(MgfWidget *w, MgfTreeItem *parent, const char *text)
{
    struct tree *t = T(w);
    if (!t) return NULL;
    MgfTreeItem *it = calloc(1, sizeof *it);
    if (!it) return NULL;
    it->text = dup(text);
    MgfTreeItem *p = parent ? parent : &t->top;
    it->parent = p;
    it->prev = p->last;
    if (p->last) p->last->next = it; else p->first = it;
    p->last = it;
    mgf_update(w);
    return it;
}

void mgf_tree_remove(MgfWidget *w, MgfTreeItem *it)
{
    struct tree *t = T(w);
    if (!t || !it || it == &t->top || it->gone) return;
    MgfTreeItem *p = it->parent;
    int lost = t->current && within(t->current, it);
    if (it->prev) it->prev->next = it->next; else p->first = it->next;
    if (it->next) it->next->prev = it->prev; else p->last = it->prev;
    it->next = NULL;
    if (lost) t->current = p != &t->top ? p : NULL;
    bury(t, it);
    if (lost) {
        mgf_emit(w, MGF_CHANGED);
    }
    fit(w, t);
    mgf_update(w);
}

void mgf_tree_clear(MgfWidget *w)
{
    struct tree *t = T(w);
    if (!t) return;
    int had = t->current != NULL;
    MgfTreeItem *all = t->top.first;
    t->top.first = t->top.last = NULL;
    t->current = NULL;
    bury(t, all);
    t->v.pos = 0;
    mgf_update(w);
    if (had) mgf_emit(w, MGF_CHANGED);
}

const char *mgf_tree_text(MgfTreeItem *it) { return it && it->text ? it->text : ""; }

void mgf_tree_set_text(MgfWidget *w, MgfTreeItem *it, const char *text)
{
    if (!it) return;
    char *d = dup(text);
    if (!d) return;
    free(it->text);
    it->text = d;
    mgf_update(w);
}

void mgf_tree_set_data(MgfTreeItem *it, void *data) { if (it) it->data = data; }
void *mgf_tree_data(MgfTreeItem *it) { return it ? it->data : NULL; }

void mgf_tree_set_icon(MgfWidget *w, MgfTreeItem *it, const uint8_t *rgba, int width, int height)
{
    if (!it) return;
    it->icon = rgba;
    it->iw = width;
    it->ih = height;
    mgf_update(w);
}

void mgf_tree_set_expandable(MgfTreeItem *it, int on) { if (it) it->expandable = on != 0; }

void mgf_tree_expand(MgfWidget *w, MgfTreeItem *it, int open)
{
    struct tree *t = T(w);
    if (t) expand(w, t, it, open);
}

int mgf_tree_expanded(MgfTreeItem *it) { return it && it->open; }

MgfTreeItem *mgf_tree_parent(MgfTreeItem *it)
{
    if (!it || !it->parent || !it->parent->parent) return NULL;    /* the top's parent is NULL */
    return it->parent;
}

MgfTreeItem *mgf_tree_first_child(MgfWidget *w, MgfTreeItem *it)
{
    struct tree *t = T(w);
    if (!t) return NULL;
    return it ? it->first : t->top.first;
}

MgfTreeItem *mgf_tree_next_sibling(MgfTreeItem *it) { return it ? it->next : NULL; }

MgfTreeItem *mgf_tree_current(MgfWidget *w)
{
    struct tree *t = T(w);
    return t ? t->current : NULL;
}

void mgf_tree_set_current(MgfWidget *w, MgfTreeItem *it)
{
    struct tree *t = T(w);
    if (!t) return;
    if (!it) {
        if (t->current) {
            t->current = NULL;
            mgf_update(w);
            mgf_emit(w, MGF_CHANGED);
        }
        return;
    }
    for (MgfTreeItem *p = it->parent; p && p != &t->top; p = p->parent) p->open = 1;
    set_current(w, t, it);
}

MgfTreeItem *mgf_tree_event_item(MgfWidget *w)
{
    struct tree *t = T(w);
    return t ? t->event_item : NULL;
}

void mgf_tree_sort(MgfWidget *w, MgfTreeItem *it)
{
    struct tree *t = T(w);
    if (!t) return;
    MgfTreeItem *p = it ? it : &t->top;
    int n = 0;
    for (MgfTreeItem *c = p->first; c; c = c->next) n++;
    if (n < 2) return;
    MgfTreeItem **a = malloc((size_t)n * sizeof *a);
    if (!a) return;
    n = 0;
    for (MgfTreeItem *c = p->first; c; c = c->next) a[n++] = c;
    /* An insertion sort: stable, and sibling lists are short. */
    for (int i = 1; i < n; i++) {
        MgfTreeItem *x = a[i];
        int j = i;
        while (j > 0 && mgf_compare_natural(a[j - 1]->text, x->text) > 0) {
            a[j] = a[j - 1];
            j--;
        }
        a[j] = x;
    }
    p->first = a[0];
    p->last = a[n - 1];
    for (int i = 0; i < n; i++) {
        a[i]->prev = i ? a[i - 1] : NULL;
        a[i]->next = i + 1 < n ? a[i + 1] : NULL;
    }
    free(a);
    mgf_update(w);
}
