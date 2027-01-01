/*
 * mgf_textedit.c - text of many lines: a buffer with a caret and a
 * selection (byte offsets, always at a character's start), the keys of a
 * plain editor, the mouse, the wheel and the clipboard. A long line
 * scrolls sideways with the caret, or goes on below
 * (mgf_textedit_set_wrap).
 *
 * Where the lines begin is found anew after each change; fine for dialogs,
 * notes and letters (a big document wants an editor of its own).
 */
#include <stdlib.h>
#include <string.h>
#include <libintl.h>
#include "mgf_internal.h"
#include "utf8.h"
#include "clip.h"

#define SC_BACKSPACE 0x0E
#define SC_TAB       0x0F
#define SC_ENTER     0x1C
#define SC_A         0x1E
#define SC_C         0x2E
#define SC_V         0x2F
#define SC_X         0x2D
#define SC_HOME      0x47
#define SC_UP        0x48
#define SC_PGUP      0x49
#define SC_LEFT      0x4B
#define SC_RIGHT     0x4D
#define SC_END       0x4F
#define SC_DOWN      0x50
#define SC_PGDN      0x51
#define SC_DELETE    0x53

#define PAD 5                   /* text from the box's edge */

struct textedit {
    char *buf;                  /* NUL-terminated */
    size_t len, cap;
    size_t cur, anchor;         /* the caret; the selection's other end */
    int top;                    /* the first line in view */
    int left;                   /* pixels scrolled sideways */
    int goal_x;                 /* Up/Down keep to this x (-1: the caret's) */
    int readonly;
    /* The lines, as shown. */
    int wrap, room;             /* room: the width they are wrapped to */
    int stale;                  /* they are to be found again */
    size_t *starts;
    int nlines, caplines;
    int font;                   /* what widths are of */
    uint8_t widths[128];        /* of the ASCII characters, + 1; 0: not known */
};

/* ---- The buffer -------------------------------------------------------- */

static int reserve(struct textedit *e, size_t need)
{
    if (need + 1 <= e->cap) return 1;
    size_t cap = e->cap ? e->cap : 256;
    while (cap < need + 1) cap *= 2;
    char *b = realloc(e->buf, cap);
    if (!b) return 0;
    e->buf = b;
    e->cap = cap;
    return 1;
}

static size_t sel_lo(const struct textedit *e) { return e->cur < e->anchor ? e->cur : e->anchor; }
static size_t sel_hi(const struct textedit *e) { return e->cur < e->anchor ? e->anchor : e->cur; }

static void remove_range(struct textedit *e, size_t a, size_t b)
{
    memmove(e->buf + a, e->buf + b, e->len - b + 1);
    e->len -= b - a;
    e->cur = e->anchor = a;
    e->stale = 1;
}

/* Put s (n bytes) in place of the selection. */
static void insert(struct textedit *e, const char *s, size_t n)
{
    if (sel_lo(e) != sel_hi(e)) remove_range(e, sel_lo(e), sel_hi(e));
    if (!reserve(e, e->len + n)) return;
    memmove(e->buf + e->cur + n, e->buf + e->cur, e->len - e->cur + 1);
    memcpy(e->buf + e->cur, s, n);
    e->len += n;
    e->cur = e->anchor = e->cur + n;
    e->stale = 1;
}

static void set_all(struct textedit *e, const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (!reserve(e, n)) return;
    memcpy(e->buf, s ? s : "", n);
    e->buf[n] = '\0';
    e->len = n;
    e->cur = e->anchor = 0;
    e->top = e->left = 0;
    e->goal_x = -1;
    e->stale = 1;
}

/* ---- Lines ------------------------------------------------------------- */

/* A character's width; the ASCII ones are measured once. */
static int char_width(struct textedit *e, size_t at, size_t next)
{
    char t[8];
    unsigned char c = (unsigned char)e->buf[at];
    if (c < 128 && e->widths[c]) return e->widths[c] - 1;
    size_t n = next - at < sizeof t ? next - at : sizeof t - 1;
    memcpy(t, e->buf + at, n);
    t[n] = '\0';
    int w = mgf_text_width(t);
    if (c < 128 && w < 255) e->widths[c] = (uint8_t)(w + 1);
    return w;
}

static void add_line(struct textedit *e, size_t at)
{
    if (e->nlines == e->caplines) {
        int cap = e->caplines ? e->caplines * 2 : 64;
        size_t *p = realloc(e->starts, (size_t)cap * sizeof *p);
        if (!p) return;                 /* the rest is one line */
        e->starts = p;
        e->caplines = cap;
    }
    e->starts[e->nlines++] = at;
}

/* Find where the lines begin, if the text changed since. Wrapped: a line
   too long goes on below after its last space (or anywhere, without one). */
static void find_lines(struct textedit *e)
{
    if (!e->stale) return;
    e->stale = 0;
    e->nlines = 0;
    add_line(e, 0);
    size_t space = 0;                   /* after the line's last space; 0: none */
    int x = 0, space_x = 0;
    for (size_t at = 0; at < e->len; ) {
        size_t next = utf8_next(e->buf, e->len, at);
        if (e->buf[at] == '\n') {
            add_line(e, next);
            x = 0;
            space = 0;
        } else if (e->wrap) {
            int w = char_width(e, at, next);
            if (e->buf[at] == ' ') {    /* (spaces hang over the edge) */
                x += w;
                space = next;
                space_x = x;
            } else {
                if (x + w > e->room && x > 0) {
                    add_line(e, space ? space : at);
                    x = space ? x - space_x : 0;
                    space = 0;
                }
                x += w;
            }
        }
        at = next;
    }
}

/* Before anything looks at lines: the width and font they are for. */
static void prepare(const MgfWidget *w, struct textedit *e)
{
    int room = w->r.w - 2 * PAD - 2, font = mgf_text_width("Mi") * 1000 + mgf_text_height();
    if (font != e->font) {
        memset(e->widths, 0, sizeof e->widths);
        e->font = font;
        e->stale = 1;
    }
    if (e->wrap && room != e->room) e->stale = 1;
    e->room = room;
}

static int line_count(struct textedit *e)
{
    find_lines(e);
    return e->nlines;
}

static size_t start_of_line(struct textedit *e, int line)
{
    find_lines(e);
    return line < e->nlines ? e->starts[line] : e->len;
}

static int line_of(struct textedit *e, size_t at)
{
    find_lines(e);
    int lo = 0, hi = e->nlines - 1;
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (e->starts[mid] <= at) lo = mid;
        else hi = mid - 1;
    }
    return lo;
}

/* Where a line's characters end: before its '\n'. *soft: it goes on in the
   next line, whose start this is. */
static size_t end_of_line(struct textedit *e, int line, int *soft)
{
    find_lines(e);
    *soft = 0;
    if (line + 1 >= e->nlines) return e->len;
    size_t next = e->starts[line + 1];
    if (e->buf[next - 1] == '\n') return next - 1;
    *soft = 1;
    return next;
}

/* The last place on a line the caret can be at. */
static size_t last_place(struct textedit *e, int line)
{
    int soft;
    size_t le = end_of_line(e, line, &soft);
    return soft ? utf8_prev(e->buf, le) : le;
}

static size_t line_start(struct textedit *e, size_t at) { return start_of_line(e, line_of(e, at)); }
static size_t line_end(struct textedit *e, size_t at) { return last_place(e, line_of(e, at)); }

/* A long line is measured and drawn in pieces: put the first one of
   buf[a..b) in t, cut where a character starts. Returns its bytes. */
#define PIECE 512

static size_t piece(const struct textedit *e, size_t a, size_t b, char t[PIECE])
{
    size_t n = b - a;
    if (n > PIECE - 1) {
        n = PIECE - 1;
        for (int k = 0; k < 3 && ((unsigned char)e->buf[a + n] & 0xC0) == 0x80; k++) n--;
    }
    memcpy(t, e->buf + a, n);
    t[n] = '\0';
    return n;
}

/* The width of buf[a..b), in the font. */
static int span_width(const struct textedit *e, size_t a, size_t b)
{
    char t[PIECE];
    int x = 0;
    while (a < b) {
        a += piece(e, a, b, t);
        x += mgf_text_width(t);
    }
    return x;
}

/* Draw buf[a..b) at x: the pieces that reach into 0..width. */
static void draw_span(const struct textedit *e, MgfPainter *p, size_t a, size_t b, int x, int y,
                      int width, uint32_t color)
{
    char t[PIECE];
    while (a < b && x < width) {
        a += piece(e, a, b, t);
        x += mgf_paint_text(p, x, y, t, color);
    }
}

/* The offset on the line [ls, le) nearest to x pixels from its start. */
static size_t offset_at_x(const struct textedit *e, size_t ls, size_t le, int x)
{
    size_t at = ls;
    int px = 0;
    while (at < le) {
        size_t next = utf8_next(e->buf, e->len, at);
        int w = span_width(e, at, next);
        if (x < px + w / 2) break;
        px += w;
        at = next;
    }
    return at;
}

static int line_height(void) { return mgf_text_height() + 2; }

static int visible_lines(const MgfWidget *w)
{
    int n = (w->r.h - 2 * PAD) / line_height();
    return n > 0 ? n : 1;
}

/* Scroll so the caret shows. */
static void show_caret(MgfWidget *w, struct textedit *e)
{
    int line = line_of(e, e->cur), vis = visible_lines(w);
    if (line < e->top) e->top = line;
    if (line >= e->top + vis) e->top = line - vis + 1;
    int x = span_width(e, line_start(e, e->cur), e->cur), room = w->r.w - 2 * PAD;
    if (x < e->left) e->left = x;
    if (x > e->left + room - 2) e->left = x - room + 2 + room / 4;
    if (e->left < 0 || e->wrap) e->left = 0;
}

/* ---- Painting ---------------------------------------------------------- */

static void text_paint(MgfWidget *w, MgfPainter *p)
{
    struct textedit *e = w->priv;
    int wd = mgf_paint_width(p), ht = mgf_paint_height(p), lh = line_height();
    struct gfx_window sw;
    int dx, dy;
    mgf_paint_fill(p, 0, 0, wd, ht, mgf_theme.bg);
    if (mgf_paint_gfx_begin(p, &sw, &dx, &dy)) {
        ui_field(&sw, &mgf_theme, dx, dy, wd, ht);
        mgf_paint_gfx_end(p);
    }
    prepare(w, e);
    MgfPainter in = mgf_paint_sub(p, PAD - 2, PAD - 2, wd - 2 * PAD + 4, ht - 2 * PAD + 4);
    size_t lo = sel_lo(e), hi = sel_hi(e);
    int focused = mgf_focused(w) && mgf_enabled(w), n_lines = line_count(e);
    if (e->top >= n_lines) e->top = n_lines - 1;
    for (int row = 0; e->top + row < n_lines && PAD + row * lh < ht - PAD; row++) {
        int soft;
        size_t ls = start_of_line(e, e->top + row), le = end_of_line(e, e->top + row, &soft);
        int y = PAD + row * lh, x0 = PAD - e->left;
        /* Before, inside and after the selection. */
        size_t a = lo > ls ? (lo < le ? lo : le) : ls;
        size_t b = hi > ls ? (hi < le ? hi : le) : ls;
        int xa = x0 + span_width(e, ls, a), xb = xa + span_width(e, a, b);
        int line_selected = hi > ls && lo <= le && hi != lo && !(soft && lo == le);
        if (line_selected) {
            int bw = xb - xa + (hi > le && le < e->len && !soft ? mgf_text_width(" ") : 0);  /* the line's end */
            mgf_paint_fill(&in, xa, y, bw, lh, mgf_theme.sel);
        }
        draw_span(e, &in, ls, a, x0, y, wd, mgf_theme.text);
        draw_span(e, &in, a, b, xa, y, wd, mgf_theme.onsel);
        draw_span(e, &in, b, le, xb, y, wd, mgf_theme.text);
        if (focused && e->cur >= ls && (soft ? e->cur < le : e->cur <= le)) {
            int cx = x0 + span_width(e, ls, e->cur);
            mgf_paint_fill(&in, cx, y, mgf_theme.outlined ? 2 : 1, lh, mgf_theme.caret);
        }
    }
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, wd, ht);
}

/* ---- Keys and mouse ---------------------------------------------------- */

static void changed(MgfWidget *w, struct textedit *e)
{
    e->goal_x = -1;
    show_caret(w, e);
    mgf_store_text(w, e->buf);
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

static void moved(MgfWidget *w, struct textedit *e, int shift, int keep_goal)
{
    if (!shift) e->anchor = e->cur;
    if (!keep_goal) e->goal_x = -1;
    show_caret(w, e);
    mgf_update(w);
}

/* Up or Down by n lines (negative: up), keeping to the goal x. */
static void vertical(struct textedit *e, int n)
{
    size_t ls = line_start(e, e->cur);
    if (e->goal_x < 0) e->goal_x = span_width(e, ls, e->cur);
    int line = line_of(e, e->cur) + n, last = line_count(e) - 1;
    if (line < 0) line = 0;
    if (line > last) line = last;
    size_t s = start_of_line(e, line);
    e->cur = offset_at_x(e, s, last_place(e, line), e->goal_x);
}

static int text_key(MgfWidget *w, struct textedit *e, const MgfEvent *ev)
{
    if (!ev->pressed) return 0;
    int shift = (ev->mods & MGF_MOD_SHIFT) != 0, ctrl = (ev->mods & MGF_MOD_CTRL) != 0;
    if (ev->extended) {
        switch (ev->scancode) {
        case SC_LEFT:
            if (!shift && sel_lo(e) != sel_hi(e)) e->cur = sel_lo(e);
            else if (e->cur > 0) e->cur = utf8_prev(e->buf, e->cur);
            moved(w, e, shift, 0); return 1;
        case SC_RIGHT:
            if (!shift && sel_lo(e) != sel_hi(e)) e->cur = sel_hi(e);
            else if (e->cur < e->len) e->cur = utf8_next(e->buf, e->len, e->cur);
            moved(w, e, shift, 0); return 1;
        case SC_UP:   vertical(e, -1); moved(w, e, shift, 1); return 1;
        case SC_DOWN: vertical(e, 1);  moved(w, e, shift, 1); return 1;
        case SC_PGUP: vertical(e, -visible_lines(w)); moved(w, e, shift, 1); return 1;
        case SC_PGDN: vertical(e, visible_lines(w));  moved(w, e, shift, 1); return 1;
        case SC_HOME: e->cur = ctrl ? 0 : line_start(e, e->cur); moved(w, e, shift, 0); return 1;
        case SC_END:  e->cur = ctrl ? e->len : line_end(e, e->cur); moved(w, e, shift, 0); return 1;
        case SC_DELETE:
            if (e->readonly) return 1;
            if (sel_lo(e) != sel_hi(e)) remove_range(e, sel_lo(e), sel_hi(e));
            else if (e->cur < e->len) remove_range(e, e->cur, utf8_next(e->buf, e->len, e->cur));
            else return 1;
            changed(w, e); return 1;
        case SC_ENTER: break;           /* the keypad's: as Enter */
        default: return 0;
        }
    }
    if (ctrl) {
        switch (ev->scancode) {
        case SC_A: e->anchor = 0; e->cur = e->len; moved(w, e, 1, 0); return 1;
        case SC_C: case SC_X:
            if (sel_lo(e) == sel_hi(e)) return 1;
            if (clip_set_text(e->buf + sel_lo(e), sel_hi(e) - sel_lo(e)) < 0) {
                gfx_notify(dgettext("formdlg", "Not copied"),
                           dgettext("formdlg", "The clipboard holds at most 4096 bytes of text."), NULL);
                return 1;               /* not copied: not cut either */
            }
            if (ev->scancode == SC_X && !e->readonly) {
                remove_range(e, sel_lo(e), sel_hi(e));
                changed(w, e);
            }
            return 1;
        case SC_V: {
            if (e->readonly) return 1;
            struct clip_data d;
            if (clip_open(&d, CLIP_KIND_TEXT) != CLIP_KIND_TEXT) return 1;
            insert(e, d.data, d.info.size);
            clip_close(&d);
            changed(w, e);
            return 1;
        }
        }
        return 0;
    }
    if (ev->scancode == SC_TAB) return 0;           /* the focus moves */
    if (e->readonly) return ev->scancode == SC_ENTER || ev->scancode == SC_BACKSPACE || ev->ch;
    if (ev->scancode == SC_ENTER) { insert(e, "\n", 1); changed(w, e); return 1; }
    if (ev->scancode == SC_BACKSPACE) {
        if (sel_lo(e) != sel_hi(e)) remove_range(e, sel_lo(e), sel_hi(e));
        else if (e->cur > 0) remove_range(e, utf8_prev(e->buf, e->cur), e->cur);
        else return 1;
        changed(w, e);
        return 1;
    }
    if (ev->ch >= 0x20 && ev->ch != 0x7F && ev->text[0]) {
        insert(e, ev->text, strlen(ev->text));
        changed(w, e);
        return 1;
    }
    return 0;
}

/* The offset at a point in the widget. */
static size_t offset_at(const MgfWidget *w, struct textedit *e, int x, int y)
{
    int line = e->top + (y - PAD) / line_height(), last = line_count(e) - 1;
    if (y < PAD) line = e->top - (y < 0 ? 1 : 0);
    if (line < 0) line = 0;
    if (line > last) line = last;
    size_t s = start_of_line(e, line);
    (void)w;
    return offset_at_x(e, s, last_place(e, line), x - PAD + e->left);
}

static int text_event(MgfWidget *w, const MgfEvent *ev)
{
    struct textedit *e = w->priv;
    prepare(w, e);
    switch (ev->type) {
    case MGF_EV_KEY:
        return text_key(w, e, ev);
    case MGF_EV_PRESS:
        if (ev->button != 1) return 1;
        e->cur = offset_at(w, e, ev->x, ev->y);
        moved(w, e, (ev->mods & MGF_MOD_SHIFT) != 0, 0);
        return 1;
    case MGF_EV_MOVE:
        if (ev->buttons & 1) {
            e->cur = offset_at(w, e, ev->x, ev->y);
            moved(w, e, 1, 0);
        }
        return 1;
    case MGF_EV_RELEASE:
        return 1;
    case MGF_EV_WHEEL: {
        int last = line_count(e) - visible_lines(w);
        e->top += ev->wheel * 3;
        if (e->top > last) e->top = last;
        if (e->top < 0) e->top = 0;
        mgf_update(w);
        return 1;
    }
    case MGF_EV_FOCUS_IN: case MGF_EV_FOCUS_OUT:
        mgf_update(w);
        return 1;
    }
    return 0;
}

/* ---- The class --------------------------------------------------------- */

static void text_init(MgfWidget *w)
{
    struct textedit *e = w->priv;
    set_all(e, "");
    w->flags |= MGF_FOCUSABLE;
}

static void text_destroy(MgfWidget *w)
{
    struct textedit *e = w->priv;
    free(e->buf);
    free(e->starts);
}

static void text_changed(MgfWidget *w)
{
    struct textedit *e = w->priv;
    set_all(e, mgf_text(w));
    mgf_update(w);
}

static void text_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 20 * mgf_text_height();
    *height = 6 * line_height() + 2 * PAD;
}

static const MgfClass textedit_class = { "textedit", sizeof(struct textedit), text_init,
                                         text_destroy, text_paint, text_event, text_hint, NULL,
                                         text_changed };

MgfWidget *mgf_textedit(MgfWidget *parent, const char *text)
{
    MgfWidget *w = parent ? mgf_widget_new(parent, &textedit_class) : NULL;
    if (w && text) mgf_set_text(w, text);
    return w;
}

void mgf_textedit_set_readonly(MgfWidget *w, int on)
{
    if (w->cls == &textedit_class) ((struct textedit *)w->priv)->readonly = on != 0;
}

void mgf_textedit_set_wrap(MgfWidget *w, int on)
{
    if (w->cls != &textedit_class) return;
    struct textedit *e = w->priv;
    e->wrap = on != 0;
    e->stale = 1;
    mgf_update(w);
}

void mgf_textedit_set_caret(MgfWidget *w, size_t at)
{
    if (w->cls != &textedit_class) return;
    struct textedit *e = w->priv;
    if (at > e->len) at = e->len;
    while (at > 0 && ((unsigned char)e->buf[at] & 0xC0) == 0x80) at--;
    prepare(w, e);
    e->cur = at;
    moved(w, e, 0, 0);
}
