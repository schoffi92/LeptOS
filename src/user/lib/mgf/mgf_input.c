/*
 * mgf_input.c - the input controls of one line or one number: line edit,
 * spin box, slider, progress bar (the many-line edit is mgf_textedit.c).
 *
 * The line edit and the spin box's text are a textfield (textfield.h), so
 * they edit like every other LeptOS field. textfield keeps positions in
 * the window it last drew into; MGF draws through a scratch buffer, so
 * after drawing they are moved back to the real window's coordinates.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"
#include "textfield.h"

#define SC_ENTER 0x1C
#define SC_UP    0x48
#define SC_DOWN  0x50
#define SC_LEFT  0x4B
#define SC_RIGHT 0x4D
#define SC_HOME  0x47
#define SC_END   0x4F
#define SC_PGUP  0x49
#define SC_PGDN  0x51

static int scale(void) { return mgf_font && mgf_font->mode == GFX_FONT_GRAY ? 1 : 2; }

/* An MGF key as libgfx's, for tf_key. */
static void to_input_key(const MgfEvent *ev, struct input_key *k)
{
    memset(k, 0, sizeof *k);
    k->scancode = (uint8_t)ev->scancode;
    k->pressed = (uint8_t)ev->pressed;
    k->extended = (uint8_t)ev->extended;
    k->modifiers = (uint8_t)ev->mods;
    k->ch = ev->ch;
    k->ascii = ev->ch < 0x80 ? (char)ev->ch : 0;
}

/* An MGF mouse event as libgfx's, in window coordinates, for tf_mouse. */
static void to_gfx_mouse(MgfWidget *w, const MgfEvent *ev, struct gfx_event *g)
{
    MgfRect r = mgf_window_rect(w);
    memset(g, 0, sizeof *g);
    g->type = WIN_EVENT_MOUSE;
    g->kind = ev->type == MGF_EV_PRESS ? WIN_MOUSE_PRESS
            : ev->type == MGF_EV_RELEASE ? WIN_MOUSE_RELEASE : WIN_MOUSE_MOVE;
    g->x = r.x + ev->x;
    g->y = r.y + ev->y;
    g->buttons = ev->buttons;
}

/* Draw a textfield in its box at (x, y, wd, ht) of the widget, and keep
   its positions in window coordinates. */
static void draw_field(MgfWidget *w, MgfPainter *p, struct textfield *tf, int x, int y,
                       int wd, int ht)
{
    struct gfx_window sw;
    int dx, dy;
    if (!mgf_paint_gfx_begin(p, &sw, &dx, &dy)) return;
    ui_textfield(&sw, &mgf_theme, tf, x + dx, y + dy, wd, ht, scale(),
                 mgf_focused(w) && mgf_enabled(w));
    mgf_paint_gfx_end(p);
    tf->x += p->clip.x;
    tf->y += p->clip.y;
    tf->win = p->gw;
}

static int field_height(void) { return mgf_text_height() + 10; }

/* ---- Line edit --------------------------------------------------------- */

struct lineedit {
    struct textfield tf;
    char fixed[1024];
    char *buf;                  /* fixed, or malloc'd (mgf_lineedit_set_room) */
    char *placeholder;          /* malloc'd, or NULL */
};

static void edit_changed(MgfWidget *w, struct lineedit *e)
{
    mgf_store_text(w, e->buf);
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

static void lineedit_init(MgfWidget *w)
{
    struct lineedit *e = w->priv;
    e->buf = e->fixed;
    tf_init(&e->tf, e->buf, sizeof e->fixed);
    w->flags |= MGF_FOCUSABLE;
}

static void lineedit_text_changed(MgfWidget *w)
{
    struct lineedit *e = w->priv;
    tf_set(&e->tf, mgf_text(w));
    mgf_store_text(w, e->buf);      /* as cut to fit */
}

static void lineedit_paint(MgfWidget *w, MgfPainter *p)
{
    struct lineedit *e = w->priv;
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p);
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    draw_field(w, p, &e->tf, 0, 0, wd, ht);
    if (e->placeholder && !e->buf[0] && !mgf_focused(w))
        mgf_paint_text(p, 6, (ht - mgf_text_height()) / 2, e->placeholder, mgf_theme.dim);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

static void lineedit_destroy(MgfWidget *w)
{
    struct lineedit *e = w->priv;
    free(e->placeholder);
    if (e->buf != e->fixed) free(e->buf);
}

static int lineedit_event(MgfWidget *w, const MgfEvent *ev)
{
    struct lineedit *e = w->priv;
    switch (ev->type) {
    case MGF_EV_KEY: {
        if (!ev->pressed) return 0;
        if (ev->scancode == SC_ENTER) {
            mgf_emit(w, MGF_ACTIVATED);
            return 0;                   /* and on to the default button */
        }
        struct input_key k;
        to_input_key(ev, &k);
        int r = tf_key(&e->tf, &k);
        if (r == TF_CHANGED) edit_changed(w, e);
        else if (r == TF_MOVED) mgf_update(w);
        return r != TF_IGNORED;
    }
    case MGF_EV_PRESS: case MGF_EV_MOVE: case MGF_EV_RELEASE: {
        struct gfx_event g;
        to_gfx_mouse(w, ev, &g);
        if (tf_mouse(&e->tf, &g) != TF_IGNORED) mgf_update(w);
        return 1;
    }
    case MGF_EV_FOCUS_IN: case MGF_EV_FOCUS_OUT:
        mgf_update(w);
        return 1;
    }
    return 0;
}

static void lineedit_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 12 * mgf_text_height();
    *height = field_height();
}

static const MgfClass lineedit_class = { "lineedit", sizeof(struct lineedit), lineedit_init,
                                         lineedit_destroy,
                                         lineedit_paint, lineedit_event, lineedit_hint, NULL,
                                         lineedit_text_changed };

MgfWidget *mgf_lineedit(MgfWidget *parent, const char *text)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &lineedit_class) : NULL;
    if (w && text) mgf_set_text(w, text);
    return w;
}

void mgf_lineedit_set_password(MgfWidget *w, int on)
{
    if (w->cls != &lineedit_class) return;
    ((struct lineedit *)w->priv)->tf.password = on != 0;
    mgf_update(w);
}

void mgf_lineedit_set_max(MgfWidget *w, int chars)
{
    if (w->cls != &lineedit_class) return;
    ((struct lineedit *)w->priv)->tf.maxchars = chars < 0 ? 0 : chars;
}

int mgf_lineedit_set_room(MgfWidget *w, int bytes)
{
    if (w->cls != &lineedit_class) return -1;
    struct lineedit *e = w->priv;
    if (bytes < (int)e->tf.cap) return 0;       /* (it only grows) */
    char *b = malloc((size_t)bytes + 1);
    if (!b) return -1;
    memcpy(b, e->buf, e->tf.len + 1);
    if (e->buf != e->fixed) free(e->buf);
    e->buf = e->tf.buf = b;
    e->tf.cap = (size_t)bytes + 1;
    return 0;
}

void mgf_lineedit_set_placeholder(MgfWidget *w, const char *text)
{
    if (w->cls != &lineedit_class) return;
    struct lineedit *e = w->priv;
    free(e->placeholder);
    e->placeholder = text && *text ? strdup(text) : NULL;
    mgf_update(w);
}

/* ---- Ranges: what spin boxes, sliders and progress bars share ---------- */

struct range { int min, max, value; };

static int clamp(const struct range *r, int v)
{
    return v < r->min ? r->min : v > r->max ? r->max : v;
}

/* ---- Spin box ---------------------------------------------------------- */

struct spin {
    struct range r;             /* first: mgf_value reads it */
    struct textfield tf;
    char buf[32];
};

static int arrows_width(void) { return mgf_text_height() + 4; }

static void spin_show(struct spin *s)
{
    char t[32];
    snprintf(t, sizeof t, "%d", s->r.value);
    tf_set(&s->tf, t);
}

static void spin_set(MgfWidget *w, int v)
{
    struct spin *s = w->priv;
    v = clamp(&s->r, v);
    spin_show(s);
    if (v == s->r.value) return;
    s->r.value = v;
    spin_show(s);
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

/* Take what was typed: a number sets the value, anything else is put back. */
static void spin_commit(MgfWidget *w)
{
    struct spin *s = w->priv;
    char *end;
    long v = strtol(s->buf, &end, 10);
    if (end != s->buf && *end == '\0') spin_set(w, (int)v);
    else spin_show(s);
    mgf_update(w);
}

static void spin_init(MgfWidget *w)
{
    struct spin *s = w->priv;
    tf_init(&s->tf, s->buf, sizeof s->buf);
    s->tf.maxchars = 11;
    w->flags |= MGF_FOCUSABLE;
}

/* A small triangle, pointing up or down, centred in a box. */
static void triangle(MgfPainter *p, int x, int y, int wd, int ht, int up, uint32_t c)
{
    int h = (wd < ht ? wd : ht) / 3;
    if (h < 2) h = 2;
    int cx = x + wd / 2, top = y + (ht - h) / 2;
    for (int i = 0; i < h; i++) {
        int half = up ? i : h - 1 - i;
        mgf_paint_fill(p, cx - half, top + i, 2 * half + 1, 1, c);
    }
}

static void spin_paint(MgfWidget *w, MgfPainter *p)
{
    struct spin *s = w->priv;
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p), aw = arrows_width();
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    draw_field(w, p, &s->tf, 0, 0, wd - aw, ht);
    int half = ht / 2;
    uint32_t ink = mgf_theme.btn_text;
    mgf_paint_fill(p, wd - aw, 0, aw, ht, mgf_theme.btn);
    mgf_paint_frame(p, wd - aw, 0, aw, half, 1, mgf_theme.rule);
    mgf_paint_frame(p, wd - aw, half, aw, ht - half, 1, mgf_theme.rule);
    triangle(p, wd - aw, 0, aw, half, 1, s->r.value < s->r.max ? ink : mgf_theme.dim);
    triangle(p, wd - aw, half, aw, ht - half, 0, s->r.value > s->r.min ? ink : mgf_theme.dim);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

static int spin_event(MgfWidget *w, const MgfEvent *ev)
{
    struct spin *s = w->priv;
    int step = (s->r.max - s->r.min) / 10 > 1 ? (s->r.max - s->r.min) / 10 : 1;
    switch (ev->type) {
    case MGF_EV_KEY: {
        if (!ev->pressed) return 0;
        if (ev->extended && ev->scancode == SC_UP)   { spin_set(w, s->r.value + 1); return 1; }
        if (ev->extended && ev->scancode == SC_DOWN) { spin_set(w, s->r.value - 1); return 1; }
        if (ev->extended && ev->scancode == SC_PGUP) { spin_set(w, s->r.value + step); return 1; }
        if (ev->extended && ev->scancode == SC_PGDN) { spin_set(w, s->r.value - step); return 1; }
        if (ev->scancode == SC_ENTER) { spin_commit(w); return 0; }
        /* Digits and a minus only. */
        if (ev->ch >= 0x20 && !(ev->mods & MGF_MOD_CTRL) &&
            !(ev->ch >= '0' && ev->ch <= '9') && ev->ch != '-') return 1;   /* refused */
        struct input_key k;
        to_input_key(ev, &k);
        int r = tf_key(&s->tf, &k);
        if (r != TF_IGNORED) mgf_update(w);
        return r != TF_IGNORED;
    }
    case MGF_EV_PRESS:
        if (ev->x >= w->r.w - arrows_width()) {
            spin_set(w, s->r.value + (ev->y < w->r.h / 2 ? 1 : -1));
            return 1;
        }
        /* in the text: */
        __attribute__((fallthrough));
    case MGF_EV_MOVE: case MGF_EV_RELEASE: {
        struct gfx_event g;
        to_gfx_mouse(w, ev, &g);
        if (tf_mouse(&s->tf, &g) != TF_IGNORED) mgf_update(w);
        return 1;
    }
    case MGF_EV_WHEEL:
        spin_set(w, s->r.value - ev->wheel);
        return 1;
    case MGF_EV_FOCUS_OUT:
        spin_commit(w);
        return 1;
    case MGF_EV_FOCUS_IN:
        mgf_update(w);
        return 1;
    }
    return 0;
}

static void spin_hint(MgfWidget *w, int *width, int *height)
{
    struct spin *s = w->priv;
    char a[16], b[16];
    snprintf(a, sizeof a, "%d", s->r.min);
    snprintf(b, sizeof b, "%d", s->r.max);
    int tw = mgf_text_width(a) > mgf_text_width(b) ? mgf_text_width(a) : mgf_text_width(b);
    *width = tw + 16 + arrows_width();
    if (*width < 4 * mgf_text_height()) *width = 4 * mgf_text_height();
    *height = field_height();
}

static const MgfClass spin_class = { "spinbox", sizeof(struct spin), spin_init, NULL, spin_paint,
                                     spin_event, spin_hint, NULL, NULL };

MgfWidget *mgf_spinbox(MgfWidget *parent, int min, int max, int value)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &spin_class) : NULL;
    if (!w) return NULL;
    struct spin *s = w->priv;
    s->r.min = min < max ? min : max;
    s->r.max = min < max ? max : min;
    s->r.value = clamp(&s->r, value);
    spin_show(s);
    return w;
}

/* ---- Slider ------------------------------------------------------------ */

struct slider {
    struct range r;             /* first: mgf_value reads it */
    int vertical;
    int grab;                   /* dragging: the thumb was taken this far from its centre */
    int colored;                /* the track's colour is `color`, not the theme's */
    uint32_t color;
};

static int thumb_len(void) { return mgf_text_height(); }

/* The thumb's centre along the track, for a value, and back. */
static int slider_pos(const MgfWidget *w, const struct slider *s, int v)
{
    int len = (s->vertical ? w->r.h : w->r.w) - thumb_len(), span = s->r.max - s->r.min;
    if (len < 0) len = 0;
    int at = span > 0 ? (int)((long long)(v - s->r.min) * len / span) : 0;
    return s->vertical ? (len - at) + thumb_len() / 2 : at + thumb_len() / 2;  /* vertical: up is more */
}

static int slider_value_at(const MgfWidget *w, const struct slider *s, int pos)
{
    int len = (s->vertical ? w->r.h : w->r.w) - thumb_len(), span = s->r.max - s->r.min;
    if (len <= 0) return s->r.min;
    int at = pos - thumb_len() / 2;
    if (s->vertical) at = len - at;
    if (at < 0) at = 0;
    if (at > len) at = len;
    return s->r.min + (int)(((long long)at * span + len / 2) / len);
}

static void slider_paint(MgfWidget *w, MgfPainter *p)
{
    struct slider *s = w->priv;
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p), tl = thumb_len();
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    int c = slider_pos(w, s, s->r.value), track = 4;
    uint32_t ink = mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule;
    if (s->vertical) {
        int x = (wd - track) / 2;
        mgf_paint_fill(p, x, tl / 2, track, ht - tl, mgf_theme.sb_track);
        mgf_paint_fill(p, x, c, track, ht - tl / 2 - c, s->colored ? s->color : mgf_theme.sel);
        mgf_paint_fill(p, 2, c - tl / 2, wd - 4, tl, mgf_theme.btn);
        mgf_paint_frame(p, 2, c - tl / 2, wd - 4, tl, 1, ink);
    } else {
        int y = (ht - track) / 2;
        mgf_paint_fill(p, tl / 2, y, wd - tl, track, mgf_theme.sb_track);
        mgf_paint_fill(p, tl / 2, y, c - tl / 2, track, s->colored ? s->color : mgf_theme.sel);
        mgf_paint_fill(p, c - tl / 2, 2, tl, ht - 4, mgf_theme.btn);
        mgf_paint_frame(p, c - tl / 2, 2, tl, ht - 4, 1, ink);
    }
    if (mgf_focused(w) && mgf_enabled(w)) mgf_paint_frame(p, 0, 0, wd, ht, 1, mgf_theme.caret);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

static int slider_event(MgfWidget *w, const MgfEvent *ev)
{
    struct slider *s = w->priv;
    int step = (s->r.max - s->r.min) / 10 > 1 ? (s->r.max - s->r.min) / 10 : 1;
    int along = s->vertical ? ev->y : ev->x;
    switch (ev->type) {
    case MGF_EV_KEY:
        if (!ev->pressed || !ev->extended) return 0;
        switch (ev->scancode) {
        case SC_LEFT: case SC_DOWN: mgf_set_value(w, s->r.value - 1); return 1;
        case SC_RIGHT: case SC_UP:  mgf_set_value(w, s->r.value + 1); return 1;
        case SC_PGUP: mgf_set_value(w, s->r.value + step); return 1;
        case SC_PGDN: mgf_set_value(w, s->r.value - step); return 1;
        case SC_HOME: mgf_set_value(w, s->r.min); return 1;
        case SC_END:  mgf_set_value(w, s->r.max); return 1;
        }
        return 0;
    case MGF_EV_PRESS: {
        if (ev->button != 1) return 1;
        int c = slider_pos(w, s, s->r.value);
        if (along >= c - thumb_len() / 2 && along < c + thumb_len() / 2) s->grab = along - c;
        else { s->grab = 0; mgf_set_value(w, slider_value_at(w, s, along)); }
        return 1;
    }
    case MGF_EV_MOVE:
        if (ev->buttons & 1) mgf_set_value(w, slider_value_at(w, s, along - s->grab));
        return 1;
    case MGF_EV_RELEASE:
        return 1;
    case MGF_EV_WHEEL:
        mgf_set_value(w, s->r.value - ev->wheel);
        return 1;
    case MGF_EV_FOCUS_IN: case MGF_EV_FOCUS_OUT:
        mgf_update(w);
        return 1;
    }
    return 0;
}

static void slider_hint(MgfWidget *w, int *width, int *height)
{
    struct slider *s = w->priv;
    int th = mgf_text_height();
    *width = s->vertical ? th + 8 : 10 * th;
    *height = s->vertical ? 10 * th : th + 8;
}

static void slider_init(MgfWidget *w) { w->flags |= MGF_FOCUSABLE; }

static const MgfClass slider_class = { "slider", sizeof(struct slider), slider_init, NULL,
                                       slider_paint, slider_event, slider_hint, NULL, NULL };

MgfWidget *mgf_slider(MgfWidget *parent, int min, int max, int value, int flags)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &slider_class) : NULL;
    if (!w) return NULL;
    struct slider *s = w->priv;
    s->r.min = min < max ? min : max;
    s->r.max = min < max ? max : min;
    s->r.value = clamp(&s->r, value);
    s->vertical = (flags & MGF_VERTICAL) != 0;
    return w;
}

void mgf_slider_set_color(MgfWidget *w, int rgb)
{
    if (w->cls != &slider_class) return;
    struct slider *s = w->priv;
    s->colored = rgb >= 0;
    s->color = (uint32_t)rgb & 0xFFFFFF;
    mgf_update(w);
}

/* ---- Progress bar ------------------------------------------------------ */

static void progress_paint(MgfWidget *w, MgfPainter *p)
{
    struct range *r = w->priv;
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p);
    int line = mgf_theme.outlined ? mgf_theme.line : 1;
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.field);
    int span = r->max - r->min, inner = wd - 2 * line;
    int fill = span > 0 ? (int)((long long)(r->value - r->min) * inner / span) : 0;
    mgf_paint_fill(p, line, line, fill, ht - 2 * line, mgf_theme.sel);
    mgf_paint_frame(p, 0, 0, wd, ht, line, mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule);
    char t[16];
    snprintf(t, sizeof t, "%d%%", span > 0 ? (int)((long long)(r->value - r->min) * 100 / span) : 0);
    int tw = mgf_text_width(t), tx = (wd - tw) / 2, ty = (ht - mgf_text_height()) / 2;
    /* The text in the bar's colours where the bar is under it. */
    MgfPainter done = mgf_paint_sub(p, 0, 0, line + fill, ht);
    MgfPainter rest = mgf_paint_sub(p, line + fill, 0, wd, ht);
    mgf_paint_text(&done, tx, ty, t, mgf_theme.onsel);
    mgf_paint_text(&rest, tx, ty, t, mgf_theme.text);
}

static void progress_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 10 * mgf_text_height();
    *height = mgf_text_height() + 8;
}

static const MgfClass progress_class = { "progress", sizeof(struct range), NULL, NULL,
                                         progress_paint, NULL, progress_hint, NULL, NULL };

MgfWidget *mgf_progress(MgfWidget *parent, int max)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &progress_class) : NULL;
    if (w) ((struct range *)w->priv)->max = max > 0 ? max : 1;
    return w;
}

/* ---- Values ------------------------------------------------------------ */

static struct range *range_of(const MgfWidget *w)
{
    if (w->cls == &spin_class || w->cls == &slider_class || w->cls == &progress_class)
        return w->priv;     /* each keeps its struct range first */
    return NULL;
}

int mgf_value(const MgfWidget *w)
{
    struct range *r = range_of(w);
    return r ? r->value : 0;
}

void mgf_set_value(MgfWidget *w, int value)
{
    if (w->cls == &spin_class) { spin_set(w, value); return; }
    struct range *r = range_of(w);
    if (!r) return;
    value = clamp(r, value);
    if (value == r->value) return;
    r->value = value;
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

void mgf_set_range(MgfWidget *w, int min, int max)
{
    struct range *r = range_of(w);
    if (!r) return;
    r->min = min < max ? min : max;
    r->max = min < max ? max : min;
    if (w->cls == &progress_class && r->max == r->min) r->max = r->min + 1;
    int v = clamp(r, r->value);
    if (v != r->value) mgf_set_value(w, v);
    else if (w->cls == &spin_class) spin_show(w->priv);
    mgf_update(w);
}
