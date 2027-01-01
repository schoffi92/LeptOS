/*
 * mgf_controls.c - the basic controls: label, button, check box, radio
 * button, group box, separator (the image is in mgf_image.c).
 *
 * Sizes come from the user's font (mgf_text_height), so a control grows
 * with a bigger font. A control that can be clicked takes the focus, and
 * acts on Space (a button also on Enter) while it has it.
 */
#include <string.h>
#include "mgf_internal.h"

#define SC_ENTER 0x1C
#define SC_SPACE 0x39

/* "&Save" -> "Save", "R&&D" -> "R&D". */
void mgf_strip_mnemonic(const char *s, char *out, size_t cap)
{
    size_t n = 0;
    if (cap == 0) return;
    for (; *s && n + 1 < cap; s++) {
        if (*s == '&') {
            if (s[1] == '&') s++;
            else continue;
        }
        out[n++] = *s;
    }
    out[n] = '\0';
}

static void plain_text(const MgfWidget *w, char *out, size_t cap)
{
    mgf_strip_mnemonic(mgf_text(w), out, cap);
}

/* Text with its shortcut letter underlined while Alt is held (the & marks
   taken out). Returns its width. */
int mgf_paint_label(MgfWidget *w, MgfPainter *p, int x, int y, const char *text, uint32_t color)
{
    char t[256];
    mgf_strip_mnemonic(text, t, sizeof t);
    int tw = mgf_paint_text(p, x, y, t, color);
    if (!w->win || !w->win->alt_held || !mgf_mnemonic(text)) return tw;
    /* Where the letter is: as many bytes into t as there are before the &,
       less the "&&" pairs that became one. */
    size_t at = 0;
    for (const char *s = text; *s; s++) {
        if (*s == '&') {
            if (s[1] == '&') { s++; at++; continue; }
            break;
        }
        at++;
    }
    if (at >= strlen(t)) return tw;         /* cut off before the letter */
    char before[256], letter[8];
    memcpy(before, t, at);
    before[at] = '\0';
    size_t n = 1;
    while (t[at + n] && ((unsigned char)t[at + n] & 0xC0) == 0x80 && n < sizeof letter - 1) n++;
    memcpy(letter, t + at, n);
    letter[n] = '\0';
    int lx = x + mgf_text_width(before), lw = mgf_text_width(letter);
    int th = mgf_text_height(), thick = th >= 24 ? 2 : 1;
    mgf_paint_fill(p, lx, y + th - thick, lw, thick, color);
    return tw;
}

/* A release with the left button inside the widget: a click. */
static int is_click(const MgfWidget *w, const MgfEvent *ev)
{
    return ev->type == MGF_EV_RELEASE && ev->button == 1 &&
           ev->x >= 0 && ev->y >= 0 && ev->x < w->r.w && ev->y < w->r.h;
}

static int is_key(const MgfEvent *ev, int scancode)
{
    return ev->type == MGF_EV_KEY && ev->pressed && !ev->extended && ev->scancode == scancode;
}

/* The focus mark: a thin frame just inside. */
static void focus_mark(MgfWidget *w, MgfPainter *p, int x, int y, int width, int height)
{
    if (mgf_focused(w) && mgf_enabled(w))
        mgf_paint_frame(p, x, y, width, height, 1, mgf_theme.caret);
}

/* ---- Label ------------------------------------------------------------- */

struct label { MgfWidget *buddy; int wrap; };

/* The bytes of the character at t: 1 to 4, also if t is no proper UTF-8. */
static int char_len(const char *t)
{
    int n = 1;
    while (n < 4 && (t[n] & 0xC0) == 0x80) n++;
    return n;
}

/* Wrapped: lines broken at spaces (or newlines) to fit the width; a word
   wider than the label is cut where it no longer fits. */
static void label_paint_wrapped(MgfWidget *w, MgfPainter *p, uint32_t color)
{
    int wd = mgf_paint_width(p) - 4, ht = mgf_paint_height(p), th = mgf_text_height();
    const char *t = mgf_text(w);
    char line[512];
    for (int y = 2; *t && y + th <= ht; y += th) {
        while (*t == ' ') t++;
        int n = 0, cut = 0;
        while (t[n] && t[n] != '\n' && n < (int)sizeof line - 1) {
            int k = n + char_len(t + n);        /* whole characters */
            if (k > (int)sizeof line - 1) break;
            memcpy(line, t, (size_t)k);
            line[k] = '\0';
            if (mgf_text_width(line) > wd) break;
            n = k;
            if (t[n] == ' ' || !t[n] || t[n] == '\n') cut = n;
        }
        if (t[n] && t[n] != '\n' && cut > 0) n = cut;       /* break at the last space */
        if (n == 0 && *t && *t != '\n') {                   /* not even one character fits */
            n = char_len(t);
        }
        memcpy(line, t, (size_t)n);
        line[n] = '\0';
        mgf_paint_text(p, 2, y, line, color);
        t += n;
        if (*t == '\n') t++;
    }
}

static void label_paint(MgfWidget *w, MgfPainter *p)
{
    struct label *l = w->priv;
    uint32_t color = mgf_enabled(w) ? mgf_theme.text : mgf_theme.dim;
    if (l->wrap) { label_paint_wrapped(w, p, color); return; }
    int y = (mgf_paint_height(p) - mgf_text_height()) / 2;
    mgf_paint_label(w, p, 2, y, mgf_text(w), color);
}

static void label_hint(MgfWidget *w, int *width, int *height)
{
    struct label *l = w->priv;
    char t[256];
    plain_text(w, t, sizeof t);
    *width = mgf_text_width(t) + 4;
    *height = mgf_text_height() + 4;
    if (l->wrap) {                      /* narrow; the layout widens it */
        int most = 16 * mgf_text_height();
        if (*width > most) *width = most;
        *height = l->wrap * mgf_text_height() + 4;
    }
}

static const MgfClass label_class = { "label", sizeof(struct label), NULL, NULL, label_paint, NULL,
                                      label_hint, NULL, NULL };

int mgf_is_label(const MgfWidget *w) { return w->cls == &label_class; }

void mgf_label_set_buddy(MgfWidget *label, MgfWidget *buddy)
{
    if (label->cls == &label_class) ((struct label *)label->priv)->buddy = buddy;
}

void mgf_label_set_wrap(MgfWidget *label, int lines)
{
    if (label->cls != &label_class) return;
    ((struct label *)label->priv)->wrap = lines < 0 ? 0 : lines;
    mgf_relayout(label);
    mgf_update(label);
}

MgfWidget *mgf_label(MgfWidget *parent, const char *text)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &label_class) : NULL;
    if (w) mgf_set_text(w, text);
    return w;
}

/* ---- Button ------------------------------------------------------------ */

struct button { int is_default; };

static void button_paint(MgfWidget *w, MgfPainter *p)
{
    struct button *b = w->priv;
    char t[256];
    plain_text(w, t, sizeof t);
    int flags = (b->is_default ? MGF_BUTTON_PRIMARY : 0) |
                (mgf_pressed(w) && mgf_hovered(w) ? MGF_BUTTON_PRESSED : 0) |
                (mgf_enabled(w) ? 0 : MGF_BUTTON_DISABLED);
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p);
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    mgf_paint_button(p, 0, 0, wd - 1, ht - 1, t, flags);    /* room to sink */
    if (w->win && w->win->alt_held && mgf_mnemonic(mgf_text(w))) {
        /* Underline the letter where ui_button wrote it: centred, upper
           case if the theme says, (height - 14) / 2 down. */
        char up[256], src[256];
        size_t n = strlen(mgf_text(w));
        if (n >= sizeof src) n = sizeof src - 1;
        memcpy(src, mgf_text(w), n);
        src[n] = '\0';
        if (mgf_theme.uppercase) ui_capitals(src);
        mgf_strip_mnemonic(src, up, sizeof up);
        int tw = mgf_text_width(up), sink = (flags & MGF_BUTTON_PRESSED) ? 1 : 0;
        MgfPainter under = mgf_paint_sub(p, 0, 0, wd, ht);
        uint32_t ink = b->is_default ? mgf_theme.primary_text : mgf_theme.btn_text;
        /* Paint the label again over itself, now with its underline. */
        mgf_paint_label(w, &under, (wd - 1 - tw) / 2 + sink, (ht - 1 - 14) / 2 + sink, src, ink);
    }
    focus_mark(w, p, 3, 3, wd - 7, ht - 7);
}

static int button_event(MgfWidget *w, const MgfEvent *ev)
{
    if (ev->type == MGF_EV_PRESS) return ev->button == 1;
    if (is_click(w, ev) || is_key(ev, SC_SPACE) || is_key(ev, SC_ENTER)) {
        mgf_emit(w, MGF_CLICKED);
        return 1;
    }
    return ev->type == MGF_EV_RELEASE;
}

static void button_hint(MgfWidget *w, int *width, int *height)
{
    char t[256];
    plain_text(w, t, sizeof t);
    /* Measured as ui_button writes it: capitals are wider. */
    if (mgf_theme.uppercase) ui_capitals(t);
    int th = mgf_text_height();
    *width = mgf_text_width(t) + 2 * th;
    if (*width < 5 * th) *width = 5 * th;
    *height = th + th / 2 + 6;
}

static void button_init(MgfWidget *w) { w->flags |= MGF_FOCUSABLE; }

static const MgfClass button_class = { "button", sizeof(struct button), button_init, NULL,
                                       button_paint, button_event, button_hint, NULL, NULL };

MgfWidget *mgf_button(MgfWidget *parent, const char *text)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &button_class) : NULL;
    if (w) mgf_set_text(w, text);
    return w;
}

void mgf_button_set_default(MgfWidget *button, int is_default)
{
    if (button->cls != &button_class) return;
    ((struct button *)button->priv)->is_default = is_default != 0;
    if (button->win) {
        if (is_default) button->win->default_button = button;
        else if (button->win->default_button == button) button->win->default_button = NULL;
    }
    mgf_update(button);
}

void mgf_button_set_cancel(MgfWidget *button, int is_cancel)
{
    if (button->cls != &button_class || !button->win) return;
    if (is_cancel) button->win->cancel_button = button;
    else if (button->win->cancel_button == button) button->win->cancel_button = NULL;
}

/* ---- Check box and radio button ---------------------------------------- */

struct check { int checked; int radio; };

static const MgfClass check_class;

/* Each row of a disc of diameter d: fill the pixels within its radius. */
static void paint_disc(MgfPainter *p, int x, int y, int d, uint32_t color)
{
    int r2 = d * d;                 /* in half pixels: (2dx)^2 + (2dy)^2 <= d^2 */
    for (int row = 0; row < d; row++) {
        int dy = 2 * row + 1 - d;
        int run = 0;
        while (run < d && (2 * run + 1 - d) * (2 * run + 1 - d) + dy * dy > r2) run++;
        if (run < d - run) mgf_paint_fill(p, x + run, y + row, d - 2 * run, 1, color);
    }
}

static void check_paint(MgfWidget *w, MgfPainter *p)
{
    struct check *c = w->priv;
    int th = mgf_text_height(), ht = mgf_paint_height(p);
    int box = th, by = (ht - box) / 2;
    int line = mgf_theme.outlined ? mgf_theme.line : 1;
    uint32_t ink = mgf_enabled(w) ? mgf_theme.text : mgf_theme.dim;
    mgf_paint_fill(p, 0, 0, mgf_paint_width(p), ht, mgf_theme.bg);
    if (c->radio) {
        paint_disc(p, 0, by, box, ink);
        paint_disc(p, line, by + line, box - 2 * line, mgf_theme.field);
        if (c->checked) paint_disc(p, box / 4, by + box / 4, box - 2 * (box / 4), mgf_theme.sel);
    } else {
        mgf_paint_fill(p, 0, by, box, box, mgf_theme.field);
        mgf_paint_frame(p, 0, by, box, box, line, ink);
        if (c->checked) {
            int in = line + 2;
            mgf_paint_fill(p, in, by + in, box - 2 * in, box - 2 * in, mgf_theme.sel);
        }
    }
    int tw = mgf_paint_label(w, p, box + 6, (ht - th) / 2, mgf_text(w), ink);
    focus_mark(w, p, box + 4, (ht - th) / 2 - 1, tw + 4, th + 2);
}

static void check_toggle(MgfWidget *w)
{
    struct check *c = w->priv;
    mgf_set_checked(w, c->radio ? 1 : !c->checked);
}

static int check_event(MgfWidget *w, const MgfEvent *ev)
{
    if (ev->type == MGF_EV_PRESS) return ev->button == 1;
    if (is_click(w, ev) || is_key(ev, SC_SPACE)) {
        check_toggle(w);
        return 1;
    }
    return ev->type == MGF_EV_RELEASE;
}

static void check_hint(MgfWidget *w, int *width, int *height)
{
    char t[256];
    plain_text(w, t, sizeof t);
    int th = mgf_text_height();
    *width = th + 6 + mgf_text_width(t) + 4;
    *height = th + 6;
}

static void check_init(MgfWidget *w) { w->flags |= MGF_FOCUSABLE; }

static const MgfClass check_class = { "checkbox", sizeof(struct check), check_init, NULL,
                                      check_paint, check_event, check_hint, NULL, NULL };

MgfWidget *mgf_checkbox(MgfWidget *parent, const char *text, int checked)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &check_class) : NULL;
    if (!w) return NULL;
    mgf_set_text(w, text);
    ((struct check *)w->priv)->checked = checked != 0;
    return w;
}

MgfWidget *mgf_radio(MgfWidget *parent, const char *text)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &check_class) : NULL;
    if (!w) return NULL;
    mgf_set_text(w, text);
    struct check *c = w->priv;
    c->radio = 1;
    /* The first radio button among its siblings starts on. */
    int first = 1;
    for (MgfWidget *s = parent->first; s; s = s->next)
        if (s != w && s->cls == &check_class && ((struct check *)s->priv)->radio) first = 0;
    c->checked = first;
    return w;
}

int mgf_checked(const MgfWidget *w)
{
    return w->cls == &check_class && ((struct check *)w->priv)->checked;
}

void mgf_set_checked(MgfWidget *w, int checked)
{
    if (w->cls != &check_class) return;
    struct check *c = w->priv;
    checked = checked != 0;
    if (c->radio && !checked) return;       /* a radio goes off when another comes on */
    if (c->checked == checked) return;
    c->checked = checked;
    mgf_update(w);
    if (c->radio && w->parent)
        for (MgfWidget *s = w->parent->first; s; s = s->next) {
            struct check *sc = s->priv;
            if (s != w && s->cls == &check_class && sc->radio && sc->checked) {
                sc->checked = 0;
                mgf_update(s);
                mgf_emit(s, MGF_CHANGED);
            }
        }
    mgf_emit(w, MGF_CHANGED);
}

/* ---- Group box --------------------------------------------------------- */

static int group_top(void) { return mgf_text_height() + 6; }

static void group_paint(MgfWidget *w, MgfPainter *p)
{
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p), th = mgf_text_height();
    int line = mgf_theme.outlined ? mgf_theme.line : 1;
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    mgf_paint_frame(p, 0, th / 2, wd, ht - th / 2, line, mgf_theme.outlined ? mgf_theme.ink
                                                                            : mgf_theme.rule);
    char t[256];
    plain_text(w, t, sizeof t);
    if (t[0]) {
        int tw = mgf_text_width(t);
        mgf_paint_fill(p, 6, 0, tw + 6, th, mgf_theme.bg);
        mgf_paint_label(w, p, 9, 0, mgf_text(w), mgf_enabled(w) ? mgf_theme.text : mgf_theme.dim);
    }
}

static void group_layout(MgfWidget *w)
{
    mgf_box_place(w, 1, 6, 8, group_top(), 8, 8);
}

static void group_hint(MgfWidget *w, int *width, int *height)
{
    char t[256];
    plain_text(w, t, sizeof t);
    mgf_box_hint(w, 1, 6, 8, group_top(), 8, 8, width, height);
    int tw = mgf_text_width(t) + 24;
    if (*width < tw) *width = tw;
}

static const MgfClass group_class = { "groupbox", 0, NULL, NULL, group_paint, NULL, group_hint,
                                      group_layout, NULL };

MgfWidget *mgf_groupbox(MgfWidget *parent, const char *title)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &group_class) : NULL;
    if (w) mgf_set_text(w, title);
    return w;
}

/* ---- Separator --------------------------------------------------------- */

static int sep_down(const MgfWidget *w)     /* a vertical line: in an hbox or a bar */
{
    return mgf_box_vertical(w->parent) == 0 || (w->parent && w->parent->dock != MGF_DOCK_NONE);
}

static void sep_paint(MgfWidget *w, MgfPainter *p)
{
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p);
    uint32_t c = mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule;
    int line = mgf_theme.outlined ? mgf_theme.line : 1;
    if (sep_down(w)) mgf_paint_fill(p, (wd - line) / 2, 0, line, ht, c);
    else             mgf_paint_fill(p, 0, (ht - line) / 2, wd, line, c);
}

static void sep_hint(MgfWidget *w, int *width, int *height)
{
    int thick = (mgf_theme.outlined ? mgf_theme.line : 1) + 6;
    *width = sep_down(w) ? thick : 0;
    *height = sep_down(w) ? 0 : thick;
}

static const MgfClass sep_class = { "separator", 0, NULL, NULL, sep_paint, NULL, sep_hint, NULL, NULL };

MgfWidget *mgf_separator(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &sep_class) : NULL;
}

/* ---- Shortcuts ---------------------------------------------------------- */

/* Whether w is still in the window's tree (a buddy may have been
   destroyed since it was set). */
static int in_tree(const MgfWidget *root, const MgfWidget *w)
{
    if (root == w) return 1;
    for (const MgfWidget *c = root->first; c; c = c->next)
        if (in_tree(c, w)) return 1;
    return 0;
}

/* Alt and w's letter: a button is clicked, a check box toggled, a radio
   button chosen; a label or group box sends the focus on, to its buddy or
   to the next widget that takes it. */
void mgf_mnemonic_activate(MgfWidget *w)
{
    if (!w->win) return;
    if (w->cls == &button_class) {
        mgf_set_focus(w);
        mgf_emit(w, MGF_CLICKED);
    } else if (w->cls == &check_class) {
        mgf_set_focus(w);
        check_toggle(w);
    } else if (w->flags & MGF_FOCUSABLE) {
        mgf_set_focus(w);
    } else {
        MgfWidget *to = NULL;
        if (w->cls == &label_class) {
            MgfWidget *b = ((struct label *)w->priv)->buddy;
            if (b && in_tree(w->win->root, b) && mgf_visible(b) && mgf_enabled(b)) to = b;
        }
        if (!to) to = mgf_focus_next(w->win->root, w, 0);
        if (to) mgf_set_focus(to);
    }
}
