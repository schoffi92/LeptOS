/*
 * mgf_frame.c - what frames a main window and divides it: toolbar, status
 * bar, tabs, splitter. (The menu bar is in mgf_menu.c; the window's layout
 * docks the bars, mgf_window.c.)
 */
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"

#define SC_TAB  0x0F
#define SC_PGUP 0x49
#define SC_PGDN 0x51
#define SC_LEFT 0x4B
#define SC_RIGHT 0x4D

/* ---- Toolbar ------------------------------------------------------------- */

static void strip_paint(MgfWidget *w, MgfPainter *p, int rule_on_top)
{
    (void)w;
    int W = mgf_paint_width(p), H = mgf_paint_height(p);
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.strip);
    mgf_paint_fill(p, 0, rule_on_top ? 0 : H - 1, W, 1, mgf_theme.rule);
}

static void toolbar_paint(MgfWidget *w, MgfPainter *p) { strip_paint(w, p, 0); }
static void toolbar_layout(MgfWidget *w) { mgf_box_place(w, 0, 2, 4, 3, 4, 3); }
static void toolbar_hint(MgfWidget *w, int *width, int *height)
{
    mgf_box_hint(w, 0, 2, 4, 3, 4, 3, width, height);
    int least = mgf_text_height() + 14;
    if (*height < least) *height = least;
}
static void toolbar_init(MgfWidget *w) { w->dock = MGF_DOCK_TOP; }

static const MgfClass toolbar_class = { "toolbar", 0, toolbar_init, NULL, toolbar_paint, NULL,
                                        toolbar_hint, toolbar_layout, NULL };

MgfWidget *mgf_toolbar(MgfWidget *window)
{
    return window && window->win ? mgf_widget_new(window->win->root, &toolbar_class) : NULL;
}

/* A tool button: flat until the pointer is over it. */
struct toolbutton {
    const uint8_t *icon;
    int iw, ih;
};

static void tool_paint(MgfWidget *w, MgfPainter *p)
{
    struct toolbutton *t = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), th = mgf_text_height();
    int hov = mgf_hovered(w), prs = mgf_pressed(w), on = mgf_enabled(w);
    if (on && (hov || prs)) {
        mgf_paint_fill(p, 0, 0, W, H, mgf_theme.btn);
        mgf_paint_frame(p, 0, 0, W, H, 1, mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule);
    }
    int sink = on && prs && hov ? 1 : 0;
    char text[128];
    mgf_strip_mnemonic(mgf_text(w), text, sizeof text);
    int tw = text[0] ? mgf_text_width(text) : 0;
    int cw = (t->icon ? t->iw : 0) + (t->icon && tw ? 4 : 0) + tw;
    int x = (W - cw) / 2 + sink;
    if (t->icon) {
        mgf_paint_rgba(p, x, (H - t->ih) / 2 + sink, t->iw, t->ih, t->icon, t->iw, t->ih);
        x += t->iw + 4;
    }
    if (tw) mgf_paint_text(p, x, (H - th) / 2 + sink, text, mgf_theme.text);
    if (!on) mgf_paint_fade(p, 0, 0, W, H);
}

static int tool_event(MgfWidget *w, const MgfEvent *ev)
{
    switch (ev->type) {
    case MGF_EV_ENTER: case MGF_EV_LEAVE: case MGF_EV_PRESS:
        mgf_update(w);
        return 1;
    case MGF_EV_RELEASE:
        mgf_update(w);
        if (ev->button == 1 && ev->x >= 0 && ev->y >= 0 && ev->x < w->r.w && ev->y < w->r.h)
            mgf_emit(w, MGF_CLICKED);
        return 1;
    }
    return 0;
}

static void tool_hint(MgfWidget *w, int *width, int *height)
{
    struct toolbutton *t = w->priv;
    char text[128];
    mgf_strip_mnemonic(mgf_text(w), text, sizeof text);
    int tw = text[0] ? mgf_text_width(text) : 0, th = mgf_text_height();
    *width = (t->icon ? t->iw : 0) + (t->icon && tw ? 4 : 0) + tw + 12;
    *height = (t->icon && t->ih > th ? t->ih : th) + 8;
    if (*width < *height) *width = *height;
}

static const MgfClass tool_class = { "toolbutton", sizeof(struct toolbutton), NULL, NULL,
                                     tool_paint, tool_event, tool_hint, NULL, NULL };

MgfWidget *mgf_toolbar_add(MgfWidget *tb, const char *text, const uint8_t *rgba, int width,
                           int height)
{
    if (!tb || tb->cls != &toolbar_class) return NULL;
    MgfWidget *w = mgf_widget_new(tb, &tool_class);
    if (!w) return NULL;
    struct toolbutton *t = w->priv;
    t->icon = rgba;
    t->iw = rgba ? width : 0;
    t->ih = rgba ? height : 0;
    if (text) mgf_set_text(w, text);
    return w;
}

void mgf_toolbar_add_separator(MgfWidget *tb)
{
    if (tb && tb->cls == &toolbar_class) mgf_separator(tb);
}

/* ---- Status bar ---------------------------------------------------------- */

static void status_paint(MgfWidget *w, MgfPainter *p) { strip_paint(w, p, 1); }
static void status_layout(MgfWidget *w) { mgf_box_place(w, 0, 8, 6, 3, 6, 2); }
static void status_hint(MgfWidget *w, int *width, int *height)
{
    mgf_box_hint(w, 0, 8, 6, 3, 6, 2, width, height);
    int least = mgf_text_height() + 8;
    if (*height < least) *height = least;
}

static void status_init(MgfWidget *w)
{
    w->dock = MGF_DOCK_BOTTOM;
    MgfWidget *msg = mgf_label(w, "");          /* the message: takes the room left */
    if (msg) mgf_set_stretch(msg, 1);
}

static const MgfClass status_class = { "statusbar", 0, status_init, NULL, status_paint, NULL,
                                       status_hint, status_layout, NULL };

MgfWidget *mgf_statusbar(MgfWidget *window)
{
    return window && window->win ? mgf_widget_new(window->win->root, &status_class) : NULL;
}

void mgf_statusbar_message(MgfWidget *sb, const char *text)
{
    if (sb && sb->cls == &status_class && sb->first) mgf_set_text(sb->first, text);
}

/* ---- Tabs ---------------------------------------------------------------- */

#define TABS_MAX 32

struct tabs {
    MgfWidget *pages[TABS_MAX];
    int n, current;
};

static int strip_height(void) { return mgf_text_height() + 10; }
static int tab_pad(void) { return mgf_text_height() / 2 + 4; }

static int tab_width(MgfWidget *page)
{
    char t[128];
    mgf_strip_mnemonic(mgf_text(page), t, sizeof t);
    return mgf_text_width(t) + 2 * tab_pad();
}

static int tab_at(const struct tabs *t, int x, int y)
{
    if (y < 0 || y >= strip_height()) return -1;
    for (int i = 0, at = 2; i < t->n; i++) {
        int tw = tab_width(t->pages[i]);
        if (x >= at && x < at + tw) return i;
        at += tw;
    }
    return -1;
}

static void tabs_paint(MgfWidget *w, MgfPainter *p)
{
    struct tabs *t = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), sh = strip_height(), th = mgf_text_height();
    uint32_t frame = mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule;
    int line = mgf_theme.outlined ? mgf_theme.line : 1;
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.bg);
    mgf_paint_frame(p, 0, sh - line, W, H - sh + line, line, frame);   /* round the page */
    for (int i = 0, x = 2; i < t->n; i++) {
        int tw = tab_width(t->pages[i]), cur = i == t->current;
        int top = cur ? 0 : 3;
        mgf_paint_fill(p, x, top, tw, sh - top, cur ? mgf_theme.bg : mgf_theme.strip);
        mgf_paint_fill(p, x, top, tw, line, frame);
        mgf_paint_fill(p, x, top, line, sh - top - (cur ? 0 : line), frame);
        mgf_paint_fill(p, x + tw - line, top, line, sh - top - (cur ? 0 : line), frame);
        if (cur) mgf_paint_fill(p, x + line, sh - line, tw - 2 * line, line, mgf_theme.bg);
        mgf_paint_label(w, p, x + tab_pad(), top + (sh - top - th) / 2, mgf_text(t->pages[i]),
                        mgf_enabled(w) ? mgf_theme.text : mgf_theme.dim);
        if (cur && mgf_focused(w))
            mgf_paint_frame(p, x + 3, top + 3, tw - 6, sh - top - 6, 1, mgf_theme.caret);
        x += tw;
    }
}

static void tabs_layout(MgfWidget *w)
{
    struct tabs *t = w->priv;
    int sh = strip_height(), line = mgf_theme.outlined ? mgf_theme.line : 1;
    for (int i = 0; i < t->n; i++)
        mgf_set_geometry(t->pages[i], line, sh, w->r.w - 2 * line, w->r.h - sh - line);
}

static void tabs_hint(MgfWidget *w, int *width, int *height)
{
    struct tabs *t = w->priv;
    int mw = 0, mh = 0, strip = 4;
    for (int i = 0; i < t->n; i++) {
        int pw, ph;
        mgf_size_hint(t->pages[i], &pw, &ph);
        if (pw > mw) mw = pw;
        if (ph > mh) mh = ph;
        strip += tab_width(t->pages[i]);
    }
    *width = (mw > strip ? mw : strip) + 2;
    *height = mh + strip_height() + 2;
}

static void show_page(MgfWidget *w, struct tabs *t, int i)
{
    if (i < 0 || i >= t->n || i == t->current) return;
    /* The focus leaves a page that goes away. */
    MgfWidget *f = w->win ? w->win->focus : NULL;
    int lost = 0;
    for (MgfWidget *a = f; a; a = a->parent)
        if (t->current >= 0 && a == t->pages[t->current]) lost = 1;
    for (int k = 0; k < t->n; k++) mgf_set_visible(t->pages[k], k == i);
    t->current = i;
    if (lost) mgf_set_focus(w);
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

static int tabs_event(MgfWidget *w, const MgfEvent *ev)
{
    struct tabs *t = w->priv;
    switch (ev->type) {
    case MGF_EV_PRESS: {
        int i = tab_at(t, ev->x, ev->y);
        if (i >= 0) {
            show_page(w, t, i);
            mgf_set_focus(w);
        }
        return 1;
    }
    case MGF_EV_KEY: {
        /* Keys come up from the page too: Ctrl+Tab, Ctrl+PgUp/PgDn from
           anywhere in it, the arrows when the tabs have the focus. */
        if (!ev->pressed || t->n == 0) return 0;
        int ctrl = (ev->mods & MGF_MOD_CTRL) != 0, shift = (ev->mods & MGF_MOD_SHIFT) != 0;
        int step = 0;
        if (ctrl && ev->scancode == SC_TAB) step = shift ? -1 : 1;
        else if (ctrl && ev->extended && ev->scancode == SC_PGDN) step = 1;
        else if (ctrl && ev->extended && ev->scancode == SC_PGUP) step = -1;
        else if (mgf_focused(w) && ev->extended && ev->scancode == SC_RIGHT) step = 1;
        else if (mgf_focused(w) && ev->extended && ev->scancode == SC_LEFT) step = -1;
        if (!step) return 0;
        show_page(w, t, (t->current + step + t->n) % t->n);
        return 1;
    }
    case MGF_EV_FOCUS_IN: case MGF_EV_FOCUS_OUT:
        mgf_update(w);
        return 1;
    }
    return 0;
}

static void tabs_init(MgfWidget *w)
{
    ((struct tabs *)w->priv)->current = -1;
    w->flags |= MGF_FOCUSABLE;
}

static const MgfClass tabs_class = { "tabs", sizeof(struct tabs), tabs_init, NULL, tabs_paint,
                                     tabs_event, tabs_hint, tabs_layout, NULL };

MgfWidget *mgf_tabs(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &tabs_class) : NULL;
}

MgfWidget *mgf_tabs_add(MgfWidget *w, const char *title)
{
    if (!w || w->cls != &tabs_class) return NULL;
    struct tabs *t = w->priv;
    if (t->n == TABS_MAX) return NULL;
    MgfWidget *page = mgf_vbox(w);
    if (!page) return NULL;
    mgf_set_margins(page, 8);
    mgf_set_text(page, title);
    t->pages[t->n] = page;
    if (t->current < 0) t->current = t->n;      /* the first page shows */
    else mgf_set_visible(page, 0);
    t->n++;
    mgf_update(w);
    return page;
}

/* A page is destroyed: its tab goes with it, and the next one (the last,
   if it was the last) shows. */
void mgf_tabs_forget(MgfWidget *page)
{
    MgfWidget *w = page->parent;
    if (!w || w->cls != &tabs_class) return;
    struct tabs *t = w->priv;
    int i = 0;
    while (i < t->n && t->pages[i] != page) i++;
    if (i == t->n) return;
    int lost = 0;
    for (MgfWidget *a = w->win ? w->win->focus : NULL; a; a = a->parent)
        if (a == page) lost = 1;
    for (int k = i; k + 1 < t->n; k++) t->pages[k] = t->pages[k + 1];
    t->n--;
    if (i < t->current) t->current--;
    else if (i == t->current) {
        t->current = -1;
        if (lost) mgf_set_focus(w);
        show_page(w, t, i < t->n ? i : t->n - 1);
    }
    mgf_relayout(w);
    mgf_update(w);
}

int mgf_tabs_current(MgfWidget *w)
{
    return w && w->cls == &tabs_class ? ((struct tabs *)w->priv)->current : -1;
}

void mgf_tabs_set_current(MgfWidget *w, int index)
{
    if (w && w->cls == &tabs_class) show_page(w, w->priv, index);
}

int mgf_tabs_mnemonic(MgfWidget *w, uint32_t ch)
{
    if (!w || w->cls != &tabs_class) return 0;
    struct tabs *t = w->priv;
    for (int i = 0; i < t->n; i++)
        if (mgf_mnemonic(mgf_text(t->pages[i])) == ch) {
            show_page(w, t, i);
            return 1;
        }
    return 0;
}

/* ---- Splitter ------------------------------------------------------------ */

struct splitter {
    int vertical;               /* one pane above the other */
    int pos;                    /* the first pane's size; -1: not yet */
    int grab;                   /* dragging: 1 + where the bar was taken */
};

static int handle(void) { return 6; }

static void panes(MgfWidget *w, MgfWidget **a, MgfWidget **b)
{
    *a = *b = NULL;
    for (MgfWidget *c = w->first; c; c = c->next) {
        if (!(c->state & MGF_S_VISIBLE)) continue;
        if (!*a) *a = c;
        else if (!*b) { *b = c; break; }
    }
}

static int clamp_pos(MgfWidget *w, struct splitter *s, int pos)
{
    int len = (s->vertical ? w->r.h : w->r.w) - handle(), least = 2 * mgf_text_height();
    if (len < 0) len = 0;
    if (least > len / 2) least = len / 2;
    if (pos < least) pos = least;
    if (pos > len - least) pos = len - least;
    return pos;
}

static void split_layout(MgfWidget *w)
{
    struct splitter *s = w->priv;
    MgfWidget *a, *b;
    panes(w, &a, &b);
    if (!b) {                           /* one pane shown (the other hidden): all of it */
        if (a) mgf_set_geometry(a, 0, 0, w->r.w, w->r.h);
        return;
    }
    if (s->pos < 0) {                   /* at first: the first pane's preferred size */
        int pw = 0, ph = 0;
        if (a) mgf_size_hint(a, &pw, &ph);
        int len = (s->vertical ? w->r.h : w->r.w) - handle();
        int want = s->vertical ? ph : pw;
        s->pos = want > 0 && want < len ? want : len / 2;
    }
    s->pos = clamp_pos(w, s, s->pos);
    int h = handle();
    if (s->vertical) {
        if (a) mgf_set_geometry(a, 0, 0, w->r.w, s->pos);
        if (b) mgf_set_geometry(b, 0, s->pos + h, w->r.w, w->r.h - s->pos - h);
    } else {
        if (a) mgf_set_geometry(a, 0, 0, s->pos, w->r.h);
        if (b) mgf_set_geometry(b, s->pos + h, 0, w->r.w - s->pos - h, w->r.h);
    }
}

static void split_paint(MgfWidget *w, MgfPainter *p)
{
    struct splitter *s = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), h = handle();
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.bg);
    MgfWidget *a, *b;
    panes(w, &a, &b);
    if (!b) return;                     /* one pane: no bar */
    int at = s->pos < 0 ? 0 : s->pos;
    uint32_t c = s->grab ? mgf_theme.sel : mgf_theme.rule;
    if (s->vertical) {
        mgf_paint_fill(p, 0, at + h / 2 - 1, W, 2, c);
        for (int i = -1; i <= 1; i++) mgf_paint_fill(p, W / 2 + i * 6 - 1, at + h / 2 - 1, 2, 2, mgf_theme.dim);
    } else {
        mgf_paint_fill(p, at + h / 2 - 1, 0, 2, H, c);
        for (int i = -1; i <= 1; i++) mgf_paint_fill(p, at + h / 2 - 1, H / 2 + i * 6 - 1, 2, 2, mgf_theme.dim);
    }
}

static void split_set(MgfWidget *w, struct splitter *s, int pos)
{
    pos = clamp_pos(w, s, pos);
    if (pos == s->pos) return;
    s->pos = pos;
    split_layout(w);
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

static int split_event(MgfWidget *w, const MgfEvent *ev)
{
    struct splitter *s = w->priv;
    int along = s->vertical ? ev->y : ev->x;
    MgfWidget *a, *b;
    panes(w, &a, &b);
    if (!b && !s->grab) return 0;       /* one pane: no bar to drag */
    switch (ev->type) {
    case MGF_EV_PRESS:
        if (along >= s->pos && along < s->pos + handle()) {
            s->grab = 1 + along - s->pos;
            mgf_update(w);
            return 1;
        }
        return 0;
    case MGF_EV_MOVE:
        if (!s->grab) return 0;
        split_set(w, s, along - (s->grab - 1));
        return 1;
    case MGF_EV_RELEASE:
        if (!s->grab) return 0;
        s->grab = 0;
        mgf_update(w);
        return 1;
    }
    return 0;
}

static void split_hint(MgfWidget *w, int *width, int *height)
{
    struct splitter *s = w->priv;
    MgfWidget *a, *b;
    int aw = 0, ah = 0, bw = 0, bh = 0;
    panes(w, &a, &b);
    if (a) mgf_size_hint(a, &aw, &ah);
    if (b) mgf_size_hint(b, &bw, &bh);
    if (s->vertical) {
        *width = aw > bw ? aw : bw;
        *height = ah + bh + handle();
    } else {
        *width = aw + bw + handle();
        *height = ah > bh ? ah : bh;
    }
}

static const MgfClass split_class = { "splitter", sizeof(struct splitter), NULL, NULL, split_paint,
                                      split_event, split_hint, split_layout, NULL };

MgfWidget *mgf_splitter(MgfWidget *parent, int flags)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &split_class) : NULL;
    if (!w) return NULL;
    struct splitter *s = w->priv;
    s->vertical = (flags & MGF_VERTICAL) != 0;
    s->pos = -1;
    return w;
}

void mgf_splitter_set_pos(MgfWidget *w, int pos)
{
    if (!w || w->cls != &split_class) return;
    struct splitter *s = w->priv;
    if (w->win && w->win->need_layout) mgf_layout_window(w->win);
    split_set(w, s, pos);
}

int mgf_splitter_pos(MgfWidget *w)
{
    return w && w->cls == &split_class ? ((struct splitter *)w->priv)->pos : -1;
}
