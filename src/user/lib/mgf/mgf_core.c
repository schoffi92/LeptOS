/*
 * mgf_core.c - widgets: the tree, their properties, signals, and the
 * plainest class, the panel.
 */
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"

/* ---- Rectangles -------------------------------------------------------- */

MgfRect mgf_rect_intersect(MgfRect a, MgfRect b)
{
    int x0 = a.x > b.x ? a.x : b.x;
    int y0 = a.y > b.y ? a.y : b.y;
    int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    MgfRect r = { x0, y0, x1 > x0 ? x1 - x0 : 0, y1 > y0 ? y1 - y0 : 0 };
    return r;
}

int mgf_rect_contains(MgfRect r, int x, int y)
{
    return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h;
}

/* ---- Making and destroying --------------------------------------------- */

MgfWidget *mgf_widget_new(MgfWidget *parent, const MgfClass *cls)
{
    MgfWidget *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    if (cls && cls->priv_size) {
        w->priv = calloc(1, cls->priv_size);
        if (!w->priv) { free(w); return NULL; }
    }
    w->cls = cls;
    w->state = MGF_S_VISIBLE | MGF_S_ENABLED;
    w->rowspan = w->colspan = 1;
    w->hint_w = w->hint_h = -1;
    if (parent) {
        w->parent = parent;
        w->win = parent->win;
        w->prev = parent->last;
        if (parent->last) parent->last->next = w;
        else parent->first = w;
        parent->last = w;
        mgf_relayout(parent);
    }
    if (cls && cls->init) cls->init(w);
    return w;
}

/* While an event is being handled or a signal emitted (mgf_busy), a widget
   is only hidden and put on a list: the code that called the listener may
   still hold it. For the program it is gone (MGF_S_DOOMED: not found any
   more). mgf_reap destroys them once the event is done. */
int mgf_busy;
static MgfWidget **doomed;
static int ndoomed, doomed_cap;
static int destroying;          /* mgf_destroy calls under way, one in another */

void mgf_reap(void)
{
    static int reaping;
    if (reaping) return;
    reaping = 1;
    while (ndoomed > 0 && !mgf_busy)
        mgf_destroy(doomed[--ndoomed]);
    reaping = 0;
}

static int is_dying(const MgfWidget *w) { return w && (w->state & MGF_S_DYING); }

/* The ones that hold a pointer to w let it go. A widget that goes with its
   parent needs none of it. */
static void let_go(MgfWidget *w)
{
    if (!w->win || is_dying(w->parent)) return;
    if (w->win->root == w) { mgf_dialog_forget(w); return; }
    mgf_tabs_forget(w);
    mgf_scroll_forget(w);
}

void mgf_destroy(MgfWidget *w)
{
    if (!w || (w->state & MGF_S_DYING)) return;
    if (mgf_busy) {
        if (w->state & MGF_S_DOOMED) return;
        if (ndoomed == doomed_cap) {
            int cap = doomed_cap ? doomed_cap * 2 : 8;
            MgfWidget **d = realloc(doomed, cap * sizeof *d);
            if (!d) return;
            doomed = d;
            doomed_cap = cap;
        }
        doomed[ndoomed++] = w;
        w->state |= MGF_S_DOOMED;
        let_go(w);
        mgf_set_visible(w, 0);
        if (w->win) mgf_window_forget(w->win, w);
        /* A window goes from the screen at once: the handler that closed it
           may run in a dialog that stays open for long. */
        if (w->win && w->win->root == w) mgf_window_off(w->win);
        return;
    }
    destroying++;
    w->state |= MGF_S_DYING;
    let_go(w);
    mgf_emit(w, MGF_DESTROYED);
    while (w->first)
        mgf_destroy(w->first);
    if (w->win) {
        if (w->parent) mgf_update(w);       /* what was under it shows again */
        mgf_window_forget(w->win, w);
    }
    if (w->parent) {
        mgf_relayout(w->parent);
        if (w->prev) w->prev->next = w->next; else w->parent->first = w->next;
        if (w->next) w->next->prev = w->prev; else w->parent->last = w->prev;
    }
    if (w->state & MGF_S_DOOMED)            /* it went with its parent: not again */
        for (int i = 0; i < ndoomed; i++)
            if (doomed[i] == w) { doomed[i] = doomed[--ndoomed]; break; }
    if (w->cls && w->cls->destroy) w->cls->destroy(w);
    for (struct mgf_listener *l = w->listeners, *n; l; l = n) {
        n = l->next;
        free(l);
    }
    free(w->text);
    free(w->name);
    free(w->priv);
    free(w);
    if (--destroying == 0) mgf_reap();      /* what a MGF_DESTROYED listener destroyed */
}

/* ---- Properties -------------------------------------------------------- */

void mgf_set_geometry(MgfWidget *w, int x, int y, int width, int height)
{
    if (width < 0) width = 0;
    if (height < 0) height = 0;
    int resized = width != w->r.w || height != w->r.h;
    if (!resized && x == w->r.x && y == w->r.y) return;
    mgf_update(w);                          /* where it was */
    w->r.x = x; w->r.y = y; w->r.w = width; w->r.h = height;
    mgf_update(w);                          /* where it is */
    if (resized) {
        if (w->cls && w->cls->layout) mgf_relayout(w);
        mgf_emit(w, MGF_RESIZED);
    }
}

MgfRect mgf_geometry(const MgfWidget *w) { return w->r; }

MgfRect mgf_window_rect(const MgfWidget *w)
{
    MgfRect r = { 0, 0, w->r.w, w->r.h };
    for (const MgfWidget *p = w; p->parent; p = p->parent) {
        r.x += p->r.x;
        r.y += p->r.y;
    }
    return r;
}

void mgf_set_visible(MgfWidget *w, int visible)
{
    int was = (w->state & MGF_S_VISIBLE) != 0;
    if (was == (visible != 0)) return;
    if (visible && (w->state & MGF_S_DOOMED)) return;
    if (was) mgf_update(w);                 /* before it disappears */
    if (visible) w->state |= MGF_S_VISIBLE; else w->state &= ~MGF_S_VISIBLE;
    if (w->parent) mgf_relayout(w->parent);
    if (visible) mgf_update(w);
    else if (w->win) mgf_window_forget(w->win, w);
}

int mgf_visible(const MgfWidget *w)
{
    for (; w; w = w->parent)
        if (!(w->state & MGF_S_VISIBLE)) return 0;
    return 1;
}

void mgf_set_enabled(MgfWidget *w, int enabled)
{
    if (enabled) w->state |= MGF_S_ENABLED; else w->state &= ~MGF_S_ENABLED;
    mgf_update(w);
}

int mgf_enabled(const MgfWidget *w)
{
    for (; w; w = w->parent)
        if (!(w->state & MGF_S_ENABLED)) return 0;
    return 1;
}

static void set_string(char **slot, const char *s)
{
    char *copy = s && *s ? strdup(s) : NULL;
    free(*slot);
    *slot = copy;
}

void mgf_reparent(MgfWidget *w, MgfWidget *np)
{
    MgfWidget *op = w->parent;
    if (!op || !np || op == np || w->win != np->win) return;
    if (w->prev) w->prev->next = w->next; else op->first = w->next;
    if (w->next) w->next->prev = w->prev; else op->last = w->prev;
    w->parent = np;
    w->next = NULL;
    w->prev = np->last;
    if (np->last) np->last->next = w; else np->first = w;
    np->last = w;
    mgf_relayout(op);
    mgf_relayout(np);
    mgf_update(op);
}

void mgf_store_text(MgfWidget *w, const char *text)
{
    set_string(&w->text, text);
}

uint32_t mgf_first_char(const char *s)
{
    const unsigned char *u = (const unsigned char *)s;
    if (!u || !u[0]) return 0;
    if (u[0] < 0x80) return u[0];
    if ((u[0] & 0xE0) == 0xC0 && u[1]) return ((u[0] & 0x1Fu) << 6) | (u[1] & 0x3F);
    if ((u[0] & 0xF0) == 0xE0 && u[1] && u[2])
        return ((u[0] & 0x0Fu) << 12) | ((u[1] & 0x3Fu) << 6) | (u[2] & 0x3F);
    if ((u[0] & 0xF8) == 0xF0 && u[1] && u[2] && u[3])
        return ((u[0] & 0x07u) << 18) | ((u[1] & 0x3Fu) << 12) | ((u[2] & 0x3Fu) << 6) | (u[3] & 0x3F);
    return 0;
}

void mgf_set_text(MgfWidget *w, const char *text)
{
    set_string(&w->text, text);
    if (w->cls && w->cls->text_changed) w->cls->text_changed(w);
    if (w->parent) mgf_relayout(w->parent);     /* its size may change */
    else if (w->win && !w->win->offscreen && w->win->open) gfx_set_title(&w->win->gw, mgf_text(w));
    mgf_update(w);
}

const char *mgf_text(const MgfWidget *w) { return w->text ? w->text : ""; }

void mgf_set_name(MgfWidget *w, const char *name) { set_string(&w->name, name); }
const char *mgf_name(const MgfWidget *w) { return w->name ? w->name : ""; }

MgfWidget *mgf_find(MgfWidget *root, const char *name)
{
    if (!root || !name) return NULL;
    if (root->name && strcmp(root->name, name) == 0) return root;
    for (MgfWidget *c = root->first; c; c = c->next) {
        if (c->state & MGF_S_DOOMED) continue;
        MgfWidget *f = mgf_find(c, name);
        if (f) return f;
    }
    return NULL;
}

void  mgf_set_user(MgfWidget *w, void *user) { w->user = user; }
void *mgf_user(const MgfWidget *w) { return w->user; }

/* The first of w and the siblings after it that is not destroyed. */
static MgfWidget *living(MgfWidget *w)
{
    while (w && (w->state & MGF_S_DOOMED)) w = w->next;
    return w;
}

MgfWidget *mgf_parent(const MgfWidget *w) { return w->parent; }
MgfWidget *mgf_first_child(const MgfWidget *w) { return living(w->first); }
MgfWidget *mgf_next_sibling(const MgfWidget *w) { return living(w->next); }
MgfWidget *mgf_window_of(const MgfWidget *w) { return w->win ? w->win->root : NULL; }

const MgfClass *mgf_class(const MgfWidget *w) { return w->cls; }
void *mgf_priv(const MgfWidget *w) { return w->priv; }

void mgf_set_flags(MgfWidget *w, int flags, int on)
{
    if (on) w->flags |= flags; else w->flags &= ~flags;
}

int mgf_hovered(const MgfWidget *w) { return (w->state & MGF_S_HOVER) != 0; }
int mgf_pressed(const MgfWidget *w) { return (w->state & MGF_S_PRESSED) != 0; }
int mgf_focused(const MgfWidget *w) { return (w->state & MGF_S_FOCUS) != 0; }

void mgf_update(MgfWidget *w)
{
    mgf_update_rect(w, 0, 0, w->r.w, w->r.h);
}

void mgf_update_rect(MgfWidget *w, int x, int y, int width, int height)
{
    if (!w->win || !mgf_visible(w)) return;
    /* Only what its parents show of it: each clips its children. */
    MgfRect r = { x, y, width, height };
    MgfRect mine = { 0, 0, w->r.w, w->r.h };
    r = mgf_rect_intersect(r, mine);
    for (const MgfWidget *p = w; p->parent; p = p->parent) {
        r.x += p->r.x;
        r.y += p->r.y;
        MgfRect pr = { 0, 0, p->parent->r.w, p->parent->r.h };
        r = mgf_rect_intersect(r, pr);
    }
    if (r.w > 0 && r.h > 0)
        mgf_window_damage(w->win, r.x, r.y, r.w, r.h);
}

/* ---- Signals ----------------------------------------------------------- */

static MgfWidget *cancelled;    /* mgf_cancel was called for it */

void mgf_on(MgfWidget *w, int signal, MgfHandler fn, void *data)
{
    struct mgf_listener *l = calloc(1, sizeof *l), **end = &w->listeners;
    if (!l) return;
    l->signal = signal;
    l->fn = fn;
    l->data = data;
    while (*end) end = &(*end)->next;
    *end = l;
}

void mgf_off(MgfWidget *w, int signal, MgfHandler fn, void *data)
{
    for (struct mgf_listener **l = &w->listeners; *l; l = &(*l)->next)
        if ((*l)->signal == signal && (*l)->fn == fn && (*l)->data == data) {
            struct mgf_listener *gone = *l;
            if (w->emitting) {          /* mgf_emit may stand on it: it goes after */
                gone->fn = NULL;
                w->listeners_dead = 1;
                return;
            }
            *l = gone->next;
            free(gone);
            return;
        }
}

int mgf_emit(MgfWidget *w, int signal)
{
    MgfWidget *outer = cancelled;
    cancelled = NULL;
    /* A listener may destroy w, or take listeners away: both wait. */
    mgf_busy++;
    w->emitting++;
    for (struct mgf_listener *l = w->listeners; l; l = l->next)
        if (l->signal == signal && l->fn)
            l->fn(w, l->data);
    if (--w->emitting == 0 && w->listeners_dead) {
        w->listeners_dead = 0;
        for (struct mgf_listener **l = &w->listeners; *l; ) {
            struct mgf_listener *gone = *l;
            if (gone->fn) { l = &gone->next; continue; }
            *l = gone->next;
            free(gone);
        }
    }
    mgf_busy--;
    int was = cancelled == w;
    cancelled = outer;
    return was;
}

void mgf_cancel(MgfWidget *w) { cancelled = w; }

int mgf_listens(const MgfWidget *w, int signal)
{
    for (const struct mgf_listener *l = w->listeners; l; l = l->next)
        if (l->signal == signal && l->fn) return 1;
    return 0;
}

/* ---- Context menus ------------------------------------------------------ */

static int context_x, context_y;            /* in the window */

void mgf_context(MgfWidget *w, int x, int y)
{
    context_x = x;
    context_y = y;
    while (w && !mgf_listens(w, MGF_CONTEXT)) w = w->parent;
    if (w) mgf_emit(w, MGF_CONTEXT);
}

void mgf_context_pos(MgfWidget *w, int *x, int *y)
{
    MgfRect r = mgf_window_rect(w);
    *x = context_x - r.x;
    *y = context_y - r.y;
}

/* ---- The panel --------------------------------------------------------- */

static void panel_paint(MgfWidget *w, MgfPainter *p)
{
    (void)w;
    mgf_paint_fill(p, 0, 0, mgf_paint_width(p), mgf_paint_height(p), mgf_color(MGF_COLOR_BG));
}

static const MgfClass panel_class = { "panel", 0, NULL, NULL, panel_paint, NULL, NULL, NULL, NULL };

MgfWidget *mgf_panel(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &panel_class) : NULL;
}
