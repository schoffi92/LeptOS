/*
 * mgf_menu.c - menus, the menu bar and context menus.
 *
 * A menu (MgfMenu) is a description: items, separators, submenus. Shown,
 * it is a popup window (mgf_popup_open) holding a "menu view" widget
 * that draws the items and takes the mouse and the keys; a submenu is one
 * more popup above it. Choosing an item closes every popup first, then
 * calls the item's function, which may open a dialog.
 */
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"

#define SC_ESC   0x01
#define SC_ENTER 0x1C
#define SC_SPACE 0x39
#define SC_HOME  0x47
#define SC_UP    0x48
#define SC_LEFT  0x4B
#define SC_RIGHT 0x4D
#define SC_END   0x4F
#define SC_DOWN  0x50

struct MgfMenuItem {
    char *text;
    char *shortcut;             /* as given, shown on the right */
    MgfKeyCombo keys;
    int has_keys;
    MgfMenuFn fn;
    void *data;
    MgfMenu *sub;
    uint8_t separator, enabled, checkable, checked;
    MgfMenuItem *next;
};

struct MgfMenu {
    MgfMenuItem *first, *last;
};

static char *dup(const char *s)
{
    size_t n = strlen(s ? s : "") + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s ? s : "", n);
    return d;
}

MgfMenu *mgf_menu_new(void) { return calloc(1, sizeof(MgfMenu)); }

void mgf_menu_free(MgfMenu *m)
{
    if (!m) return;
    for (MgfMenuItem *it = m->first, *next; it; it = next) {
        next = it->next;
        mgf_menu_free(it->sub);
        free(it->text);
        free(it->shortcut);
        free(it);
    }
    free(m);
}

static MgfMenuItem *append(MgfMenu *m)
{
    MgfMenuItem *it = m ? calloc(1, sizeof *it) : NULL;
    if (!it) return NULL;
    it->enabled = 1;
    if (m->last) m->last->next = it; else m->first = it;
    m->last = it;
    return it;
}

MgfMenuItem *mgf_menu_add(MgfMenu *m, const char *text, const char *shortcut, MgfMenuFn fn,
                          void *data)
{
    MgfMenuItem *it = append(m);
    if (!it) return NULL;
    it->text = dup(text);
    it->fn = fn;
    it->data = data;
    if (shortcut && *shortcut) {
        it->shortcut = dup(shortcut);
        it->has_keys = mgf_parse_shortcut(shortcut, &it->keys) == 0;
    }
    return it;
}

MgfMenuItem *mgf_menu_add_submenu(MgfMenu *m, const char *text, MgfMenu *sub)
{
    MgfMenuItem *it = append(m);
    if (!it) return NULL;
    it->text = dup(text);
    it->sub = sub;
    return it;
}

void mgf_menu_add_separator(MgfMenu *m)
{
    MgfMenuItem *it = append(m);
    if (it) it->separator = 1;
}

void mgf_menu_item_set_enabled(MgfMenuItem *it, int on) { if (it) it->enabled = on != 0; }
void mgf_menu_item_set_checkable(MgfMenuItem *it, int on) { if (it) it->checkable = on != 0; }
void mgf_menu_item_set_checked(MgfMenuItem *it, int on) { if (it) it->checked = on != 0; }
int  mgf_menu_item_checked(const MgfMenuItem *it) { return it && it->checked; }
const char *mgf_menu_item_text(const MgfMenuItem *it) { return it && it->text ? it->text : ""; }

/* Choosing an item: what a click, Enter or its shortcut does. */
static void run_item(MgfMenuItem *it)
{
    if (it->checkable) it->checked = !it->checked;
    if (it->fn) it->fn(it, it->data);
}

static int usable(const MgfMenuItem *it) { return it && !it->separator && it->enabled; }

/* ---- The menu view: a shown menu ---------------------------------------- */

struct menuview {
    MgfMenu *menu;
    MgfMenuItem *hover;
    MgfWidget *bar;             /* the menu bar it dropped from, or NULL */
    MgfWidget *sub;             /* the submenu's view, while one is open */
    MgfMenuItem *sub_item;
};

static int item_height(void) { return mgf_text_height() + 8; }
static int sep_height(void) { return 7; }
static int pad(void) { return mgf_text_height(); }      /* the check column, the arrow column */

static int height_of(const MgfMenuItem *it) { return it->separator ? sep_height() : item_height(); }

static void menu_size(const MgfMenu *m, int *width, int *height)
{
    int tw = 0, sw = 0, h = 2;
    char t[256];
    for (const MgfMenuItem *it = m->first; it; it = it->next) {
        h += height_of(it);
        if (it->separator) continue;
        mgf_strip_mnemonic(it->text, t, sizeof t);
        int w = mgf_text_width(t);
        if (w > tw) tw = w;
        if (it->shortcut && mgf_text_width(it->shortcut) > sw) sw = mgf_text_width(it->shortcut);
    }
    *width = 1 + pad() + tw + (sw ? 2 * pad() + sw : 0) + pad() + 6 + 1;
    if (*width < 8 * mgf_text_height()) *width = 8 * mgf_text_height();
    *height = h;
}

/* The item at y in the view, and its top. */
static MgfMenuItem *item_at(const struct menuview *v, int y, int *top)
{
    int at = 1;
    for (MgfMenuItem *it = v->menu->first; it; it = it->next) {
        int h = height_of(it);
        if (y >= at && y < at + h) {
            if (top) *top = at;
            return it;
        }
        at += h;
    }
    return NULL;
}

static int item_top(const struct menuview *v, const MgfMenuItem *want)
{
    int at = 1;
    for (MgfMenuItem *it = v->menu->first; it; it = it->next) {
        if (it == want) return at;
        at += height_of(it);
    }
    return 1;
}

static void view_paint(MgfWidget *w, MgfPainter *p)
{
    struct menuview *v = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), th = mgf_text_height(), ih = item_height();
    uint32_t frame = mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule;
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.menu);
    mgf_paint_frame(p, 0, 0, W, H, 1, frame);
    int y = 1;
    for (MgfMenuItem *it = v->menu->first; it; it = it->next) {
        if (it->separator) {
            mgf_paint_fill(p, 4, y + sep_height() / 2, W - 8, 1, mgf_theme.rule);
            y += sep_height();
            continue;
        }
        int lit = it == v->hover && it->enabled;
        if (lit) mgf_paint_fill(p, 1, y, W - 2, ih, mgf_theme.menu_hover);
        uint32_t ink = !it->enabled ? mgf_theme.dim : lit ? mgf_theme.onsel : mgf_theme.menu_text;
        int ty = y + (ih - th) / 2;
        if (it->checked) {                          /* a tick */
            int cx = 1 + pad() / 2, cy = y + ih / 2, s = th / 4 + 1;
            for (int i = 0; i < s; i++) mgf_paint_fill(p, cx - s + i, cy + i - s / 2, 2, 2, ink);
            for (int i = 0; i < 2 * s; i++) mgf_paint_fill(p, cx + i, cy + s - 1 - i - s / 2, 2, 2, ink);
        }
        mgf_paint_label(w, p, 1 + pad(), ty, it->text, ink);
        if (it->shortcut) {
            int sw = mgf_text_width(it->shortcut);
            mgf_paint_text(p, W - 1 - pad() - 6 - sw, ty, it->shortcut, lit ? ink : mgf_theme.dim);
        }
        if (it->sub) {                              /* an arrow: more to the right */
            int h = th / 3 + 1, cx = W - 1 - pad() / 2 - h / 2, cy = y + ih / 2;
            for (int i = 0; i < h; i++)
                mgf_paint_fill(p, cx + i, cy - (h - 1 - i), 1, 2 * (h - 1 - i) + 1, ink);
        }
        y += ih;
    }
}

static MgfWidget *show(MgfMenu *m, MgfWidget *owner, int sx, int sy, MgfWidget *bar,
                       void (*closed)(MgfWidget *), int keyboard);

static void sub_closed(MgfWidget *view)
{
    struct menuview *v = view->priv;
    v->sub = NULL;
    v->sub_item = NULL;
    mgf_update(view);
}

/* Open the hovered item's submenu (closing another one). */
static void open_sub(MgfWidget *w, struct menuview *v, MgfMenuItem *it, int keyboard)
{
    if (v->sub && v->sub_item == it) return;
    if (v->sub) mgf_popup_close(v->sub->win->root);
    if (!it || !it->sub || !it->enabled || !it->sub->first) return;
    int ox, oy, sw, sh, mw, mh;
    mgf_screen_origin(w->win, &ox, &oy);
    mgf_screen_size(&sw, &sh);
    menu_size(it->sub, &mw, &mh);
    int x = ox + w->r.w - 3, y = oy + item_top(v, it) - 1;
    if (x + mw > sw) x = ox - mw + 3;               /* no room on the right: the left */
    v->sub = show(it->sub, w, x, y, v->bar, sub_closed, keyboard);
    v->sub_item = v->sub ? it : NULL;
}

static void choose(MgfWidget *w, struct menuview *v, MgfMenuItem *it)
{
    if (!usable(it)) return;
    if (it->sub) { open_sub(w, v, it, 1); return; }
    mgf_popups_close_all();                         /* first: the item may open a dialog */
    run_item(it);
}

/* The next usable item after (or before) it, round the menu. */
static MgfMenuItem *step(const struct menuview *v, MgfMenuItem *it, int back)
{
    MgfMenuItem *list[256];
    int n = 0, at = -1;
    for (MgfMenuItem *i = v->menu->first; i && n < 256; i = i->next) {
        if (i == it) at = n;
        list[n++] = i;
    }
    for (int k = 1; k <= n; k++) {
        int i = at < 0 ? (back ? n - k : k - 1) : ((at + (back ? -k : k)) % n + n) % n;
        if (usable(list[i])) return list[i];
    }
    return it;
}

static void bar_step(MgfWidget *bar, int delta);

static int view_key(MgfWidget *w, struct menuview *v, const MgfEvent *ev)
{
    if (!ev->pressed) return 1;
    if (ev->extended) {
        switch (ev->scancode) {
        case SC_UP:   v->hover = step(v, v->hover, 1); mgf_update(w); return 1;
        case SC_DOWN: v->hover = step(v, v->hover, 0); mgf_update(w); return 1;
        case SC_HOME: v->hover = step(v, NULL, 0); mgf_update(w); return 1;
        case SC_END:  v->hover = step(v, NULL, 1); mgf_update(w); return 1;
        case SC_RIGHT:
            if (v->hover && v->hover->sub) open_sub(w, v, v->hover, 1);
            else if (v->bar) bar_step(v->bar, 1);
            return 1;
        case SC_LEFT: {
            MgfWidget *owner = w->win->popup_owner;
            if (owner && owner->cls == w->cls) mgf_popup_close(w->win->root);  /* a submenu: back */
            else if (v->bar) bar_step(v->bar, -1);
            return 1;
        }
        }
    }
    if (ev->scancode == SC_ENTER || ev->scancode == SC_SPACE) {
        choose(w, v, v->hover);
        return 1;
    }
    if (ev->scancode == SC_ESC) {
        MgfWidget *owner = w->win->popup_owner;
        if (owner && owner->cls == w->cls) mgf_popup_close(w->win->root);   /* one level */
        else mgf_popups_close_all();
        return 1;
    }
    if (ev->ch && !(ev->mods & (MGF_MOD_CTRL | MGF_MOD_ALT))) {     /* an item's letter */
        uint32_t c = ev->ch >= 'A' && ev->ch <= 'Z' ? ev->ch + 32 : ev->ch;
        for (MgfMenuItem *it = v->menu->first; it; it = it->next)
            if (usable(it) && mgf_mnemonic(it->text) == c) {
                v->hover = it;
                mgf_update(w);
                choose(w, v, it);
                return 1;
            }
    }
    return 1;
}

static int view_event(MgfWidget *w, const MgfEvent *ev)
{
    struct menuview *v = w->priv;
    switch (ev->type) {
    case MGF_EV_KEY:
        return view_key(w, v, ev);
    case MGF_EV_MOVE: {
        MgfMenuItem *it = ev->x >= 0 && ev->x < w->r.w ? item_at(v, ev->y, NULL) : NULL;
        if (it && it != v->hover && usable(it)) {
            v->hover = it;
            mgf_update(w);
            open_sub(w, v, it->sub ? it : NULL, 0);
        }
        return 1;
    }
    case MGF_EV_PRESS: {
        MgfMenuItem *it = item_at(v, ev->y, NULL);
        if (it && it->sub) choose(w, v, it);
        return 1;
    }
    case MGF_EV_RELEASE: {
        if (ev->x < 0 || ev->x >= w->r.w) return 1;
        MgfMenuItem *it = item_at(v, ev->y, NULL);
        if (it && !it->sub) choose(w, v, it);
        return 1;
    }
    case MGF_EV_LEAVE:
        if (!v->sub && v->hover) { v->hover = NULL; mgf_update(w); }
        return 1;
    }
    return 0;
}

static const MgfClass view_class = { "menu", sizeof(struct menuview), NULL, NULL, view_paint,
                                     view_event, NULL, NULL, NULL };

/* Show menu m in a popup at (sx, sy) on screen, kept on the screen. */
static MgfWidget *show(MgfMenu *m, MgfWidget *owner, int sx, int sy, MgfWidget *bar,
                       void (*closed)(MgfWidget *), int keyboard)
{
    if (!m || !m->first) return NULL;
    int mw, mh, sw, sh;
    menu_size(m, &mw, &mh);
    mgf_screen_size(&sw, &sh);
    if (sx + mw > sw) sx = sw - mw;
    if (sy + mh > sh) sy = sh - mh;
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    MgfWidget *pop = mgf_popup_open(owner, sx, sy, mw, mh, closed);
    if (!pop) return NULL;
    MgfWidget *view = mgf_widget_new(pop, &view_class);
    if (!view) { mgf_popup_close(pop); return NULL; }
    struct menuview *v = view->priv;
    v->menu = m;
    v->bar = bar;
    if (keyboard) v->hover = step(v, NULL, 0);
    mgf_popup_set_content(pop, view);
    return view;
}

void mgf_menu_popup(MgfMenu *m, MgfWidget *w, int x, int y)
{
    if (!m || !w || !w->win) return;
    mgf_popups_close_all();
    MgfRect r = mgf_window_rect(w);
    int ox, oy;
    mgf_screen_origin(w->win, &ox, &oy);
    show(m, w, ox + r.x + x, oy + r.y + y, NULL, NULL, 0);
}

/* ---- The menu bar --------------------------------------------------------- */

#define BAR_MAX 16

struct bar {
    char *titles[BAR_MAX];
    MgfMenu *menus[BAR_MAX];
    int n;
    int open;                   /* the menu dropped down (-1: none) */
    int hover;
};

static int bar_height(void) { return mgf_text_height() + 8; }
static int title_pad(void) { return mgf_text_height() / 2 + 4; }

static int title_width(const struct bar *b, int i)
{
    char t[128];
    mgf_strip_mnemonic(b->titles[i], t, sizeof t);
    return mgf_text_width(t) + 2 * title_pad();
}

static int title_x(const struct bar *b, int i)
{
    int x = 2;
    for (int k = 0; k < i; k++) x += title_width(b, k);
    return x;
}

static int title_at(const struct bar *b, int x)
{
    for (int i = 0, at = 2; i < b->n; i++) {
        int tw = title_width(b, i);
        if (x >= at && x < at + tw) return i;
        at += tw;
    }
    return -1;
}

static void bar_paint(MgfWidget *w, MgfPainter *p)
{
    struct bar *b = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), th = mgf_text_height();
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.strip);
    mgf_paint_fill(p, 0, H - 1, W, 1, mgf_theme.rule);
    for (int i = 0; i < b->n; i++) {
        int x = title_x(b, i), tw = title_width(b, i);
        int lit = i == b->open || (b->open < 0 && i == b->hover);
        if (lit) mgf_paint_fill(p, x, 1, tw, H - 3, i == b->open ? mgf_theme.menu_hover : mgf_theme.btn);
        mgf_paint_label(w, p, x + title_pad(), (H - th) / 2, b->titles[i],
                        i == b->open ? mgf_theme.onsel : mgf_theme.text);
    }
}

static void bar_closed(MgfWidget *w)
{
    struct bar *b = w->priv;
    b->open = -1;
    mgf_update(w);
}

static void bar_open(MgfWidget *w, int i, int keyboard)
{
    struct bar *b = w->priv;
    if (i < 0 || i >= b->n || !w->win) return;
    mgf_popups_close_all();
    MgfRect r = mgf_window_rect(w);
    int ox, oy;
    mgf_screen_origin(w->win, &ox, &oy);
    if (show(b->menus[i], w, ox + r.x + title_x(b, i), oy + r.y + r.h, w, bar_closed, keyboard)) {
        b->open = i;
        mgf_update(w);
    }
}

static void bar_step(MgfWidget *w, int delta)
{
    struct bar *b = w->priv;
    if (b->n == 0) return;
    int i = ((b->open < 0 ? 0 : b->open) + delta + b->n) % b->n;
    bar_open(w, i, 1);
}

void mgf_menubar_open(MgfWidget *w, int index) { bar_open(w, index, 1); }

static int bar_event(MgfWidget *w, const MgfEvent *ev)
{
    struct bar *b = w->priv;
    switch (ev->type) {
    case MGF_EV_PRESS: {
        int i = title_at(b, ev->x);
        if (i >= 0) bar_open(w, i, 0);
        return 1;
    }
    case MGF_EV_MOVE: {
        int i = title_at(b, ev->x);
        if (i != b->hover) { b->hover = i; mgf_update(w); }
        if (b->open >= 0 && i >= 0 && i != b->open) bar_open(w, i, 0);    /* slide across */
        return 1;
    }
    case MGF_EV_LEAVE:
        b->hover = -1;
        mgf_update(w);
        return 1;
    case MGF_EV_RELEASE:
        return 1;
    }
    return 0;
}

static void bar_hint(MgfWidget *w, int *width, int *height)
{
    struct bar *b = w->priv;
    *width = title_x(b, b->n) + 2;
    *height = bar_height();
}

static void bar_init(MgfWidget *w)
{
    struct bar *b = w->priv;
    b->open = b->hover = -1;
    w->dock = MGF_DOCK_TOP;
}

static void bar_destroy(MgfWidget *w)
{
    struct bar *b = w->priv;
    for (int i = 0; i < b->n; i++) {
        free(b->titles[i]);
        mgf_menu_free(b->menus[i]);
    }
}

static const MgfClass bar_class = { "menubar", sizeof(struct bar), bar_init, bar_destroy,
                                    bar_paint, bar_event, bar_hint, NULL, NULL };

MgfWidget *mgf_menubar(MgfWidget *window)
{
    if (!window || !window->win) return NULL;
    MgfWidget *root = window->win->root;
    if (root->win->menubar) return root->win->menubar;
    MgfWidget *w = mgf_widget_new(root, &bar_class);
    if (!w) return NULL;
    /* First among the bars at the top, whatever was made before it. */
    if (w->prev) {
        MgfWidget *first = root->first;
        w->prev->next = NULL;
        root->last = w->prev;
        w->prev = NULL;
        w->next = first;
        first->prev = w;
        root->first = w;
    }
    root->win->menubar = w;
    return w;
}

void mgf_menubar_add(MgfWidget *w, const char *title, MgfMenu *menu)
{
    if (!w || w->cls != &bar_class || !menu) return;
    struct bar *b = w->priv;
    if (b->n == BAR_MAX) return;
    b->titles[b->n] = dup(title);
    b->menus[b->n] = menu;
    b->n++;
    mgf_relayout(w);
    mgf_update(w);
}

int mgf_menubar_mnemonic(MgfWidget *w, uint32_t ch)
{
    struct bar *b = w->cls == &bar_class ? w->priv : NULL;
    if (!b || !mgf_visible(w)) return 0;
    for (int i = 0; i < b->n; i++)
        if (mgf_mnemonic(b->titles[i]) == ch) {
            bar_open(w, i, 1);
            return 1;
        }
    return 0;
}

static int menu_shortcut(MgfMenu *m, const MgfEvent *ev)
{
    for (MgfMenuItem *it = m ? m->first : NULL; it; it = it->next) {
        if (!usable(it)) continue;
        if (it->sub) {
            if (menu_shortcut(it->sub, ev)) return 1;
        } else if (it->has_keys && mgf_keys_match(&it->keys, ev)) {
            run_item(it);
            return 1;
        }
    }
    return 0;
}

int mgf_menubar_shortcut(MgfWidget *w, const MgfEvent *ev)
{
    struct bar *b = w->cls == &bar_class ? w->priv : NULL;
    if (!b) return 0;
    for (int i = 0; i < b->n; i++)
        if (menu_shortcut(b->menus[i], ev)) return 1;
    return 0;
}
