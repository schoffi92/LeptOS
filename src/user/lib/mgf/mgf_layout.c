/*
 * mgf_layout.c - layouts: boxes, grids, forms, and the pass that lays a
 * window out before it is painted.
 *
 * Each layout asks its children for their preferred sizes (mgf_size_hint)
 * and splits its own size among them with mgf_distribute (mgf_dist.c):
 * a box along its direction, a grid once for its columns and once for its
 * rows. Laying out is lazy: anything that may change a size marks the
 * window (mgf_relayout), and mgf_repaint lays the whole tree out, parents
 * before children, before it paints.
 */
#include <string.h>
#include "mgf_internal.h"

#define MAX_CHILDREN 256        /* a box places this many, at most */

/* ---- The pass ---------------------------------------------------------- */

static int laying_out;          /* geometry set by the pass marks nothing */

void mgf_relayout(MgfWidget *w)
{
    if (w && w->win && !laying_out) w->win->need_layout = 1;
}

static void layout_tree(MgfWidget *w)
{
    if (!(w->state & MGF_S_VISIBLE)) return;
    if (w->cls && w->cls->layout) w->cls->layout(w);
    for (MgfWidget *c = w->first; c; c = c->next)
        layout_tree(c);
}

void mgf_layout_window(struct mgf_window *win)
{
    win->need_layout = 0;
    laying_out = 1;
    layout_tree(win->root);
    laying_out = 0;
}

void mgf_layout(MgfWidget *window)
{
    if (window && window->win) mgf_layout_window(window->win);
}

/* ---- Per-widget settings ----------------------------------------------- */

void mgf_size_hint(MgfWidget *w, int *width, int *height)
{
    int hw = w->r.w, hh = w->r.h;
    if (w->cls && w->cls->size_hint) w->cls->size_hint(w, &hw, &hh);
    if (w->hint_w >= 0) hw = w->hint_w;
    if (w->hint_h >= 0) hh = w->hint_h;
    if (width) *width = hw;
    if (height) *height = hh;
}

void mgf_set_size_hint(MgfWidget *w, int width, int height)
{
    w->hint_w = width;
    w->hint_h = height;
    mgf_relayout(w->parent ? w->parent : w);
}

void mgf_set_stretch(MgfWidget *w, int stretch)
{
    w->stretch = stretch < 0 ? 0 : stretch;
    mgf_relayout(w->parent ? w->parent : w);
}

void mgf_set_align(MgfWidget *w, int align)
{
    w->align = align;
    mgf_relayout(w->parent ? w->parent : w);
}

/* Where a child of preferred size `pref` goes in `avail` across, by its
   alignment: *pos from the start, *size. */
static void place_across(int align, int pref, int avail, int *pos, int *size)
{
    if (align == MGF_ALIGN_FILL || pref >= avail) {
        *pos = 0;
        *size = avail;
        return;
    }
    *size = pref;
    *pos = align == MGF_ALIGN_CENTER ? (avail - pref) / 2
         : align == MGF_ALIGN_END    ? avail - pref : 0;
}

/* ---- Boxes ------------------------------------------------------------- */

struct box { int vertical, spacing, margins; };

void mgf_box_hint(MgfWidget *w, int vertical, int spacing, int l, int t, int r, int b,
                  int *width, int *height)
{
    int along = 0, across = 0, n = 0;
    for (MgfWidget *c = w->first; c; c = c->next) {
        if (!(c->state & MGF_S_VISIBLE)) continue;
        int cw, ch;
        mgf_size_hint(c, &cw, &ch);
        along += vertical ? ch : cw;
        int a = vertical ? cw : ch;
        if (a > across) across = a;
        n++;
    }
    if (n > 1) along += spacing * (n - 1);
    *width  = (vertical ? across : along) + l + r;
    *height = (vertical ? along : across) + t + b;
}

void mgf_box_place(MgfWidget *w, int vertical, int spacing, int l, int t, int r, int b)
{
    MgfWidget *kids[MAX_CHILDREN];
    int pref[MAX_CHILDREN], stretch[MAX_CHILDREN], cross[MAX_CHILDREN];
    int pos[MAX_CHILDREN], size[MAX_CHILDREN];
    int n = 0;
    for (MgfWidget *c = w->first; c && n < MAX_CHILDREN; c = c->next) {
        if (!(c->state & MGF_S_VISIBLE)) continue;
        int cw, ch;
        mgf_size_hint(c, &cw, &ch);
        kids[n] = c;
        pref[n] = vertical ? ch : cw;
        cross[n] = vertical ? cw : ch;
        stretch[n] = c->stretch;
        n++;
    }
    if (n == 0) return;
    int along = (vertical ? w->r.h - t - b : w->r.w - l - r);
    int across = (vertical ? w->r.w - l - r : w->r.h - t - b);
    if (along < 0) along = 0;
    if (across < 0) across = 0;
    mgf_distribute(n, pref, stretch, spacing, along, pos, size);
    for (int i = 0; i < n; i++) {
        int ap, as;
        place_across(kids[i]->align, cross[i], across, &ap, &as);
        if (vertical) mgf_set_geometry(kids[i], l + ap, t + pos[i], as, size[i]);
        else          mgf_set_geometry(kids[i], l + pos[i], t + ap, size[i], as);
    }
}

static void box_layout(MgfWidget *w)
{
    struct box *b = w->priv;
    int m = b->margins;
    mgf_box_place(w, b->vertical, b->spacing, m, m, m, m);
}

static void box_size_hint(MgfWidget *w, int *width, int *height)
{
    struct box *b = w->priv;
    int m = b->margins;
    mgf_box_hint(w, b->vertical, b->spacing, m, m, m, m, width, height);
}

static const MgfClass box_class = { "box", sizeof(struct box), NULL, NULL, NULL, NULL,
                                    box_size_hint, box_layout, NULL };

/* Margins round a layout made in a window; none for one inside another. */
static int default_margins(MgfWidget *parent) { return parent->parent ? 0 : 8; }

static MgfWidget *box_new(MgfWidget *parent, int vertical)
{
    if (!parent) return NULL;
    MgfWidget *w = mgf_widget_new(parent, &box_class);
    if (!w) return NULL;
    struct box *b = w->priv;
    b->vertical = vertical;
    b->spacing = 6;
    b->margins = default_margins(parent);
    return w;
}

int mgf_box_vertical(const MgfWidget *w)
{
    if (!w || w->cls != &box_class) return -1;
    return ((const struct box *)w->priv)->vertical;
}

MgfWidget *mgf_vbox(MgfWidget *parent) { return box_new(parent, 1); }
MgfWidget *mgf_hbox(MgfWidget *parent) { return box_new(parent, 0); }

static void spacer_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = *height = 0;
}

static const MgfClass spacer_class = { "spacer", 0, NULL, NULL, NULL, NULL, spacer_hint, NULL, NULL };

MgfWidget *mgf_spacer(MgfWidget *box)
{
    MgfWidget *w = box ? mgf_widget_new(box, &spacer_class) : NULL;
    if (w) w->stretch = 1;
    return w;
}

/* ---- Grids and forms --------------------------------------------------- */

struct grid {
    int spacing, margins;
    int col_stretch[MGF_GRID_MAX], row_stretch[MGF_GRID_MAX];
    int form_rows;              /* a form: rows made so far */
};

static const MgfClass grid_class;

static struct grid *grid_of(MgfWidget *w)
{
    return w && w->cls == &grid_class ? w->priv : NULL;
}

/* The grid's columns' and rows' preferred sizes, from the children that
   span only one; then, where a child over several columns or rows needs more
   than they have together, the rest goes to its first stretching one (or its
   last).
   Returns the number of columns and rows. */
static void grid_measure(MgfWidget *w, int *ncols, int *nrows, int *colw, int *rowh)
{
    *ncols = *nrows = 0;
    memset(colw, 0, MGF_GRID_MAX * sizeof *colw);
    memset(rowh, 0, MGF_GRID_MAX * sizeof *rowh);
    for (MgfWidget *c = w->first; c; c = c->next) {
        if (!(c->state & MGF_S_VISIBLE)) continue;
        int ce = c->col + c->colspan, re = c->row + c->rowspan;
        if (ce > MGF_GRID_MAX || re > MGF_GRID_MAX) continue;
        if (ce > *ncols) *ncols = ce;
        if (re > *nrows) *nrows = re;
        int cw, ch;
        mgf_size_hint(c, &cw, &ch);
        if (c->colspan == 1 && cw > colw[c->col]) colw[c->col] = cw;
        if (c->rowspan == 1 && ch > rowh[c->row]) rowh[c->row] = ch;
    }
    struct grid *g = w->priv;
    for (MgfWidget *c = w->first; c; c = c->next) {
        int re = c->row + c->rowspan;
        if (!(c->state & MGF_S_VISIBLE) || c->rowspan < 2 || re > MGF_GRID_MAX) continue;
        int cw, ch, have = g->spacing * (c->rowspan - 1), into = re - 1;
        mgf_size_hint(c, &cw, &ch);
        for (int i = re - 1; i >= c->row; i--) {
            have += rowh[i];
            if (g->row_stretch[i] > 0) into = i;
        }
        if (ch > have) rowh[into] += ch - have;
    }
    for (MgfWidget *c = w->first; c; c = c->next) {
        int ce = c->col + c->colspan;
        if (!(c->state & MGF_S_VISIBLE) || c->colspan < 2 || ce > MGF_GRID_MAX) continue;
        int cw, ch, have = g->spacing * (c->colspan - 1), into = ce - 1;
        mgf_size_hint(c, &cw, &ch);
        for (int i = ce - 1; i >= c->col; i--) {
            have += colw[i];
            if (g->col_stretch[i] > 0) into = i;
        }
        if (cw > have) colw[into] += cw - have;
    }
}

static void grid_layout(MgfWidget *w)
{
    struct grid *g = w->priv;
    int ncols, nrows, colw[MGF_GRID_MAX], rowh[MGF_GRID_MAX];
    int cpos[MGF_GRID_MAX], csize[MGF_GRID_MAX], rpos[MGF_GRID_MAX], rsize[MGF_GRID_MAX];
    grid_measure(w, &ncols, &nrows, colw, rowh);
    if (ncols == 0 || nrows == 0) return;
    int m = g->margins;
    int aw = w->r.w - 2 * m, ah = w->r.h - 2 * m;
    mgf_distribute(ncols, colw, g->col_stretch, g->spacing, aw < 0 ? 0 : aw, cpos, csize);
    mgf_distribute(nrows, rowh, g->row_stretch, g->spacing, ah < 0 ? 0 : ah, rpos, rsize);
    for (MgfWidget *c = w->first; c; c = c->next) {
        if (!(c->state & MGF_S_VISIBLE)) continue;
        int ce = c->col + c->colspan - 1, re = c->row + c->rowspan - 1;
        if (ce >= MGF_GRID_MAX || re >= MGF_GRID_MAX) continue;
        int x = cpos[c->col], y = rpos[c->row];
        int cellw = cpos[ce] + csize[ce] - x, cellh = rpos[re] + rsize[re] - y;
        int cw, ch, ap, as;
        mgf_size_hint(c, &cw, &ch);
        place_across(c->align, cw, cellw, &ap, &as);
        mgf_set_geometry(c, m + x + ap, m + y, as, cellh);
    }
}

static void grid_size_hint(MgfWidget *w, int *width, int *height)
{
    struct grid *g = w->priv;
    int ncols, nrows, colw[MGF_GRID_MAX], rowh[MGF_GRID_MAX];
    grid_measure(w, &ncols, &nrows, colw, rowh);
    int tw = 0, th = 0;
    for (int i = 0; i < ncols; i++) tw += colw[i];
    for (int i = 0; i < nrows; i++) th += rowh[i];
    if (ncols > 1) tw += g->spacing * (ncols - 1);
    if (nrows > 1) th += g->spacing * (nrows - 1);
    *width = tw + 2 * g->margins;
    *height = th + 2 * g->margins;
}

static const MgfClass grid_class = { "grid", sizeof(struct grid), NULL, NULL, NULL, NULL,
                                     grid_size_hint, grid_layout, NULL };

MgfWidget *mgf_grid(MgfWidget *parent)
{
    if (!parent) return NULL;
    MgfWidget *w = mgf_widget_new(parent, &grid_class);
    if (!w) return NULL;
    struct grid *g = w->priv;
    g->spacing = 6;
    g->margins = default_margins(parent);
    return w;
}

void mgf_grid_cell(MgfWidget *child, int row, int col, int rowspan, int colspan)
{
    if (row < 0 || col < 0 || rowspan < 1 || colspan < 1) return;
    if (row > MGF_GRID_MAX) row = MGF_GRID_MAX;         /* outside: not placed */
    if (col > MGF_GRID_MAX) col = MGF_GRID_MAX;
    if (rowspan > MGF_GRID_MAX) rowspan = MGF_GRID_MAX;
    if (colspan > MGF_GRID_MAX) colspan = MGF_GRID_MAX;
    child->row = row;
    child->col = col;
    child->rowspan = rowspan;
    child->colspan = colspan;
    mgf_relayout(child->parent ? child->parent : child);
}

void mgf_grid_col_stretch(MgfWidget *grid, int col, int stretch)
{
    struct grid *g = grid_of(grid);
    if (!g || col < 0 || col >= MGF_GRID_MAX) return;
    g->col_stretch[col] = stretch < 0 ? 0 : stretch;
    mgf_relayout(grid);
}

void mgf_grid_row_stretch(MgfWidget *grid, int row, int stretch)
{
    struct grid *g = grid_of(grid);
    if (!g || row < 0 || row >= MGF_GRID_MAX) return;
    g->row_stretch[row] = stretch < 0 ? 0 : stretch;
    mgf_relayout(grid);
}

MgfWidget *mgf_form(MgfWidget *parent)
{
    MgfWidget *w = mgf_grid(parent);
    if (w) mgf_grid_col_stretch(w, 1, 1);
    return w;
}

MgfWidget *mgf_form_row(MgfWidget *form, const char *label, MgfWidget *field)
{
    struct grid *g = grid_of(form);
    if (!g || !field || field->parent != form || g->form_rows >= MGF_GRID_MAX) return NULL;
    MgfWidget *l = mgf_label(form, label);
    if (!l) return NULL;
    mgf_grid_cell(l, g->form_rows, 0, 1, 1);
    mgf_grid_cell(field, g->form_rows, 1, 1, 1);
    mgf_label_set_buddy(l, field);              /* its shortcut goes to the field */
    g->form_rows++;
    return l;
}

void mgf_set_spacing(MgfWidget *layout, int pixels)
{
    if (pixels < 0) pixels = 0;
    if (layout->cls == &box_class) ((struct box *)layout->priv)->spacing = pixels;
    else if (layout->cls == &grid_class) ((struct grid *)layout->priv)->spacing = pixels;
    mgf_relayout(layout);
}

void mgf_set_margins(MgfWidget *layout, int pixels)
{
    if (pixels < 0) pixels = 0;
    if (layout->cls == &box_class) ((struct box *)layout->priv)->margins = pixels;
    else if (layout->cls == &grid_class) ((struct grid *)layout->priv)->margins = pixels;
    mgf_relayout(layout);
}
