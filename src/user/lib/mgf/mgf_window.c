/*
 * mgf_window.c - windows, input, the main loop and timers.
 *
 * A window is the root of a widget tree. Its input is turned into widget
 * events here: the mouse goes to the widget under the pointer (found by
 * mgf_widget_at), or to the one a button went down on until it comes up;
 * keys go to the focused widget; unused keys, wheels and presses go up the
 * tree. What changed is collected as one dirty rectangle per window, and
 * painted before the loop waits again.
 */
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"
#include "rat.h"
#include "uifont.h"

struct mgf_window *mgf_windows;
struct ui_theme mgf_theme;
struct gfx_font *mgf_font;

static int quit_code, quitting;
static void popups_forget(MgfWidget *w);
static int is_within(const MgfWidget *w, const MgfWidget *ancestor);

/* ---- Starting ---------------------------------------------------------- */

static int inited;

void mgf_init(int argc, char **argv)
{
    (void)argc; (void)argv;
    if (inited) return;
    inited = 1;
    ui_theme_load(&mgf_theme);
    /* The user's font (Appearance), loaded once for every window. */
    struct gfx_font *f = malloc(sizeof *f);
    struct gfx_window probe;
    memset(&probe, 0, sizeof probe);
    if (f && gfx_default_font(&probe, f))
        mgf_font = f;
    else
        free(f);
}

/* ---- The window class ---------------------------------------------------- */

static void window_paint(MgfWidget *w, MgfPainter *p)
{
    (void)w;
    mgf_paint_fill(p, 0, 0, mgf_paint_width(p), mgf_paint_height(p), mgf_color(MGF_COLOR_BG));
}

static void window_destroy(MgfWidget *w)
{
    struct mgf_window *win = w->priv;
    for (struct mgf_window **l = &mgf_windows; *l; l = &(*l)->next_win)
        if (*l == win) { *l = win->next_win; break; }
    mgf_shortcuts_free(win);
    if (win->offscreen) free(win->gw.pixels);
    else if (win->open) gfx_close(&win->gw);
}

/* The bars docked at the top (menu bar, toolbar: in the order they were
   made) and the bottom (status bar) take their height across the window;
   a layout (or group box) made in the window fills what is left. */
static void window_layout(MgfWidget *w)
{
    int top = 0, bottom = w->r.h;
    for (MgfWidget *c = w->first; c; c = c->next) {
        if (!(c->state & MGF_S_VISIBLE) || c->dock != MGF_DOCK_TOP) continue;
        int h;
        mgf_size_hint(c, NULL, &h);
        mgf_set_geometry(c, 0, top, w->r.w, h);
        top += h;
    }
    for (MgfWidget *c = w->last; c; c = c->prev) {
        if (!(c->state & MGF_S_VISIBLE) || c->dock != MGF_DOCK_BOTTOM) continue;
        int h;
        mgf_size_hint(c, NULL, &h);
        bottom -= h;
        mgf_set_geometry(c, 0, bottom, w->r.w, h);
    }
    for (MgfWidget *c = w->first; c; c = c->next)
        if (c->cls && c->cls->layout && (c->state & MGF_S_VISIBLE) && c->dock == MGF_DOCK_NONE)
            mgf_set_geometry(c, 0, top, w->r.w, bottom - top > 0 ? bottom - top : 0);
}

static const MgfClass window_class = {
    "window", sizeof(struct mgf_window), NULL, window_destroy, window_paint, NULL, NULL,
    window_layout, NULL };

static MgfWidget *window_new(int width, int height)
{
    mgf_init(0, NULL);
    MgfWidget *root = mgf_widget_new(NULL, &window_class);
    if (!root) return NULL;
    struct mgf_window *win = root->priv;
    win->root = root;
    root->win = win;
    root->r.w = width;
    root->r.h = height;
    return root;
}

static void window_link(struct mgf_window *win)
{
    win->open = 1;
    win->gw.font = mgf_font;
    win->next_win = mgf_windows;
    mgf_windows = win;
    mgf_window_damage(win, 0, 0, win->gw.width, win->gw.height);
}

/* Open win's window on the display, in the style its flags say (a toast
   at its place, sx and sy). */
#define STYLE_TOAST 0x10000         /* mgf_toast's: not a flag of mgf_window */

static int open_gw(struct mgf_window *win, int flags, int width, int height, const char *title)
{
    return (flags & STYLE_TOAST)   ? gfx_open_toast(&win->gw, win->sx, win->sy, width, height, title)
         : (flags & MGF_RESIZABLE) ? gfx_open_resizable(&win->gw, width, height, title)
         : (flags & MGF_MODAL)     ? gfx_open_modal(&win->gw, width, height, title)
         : (flags & MGF_DIALOG)    ? gfx_open_dialog(&win->gw, width, height, title)
         :                           gfx_open(&win->gw, width, height, title);
}

MgfWidget *mgf_toast(int x, int y, int width, int height)
{
    MgfWidget *root = window_new(width, height);
    if (!root) return NULL;
    struct mgf_window *win = root->priv;
    win->sx = x;
    win->sy = y;
    if (open_gw(win, STYLE_TOAST, width, height, "toast") != 0) {
        mgf_destroy(root);
        return NULL;
    }
    win->style = STYLE_TOAST;
    window_link(win);
    return root;
}

MgfWidget *mgf_window(const char *title, int width, int height, int flags)
{
    MgfWidget *root = window_new(width, height);
    if (!root) return NULL;
    struct mgf_window *win = root->priv;
    flags &= ~STYLE_TOAST;
    int r = open_gw(win, flags, width, height, title);
    if (r != 0) {
        mgf_destroy(root);
        return NULL;
    }
    win->style = flags;
    mgf_set_text(root, title);
    window_link(win);
    return root;
}

int mgf_window_resize(MgfWidget *window, int width, int height)
{
    if (!window || !window->win || width <= 0 || height <= 0) return -1;
    struct mgf_window *win = window->win;
    if (win->offscreen) {
        uint32_t *px = calloc((size_t)width * height, sizeof(uint32_t));
        if (!px) return -1;
        free(win->gw.pixels);
        win->gw.pixels = px;
        win->gw.width = width;
        win->gw.height = height;
    } else if (win->is_popup || !win->open) {
        return -1;
    } else {
        /* The display opens windows at a size: show it again at the new one. */
        const char *title = mgf_text(win->root);
        gfx_close(&win->gw);
        int r = open_gw(win, win->style, width, height, title);
        if (r != 0) {
            mgf_close(win->root);
            return -1;
        }
        win->gw.font = mgf_font;
    }
    mgf_set_geometry(win->root, 0, 0, win->gw.width, win->gw.height);
    mgf_window_damage(win, 0, 0, win->gw.width, win->gw.height);
    return 0;
}

MgfWidget *mgf_window_offscreen(int width, int height)
{
    if (width <= 0 || height <= 0) return NULL;
    MgfWidget *root = window_new(width, height);
    if (!root) return NULL;
    struct mgf_window *win = root->priv;
    win->offscreen = 1;
    win->gw.pixels = calloc((size_t)width * height, sizeof(uint32_t));
    if (!win->gw.pixels) {
        mgf_destroy(root);
        return NULL;
    }
    win->gw.width = width;
    win->gw.height = height;
    window_link(win);
    return root;
}

const uint32_t *mgf_window_pixels(MgfWidget *window, int *width, int *height)
{
    struct mgf_window *win = window->win;
    if (width) *width = win->gw.width;
    if (height) *height = win->gw.height;
    return win->gw.pixels;
}

/* Off the screen; the widgets live on. */
void mgf_window_off(struct mgf_window *win)
{
    if (win->offscreen || !win->open) return;
    mgf_set_visible(win->root, 0);
    gfx_close(&win->gw);
    win->open = 0;
}

void mgf_close(MgfWidget *window)
{
    if (window && window->win) mgf_destroy(window->win->root);
}

/* ---- Damage and painting ----------------------------------------------- */

void mgf_window_damage(struct mgf_window *win, int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (win->dirty_w <= 0) {
        win->dirty_x = x; win->dirty_y = y; win->dirty_w = w; win->dirty_h = h;
        return;
    }
    int x0 = x < win->dirty_x ? x : win->dirty_x;
    int y0 = y < win->dirty_y ? y : win->dirty_y;
    int x1 = x + w > win->dirty_x + win->dirty_w ? x + w : win->dirty_x + win->dirty_w;
    int y1 = y + h > win->dirty_y + win->dirty_h ? y + h : win->dirty_y + win->dirty_h;
    win->dirty_x = x0; win->dirty_y = y0; win->dirty_w = x1 - x0; win->dirty_h = y1 - y0;
}

int mgf_repaint(MgfWidget *window)
{
    struct mgf_window *win = window->win;
    if (!win->offscreen && !win->open) return 0;       /* a popup that is gone */
    if (win->need_layout) mgf_layout_window(win);
    if (win->dirty_w <= 0) return 0;
    MgfRect area = { win->dirty_x, win->dirty_y, win->dirty_w, win->dirty_h };
    win->dirty_w = 0;
    mgf_paint_tree(win, area);
    if (!win->offscreen) {
        /* Text was copied in from a scratch buffer, which gfx_fill's own
           damage tracking did not see. */
        gfx_damage(&win->gw, area.x, area.y, area.w, area.h);
        gfx_show(&win->gw);
    }
    return 1;
}

/* ---- Popups ------------------------------------------------------------ */

#define MAX_POPUPS 8
static struct mgf_window *popups[MAX_POPUPS];
static int npopups;

int mgf_popup_level(const struct mgf_window *win)
{
    for (int i = 0; i < npopups; i++)
        if (popups[i] == win) return i;
    return -1;
}

MgfWidget *mgf_popup_top(void) { return npopups ? popups[npopups - 1]->root : NULL; }

void mgf_screen_origin(const struct mgf_window *win, int *x, int *y)
{
    *x = win->offscreen ? win->sx : win->gw.x;
    *y = win->offscreen ? win->sy : win->gw.y;
}

void mgf_screen_size(int *width, int *height)
{
    if (gfx_screen_size(width, height) != 0 || *width <= 0 || *height <= 0) {
        *width = 4096;
        *height = 4096;
    }
}

MgfWidget *mgf_popup_open(MgfWidget *owner, int sx, int sy, int width, int height,
                          void (*closed)(MgfWidget *owner))
{
    if (!owner || !owner->win || npopups == MAX_POPUPS || width <= 0 || height <= 0) return NULL;
    struct mgf_window *ow = owner->win;
    MgfWidget *root = window_new(width, height);
    if (!root) return NULL;
    struct mgf_window *win = root->priv;
    if (ow->offscreen) {                /* the tests' windows: a popup of the same kind */
        win->offscreen = 1;
        win->gw.pixels = calloc((size_t)width * height, sizeof(uint32_t));
        win->gw.width = width;
        win->gw.height = height;
        win->sx = sx;
        win->sy = sy;
        if (!win->gw.pixels) { mgf_destroy(root); return NULL; }
    } else if (gfx_open_plain(&win->gw, sx, sy, width, height, "popup") != 0) {
        mgf_destroy(root);
        return NULL;
    }
    win->is_popup = 1;
    win->popup_owner = owner;
    win->popup_closed = closed;
    window_link(win);
    popups[npopups++] = win;
    if (!win->offscreen) gfx_request_focus(&win->gw);
    return root;
}

void mgf_popup_set_content(MgfWidget *popup, MgfWidget *content)
{
    struct mgf_window *win = popup->win;
    mgf_set_geometry(content, 0, 0, popup->r.w, popup->r.h);
    if (win->focus) win->focus->state &= ~MGF_S_FOCUS;
    win->focus = content;               /* its keys, focusable or not */
    content->state |= MGF_S_FOCUS;
}

void mgf_popup_close(MgfWidget *popup)
{
    int level = popup && popup->win ? mgf_popup_level(popup->win) : -1;
    if (level < 0) return;
    while (npopups > level) {           /* the top one first */
        struct mgf_window *win = popups[--npopups];
        MgfWidget *owner = win->popup_owner;
        void (*closed)(MgfWidget *) = win->popup_closed;
        win->popup_owner = NULL;
        win->popup_closed = NULL;
        /* Within an event the widgets live on until it is over, and it may
           open a dialog and wait for it: the window goes at once. */
        if (mgf_busy) mgf_window_off(win);
        mgf_destroy(win->root);
        if (closed && owner) closed(owner);
    }
}

void mgf_popups_close_all(void)
{
    if (npopups) mgf_popup_close(popups[0]->root);
}

/* A widget is going: popups it opened (or that it is in) close without
   telling it. */
static void popups_forget(MgfWidget *w)
{
    for (int i = 0; i < npopups; i++) {
        struct mgf_window *p = popups[i];
        if ((p->popup_owner && is_within(p->popup_owner, w)) || p->root == w) {
            for (int k = i; k < npopups; k++) {
                popups[k]->popup_closed = NULL;
                popups[k]->popup_owner = NULL;
            }
            if (p->root == w) {         /* it is being destroyed already */
                for (int k = npopups - 1; k > i; k--) mgf_destroy(popups[k]->root);
                npopups = i;
            } else {
                mgf_popup_close(p->root);
            }
            return;
        }
    }
}

/* The display took the focus from the top popup: if it went to none of
   ours, the popups close (a click on the desktop, another program). */
static void popup_focus_check(void *data)
{
    (void)data;
    for (int i = 0; i < npopups; i++)
        if (popups[i]->focused) return;
    mgf_popups_close_all();
}

/* ---- Focus and the widgets the window points at ------------------------ */

static int is_within(const MgfWidget *w, const MgfWidget *ancestor)
{
    for (; w; w = w->parent)
        if (w == ancestor) return 1;
    return 0;
}

static void send(MgfWidget *w, int type)
{
    MgfEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = type;
    if (w->cls && w->cls->event) w->cls->event(w, &ev);
}

void mgf_set_focus(MgfWidget *w)
{
    struct mgf_window *win = w ? w->win : NULL;
    if (!win || win->focus == w) return;
    MgfWidget *old = win->focus;
    win->focus = w;
    if (old) {
        old->state &= ~MGF_S_FOCUS;
        mgf_update(old);
        send(old, MGF_EV_FOCUS_OUT);
        mgf_emit(old, MGF_FOCUS_OUT);
    }
    w->state |= MGF_S_FOCUS;
    mgf_update(w);
    send(w, MGF_EV_FOCUS_IN);
    mgf_emit(w, MGF_FOCUS_IN);
}

MgfWidget *mgf_focus(MgfWidget *window) { return window->win->focus; }

/* w is being hidden or destroyed: the window must not point into it. */
void mgf_window_forget(struct mgf_window *win, MgfWidget *w)
{
    int gone = (w->state & (MGF_S_DYING | MGF_S_DOOMED)) != 0;
    if (w->state & MGF_S_DYING) popups_forget(w);
    if (gone && win->menubar && is_within(win->menubar, w)) win->menubar = NULL;
    if (gone && win->default_button && is_within(win->default_button, w))
        win->default_button = NULL;
    if (gone && win->cancel_button && is_within(win->cancel_button, w))
        win->cancel_button = NULL;
    if (win->focus && is_within(win->focus, w)) {
        win->focus->state &= ~MGF_S_FOCUS;
        win->focus = NULL;
    }
    if (win->hover && is_within(win->hover, w)) {
        win->hover->state &= ~MGF_S_HOVER;
        win->hover = NULL;
    }
    if (win->capture && is_within(win->capture, w)) {
        win->capture->state &= ~MGF_S_PRESSED;
        win->capture = NULL;
    }
}

/* ---- Input ------------------------------------------------------------- */

/* Give ev (its x, y in w's coordinates) to w; if w does not use it and it
   may bubble, to w's parent, and so on up. A disabled widget (or one in a
   disabled parent) gets nothing, and passes nothing on. */
static int deliver(MgfWidget *w, MgfEvent *ev, int bubble)
{
    while (w) {
        if (!mgf_enabled(w)) return 0;
        if (w->cls && w->cls->event && w->cls->event(w, ev)) return 1;
        if (!bubble) return 0;
        ev->x += w->r.x;
        ev->y += w->r.y;
        w = w->parent;
    }
    return 0;
}

static void set_hover(struct mgf_window *win, MgfWidget *w)
{
    if (win->hover == w) return;
    MgfWidget *old = win->hover;
    win->hover = w;
    if (old) {
        old->state &= ~MGF_S_HOVER;
        mgf_update(old);
        send(old, MGF_EV_LEAVE);
    }
    if (w) {
        w->state |= MGF_S_HOVER;
        mgf_update(w);
        send(w, MGF_EV_ENTER);
    }
}

/* While a modal dialog runs, the other windows take no input (the
   dialog's popups do); a press brings the dialog forward. */
static int modal_blocks(struct mgf_window *win)
{
    struct mgf_window *m = mgf_modal_window();
    return m && win != m && !win->is_popup;
}

static void modal_forward(void)
{
    struct mgf_window *m = mgf_modal_window();
    if (m && !m->offscreen && m->open) gfx_request_focus(&m->gw);
}

/* No button is held on a widget any more. */
static void drop_capture(struct mgf_window *win)
{
    MgfWidget *w = win->capture;
    if (!w) return;
    win->capture = NULL;
    w->state &= ~MGF_S_PRESSED;
    mgf_update(w);
}

static void mouse(struct mgf_window *win, int kind, int x, int y, int buttons, int wheel)
{
    if (modal_blocks(win)) {
        if (kind == WIN_MOUSE_PRESS) modal_forward();
        /* The button whose press opened the dialog is let go now: without
           this the first click after the dialog would go to the old widget. */
        win->buttons = buttons;
        if (buttons == 0) drop_capture(win);
        return;
    }
    int lx = 0, ly = 0;
    MgfWidget *at = mgf_widget_at(win->root, x, y, &lx, &ly);
    int old = win->buttons;
    win->buttons = buttons;
    if (kind == WIN_MOUSE_PRESS && !(buttons & ~old)) {     /* a release never came */
        old = 0;
        drop_capture(win);
    }

    MgfEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.buttons = buttons;
    ev.mods = win->mods;

    /* A press in one of our other windows closes the popups, and goes no
       further; one in a popup closes those above it (a submenu). */
    if (kind == WIN_MOUSE_PRESS && npopups) {
        int level = mgf_popup_level(win);
        if (level < 0) {
            mgf_popups_close_all();
            win->swallow = 1;
            return;
        }
        if (level + 1 < npopups) mgf_popup_close(popups[level + 1]->root);
    }
    if (win->swallow) {
        if (buttons == 0) win->swallow = 0;
        if (kind == WIN_MOUSE_PRESS || kind == WIN_MOUSE_RELEASE) return;
    }
    if (kind == WIN_MOUSE_PRESS && at) {
        int down = buttons & ~old;
        ev.type = MGF_EV_PRESS;
        ev.button = (down & 1) ? 1 : (down & 2) ? 2 : (down & 4) ? 3 : 1;
        ev.x = lx; ev.y = ly;
        if ((at->flags & MGF_FOCUSABLE) && mgf_enabled(at))
            mgf_set_focus(at);
        if (!win->capture) {
            win->capture = at;
            at->state |= MGF_S_PRESSED;
            mgf_update(at);
        }
        deliver(at, &ev, 1);
        if (ev.button == 2 && !win->is_popup) mgf_context(at, x, y);
    } else if (kind == WIN_MOUSE_RELEASE) {
        MgfWidget *t = win->capture ? win->capture : at;
        int up = old & ~buttons;
        if (t) {
            MgfRect r = mgf_window_rect(t);
            ev.type = MGF_EV_RELEASE;
            ev.button = (up & 1) ? 1 : (up & 2) ? 2 : (up & 4) ? 3 : 1;
            ev.x = x - r.x; ev.y = y - r.y;
            deliver(t, &ev, 0);
        }
        if (buttons == 0) drop_capture(win);
    } else if (kind == WIN_MOUSE_WHEEL && at) {
        ev.type = MGF_EV_WHEEL;
        ev.wheel = wheel;
        ev.x = lx; ev.y = ly;
        deliver(at, &ev, 1);
    } else if (kind == WIN_MOUSE_MOVE) {
        MgfWidget *t = win->capture ? win->capture : at;
        if (t) {
            MgfRect r = mgf_window_rect(t);
            ev.type = MGF_EV_MOVE;
            ev.x = x - r.x; ev.y = y - r.y;
            deliver(t, &ev, 0);
        }
    }
    /* Over a widget, unless a button is held on another one. */
    set_hover(win, win->capture && win->capture != at ? NULL : at);
}

#define SC_ALT 0x38

static void key(struct mgf_window *win, int scancode, int extended, int pressed, int mods,
                const char *text)
{
    if (modal_blocks(win)) return;
    MgfEvent ev;
    memset(&ev, 0, sizeof ev);
    ev.type = MGF_EV_KEY;
    ev.scancode = scancode;
    ev.extended = extended;
    ev.pressed = pressed;
    ev.mods = mods;
    /* What is held, for mouse events (Shift-click, Ctrl-click). A
       modifier's own event may or may not count itself in mods yet. */
    {
        int bit = scancode == 0x2A || scancode == 0x36 ? MGF_MOD_SHIFT
                : scancode == 0x1D ? MGF_MOD_CTRL : scancode == SC_ALT ? MGF_MOD_ALT : 0;
        win->mods = bit ? (pressed ? mods | bit : mods & ~bit) : mods;
    }
    if (text) {
        strncpy(ev.text, text, sizeof ev.text - 1);
        ev.ch = mgf_first_char(ev.text);
    }
    /* Alt (the left one; the right one is AltGr on many layouts) shows the
       shortcut letters while it is held. */
    if (scancode == SC_ALT && !extended) {
        if (win->alt_held != pressed) {
            win->alt_held = pressed;
            mgf_window_damage(win, 0, 0, win->gw.width, win->gw.height);
        }
        return;
    }
    if (npopups && !win->is_popup) {    /* the top popup takes the keys */
        struct mgf_window *top = popups[npopups - 1];
        deliver(top->focus ? top->focus : top->root, &ev, 0);
        return;
    }
    /* Alt and a letter: a shortcut, before any widget sees the key. */
    if (pressed && (mods & MGF_MOD_ALT) && !(mods & MGF_MOD_CTRL) && ev.ch &&
        mgf_window_mnemonic(win, ev.ch))
        return;
    /* The Menu key or Shift+F10: a context menu, for the focused widget. */
    if (pressed && ((extended && scancode == 0x5D) ||
                    (!extended && scancode == 0x44 && (mods & MGF_MOD_SHIFT)))) {
        MgfWidget *t = win->focus ? win->focus : win->root;
        int cx, cy;
        if (!mgf_list_context_point(t, &cx, &cy)) {
            MgfRect r = mgf_window_rect(t);
            cx = r.x + r.w / 2;
            cy = r.y + r.h / 2;
        }
        mgf_context(t, cx, cy);
        return;
    }
    if (!deliver(win->focus ? win->focus : win->root, &ev, 1))
        mgf_window_key(win, &ev);
}

void mgf_feed_mouse(MgfWidget *window, int kind, int x, int y, int buttons, int wheel)
{
    mgf_busy++;
    mouse(window->win, kind, x, y, buttons, wheel);
    mgf_busy--;
    mgf_reap();
}

void mgf_feed_key(MgfWidget *window, int scancode, int extended, int pressed, int mods,
                  const char *text)
{
    mgf_busy++;
    key(window->win, scancode, extended, pressed, mods, text);
    mgf_busy--;
    mgf_reap();
}

/* What the display said about one of our windows. */
static void window_event(struct mgf_window *win, const struct gfx_event *ev)
{
    MgfWidget *root = win->root;
    /* While a modal dialog runs, the other windows take no input (its
       popups do); one clicked on its title bar or close box came to the
       front, and the dialog goes there again. */
    if ((ev->type == WIN_EVENT_CLOSE || (ev->type == WIN_EVENT_FOCUS && ev->focused)) &&
        modal_blocks(win))
        modal_forward();
    if (ev->type == WIN_EVENT_CLOSE && modal_blocks(win)) return;
    switch (ev->type) {
    case WIN_EVENT_FOCUS:
        win->focused = ev->focused;
        /* The keys held now are let go in another window: this one never hears
           of it (Ctrl+N opens a window; the next click here is no Ctrl-click). */
        win->mods = 0;
        if (win->alt_held) {
            win->alt_held = 0;
            mgf_window_damage(win, 0, 0, win->gw.width, win->gw.height);
        }
        if (npopups) {
            if (win->is_popup && !ev->focused) mgf_timer(60, 0, popup_focus_check, NULL);
            else if (!win->is_popup && ev->focused) mgf_popups_close_all();
        }
        break;
    case WIN_EVENT_MOUSE:
        mouse(win, ev->kind, ev->x, ev->y, ev->buttons, ev->wheel);
        break;
    case WIN_EVENT_KEY: {
        char text[5];
        if (gfx_key_utf8(&ev->key, text) == 0) text[0] = '\0';
        key(win, ev->key.scancode, ev->key.extended, ev->key.pressed, ev->key.modifiers, text);
        break;
    }
    case WIN_EVENT_CLOSE:
        if (!mgf_emit(root, MGF_CLOSE))
            mgf_close(root);
        break;
    case WIN_EVENT_RESIZE:
        /* gfx_handle_message already gave the window its new pixels. */
        mgf_set_geometry(root, 0, 0, win->gw.width, win->gw.height);
        mgf_window_damage(win, 0, 0, win->gw.width, win->gw.height);
        break;
    case WIN_EVENT_LOOK:
        ui_theme_use(&mgf_theme, ev->theme);
        for (struct mgf_window *w = mgf_windows; w; w = w->next_win)
            mgf_window_damage(w, 0, 0, w->gw.width, w->gw.height);
        break;
    }
}

/* ---- Timers ------------------------------------------------------------ */

struct mgf_timer {
    int id;
    uint64_t due;               /* ms, sys_clock's */
    int period;                 /* 0: once */
    MgfTimerFn fn;
    void *data;
};
static struct mgf_timer *timers;
static int ntimers, timers_cap, next_timer_id = 1;

static uint64_t now_ms(void) { return (uint64_t)sys_clock() / 1000000; }

int mgf_timer(int ms, int repeat, MgfTimerFn fn, void *data)
{
    if (ms < 0) ms = 0;
    if (ntimers == timers_cap) {
        int cap = timers_cap ? timers_cap * 2 : 8;
        struct mgf_timer *t = realloc(timers, cap * sizeof *t);
        if (!t) return 0;
        timers = t;
        timers_cap = cap;
    }
    struct mgf_timer *t = &timers[ntimers++];
    t->id = next_timer_id++;
    t->due = now_ms() + ms;
    t->period = repeat ? (ms > 0 ? ms : 1) : 0;
    t->fn = fn;
    t->data = data;
    return t->id;
}

void mgf_timer_stop(int id)
{
    for (int i = 0; i < ntimers; i++)
        if (timers[i].id == id) {
            timers[i] = timers[--ntimers];
            return;
        }
}

/* Milliseconds until the next timer is due (0: one is due now), or -1. */
static int64_t next_due(void)
{
    if (ntimers == 0) return -1;
    uint64_t now = now_ms(), first = timers[0].due;
    for (int i = 1; i < ntimers; i++)
        if (timers[i].due < first) first = timers[i].due;
    return first > now ? (int64_t)(first - now) : 0;
}

static void run_timers(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < ntimers; ) {
        struct mgf_timer t = timers[i];
        if (t.due > now) { i++; continue; }
        if (t.period) {
            timers[i].due = now + t.period;
            i++;
        } else {
            timers[i] = timers[--ntimers];      /* i now holds another: not i++ */
        }
        t.fn(t.data);                           /* it may add or stop timers */
    }
}

/* ---- The loop ---------------------------------------------------------- */

void mgf_quit(int code)
{
    quit_code = code;
    quitting = 1;
}

int mgf_process(int timeout_ms)
{
    mgf_reap();                     /* what a signal outside the loop destroyed */
    if (quitting || !mgf_windows) return 1;
    for (struct mgf_window *w = mgf_windows; w; w = w->next_win)
        mgf_repaint(w->root);

    int64_t wait = timeout_ms, due = next_due();
    if (due >= 0 && (wait < 0 || due < wait)) wait = due;

    struct rat_message msg;
    int64_t from = wait == 0 ? sys_receive_poll(&msg)
                 : wait < 0  ? sys_receive(&msg)
                 :             sys_receive_timeout(&msg, (uint64_t)wait);

    mgf_busy++;
    if (from >= 0) {
        for (struct mgf_window *w = mgf_windows; w; w = w->next_win) {
            if (!w->offscreen && !w->open) continue;
            struct gfx_event ev;
            int r = gfx_handle_message(&w->gw, from, &msg, &ev);
            if (r == GFX_MSG_OTHER_WINDOW) continue;
            if (r == GFX_MSG_EVENT && ev.type != GFX_EVENT_MESSAGE)
                window_event(w, &ev);
            break;      /* a message that is not the display's is dropped */
        }
    }
    run_timers();
    mgf_busy--;
    mgf_reap();
    return quitting || !mgf_windows;
}

int mgf_run(void)
{
    while (!mgf_process(-1))
        ;
    quitting = 0;
    return quit_code;
}
