/*
 * mgf_list.c - list boxes, list views and combo boxes.
 *
 * A list box is a list view without a header and with one column; one
 * class does both. Rows are kept here (text copied) or asked for
 * (virtual: a count and a function; only the rows in view are drawn, so
 * a million rows cost nothing until they are looked at).
 *
 * A combo box drops a list box down in a popup window (mgf_popup_open),
 * which takes the keys until it closes.
 */
#include <stdlib.h>
#include <string.h>
#include "mgf_internal.h"

#define SC_ESC    0x01
#define SC_SPACE  0x39
#define SC_ENTER  0x1C
#define SC_F4     0x3E
#define SC_HOME   0x47
#define SC_UP     0x48
#define SC_PGUP   0x49
#define SC_END    0x4F
#define SC_DOWN   0x50
#define SC_PGDN   0x51

#define MAX_COLS 16
#define CUR_MARK 0x2            /* row.flags: the current row, while sorting */

struct row {
    char *cells[MAX_COLS];      /* NULL: "" */
    const uint8_t *icon;
    int iw, ih;
    void *data;
    uint8_t sel, flags;
};

struct column {
    char *title;
    int width;                  /* -1: what is left */
};

struct list {
    int header;                 /* a list view */
    struct column cols[MAX_COLS];
    int ncols;
    struct row *rows;
    int nrows, cap;
    /* Virtual: the program's rows; selection kept in vsel. */
    MgfCellFn cell;
    void *cell_data;
    int vrows;
    uint8_t *vsel;
    MgfStrongFn strong;
    void *strong_data;
    MgfIconFn icon;
    void *icon_data;
    int current, anchor;
    int multi;
    struct mgf_sbar v, h;       /* rows; pixels across the columns */
    int sort_col, sort_desc;
    int popup;                  /* a combo's: hover follows, a release picks */
    int on_bar;                 /* the button went down on a scroll bar */
    uint64_t last_press;
    int last_row;
    int resizing;               /* 1 + the column whose edge is dragged */
    int resize_x0, resize_w0;
    char typed[32];             /* type-ahead */
    uint64_t typed_ms;
};

/* ---- Rows --------------------------------------------------------------- */

static int count(const struct list *l) { return l->cell ? l->vrows : l->nrows; }

static const char *cell_text(MgfWidget *w, struct list *l, int row, int col)
{
    const char *s = NULL;
    if (row < 0 || row >= count(l) || col < 0 || col >= MAX_COLS) return "";
    if (l->cell) s = l->cell(w, row, col, l->cell_data);
    else s = l->rows[row].cells[col];
    return s ? s : "";
}

static int is_sel(const struct list *l, int row)
{
    if (row < 0 || row >= count(l)) return 0;
    return l->cell ? (l->vsel && l->vsel[row]) : l->rows[row].sel;
}

/* Returns 1 if it changed. */
static int set_sel(struct list *l, int row, int on)
{
    if (row < 0 || row >= count(l)) return 0;
    uint8_t *p = l->cell ? (l->vsel ? &l->vsel[row] : NULL) : &l->rows[row].sel;
    if (!p || *p == (on != 0)) return 0;
    *p = on != 0;
    return 1;
}

static int clear_sel(struct list *l)
{
    int ch = 0;
    for (int i = 0; i < count(l); i++) ch |= set_sel(l, i, 0);
    return ch;
}

static void free_row(struct row *r)
{
    for (int c = 0; c < MAX_COLS; c++) free(r->cells[c]);
}

static char *dup(const char *s)
{
    if (!s || !*s) return NULL;
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* ---- Geometry ----------------------------------------------------------- */

static int border(void) { return mgf_theme.outlined ? mgf_theme.line : 1; }
static int row_height(void) { int h = mgf_text_height() + 4; return h < 18 ? 18 : h; }
static int header_height(const struct list *l) { return l->header ? mgf_text_height() + 8 : 0; }

/* The rows' area, inside the frame, the header and the scroll bars. */
static MgfRect body(const MgfWidget *w, const struct list *l)
{
    int b = border(), t = mgf_sbar_thickness();
    MgfRect r = { b, b + header_height(l), w->r.w - 2 * b, w->r.h - 2 * b - header_height(l) };
    if (mgf_sbar_needed(&l->v)) r.w -= t;
    if (mgf_sbar_needed(&l->h)) r.h -= t;
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}

static int visible_rows(const MgfWidget *w, const struct list *l)
{
    int n = body(w, l).h / row_height();
    return n > 0 ? n : 1;
}

/* A column's width as drawn (the -1 one takes what is left). */
static int col_width(const MgfWidget *w, const struct list *l, int c, int room)
{
    (void)w;
    if (!l->header) return room;
    if (l->cols[c].width >= 0) return l->cols[c].width;
    int used = 0;
    for (int i = 0; i < l->ncols; i++)
        if (i != c && l->cols[i].width >= 0) used += l->cols[i].width;
    int rest = room - used, least = 3 * mgf_text_height();
    return rest > least ? rest : least;
}

static int ncols(const struct list *l) { return l->header && l->ncols > 0 ? l->ncols : 1; }

static int total_width(const MgfWidget *w, const struct list *l, int room)
{
    int sum = 0;
    for (int c = 0; c < ncols(l); c++) sum += col_width(w, l, c, room);
    return sum;
}

/* Work out the scroll bars for the current size and rows. */
static void fit(MgfWidget *w, struct list *l)
{
    int b = border(), t = mgf_sbar_thickness();
    int W = w->r.w - 2 * b, H = w->r.h - 2 * b - header_height(l), rh = row_height();
    int need_v = count(l) * rh > H;
    int tw = total_width(w, l, W - (need_v ? t : 0));
    int need_h = l->header && tw > W - (need_v ? t : 0);
    if (need_h && !need_v) need_v = count(l) * rh > H - t;
    int bw = W - (need_v ? t : 0), bh = H - (need_h ? t : 0);
    int page = bh / rh > 0 ? bh / rh : 1;
    mgf_sbar_set(&l->v, need_v ? count(l) : 0, page);
    if (!need_v) l->v.pos = 0;
    mgf_sbar_set(&l->h, need_h ? total_width(w, l, bw) : 0, bw > 0 ? bw : 1);
    if (!need_h) l->h.pos = 0;
    l->v.x = b + bw; l->v.y = b + header_height(l); l->v.len = bh;
    l->h.x = b; l->h.y = b + header_height(l) + bh; l->h.len = bw;
}

static void show_row(MgfWidget *w, struct list *l, int row)
{
    fit(w, l);
    int vis = visible_rows(w, l);
    if (row < l->v.pos) mgf_sbar_scroll(&l->v, row);
    else if (row >= l->v.pos + vis) mgf_sbar_scroll(&l->v, row - vis + 1);
}

/* ---- Painting ----------------------------------------------------------- */

static void triangle(MgfPainter *p, int cx, int cy, int h, int up, uint32_t c)
{
    for (int i = 0; i < h; i++) {
        int half = up ? i : h - 1 - i;
        mgf_paint_fill(p, cx - half, cy - h / 2 + i, 2 * half + 1, 1, c);
    }
}

static void list_paint(MgfWidget *w, MgfPainter *p)
{
    struct list *l = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), b = border(), rh = row_height();
    int th = mgf_text_height();
    fit(w, l);
    MgfRect bd = body(w, l);
    uint32_t frame = mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule;
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.field);
    mgf_paint_frame(p, 0, 0, W, H, b, frame);

    /* The header. */
    if (l->header) {
        int hh = header_height(l), x = b - l->h.pos;
        MgfPainter hp = mgf_paint_sub(p, b, b, bd.w, hh);
        mgf_paint_fill(&hp, b, b, bd.w, hh, mgf_theme.strip);
        mgf_paint_fill(&hp, b, b + hh - 1, bd.w, 1, mgf_theme.rule);
        for (int c = 0; c < ncols(l); c++) {
            int cw = col_width(w, l, c, bd.w);
            MgfPainter cp = mgf_paint_sub(&hp, x, b, cw - 1, hh);
            const char *t = c < l->ncols && l->cols[c].title ? l->cols[c].title : "";
            mgf_paint_text(&cp, x + 5, b + (hh - th) / 2, t, mgf_theme.text);
            if (c == l->sort_col)
                triangle(&cp, x + cw - th / 2 - 4, b + hh / 2, th / 3 + 1, !l->sort_desc,
                         mgf_theme.dim);
            mgf_paint_fill(&hp, x + cw - 1, b + 3, 1, hh - 6, mgf_theme.rule);
            x += cw;
        }
    }

    /* The rows. */
    MgfPainter rp = mgf_paint_sub(p, bd.x, bd.y, bd.w, bd.h);
    int focused = mgf_focused(w) || l->popup;
    for (int i = l->v.pos, y = bd.y; i < count(l) && y < bd.y + bd.h; i++, y += rh) {
        int sel = is_sel(l, i);
        if (sel) mgf_paint_fill(&rp, bd.x, y, bd.w, rh, mgf_theme.sel);
        uint32_t ink = sel ? mgf_theme.onsel : mgf_theme.text;
        int x = bd.x - l->h.pos, strong = l->strong && l->strong(w, i, l->strong_data);
        for (int c = 0; c < ncols(l); c++) {
            int cw = col_width(w, l, c, bd.w), tx = x + 4;
            MgfPainter cp = mgf_paint_sub(&rp, x, y, cw - 2, rh);
            if (c == 0 && !l->cell && l->rows[i].icon) {
                const struct row *r = &l->rows[i];
                mgf_paint_rgba(&cp, tx, y + (rh - r->ih) / 2, r->iw, r->ih, r->icon, r->iw, r->ih);
                tx += r->iw + 4;
            }
            int iw = 0, ih = 0;
            const uint8_t *icon = c == 0 && l->icon ? l->icon(w, i, &iw, &ih, l->icon_data) : NULL;
            if (icon) {
                mgf_paint_rgba(&cp, tx, y + (rh - ih) / 2, iw, ih, icon, iw, ih);
                tx += iw + 4;
            }
            mgf_paint_text(&cp, tx, y + (rh - th) / 2, cell_text(w, l, i, c), ink);
            if (strong) mgf_paint_text(&cp, tx + 1, y + (rh - th) / 2, cell_text(w, l, i, c), ink);
            x += cw;
        }
        if (i == l->current && focused && mgf_enabled(w) && !l->popup)
            mgf_paint_frame(&rp, bd.x, y, bd.w, rh, 1, mgf_theme.caret);
    }

    int t = mgf_sbar_thickness();
    if (mgf_sbar_needed(&l->v)) mgf_sbar_paint(&l->v, p);
    if (mgf_sbar_needed(&l->h)) mgf_sbar_paint(&l->h, p);
    if (mgf_sbar_needed(&l->v) && mgf_sbar_needed(&l->h))
        mgf_paint_fill(p, l->v.x, l->h.y, t, t, mgf_theme.bg);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, W, H);
}

/* ---- Selecting ---------------------------------------------------------- */

/* Move the caret to row; how the selection follows: 0 the row alone,
   1 (Shift) the rows from the anchor, 2 (Ctrl) not at all, 3 (Ctrl
   click) the row toggled. */
static void go(MgfWidget *w, struct list *l, int row, int how)
{
    int n = count(l);
    if (n == 0) return;
    if (row < 0) row = 0;
    if (row >= n) row = n - 1;
    if (!l->multi) how = 0;
    int changed = row != l->current;
    switch (how) {
    case 0:
        changed |= clear_sel(l);
        changed |= set_sel(l, row, 1);
        l->anchor = row;
        break;
    case 1: {
        int a = l->anchor < 0 ? row : l->anchor;
        int lo = a < row ? a : row, hi = a < row ? row : a;
        for (int i = 0; i < n; i++) changed |= set_sel(l, i, i >= lo && i <= hi);
        break;
    }
    case 3:
        changed |= set_sel(l, row, !is_sel(l, row));
        l->anchor = row;
        break;
    }
    l->current = row;
    show_row(w, l, row);
    mgf_update(w);
    if (changed) mgf_emit(w, MGF_CHANGED);
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int starts_with(const char *s, const char *prefix)
{
    for (; *prefix; s++, prefix++)
        if (lower((unsigned char)*s) != lower((unsigned char)*prefix)) return 0;
    return 1;
}

/* A letter typed: the next row starting with what was typed lately. */
static int type_ahead(MgfWidget *w, struct list *l, const char *text)
{
    uint64_t now = mgf_now_ms();
    size_t n = strlen(l->typed);
    if (now - l->typed_ms > 1000) n = 0;
    l->typed_ms = now;
    size_t add = strlen(text);
    if (n + add >= sizeof l->typed) n = 0;
    memcpy(l->typed + n, text, add + 1);
    int rows = count(l), start = l->current < 0 ? 0 : l->current;
    /* A new search starts after the current row; a longer one at it. */
    if (n == 0) start++;
    for (int k = 0; k < rows; k++) {
        int i = (start + k) % rows;
        if (starts_with(cell_text(w, l, i, 0), l->typed)) {
            go(w, l, i, 0);
            return 1;
        }
    }
    return 1;
}

static int list_key(MgfWidget *w, struct list *l, const MgfEvent *ev)
{
    if (!ev->pressed) return 0;
    int how = (ev->mods & MGF_MOD_SHIFT) ? 1 : (ev->mods & MGF_MOD_CTRL) ? 2 : 0;
    int cur = l->current, vis = visible_rows(w, l);
    if (ev->extended) {
        switch (ev->scancode) {
        case SC_UP:   go(w, l, cur < 0 ? 0 : cur - 1, how); return 1;
        case SC_DOWN: go(w, l, cur + 1, how); return 1;
        case SC_PGUP: go(w, l, cur - (vis > 1 ? vis - 1 : 1), how); return 1;
        case SC_PGDN: go(w, l, cur + (vis > 1 ? vis - 1 : 1), how); return 1;
        case SC_HOME: go(w, l, 0, how); return 1;
        case SC_END:  go(w, l, count(l) - 1, how); return 1;
        }
    }
    if (ev->scancode == SC_ENTER) {
        if (l->current >= 0) mgf_emit(w, MGF_ACTIVATED);
        return l->popup ? 1 : 0;        /* and on to the default button, as in a line edit */
    }
    if (ev->scancode == SC_ESC && l->popup) {
        mgf_popup_close(w->win->root);
        return 1;
    }
    if (ev->scancode == SC_SPACE && (ev->mods & MGF_MOD_CTRL) && l->current >= 0) {
        go(w, l, l->current, 3);
        return 1;
    }
    if (ev->ch > 0x20 && !(ev->mods & (MGF_MOD_CTRL | MGF_MOD_ALT)))
        return type_ahead(w, l, ev->text);
    return 0;
}

/* The row at y in the widget (-1: none). */
static int row_at(const MgfWidget *w, const struct list *l, int y)
{
    MgfRect bd = body(w, l);
    if (y < bd.y || y >= bd.y + bd.h) return -1;
    int row = l->v.pos + (y - bd.y) / row_height();
    return row < count(l) ? row : -1;
}

/* The column whose right edge is at x in the header (-1: none). */
static int edge_at(const MgfWidget *w, const struct list *l, int x)
{
    MgfRect bd = body(w, l);
    int at = border() - l->h.pos;
    for (int c = 0; c < ncols(l); c++) {
        at += col_width(w, l, c, bd.w);
        if (x >= at - 4 && x <= at + 3) return c;
    }
    return -1;
}

static int column_at(const MgfWidget *w, const struct list *l, int x)
{
    MgfRect bd = body(w, l);
    int at = border() - l->h.pos;
    for (int c = 0; c < ncols(l); c++) {
        int cw = col_width(w, l, c, bd.w);
        if (x >= at && x < at + cw) return c;
        at += cw;
    }
    return -1;
}

static int list_event(MgfWidget *w, const MgfEvent *ev)
{
    struct list *l = w->priv;
    switch (ev->type) {
    case MGF_EV_KEY:
        return list_key(w, l, ev);
    case MGF_EV_PRESS: {
        if (ev->button == 2 && !l->popup) {         /* a context menu: its row first */
            fit(w, l);
            int row = row_at(w, l, ev->y);
            if (row >= 0 && !(l->multi && mgf_list_selected(w, row))) go(w, l, row, 0);
            return 0;
        }
        if (ev->button != 1) return 0;
        fit(w, l);
        if (mgf_sbar_needed(&l->v) && mgf_sbar_hit(&l->v, ev->x, ev->y)) {
            l->on_bar = 1;
            if (mgf_sbar_press(&l->v, ev->x, ev->y)) mgf_update(w);
            return 1;
        }
        if (mgf_sbar_needed(&l->h) && mgf_sbar_hit(&l->h, ev->x, ev->y)) {
            l->on_bar = 1;
            if (mgf_sbar_press(&l->h, ev->x, ev->y)) mgf_update(w);
            return 1;
        }
        if (l->header && ev->y < border() + header_height(l)) {
            int e = edge_at(w, l, ev->x);
            if (e >= 0) {
                MgfRect bd = body(w, l);
                l->resizing = 1 + e;
                l->resize_x0 = ev->x;
                l->resize_w0 = col_width(w, l, e, bd.w);
            } else {
                int c = column_at(w, l, ev->x);
                if (c >= 0) {
                    int desc = c == l->sort_col ? !l->sort_desc : 0;
                    mgf_list_sort(w, c, desc);
                    mgf_emit(w, MGF_SORTED);
                }
            }
            return 1;
        }
        int row = row_at(w, l, ev->y);
        if (row < 0) return 1;
        int how = (ev->mods & MGF_MOD_SHIFT) ? 1 : (ev->mods & MGF_MOD_CTRL) ? 3 : 0;
        int dbl = mgf_double_click(&l->last_press, &l->last_row, row);
        go(w, l, row, how);
        if (dbl && !l->popup) mgf_emit(w, MGF_ACTIVATED);
        return 1;
    }
    case MGF_EV_MOVE:
        if (l->resizing) {
            int c = l->resizing - 1, nw = l->resize_w0 + ev->x - l->resize_x0;
            int least = mgf_text_height();
            l->cols[c].width = nw < least ? least : nw;
            mgf_update(w);
            return 1;
        }
        if (mgf_sbar_move(&l->v, ev->x, ev->y) | mgf_sbar_move(&l->h, ev->x, ev->y)) {
            mgf_update(w);
            return 1;
        }
        if (l->popup && !l->on_bar) {
            int row = row_at(w, l, ev->y);
            if (row >= 0 && row != l->current) go(w, l, row, 0);
        }
        return 1;
    case MGF_EV_RELEASE: {
        int bar = l->on_bar || (mgf_sbar_needed(&l->v) && mgf_sbar_hit(&l->v, ev->x, ev->y));
        l->on_bar = 0;
        l->resizing = 0;
        mgf_sbar_release(&l->v);
        mgf_sbar_release(&l->h);
        if (l->popup && !bar && ev->x >= 0 && ev->y >= 0 && ev->x < w->r.w && row_at(w, l, ev->y) >= 0)
            mgf_emit(w, MGF_ACTIVATED);
        return 1;
    }
    case MGF_EV_WHEEL:
        fit(w, l);
        if (mgf_sbar_scroll(&l->v, l->v.pos + 3 * ev->wheel)) mgf_update(w);
        return 1;
    case MGF_EV_FOCUS_IN: case MGF_EV_FOCUS_OUT:
        mgf_update(w);
        return 1;
    }
    return 0;
}

/* ---- The class ---------------------------------------------------------- */

static void list_init(MgfWidget *w)
{
    struct list *l = w->priv;
    l->current = l->anchor = -1;
    l->sort_col = -1;
    l->last_row = -1;
    l->v.vertical = 1;
    w->flags |= MGF_FOCUSABLE;
}

static void list_destroy(MgfWidget *w)
{
    struct list *l = w->priv;
    for (int i = 0; i < l->nrows; i++) free_row(&l->rows[i]);
    free(l->rows);
    free(l->vsel);
    for (int c = 0; c < l->ncols; c++) free(l->cols[c].title);
}

static void list_hint(MgfWidget *w, int *width, int *height)
{
    struct list *l = w->priv;
    int th = mgf_text_height();
    *width = l->header ? total_width(w, l, 12 * th) + 2 * border() + mgf_sbar_thickness() : 12 * th;
    *height = 8 * row_height() + header_height(l) + 2 * border();
}

static const MgfClass list_class = { "list", sizeof(struct list), list_init, list_destroy,
                                     list_paint, list_event, list_hint, NULL, NULL };

static struct list *L(MgfWidget *w) { return w && w->cls == &list_class ? w->priv : NULL; }

int mgf_list_row_at(MgfWidget *w, int x, int y)
{
    struct list *l = L(w);
    if (!l) return -1;
    fit(w, l);
    MgfRect bd = body(w, l);
    if (x < bd.x || x >= bd.x + bd.w) return -1;
    return row_at(w, l, y);
}

int mgf_list_context_point(MgfWidget *w, int *x, int *y)
{
    if (!w || w->cls != &list_class) return 0;
    struct list *l = w->priv;
    fit(w, l);
    MgfRect r = mgf_window_rect(w), bd = body(w, l);
    int row = l->current >= 0 ? l->current - l->v.pos : 0;
    if (row < 0 || (row + 1) * row_height() > bd.h) row = 0;      /* scrolled away */
    *x = r.x + bd.x + 3 * row_height();
    *y = r.y + bd.y + row * row_height() + row_height() / 2;
    return 1;
}

MgfWidget *mgf_listbox(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &list_class) : NULL;
}

MgfWidget *mgf_listview(MgfWidget *parent)
{
    MgfWidget *w = mgf_listbox(parent);
    if (w) ((struct list *)w->priv)->header = 1;
    return w;
}

int mgf_list_add_column(MgfWidget *w, const char *title, int width)
{
    struct list *l = L(w);
    if (!l || l->ncols >= MAX_COLS) return -1;
    l->cols[l->ncols].title = dup(title);
    l->cols[l->ncols].width = width < 0 ? -1 : width;
    l->header = 1;
    mgf_update(w);
    return l->ncols++;
}

void mgf_list_set_multi(MgfWidget *w, int on)
{
    struct list *l = L(w);
    if (l) l->multi = on != 0;
}

int mgf_list_add(MgfWidget *w, const char *text)
{
    struct list *l = L(w);
    if (!l || l->cell) return -1;
    if (l->nrows == l->cap) {
        int cap = l->cap ? l->cap * 2 : 16;
        struct row *r = realloc(l->rows, (size_t)cap * sizeof *r);
        if (!r) return -1;
        l->rows = r;
        l->cap = cap;
    }
    struct row *r = &l->rows[l->nrows];
    memset(r, 0, sizeof *r);
    r->cells[0] = dup(text);
    mgf_update(w);
    return l->nrows++;
}

void mgf_list_set_cell(MgfWidget *w, int row, int col, const char *text)
{
    struct list *l = L(w);
    if (!l || l->cell || row < 0 || row >= l->nrows || col < 0 || col >= MAX_COLS) return;
    free(l->rows[row].cells[col]);
    l->rows[row].cells[col] = dup(text);
    mgf_update(w);
}

const char *mgf_list_cell(MgfWidget *w, int row, int col)
{
    struct list *l = L(w);
    return l ? cell_text(w, l, row, col) : "";
}

void mgf_list_set_icon(MgfWidget *w, int row, const uint8_t *rgba, int width, int height)
{
    struct list *l = L(w);
    if (!l || l->cell || row < 0 || row >= l->nrows) return;
    l->rows[row].icon = rgba;
    l->rows[row].iw = width;
    l->rows[row].ih = height;
    mgf_update(w);
}

void mgf_list_set_data(MgfWidget *w, int row, void *data)
{
    struct list *l = L(w);
    if (l && !l->cell && row >= 0 && row < l->nrows) l->rows[row].data = data;
}

void *mgf_list_data(MgfWidget *w, int row)
{
    struct list *l = L(w);
    return l && !l->cell && row >= 0 && row < l->nrows ? l->rows[row].data : NULL;
}

void mgf_list_remove(MgfWidget *w, int row)
{
    struct list *l = L(w);
    if (!l || l->cell || row < 0 || row >= l->nrows) return;
    int was_sel = l->rows[row].sel, was_cur = row == l->current;
    free_row(&l->rows[row]);
    memmove(&l->rows[row], &l->rows[row + 1], (size_t)(l->nrows - row - 1) * sizeof *l->rows);
    l->nrows--;
    if (l->current > row || (was_cur && l->current >= l->nrows)) l->current--;
    if (l->anchor > row) l->anchor--;
    if (l->anchor >= l->nrows) l->anchor = l->nrows - 1;
    mgf_update(w);
    if (was_sel || was_cur) mgf_emit(w, MGF_CHANGED);
}

void mgf_list_clear(MgfWidget *w)
{
    struct list *l = L(w);
    if (!l) return;
    int had = l->current >= 0;
    for (int i = 0; i < l->nrows; i++) free_row(&l->rows[i]);
    l->nrows = 0;
    l->current = l->anchor = -1;
    l->v.pos = l->h.pos = 0;
    mgf_update(w);
    if (had) mgf_emit(w, MGF_CHANGED);
}

int mgf_list_count(MgfWidget *w)
{
    struct list *l = L(w);
    return l ? count(l) : 0;
}

int mgf_list_current(MgfWidget *w)
{
    struct list *l = L(w);
    return l ? l->current : -1;
}

void mgf_list_set_current(MgfWidget *w, int row)
{
    struct list *l = L(w);
    if (!l) return;
    if (row < 0 || row >= count(l)) {
        int ch = clear_sel(l) || l->current != -1;
        l->current = l->anchor = -1;
        mgf_update(w);
        if (ch) mgf_emit(w, MGF_CHANGED);
        return;
    }
    int keep = l->multi;
    l->multi = 0;               /* the row alone */
    go(w, l, row, 0);
    l->multi = keep;
}

int mgf_list_selected(MgfWidget *w, int row)
{
    struct list *l = L(w);
    return l ? is_sel(l, row) : 0;
}

void mgf_list_select(MgfWidget *w, int row, int on)
{
    struct list *l = L(w);
    if (!l) return;
    if (on && !l->multi) clear_sel(l);
    if (set_sel(l, row, on) || on) {
        mgf_update(w);
        mgf_emit(w, MGF_CHANGED);
    }
}

/* ---- Sorting ------------------------------------------------------------ */

static int sort_col, sort_desc;

static int row_cmp(const struct row *a, const struct row *b)
{
    const char *x = a->cells[sort_col] ? a->cells[sort_col] : "";
    const char *y = b->cells[sort_col] ? b->cells[sort_col] : "";
    int c = mgf_compare_natural(x, y);
    return sort_desc ? -c : c;
}

/* A merge sort: rows that compare equal keep their order. */
static void merge_sort(struct row *r, struct row *tmp, int n)
{
    if (n < 2) return;
    int m = n / 2;
    merge_sort(r, tmp, m);
    merge_sort(r + m, tmp, n - m);
    int i = 0, j = m, k = 0;
    while (i < m && j < n) tmp[k++] = row_cmp(&r[j], &r[i]) < 0 ? r[j++] : r[i++];
    while (i < m) tmp[k++] = r[i++];
    while (j < n) tmp[k++] = r[j++];
    memcpy(r, tmp, (size_t)n * sizeof *r);
}

void mgf_list_sort(MgfWidget *w, int col, int descending)
{
    struct list *l = L(w);
    if (!l || col < 0 || col >= MAX_COLS) return;
    l->sort_col = col;
    l->sort_desc = descending != 0;
    if (!l->cell && l->nrows > 1) {
        struct row *tmp = malloc((size_t)l->nrows * sizeof *tmp);
        if (tmp) {
            if (l->current >= 0) l->rows[l->current].flags |= CUR_MARK;
            sort_col = col;
            sort_desc = l->sort_desc;
            merge_sort(l->rows, tmp, l->nrows);
            free(tmp);
            for (int i = 0; i < l->nrows; i++)
                if (l->rows[i].flags & CUR_MARK) {
                    l->rows[i].flags &= ~CUR_MARK;
                    l->current = l->anchor = i;
                }
            if (l->current >= 0) show_row(w, l, l->current);
        }
    }
    mgf_update(w);
}

int mgf_list_sort_column(MgfWidget *w, int *descending)
{
    struct list *l = L(w);
    if (descending) *descending = l ? l->sort_desc : 0;
    return l ? l->sort_col : -1;
}

void mgf_list_set_virtual(MgfWidget *w, int rows, MgfCellFn cell, void *data)
{
    struct list *l = L(w);
    if (!l) return;
    if (rows < 0) rows = 0;
    uint8_t *vs = cell ? calloc((size_t)rows + 1, 1) : NULL;
    for (int i = 0; i < l->nrows; i++) free_row(&l->rows[i]);
    l->nrows = 0;
    free(l->vsel);
    l->vsel = vs;
    l->cell = cell;
    l->cell_data = data;
    l->vrows = cell ? rows : 0;
    if (l->current >= count(l)) l->current = l->anchor = -1;
    mgf_update(w);
}

void mgf_list_set_strong(MgfWidget *w, MgfStrongFn strong, void *data)
{
    struct list *l = L(w);
    if (!l) return;
    l->strong = strong;
    l->strong_data = data;
    mgf_update(w);
}

void mgf_list_set_icons(MgfWidget *w, MgfIconFn icon, void *data)
{
    struct list *l = L(w);
    if (!l) return;
    l->icon = icon;
    l->icon_data = data;
    mgf_update(w);
}

/* ---- Combo box ---------------------------------------------------------- */

struct combo {
    char **items;
    int n, cap;
    int current;
    MgfWidget *popup;
};

static int combo_arrow(void) { return mgf_text_height() + 6; }

static void combo_paint(MgfWidget *w, MgfPainter *p)
{
    struct combo *c = w->priv;
    int W = mgf_paint_width(p), H = mgf_paint_height(p), b = border(), aw = combo_arrow();
    int th = mgf_text_height();
    uint32_t frame = mgf_theme.outlined ? mgf_theme.ink : mgf_theme.rule;
    mgf_paint_fill(p, 0, 0, W, H, mgf_theme.field);
    mgf_paint_fill(p, W - aw, 0, aw, H, mgf_theme.btn);
    mgf_paint_frame(p, 0, 0, W, H, b, frame);
    mgf_paint_fill(p, W - aw, 0, b, H, frame);
    triangle(p, W - aw / 2, H / 2, th / 3 + 1, c->popup != NULL, mgf_theme.btn_text);
    MgfPainter tp = mgf_paint_sub(p, 0, 0, W - aw, H);
    mgf_paint_text(&tp, 6, (H - th) / 2, mgf_text(w), mgf_theme.text);
    if (mgf_focused(w) && mgf_enabled(w))
        mgf_paint_frame(p, b + 2, b + 2, W - aw - 2 * b - 4, H - 2 * b - 4, 1, mgf_theme.caret);
    if (!mgf_enabled(w)) mgf_paint_fade(p, 0, 0, W, H);
}

static void combo_pick(MgfWidget *w, int index)
{
    struct combo *c = w->priv;
    if (index < -1 || index >= c->n || index == c->current) return;
    c->current = index;
    mgf_store_text(w, index >= 0 ? c->items[index] : "");
    mgf_update(w);
    mgf_emit(w, MGF_CHANGED);
}

static void combo_closed(MgfWidget *w)
{
    struct combo *c = w->priv;
    c->popup = NULL;
    mgf_update(w);
}

static void popup_activated(MgfWidget *list, void *data)
{
    MgfWidget *w = data;
    int index = mgf_list_current(list);
    mgf_popup_close(list->win->root);   /* destroys the list (after this event) */
    combo_pick(w, index);
}

static void combo_open(MgfWidget *w)
{
    struct combo *c = w->priv;
    if (c->popup || c->n == 0 || !w->win) return;
    /* Below the combo box on screen, or above it if it would not fit. */
    MgfRect r = mgf_window_rect(w);
    int ox, oy, sw, sh;
    mgf_screen_origin(w->win, &ox, &oy);
    mgf_screen_size(&sw, &sh);
    int shown = c->n < 10 ? c->n : 10;
    int h = shown * row_height() + 2 * border();
    int x = ox + r.x, y = oy + r.y + r.h;
    if (y + h > sh && oy + r.y - h >= 0) y = oy + r.y - h;
    if (x + r.w > sw) x = sw - r.w;
    if (x < 0) x = 0;
    MgfWidget *pop = mgf_popup_open(w, x, y, r.w, h, combo_closed);
    if (!pop) return;
    MgfWidget *list = mgf_listbox(pop);
    if (!list) { mgf_popup_close(pop); return; }
    struct list *l = list->priv;
    l->popup = 1;
    for (int i = 0; i < c->n; i++) mgf_list_add(list, c->items[i]);
    mgf_popup_set_content(pop, list);
    if (c->current >= 0) mgf_list_set_current(list, c->current);
    mgf_on(list, MGF_ACTIVATED, popup_activated, w);
    c->popup = list;
    mgf_update(w);
}

static int combo_event(MgfWidget *w, const MgfEvent *ev)
{
    struct combo *c = w->priv;
    switch (ev->type) {
    case MGF_EV_PRESS:
        if (ev->button == 1) combo_open(w);
        return 1;
    case MGF_EV_RELEASE:
        return 1;
    case MGF_EV_KEY:
        if (!ev->pressed) return 0;
        if ((ev->extended && ev->scancode == SC_DOWN && (ev->mods & MGF_MOD_ALT)) ||
            ev->scancode == SC_F4 || ev->scancode == SC_SPACE) {
            combo_open(w);
            return 1;
        }
        if (ev->extended && ev->scancode == SC_UP)   { combo_pick(w, c->current > 0 ? c->current - 1 : 0); return 1; }
        if (ev->extended && ev->scancode == SC_DOWN) { combo_pick(w, c->current + 1 < c->n ? c->current + 1 : c->n - 1); return 1; }
        if (ev->extended && ev->scancode == SC_HOME) { combo_pick(w, c->n ? 0 : -1); return 1; }
        if (ev->extended && ev->scancode == SC_END)  { combo_pick(w, c->n - 1); return 1; }
        return 0;
    case MGF_EV_WHEEL:
        if (c->n) {
            int i = c->current + ev->wheel;
            combo_pick(w, i < 0 ? 0 : i >= c->n ? c->n - 1 : i);
        }
        return 1;
    case MGF_EV_FOCUS_IN: case MGF_EV_FOCUS_OUT:
        mgf_update(w);
        return 1;
    }
    return 0;
}

static void combo_init(MgfWidget *w)
{
    ((struct combo *)w->priv)->current = -1;
    w->flags |= MGF_FOCUSABLE;
}

static void combo_destroy(MgfWidget *w)
{
    struct combo *c = w->priv;
    for (int i = 0; i < c->n; i++) free(c->items[i]);
    free(c->items);
}

static void combo_hint(MgfWidget *w, int *width, int *height)
{
    struct combo *c = w->priv;
    int widest = 6 * mgf_text_height();
    for (int i = 0; i < c->n; i++) {
        int tw = mgf_text_width(c->items[i]);
        if (tw > widest) widest = tw;
    }
    *width = widest + 12 + combo_arrow();
    *height = mgf_text_height() + 10;
}

static const MgfClass combo_class = { "combobox", sizeof(struct combo), combo_init, combo_destroy,
                                      combo_paint, combo_event, combo_hint, NULL, NULL };

static struct combo *C(MgfWidget *w) { return w && w->cls == &combo_class ? w->priv : NULL; }

MgfWidget *mgf_combobox(MgfWidget *parent)
{
    return parent ? mgf_widget_new(parent, &combo_class) : NULL;
}

int mgf_combo_add(MgfWidget *w, const char *text)
{
    struct combo *c = C(w);
    if (!c) return -1;
    if (c->n == c->cap) {
        int cap = c->cap ? c->cap * 2 : 8;
        char **it = realloc(c->items, (size_t)cap * sizeof *it);
        if (!it) return -1;
        c->items = it;
        c->cap = cap;
    }
    size_t n = strlen(text ? text : "") + 1;
    char *d = malloc(n);
    if (!d) return -1;
    memcpy(d, text ? text : "", n);
    c->items[c->n] = d;
    if (c->current < 0) {               /* the first item is chosen */
        c->current = c->n;
        mgf_store_text(w, d);
    }
    mgf_relayout(w);
    mgf_update(w);
    return c->n++;
}

void mgf_combo_clear(MgfWidget *w)
{
    struct combo *c = C(w);
    if (!c) return;
    if (c->popup) mgf_popup_close(c->popup->win->root);
    for (int i = 0; i < c->n; i++) free(c->items[i]);
    c->n = 0;
    int had = c->current >= 0;
    c->current = -1;
    mgf_store_text(w, "");
    mgf_update(w);
    if (had) mgf_emit(w, MGF_CHANGED);
}

int mgf_combo_count(MgfWidget *w) { struct combo *c = C(w); return c ? c->n : 0; }
int mgf_combo_current(MgfWidget *w) { struct combo *c = C(w); return c ? c->current : -1; }
int mgf_combo_is_open(MgfWidget *w) { struct combo *c = C(w); return c && c->popup; }

void mgf_combo_set_current(MgfWidget *w, int index)
{
    if (C(w)) combo_pick(w, index);
}
