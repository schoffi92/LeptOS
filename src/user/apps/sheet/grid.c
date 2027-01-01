/*
 * grid.c - the cells on the screen.
 *
 * Only what is in sight is drawn. The cells are drawn once into `cells` and
 * kept there until something changes; what moves (the selection, the editor)
 * is drawn over a copy of them. Up to four panes: frozen rows and columns
 * stay, the rest starts at the view's top and left.
 */
#include <math.h>
#include <time.h>

#include "app.h"

#define SB     14                       /* the scroll bars */
#define BUTTON 15                       /* the filter's */

struct pane { int r0, c0, r1, c1; int x, y, w, h; };    /* its first and last cell, where it lies */

static struct view *views;
static int nviews;
static struct geom geo;
static unsigned long geo_serial;
static double geo_zoom;
static L2dSurface *cells, *out;         /* the cells; and with all that lies over them */
static struct { unsigned long serial; ShSheet *s; int top, left; double zoom; uint32_t bg; int chart; } drawn;

static struct { ShSheet *s; ShRange r; } copied;
static int copied_on;

enum { D_NONE, D_SELECT, D_ROWS, D_COLS, D_WIDTH, D_HEIGHT, D_FILL, D_MOVE, D_POINT, D_VBAR, D_HBAR, D_CHART, D_CHART_SIZE, D_EDIT };
static struct {
    int what, row, col, x, y, px, py;   /* where it began; where the pointer is */
    int edges;                          /* of a chart: 1 left, 2 right, 4 top, 8 bottom */
    double was;
    ShRange target;
    ShChart chart;
    int moved;
} drag;
static int chart_on = -1, tab_col = -1;
static int timer;

static double scale(void) { return zoom * 96 / 72; }

/* ---- What is selected ---------------------------------------------------------------- */

struct view *view_of(ShSheet *s)
{
    for (int i = 0; i < nviews; i++)
        if (views[i].sheet == s)
            return &views[i];
    struct view *v = realloc(views, (size_t)(nviews + 1) * sizeof *v);
    if (!v)
        abort();
    views = v;
    views[nviews] = (struct view){ .sheet = s };
    return &views[nviews++];
}
struct view *cur(void) { return view_of(sheet); }
void views_forget(void)
{
    nviews = 0;
    geom_free(&geo);
    memset(&geo, 0, sizeof geo);
    memset(&drawn, 0, sizeof drawn);
}

static ShRange grown(ShRange r)         /* until no merged cell is cut */
{
    ShRange m;
    for (int again = 1; again;) {
        again = 0;
        for (int i = 0; sh_merge_at(sheet, i, &m) == 0; i++)
            if (m.r0 <= r.r1 && m.r1 >= r.r0 && m.c0 <= r.c1 && m.c1 >= r.c0 && (m.r0 < r.r0 || m.r1 > r.r1 || m.c0 < r.c0 || m.c1 > r.c1)) {
                r = (ShRange){ imin(r.r0, m.r0), imin(r.c0, m.c0), imax(r.r1, m.r1), imax(r.c1, m.c1) };
                again = 1;
            }
    }
    return r;
}

ShRange selection(void)
{
    struct view *v = cur();
    return grown((ShRange){ imin(v->row1, v->row2), imin(v->col1, v->col2), imax(v->row1, v->row2), imax(v->col1, v->col2) });
}

ShRange selection_used(void)
{
    ShRange r = selection();
    int rows, cols;
    sh_used(sheet, &rows, &cols);
    if (r.r1 >= rows) r.r1 = imax(r.r0, rows - 1);
    if (r.c1 >= cols) r.c1 = imax(r.c0, cols - 1);
    return r;
}

void select_range(ShRange r, int show)
{
    struct view *v = cur();
    v->row = v->row1 = r.r0;
    v->col = v->col1 = r.c0;
    v->row2 = r.r1;
    v->col2 = r.c1;
    chart_on = -1;
    tab_col = -1;
    if (show)
        show_cell(r.r0, r.c0);
    state_changed();
    mgf_update(grid);
}

void go_to_cell(int row, int col, int extend)
{
    struct view *v = cur();
    ShRange m;
    row = imax(0, imin(row, SH_ROWS - 1));
    col = imax(0, imin(col, SH_COLS - 1));
    chart_on = -1;
    if (extend) {
        v->row1 = v->row;
        v->col1 = v->col;
        v->row2 = row;
        v->col2 = col;
    } else {
        if (sh_merged(sheet, row, col, &m)) {
            row = m.r0;
            col = m.c0;
        }
        v->row = v->row1 = v->row2 = row;
        v->col = v->col1 = v->col2 = col;
    }
    show_cell(row, col);
    state_changed();
    mgf_update(grid);
}

int  chart_selected(void) { return chart_on < sh_charts(sheet) ? chart_on : -1; }
void select_chart(int i) { chart_on = i; mgf_update(grid); }

void ants(const ShRange *r, ShSheet *s)
{
    copied_on = r != NULL;
    if (r) {
        copied.r = *r;
        copied.s = s;
    }
    mgf_update(grid);
}

/* ---- Where things are ---------------------------------------------------------------------- */

const struct geom *grid_geom(void)
{
    if (geo.sheet != sheet || geo_serial != sh_serial(book) || geo_zoom != zoom || !geo.row) {
        geom_make(&geo, sheet, scale(), 1);
        geo_serial = sh_serial(book);
        geo_zoom = zoom;
    }
    return &geo;
}

static double ui(void) { return mgf_text_height() * 0.72; }     /* the headers' letters */
static int head_h(void) { return mgf_text_height() + 5; }
static int head_w(void)
{
    char t[16];
    MgfRect g = mgf_geometry(grid);
    struct view *v = cur();
    int last = geom_row(grid_geom(), geom_y(&geo, v->top) + g.h) + 1;
    snprintf(t, sizeof t, "%d", imax(last, 999));
    memset(t, '0', strlen(t));
    return (int)text_width(ui_font(0), ui(), t) + 14;
}

struct lie { int hw, hh, w, h, fr, fc, fx, fy; };       /* the grid's layout now */
static struct lie lie_of(void)
{
    const struct geom *g = grid_geom();
    MgfRect r = mgf_geometry(grid);
    struct lie l = { .hw = head_w(), .hh = head_h(), .w = r.w - SB, .h = r.h - SB };
    struct view *v = cur();
    sh_frozen(sheet, &l.fr, &l.fc);
    l.fx = (int)geom_x(g, l.fc);
    l.fy = (int)geom_y(g, l.fr);
    /* Frozen parts bigger than the window would leave nothing to scroll. */
    if (l.fx > (l.w - l.hw) * 3 / 4) l.fx = l.fc = 0;
    if (l.fy > (l.h - l.hh) * 3 / 4) l.fy = l.fr = 0;
    if (v->top < l.fr) v->top = l.fr;
    if (v->left < l.fc) v->left = l.fc;
    return l;
}

static int panes(const struct lie *l, struct pane p[4])
{
    const struct geom *g = grid_geom();
    struct view *v = cur();
    int n = 0;
    for (int i = l->fr ? 0 : 1; i < 2; i++)
        for (int j = l->fc ? 0 : 1; j < 2; j++) {
            struct pane q = { i ? v->top : 0, j ? v->left : 0, l->fr - 1, l->fc - 1, l->hw + (j ? l->fx : 0), l->hh + (i ? l->fy : 0), l->fx, l->fy };
            if (j) q.w = l->w - q.x;
            if (i) q.h = l->h - q.y;
            if (q.w <= 0 || q.h <= 0)
                continue;
            if (i) q.r1 = geom_row(g, geom_y(g, q.r0) + q.h - 1);
            if (j) q.c1 = geom_col(g, geom_x(g, q.c0) + q.w - 1);
            p[n++] = q;
        }
    return n;
}

/* A range's box in a pane, not cut; 0: none of it is there. */
static int range_box(const struct pane *p, ShRange r, double b[4])
{
    const struct geom *g = grid_geom();
    if (r.r1 < p->r0 || r.r0 > p->r1 || r.c1 < p->c0 || r.c0 > p->c1)
        return 0;
    b[0] = p->x + geom_x(g, r.c0) - geom_x(g, p->c0);
    b[1] = p->y + geom_y(g, r.r0) - geom_y(g, p->r0);
    b[2] = p->x + geom_x(g, r.c1 + 1) - geom_x(g, p->c0);
    b[3] = p->y + geom_y(g, r.r1 + 1) - geom_y(g, p->r0);
    return 1;
}

int cell_rect(int row, int col, MgfRect *o)
{
    struct lie l = lie_of();
    struct pane p[4];
    ShRange r = { row, col, row, col };
    double b[4];
    sh_merged(sheet, row, col, &r);
    for (int i = panes(&l, p) - 1; i >= 0; i--)
        if (range_box(&p[i], r, b)) {
            *o = (MgfRect){ (int)b[0], (int)b[1], (int)(b[2] - b[0]), (int)(b[3] - b[1]) };
            return 1;
        }
    return 0;
}

static int col_at(const struct lie *l, int x)
{
    const struct geom *g = grid_geom();
    x = imax(0, x - l->hw);
    return geom_col(g, x < l->fx ? x : x - l->fx + geom_x(g, cur()->left));
}
static int row_at(const struct lie *l, int y)
{
    const struct geom *g = grid_geom();
    y = imax(0, y - l->hh);
    return geom_row(g, y < l->fy ? y : y - l->fy + geom_y(g, cur()->top));
}
/* Where a column begins (its end is the next one's start). */
static int col_x(const struct lie *l, int col)
{
    const struct geom *g = grid_geom();
    return l->hw + (int)(col < l->fc ? geom_x(g, col) : l->fx + geom_x(g, col) - geom_x(g, cur()->left));
}
static int row_y(const struct lie *l, int row)
{
    const struct geom *g = grid_geom();
    return l->hh + (int)(row < l->fr ? geom_y(g, row) : l->fy + geom_y(g, row) - geom_y(g, cur()->top));
}

void show_cell(int row, int col)
{
    const struct geom *g = grid_geom();
    struct lie l = lie_of();
    struct view *v = cur();
    int w = l.w - l.hw - l.fx, h = l.h - l.hh - l.fy;
    if (row >= l.fr) {
        if (row < v->top)
            v->top = row;
        else if (geom_y(g, row + 1) - geom_y(g, v->top) > h) {
            int top = geom_row(g, geom_y(g, row + 1) - h);
            if (geom_y(g, row + 1) - geom_y(g, top) > h) top++;
            v->top = imax(l.fr, imin(top, row));
        }
    }
    if (col >= l.fc) {
        if (col < v->left)
            v->left = col;
        else if (geom_x(g, col + 1) - geom_x(g, v->left) > w) {
            int left = geom_col(g, geom_x(g, col + 1) - w);
            if (geom_x(g, col + 1) - geom_x(g, left) > w) left++;
            v->left = imax(l.fc, imin(left, col));
        }
    }
    mgf_update(grid);
}

static void scroll(int rows, int cols)
{
    const struct geom *g = grid_geom();
    struct view *v = cur();
    struct lie l = lie_of();
    /* Hidden ones do not count. */
    for (int step = rows < 0 ? -1 : 1; rows; rows -= step) {
        int t = v->top + step;
        while (t > l.fr && t < SH_ROWS - 1 && geom_y(g, t + 1) == geom_y(g, t))
            t += step;
        if (t < l.fr || t > SH_ROWS - 2) break;
        v->top = t;
    }
    for (int step = cols < 0 ? -1 : 1; cols; cols -= step) {
        int t = v->left + step;
        while (t > l.fc && t < SH_COLS - 1 && geom_x(g, t + 1) == geom_x(g, t))
            t += step;
        if (t < l.fc || t > SH_COLS - 2) break;
        v->left = t;
    }
    mgf_update(grid);
}

/* A chart's box, unscrolled: from the sheet's corner. */
static void chart_box(const ShChart *c, double b[4])
{
    const struct geom *g = grid_geom();
    b[0] = geom_x(g, c->col) + floor(c->dx * scale());
    b[1] = geom_y(g, c->row) + floor(c->dy * scale());
    b[2] = b[0] + floor(c->width * scale());
    b[3] = b[1] + floor(c->height * scale());
}

/* ---- Drawing ----------------------------------------------------------------------------------- */

static uint32_t mixed(uint32_t a, uint32_t b, int part)         /* part of 255: b's */
{
    uint32_t o = 0xFF000000;
    for (int s = 0; s < 24; s += 8)
        o |= ((a >> s & 255) * (uint32_t)(255 - part) + (b >> s & 255) * (uint32_t)part) / 255 << s;
    return o;
}

static int resized(L2dSurface **s, int w, int h)
{
    if (*s && (*s)->width == w && (*s)->height == h)
        return 0;
    l2d_surface_free(*s);
    *s = l2d_surface_new(w, h);
    return 1;
}

static void draw_sheet(int W, int H, const struct lie *l, const struct pane *p, int n)
{
    const struct geom *g = grid_geom();
    struct view *v = cur();
    if (!resized(&cells, W, H) && drawn.serial == sh_serial(book) && drawn.s == sheet && drawn.top == v->top && drawn.left == v->left && drawn.zoom == zoom &&
        drawn.bg == mgf_color(MGF_COLOR_BG) && drawn.chart == (drag.what == D_CHART || drag.what == D_CHART_SIZE ? chart_on : -1))
        return;
    drawn.serial = sh_serial(book);
    drawn.s = sheet;
    drawn.top = v->top;
    drawn.left = v->left;
    drawn.zoom = zoom;
    drawn.bg = mgf_color(MGF_COLOR_BG);
    drawn.chart = drag.what == D_CHART || drag.what == D_CHART_SIZE ? chart_on : -1;
    L2dCanvas *c = cells ? l2d_canvas_new(cells) : NULL;
    if (!c)
        return;
    l2d_surface_fill(cells, 0xFFFFFFFF);
    ShChart ch;
    for (int i = 0; i < n; i++) {
        l2d_save(c);
        l2d_clip_rect(c, p[i].x, p[i].y, p[i].w, p[i].h);
        draw_cells(c, g, (ShRange){ p[i].r0, p[i].c0, p[i].r1, p[i].c1 }, p[i].x, p[i].y, sh_gridlines(sheet) ? DRAW_GRID : 0);
        if (l->fr && p[i].y == l->hh) l2d_fill_rect(c, p[i].x, l->hh + l->fy - 1, p[i].w, 1, 0xFF808080);
        if (l->fc && p[i].x == l->hw) l2d_fill_rect(c, l->hw + l->fx - 1, p[i].y, 1, p[i].h, 0xFF808080);
        for (int k = 0; sh_chart(sheet, k, &ch) == 0; k++) {
            double b[4], x = p[i].x - geom_x(g, p[i].c0), y = p[i].y - geom_y(g, p[i].r0);
            if (k == drawn.chart)
                continue;
            chart_box(&ch, b);
            if (b[0] + x < p[i].x + p[i].w && b[2] + x > p[i].x && b[1] + y < p[i].y + p[i].h && b[3] + y > p[i].y)
                draw_chart(c, sheet, &ch, b[0] + x, b[1] + y, scale());
        }
        l2d_restore(c);
    }
    l2d_canvas_free(c);
}

static void frame(L2dCanvas *c, const double b[4], double t, uint32_t argb)
{
    l2d_fill_rect(c, b[0] - t / 2, b[1] - t / 2, b[2] - b[0] + t, t, argb);
    l2d_fill_rect(c, b[0] - t / 2, b[3] - t / 2, b[2] - b[0] + t, t, argb);
    l2d_fill_rect(c, b[0] - t / 2, b[1] - t / 2, t, b[3] - b[1] + t, argb);
    l2d_fill_rect(c, b[2] - t / 2, b[1] - t / 2, t, b[3] - b[1] + t, argb);
}

/* Far out of sight, coordinates only make the drawing slow. */
static void tame(double b[4], const struct pane *p)
{
    if (b[0] < p->x - 9) b[0] = p->x - 9;
    if (b[1] < p->y - 9) b[1] = p->y - 9;
    if (b[2] > p->x + p->w + 9) b[2] = p->x + p->w + 9;
    if (b[3] > p->y + p->h + 9) b[3] = p->y + p->h + 9;
}

static void dashed(L2dCanvas *c, const double b[4], uint32_t argb)
{
    L2dPath *p = l2d_path_new();
    L2dPaint paint = l2d_color(argb);
    L2dStroke how = { .width = 2, .dash = { 5, 3 }, .ndash = 2 };
    if (!p)
        return;
    l2d_path_rect(p, b[0], b[1], b[2] - b[0] - 1, b[3] - b[1] - 1);
    l2d_stroke(c, p, &how, &paint);
    l2d_path_free(p);
}

static void handles(L2dCanvas *c, const double b[4], uint32_t argb)
{
    frame(c, b, 2, argb);
    for (int i = 0; i < 9; i++) {
        if (i == 4)
            continue;
        double x = i % 3 == 0 ? b[0] : i % 3 == 1 ? (b[0] + b[2]) / 2 : b[2], y = i / 3 == 0 ? b[1] : i / 3 == 1 ? (b[1] + b[3]) / 2 : b[3];
        l2d_fill_rect(c, x - 4, y - 4, 8, 8, argb);
        l2d_fill_rect(c, x - 3, y - 3, 6, 6, 0xFFFFFFFF);
    }
}

static void draw_headers(L2dCanvas *c, int W, int H, const struct lie *l, const struct pane *p, int n)
{
    const struct geom *g = grid_geom();
    ShRange s = selection();
    uint32_t bg = 0xFF000000 | mgf_color(MGF_COLOR_BG), ink = 0xFF000000 | mgf_color(MGF_COLOR_TEXT), sel = 0xFF000000 | mgf_color(MGF_COLOR_SEL);
    uint32_t rule = mixed(bg, ink, 60), lit = mixed(bg, sel, 90);
    L2dFont *f = ui_font(0);
    double size = ui();
    char t[24];
    l2d_fill_rect(c, 0, 0, W, l->hh, bg);
    l2d_fill_rect(c, 0, 0, l->hw, H, bg);
    for (int i = 0; i < n; i++) {
        l2d_save(c);
        l2d_clip_rect(c, p[i].x, 0, p[i].w, l->hh);
        for (int k = p[i].c0; k <= p[i].c1 && p[i].y == l->hh; k++) {
            double a = p[i].x + geom_x(g, k) - geom_x(g, p[i].c0), b = p[i].x + geom_x(g, k + 1) - geom_x(g, p[i].c0);
            if (b <= a)
                continue;
            if (k >= s.c0 && k <= s.c1)
                l2d_fill_rect(c, a, 0, b - a, l->hh, lit);
            l2d_fill_rect(c, b - 1, 0, 1, l->hh, rule);
            sh_cell_name(-1, k, 0, t);
            if (b - a > 8)
                draw_line(c, f, 0, size, (a + b) / 2, l->hh - 6, 0, t, ink);
        }
        l2d_restore(c);
        l2d_save(c);
        l2d_clip_rect(c, 0, p[i].y, l->hw, p[i].h);
        for (int k = p[i].r0; k <= p[i].r1 && p[i].x == l->hw; k++) {
            double a = p[i].y + geom_y(g, k) - geom_y(g, p[i].r0), b = p[i].y + geom_y(g, k + 1) - geom_y(g, p[i].r0);
            if (b <= a)
                continue;
            if (k >= s.r0 && k <= s.r1)
                l2d_fill_rect(c, 0, a, l->hw, b - a, lit);
            l2d_fill_rect(c, 0, b - 1, l->hw, 1, rule);
            snprintf(t, sizeof t, "%d", k + 1);
            if (b - a > size * 0.8)
                draw_line(c, f, 0, size, l->hw - 6, (a + b) / 2 + size * 0.36, 1, t, ink);
        }
        l2d_restore(c);
    }
    l2d_fill_rect(c, 0, l->hh - 1, W, 1, rule);
    l2d_fill_rect(c, l->hw - 1, 0, 1, H, rule);
}

/* A scroll bar's thumb: its start and length, for a track of `room`. */
static void thumb(int vertical, int room, int *at, int *len)
{
    const struct geom *g = grid_geom();
    struct lie l = lie_of();
    struct view *v = cur();
    int rows, cols;
    sh_used(sheet, &rows, &cols);
    double seen = vertical ? l.h - l.hh - l.fy : l.w - l.hw - l.fx, from = vertical ? geom_y(g, v->top) - l.fy : geom_x(g, v->left) - l.fx;
    double all = vertical ? geom_y(g, imin(rows + 20, SH_ROWS)) - l.fy : geom_x(g, imin(cols + 5, SH_COLS)) - l.fx;
    if (from + seen > all) all = from + seen;
    if (all < seen * 1.2) all = seen * 1.2;
    double n = room * seen / all;
    if (n < 24) n = 24;
    *len = (int)n;
    *at = (int)((room - n) * from / (all - seen > 1 ? all - seen : 1));
    if (*at > room - *len) *at = room - *len;
}

static void draw_bars(L2dCanvas *c, int W, int H)
{
    uint32_t bg = 0xFF000000 | mgf_color(MGF_COLOR_BG), ink = 0xFF000000 | mgf_color(MGF_COLOR_TEXT);
    int at, len;
    l2d_fill_rect(c, W - SB, 0, SB, H, mixed(bg, ink, 18));
    l2d_fill_rect(c, 0, H - SB, W, SB, mixed(bg, ink, 18));
    thumb(1, H - SB, &at, &len);
    l2d_fill_rect(c, W - SB + 3, at + 1, SB - 6, len - 2, mixed(bg, ink, drag.what == D_VBAR ? 160 : 100));
    thumb(0, W - SB, &at, &len);
    l2d_fill_rect(c, at + 1, H - SB + 3, len - 2, SB - 6, mixed(bg, ink, drag.what == D_HBAR ? 160 : 100));
}

/* The range the fill handle has been pulled over. */
static ShRange fill_target(ShRange s)
{
    ShRange t = s;
    struct lie l = lie_of();
    int r = row_at(&l, drag.py), c = col_at(&l, drag.px);
    int down = r > s.r1 ? r - s.r1 : r < s.r0 ? r - s.r0 : 0, right = c > s.c1 ? c - s.c1 : c < s.c0 ? c - s.c0 : 0;
    const struct geom *g = grid_geom();
    double dy = fabs(geom_y(g, r) - geom_y(g, down > 0 ? s.r1 : s.r0)), dx = fabs(geom_x(g, c) - geom_x(g, right > 0 ? s.c1 : s.c0));
    if (!down && !right)
        return s;
    if (down && (!right || dy >= dx)) {
        if (down > 0) t.r1 = r;
        else t.r0 = r;
    } else {
        if (right > 0) t.c1 = c;
        else t.c0 = c;
    }
    return t;
}

static void draw_over(L2dCanvas *c, const struct lie *l, const struct pane *p, int n)
{
    struct view *v = cur();
    ShRange s = selection(), one = { v->row, v->col, v->row, v->col }, r;
    uint32_t sel = mgf_color(MGF_COLOR_SEL), line = 0xFF000000 | sel, color;
    double b[4], in[4];
    int several, chart = chart_selected();
    (void)l;
    sh_merged(sheet, v->row, v->col, &one);
    several = memcmp(&one, &s, sizeof s) != 0;
    for (int i = 0; i < n; i++) {
        l2d_save(c);
        l2d_clip_rect(c, p[i].x, p[i].y, p[i].w, p[i].h);
        if (chart < 0 && range_box(&p[i], s, b)) {
            double whole[4] = { b[0], b[1], b[2], b[3] };
            tame(b, &p[i]);
            if (several) {
                L2dPath *q = l2d_path_new();
                L2dPaint wash = l2d_color(0x30000000 | sel);
                if (q) {
                    l2d_path_rect(q, b[0], b[1], b[2] - b[0], b[3] - b[1]);
                    if (range_box(&p[i], one, in))
                        l2d_path_rect(q, in[0], in[1], in[2] - in[0], in[3] - in[1]);
                    l2d_fill(c, q, L2D_EVENODD, &wash);
                    l2d_path_free(q);
                }
            }
            if (!(editing() && edit_sheet() == sheet && !several)) {
                b[0]--, b[1]--;
                frame(c, b, 2, line);
                l2d_fill_rect(c, whole[2] - 5, whole[3] - 5, 8, 8, 0xFFFFFFFF);
                l2d_fill_rect(c, whole[2] - 4, whole[3] - 4, 6, 6, line);
            }
        }
        if (copied_on && copied.s == sheet && range_box(&p[i], copied.r, b)) {
            tame(b, &p[i]);
            dashed(c, b, line);
        }
        if ((drag.what == D_FILL || drag.what == D_MOVE) && range_box(&p[i], drag.target, b)) {
            tame(b, &p[i]);
            dashed(c, b, 0xFF505050);
        }
        ShSheet *of;
        for (int k = 0; editing() && edit_ref(k, &of, &r, &color) == 0; k++)
            if (of == sheet && range_box(&p[i], r, b)) {
                tame(b, &p[i]);
                L2dPath *q = l2d_path_new();
                L2dPaint wash = l2d_color((color & 0xFFFFFF) | 0x20000000);
                if (q) {
                    l2d_path_rect(q, b[0], b[1], b[2] - b[0], b[3] - b[1]);
                    l2d_fill(c, q, L2D_NONZERO, &wash);
                    l2d_path_free(q);
                }
                b[0]--, b[1]--;
                frame(c, b, 2, color);
            }
        if (sh_filter(sheet, &r))
            for (int k = r.c0; k <= r.c1 && k <= p[i].c1; k++)
                if (range_box(&p[i], (ShRange){ r.r0, k, r.r0, k }, b) && b[2] - b[0] > BUTTON) {
                    double x = b[2] - BUTTON - 1, y = b[3] - BUTTON - 1;
                    int on = filter_on(sheet, k);
                    l2d_fill_rect(c, x, y, BUTTON, BUTTON, 0xFF909090);
                    l2d_fill_rect(c, x + 1, y + 1, BUTTON - 2, BUTTON - 2, on ? line : 0xFFF2F2F2);
                    L2dPath *q = l2d_path_new();
                    L2dPaint ink = l2d_color(on ? 0xFFFFFFFF : 0xFF404040);
                    if (q) {
                        l2d_path_move(q, x + 4, y + 6);
                        l2d_path_line(q, x + BUTTON - 4, y + 6);
                        l2d_path_line(q, x + BUTTON / 2.0, y + 11);
                        l2d_path_close(q);
                        l2d_fill(c, q, L2D_NONZERO, &ink);
                        l2d_path_free(q);
                    }
                }
        ShChart ch;
        if (chart >= 0 && sh_chart(sheet, chart, &ch) == 0) {
            const struct geom *g = grid_geom();
            int dragged = drag.what == D_CHART || drag.what == D_CHART_SIZE;
            if (dragged)
                ch = drag.chart;
            chart_box(&ch, b);
            b[0] += p[i].x - geom_x(g, p[i].c0), b[2] += p[i].x - geom_x(g, p[i].c0);
            b[1] += p[i].y - geom_y(g, p[i].r0), b[3] += p[i].y - geom_y(g, p[i].r0);
            if (dragged)
                draw_chart(c, sheet, &ch, b[0], b[1], scale());
            handles(c, b, line);
        }
        l2d_restore(c);
    }
    if (drag.what == D_WIDTH || drag.what == D_HEIGHT) {
        if (drag.what == D_WIDTH) l2d_fill_rect(c, drag.px, 0, 1, cells->height, 0xFF404040);
        else l2d_fill_rect(c, 0, drag.py, cells->width, 1, 0xFF404040);
    }
}

static void grid_paint(MgfWidget *w, MgfPainter *mp)
{
    int W = mgf_paint_width(mp), H = mgf_paint_height(mp), dx, dy, n;
    struct gfx_window scratch, *g;
    struct pane p[4];
    (void)w;
    if (W < 60 || H < 60) {
        mgf_paint_fill(mp, 0, 0, W, H, mgf_color(MGF_COLOR_BG));
        return;
    }
    struct lie l = lie_of();
    n = panes(&l, p);
    draw_sheet(W, H, &l, p, n);
    resized(&out, W, H);
    L2dCanvas *c = out && cells ? l2d_canvas_new(out) : NULL;
    if (!c)
        return;
    for (int y = 0; y < H; y++)
        memcpy(out->pixels + (size_t)y * (size_t)out->stride, cells->pixels + (size_t)y * (size_t)cells->stride, (size_t)W * 4);
    draw_over(c, &l, p, n);
    draw_headers(c, W, H, &l, p, n);
    draw_bars(c, W, H);
    if (editing() && edit_sheet() == sheet)
        edit_paint(c, l.w, l.h);
    l2d_canvas_free(c);
    if (!(g = mgf_paint_gfx_begin(mp, &scratch, &dx, &dy)))
        return;
    for (int y = 0; y < H; y++) {
        int to = y + dy, x0 = dx < 0 ? -dx : 0, x1 = imin(W, (int)g->width - dx);
        if (to >= 0 && to < (int)g->height && x1 > x0)
            memcpy(g->pixels + (size_t)to * g->width + x0 + dx, out->pixels + (size_t)y * (size_t)out->stride + x0, (size_t)(x1 - x0) * 4);
    }
    mgf_paint_gfx_end(mp);
}

void cells_changed(void)
{
    state_changed();
    mgf_update(grid);
}

/* ---- The keyboard --------------------------------------------------------------------------------- */

static int filled(int row, int col) { return sh_value(sheet, row, col).type != SH_EMPTY; }

/* Ctrl and an arrow: to the edge of what is there. */
static void edge(int *row, int *col, int dr, int dc)
{
    int rows, cols, r = *row, c = *col;
    sh_used(sheet, &rows, &cols);
    int last_r = dr > 0 ? rows - 1 : 0, last_c = dc > 0 ? cols - 1 : 0;
#define INSIDE(r, c) (dr ? (dr > 0 ? (r) <= last_r : (r) >= 0) : (dc > 0 ? (c) <= last_c : (c) >= 0))
    int full = filled(r, c) && INSIDE(r + dr, c + dc) && filled(r + dr, c + dc);
    if (full) {
        while (INSIDE(r + dr, c + dc) && filled(r + dr, c + dc))
            r += dr, c += dc;
    } else {
        r += dr, c += dc;
        while (INSIDE(r, c) && !filled(r, c))
            r += dr, c += dc;
        if (!INSIDE(r, c)) {
            if (dr) r = dr > 0 ? SH_ROWS - 1 : 0;
            if (dc) c = dc > 0 ? SH_COLS - 1 : 0;
        }
    }
#undef INSIDE
    *row = r;
    *col = c;
}

/* One step, past hidden rows and out of merged cells. */
static void step(int *row, int *col, int dr, int dc)
{
    const struct geom *g = grid_geom();
    ShRange m = { *row, *col, *row, *col };
    sh_merged(sheet, *row, *col, &m);
    if (dr) {
        int r = dr > 0 ? m.r1 + 1 : m.r0 - 1;
        while (r > 0 && r < SH_ROWS - 1 && geom_y(g, r + 1) == geom_y(g, r))
            r += dr;
        if (r >= 0 && r < SH_ROWS && geom_y(g, r + 1) > geom_y(g, r)) *row = r;
    }
    if (dc) {
        int c = dc > 0 ? m.c1 + 1 : m.c0 - 1;
        while (c > 0 && c < SH_COLS - 1 && geom_x(g, c + 1) == geom_x(g, c))
            c += dc;
        if (c >= 0 && c < SH_COLS && geom_x(g, c + 1) > geom_x(g, c)) *col = c;
    }
}

/* Enter and Tab: inside a selection of several cells, or on. */
static void walk(int dr, int dc)
{
    struct view *v = cur();
    ShRange s = selection(), one = { v->row, v->col, v->row, v->col };
    sh_merged(sheet, v->row, v->col, &one);
    if (memcmp(&s, &one, sizeof s) && s.r1 - s.r0 < 100000) {
        const struct geom *g = grid_geom();
        int r = v->row, c = v->col;
        for (long tries = 0; tries < 2000000; tries++) {        /* hidden rows and columns are passed over */
            r += dr, c += dc;
            if (r > s.r1) r = s.r0, c++;
            if (r < s.r0) r = s.r1, c--;
            if (c > s.c1) c = s.c0, r++;
            if (c < s.c0) c = s.c1, r--;
            if (r > s.r1) r = s.r0;
            if (r < s.r0) r = s.r1;
            if (geom_y(g, r + 1) > geom_y(g, r) && geom_x(g, c + 1) > geom_x(g, c))
                break;
            if (r == v->row && c == v->col)
                break;
        }
        v->row = r;
        v->col = c;
        show_cell(r, c);
        state_changed();
        return;
    }
    int r = v->row, c = v->col, was = tab_col;
    if (dc && was < 0) was = c;
    if (dr && was >= 0) c = was;
    step(&r, &c, dr, dc);
    go_to_cell(r, c, 0);
    tab_col = dc ? was : -1;
}

static int grid_key(const MgfEvent *ev)
{
    struct view *v = cur();
    int shift = ev->mods & MGF_MOD_SHIFT, ctrl = ev->mods & MGF_MOD_CTRL, alt = ev->mods & MGF_MOD_ALT;
    int r = shift ? v->row2 : v->row, c = shift ? v->col2 : v->col, dr = 0, dc = 0;
    if (!ev->pressed)
        return 0;
    if (ctrl && (ev->scancode == 0x0D || ev->scancode == 0x4E)) { act(A_ZOOM_IN); return 1; }
    if (ctrl && (ev->scancode == 0x0C || ev->scancode == 0x4A)) { act(A_ZOOM_OUT); return 1; }
    if (ctrl && ev->extended && (ev->scancode == 0x49 || ev->scancode == 0x51)) { act(ev->scancode == 0x51 ? A_NEXT_SHEET : A_PREV_SHEET); return 1; }
    if (editing())
        return edit_key(ev);
    if (alt && ev->scancode == 0x0D) { act(A_SUM); return 1; }
    if (ev->extended) {
        int page = imax(1, geom_row(grid_geom(), geom_y(grid_geom(), v->top) + mgf_geometry(grid).h - SB - head_h()) - v->top - 1);
        switch (ev->scancode) {
        case 0x48: dr = -1; break;
        case 0x50: dr = 1; break;
        case 0x4B: dc = -1; break;
        case 0x4D: dc = 1; break;
        case 0x49: r -= page; scroll(-page, 0); go_to_cell(r, c, shift); return 1;
        case 0x51: r += page; scroll(page, 0); go_to_cell(r, c, shift); return 1;
        case 0x47: go_to_cell(ctrl ? 0 : r, 0, shift); return 1;
        case 0x4F: {
            int rows, cols;
            sh_used(sheet, &rows, &cols);
            if (ctrl) go_to_cell(rows - 1, cols - 1, shift);
            else {
                int last = 0;
                for (int k = sh_next_col(sheet, r, -1); k >= 0; k = sh_next_col(sheet, r, k)) last = k;
                go_to_cell(r, last, shift);
            }
            return 1;
        }
        case 0x53:
            if (shift || ctrl) return 0;
            if (chart_selected() >= 0) {
                sh_set_chart(sheet, chart_on, NULL);
                chart_on = -1;
                cells_changed();
            } else {
                act(A_DELETE);
            }
            return 1;
        }
        if ((dr || dc) && alt) {
            ShRange f;
            if (dr > 0 && sh_filter(sheet, &f) && v->col >= f.c0 && v->col <= f.c1 && v->row >= f.r0 && v->row <= f.r1) {
                filter_menu(v->col);
                return 1;
            }
            return 0;
        }
        if (dr || dc) {
            tab_col = -1;
            if (ctrl) edge(&r, &c, dr, dc);
            else step(&r, &c, dr, dc);
            go_to_cell(r, c, shift);
            return 1;
        }
        if (ev->scancode != 0x1C && ev->scancode != 0x35)
            return 0;
    }
    if (ctrl && ev->scancode == 0x39) { select_range((ShRange){ 0, selection().c0, SH_ROWS - 1, selection().c1 }, 0); return 1; }
    if (ctrl || alt) {
        if (ctrl && ev->scancode == 0x27) { act(shift ? A_NOW : A_TODAY); return 1; }
        return 0;
    }
    switch (ev->scancode) {
    case 0x1C: walk(shift ? -1 : 1, 0); return 1;
    case 0x0F: walk(0, shift ? -1 : 1); return 1;
    case 0x0E: edit_start("", 0); return 1;
    case 0x3C: edit_start(NULL, 1); return 1;           /* F2 */
    case 0x01:
        if (chart_on >= 0) select_chart(-1);
        else if (copied_on) ants(NULL, NULL);
        else return 0;
        return 1;
    case 0x39:
        if (shift) { select_range((ShRange){ selection().r0, 0, selection().r1, SH_COLS - 1 }, 0); return 1; }
        break;
    }
    if (*ev->text && (unsigned char)*ev->text >= 32 && *ev->text != 127) {
        chart_on = -1;
        edit_start(ev->text, 0);
        return 1;
    }
    return 0;
}

/* ---- The mouse -------------------------------------------------------------------------------------- */

static long now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

/* Which chart is at x, y; edges: what of it was taken hold of. */
static int chart_at(const struct lie *l, int x, int y, int *edges)
{
    const struct geom *g = grid_geom();
    struct view *v = cur();
    double sx = x - l->hw < l->fx ? x - l->hw : x - l->hw - l->fx + geom_x(g, v->left), sy = y - l->hh < l->fy ? y - l->hh : y - l->hh - l->fy + geom_y(g, v->top), b[4];
    ShChart c;
    *edges = 0;
    for (int i = sh_charts(sheet) - 1; i >= 0; i--) {
        double near = i == chart_on ? 5 : 0;
        sh_chart(sheet, i, &c);
        chart_box(&c, b);
        if (sx < b[0] - near || sx > b[2] + near || sy < b[1] - near || sy > b[3] + near)
            continue;
        if (i == chart_on)
            *edges = (sx < b[0] + near ? 1 : sx > b[2] - near ? 2 : 0) | (sy < b[1] + near ? 4 : sy > b[3] - near ? 8 : 0);
        return i;
    }
    return -1;
}

static void place_chart(ShChart *c, double x, double y)         /* its corner there, from the sheet's */
{
    const struct geom *g = grid_geom();
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    c->col = geom_col(g, x);
    c->row = geom_row(g, y);
    c->dx = (x - geom_x(g, c->col)) / scale();
    c->dy = (y - geom_y(g, c->row)) / scale();
}

static void drag_to(int x, int y)
{
    struct lie l = lie_of();
    struct view *v = cur();
    int r = row_at(&l, y), c = col_at(&l, x);
    drag.px = x;
    drag.py = y;
    if (abs(x - drag.x) + abs(y - drag.y) > 3)
        drag.moved = 1;
    switch (drag.what) {
    case D_SELECT: v->row2 = r; v->col2 = c; state_changed(); break;
    case D_ROWS: v->row2 = r; v->col2 = SH_COLS - 1; state_changed(); break;
    case D_COLS: v->col2 = c; v->row2 = SH_ROWS - 1; state_changed(); break;
    case D_POINT:
        edit_reference(sheet, (ShRange){ imin(r, drag.row), imin(c, drag.col), imax(r, drag.row), imax(c, drag.col) });
        break;
    case D_FILL: drag.target = fill_target(selection()); break;
    case D_MOVE: {
        ShRange s = selection();
        int dr = imax(-s.r0, imin(SH_ROWS - 1 - s.r1, r - drag.row)), dc = imax(-s.c0, imin(SH_COLS - 1 - s.c1, c - drag.col));
        drag.target = (ShRange){ s.r0 + dr, s.c0 + dc, s.r1 + dr, s.c1 + dc };
        break;
    }
    case D_VBAR:
    case D_HBAR: {
        MgfRect g = mgf_geometry(grid);
        int vertical = drag.what == D_VBAR, room = (vertical ? g.h : g.w) - SB, at, len;
        thumb(vertical, room, &at, &len);
        int to = (vertical ? y - drag.y : x - drag.x) + (int)drag.was, rows, cols;
        const struct geom *q = grid_geom();
        sh_used(sheet, &rows, &cols);
        double seen = vertical ? l.h - l.hh - l.fy : l.w - l.hw - l.fx, all = vertical ? geom_y(q, imin(rows + 20, SH_ROWS)) - l.fy : geom_x(q, imin(cols + 5, SH_COLS)) - l.fx;
        if (all < seen * 1.2) all = seen * 1.2;
        double from = room > len ? (all - seen) * imax(0, imin(to, room - len)) / (room - len) : 0;
        if (vertical) v->top = imax(l.fr, geom_row(q, from + l.fy));
        else v->left = imax(l.fc, geom_col(q, from + l.fx));
        break;
    }
    case D_CHART:
    case D_CHART_SIZE: {
        double b[4], dx = x - drag.x, dy = y - drag.y;
        ShChart was;
        sh_chart(sheet, chart_on, &was);
        chart_box(&was, b);
        if (drag.what == D_CHART) {
            place_chart(&drag.chart, b[0] + dx, b[1] + dy);
        } else {
            if (drag.edges & 1) b[0] = fmin(b[0] + dx, b[2] - 60);
            if (drag.edges & 2) b[2] = fmax(b[2] + dx, b[0] + 60);
            if (drag.edges & 4) b[1] = fmin(b[1] + dy, b[3] - 40);
            if (drag.edges & 8) b[3] = fmax(b[3] + dy, b[1] + 40);
            place_chart(&drag.chart, b[0], b[1]);
            drag.chart.width = (b[2] - b[0]) / scale();
            drag.chart.height = (b[3] - b[1]) / scale();
        }
        break;
    }
    }
    mgf_update(grid);
}

/* While the pointer is held past the edge, the cells move along. */
static void pulled(void *data)
{
    struct lie l = lie_of();
    (void)data;
    if (drag.what != D_SELECT && drag.what != D_ROWS && drag.what != D_COLS && drag.what != D_FILL && drag.what != D_MOVE && drag.what != D_POINT)
        return;
    int dy = drag.what == D_COLS ? 0 : drag.py > l.h ? 1 + (drag.py - l.h) / 30 : drag.py < l.hh + l.fy && cur()->top > l.fr ? -1 : 0;
    int dx = drag.what == D_ROWS ? 0 : drag.px > l.w ? 1 : drag.px < l.hw + l.fx && cur()->left > l.fc ? -1 : 0;
    if (dx || dy) {
        scroll(dy, dx);
        drag_to(drag.px, drag.py);
    }
}

static void drop(void)
{
    int what = drag.what;
    struct lie l = lie_of();
    ShRange s = selection();
    drag.what = D_NONE;
    if (timer) {
        mgf_timer_stop(timer);
        timer = 0;
    }
    switch (what) {
    case D_WIDTH: {
        double w = (drag.px - col_x(&l, drag.col)) / scale();
        /* All selected columns, if it was one of them. */
        int whole = s.r0 == 0 && s.r1 == SH_ROWS - 1 && drag.col >= s.c0 && drag.col <= s.c1;
        if (drag.moved)
            sh_set_col_width(sheet, whole ? s.c0 : drag.col, whole ? s.c1 : drag.col, w < 1 ? -1 : w);
        break;
    }
    case D_HEIGHT: {
        double h = (drag.py - row_y(&l, drag.row)) / scale();
        int whole = s.c0 == 0 && s.c1 == SH_COLS - 1 && drag.row >= s.r0 && drag.row <= s.r1;
        if (drag.moved)
            sh_set_row_height(sheet, whole ? s.r0 : drag.row, whole ? s.r1 : drag.row, h < 1 ? -1 : h > 409 ? 409 : h);
        break;
    }
    case D_FILL:
        if (memcmp(&drag.target, &s, sizeof s) && !too_many(drag.target)) {
            fill_to(s, drag.target);
            select_range(drag.target, 0);
        }
        break;
    case D_MOVE:
        if (memcmp(&drag.target, &s, sizeof s) && !in_the_way(sheet, s) && !in_the_way(sheet, drag.target)) {
            copied_moved();
            sh_move(sheet, s, sheet, drag.target.r0, drag.target.c0);
            select_range(drag.target, 0);
        }
        break;
    case D_CHART:
    case D_CHART_SIZE:
        if (drag.moved)
            sh_set_chart(sheet, chart_on, &drag.chart);
        break;
    }
    cells_changed();
}

static int press(const MgfEvent *ev)
{
    static long last;
    static int last_x, last_y;
    struct lie l = lie_of();
    struct view *v = cur();
    MgfRect g = mgf_geometry(grid);
    int x = ev->x, y = ev->y, r = row_at(&l, y), c = col_at(&l, x), shift = ev->mods & MGF_MOD_SHIFT, edges, k;
    int twice = ev->button == 1 && now_ms() - last < 400 && abs(x - last_x) + abs(y - last_y) < 6;
    ShRange s = selection();
    last = ev->button == 1 && !twice ? now_ms() : 0;
    last_x = x;
    last_y = y;
    if (editing() && edit_sheet() == sheet && edit_press(x, y, MGF_EV_PRESS)) {
        drag.what = D_EDIT;
        return 1;
    }
    drag.x = drag.px = x;
    drag.y = drag.py = y;
    drag.row = r;
    drag.col = c;
    drag.moved = 0;
    if (x >= g.w - SB || y >= g.h - SB) {
        if (ev->button != 1 || (x >= g.w - SB && y >= g.h - SB))
            return 1;
        int vertical = x >= g.w - SB, at, len, p = vertical ? y : x;
        thumb(vertical, (vertical ? g.h : g.w) - SB, &at, &len);
        if (p < at || p > at + len) {   /* beside the thumb: a page */
            int page = vertical ? imax(1, row_at(&l, l.h) - v->top - 1) : imax(1, col_at(&l, l.w) - v->left - 1);
            scroll(vertical ? (p < at ? -page : page) : 0, vertical ? 0 : p < at ? -page : page);
        } else {
            drag.what = vertical ? D_VBAR : D_HBAR;
            drag.was = at;
        }
        return 1;
    }
    /* A formula is being written: this is the cell it means. */
    if (ev->button == 1 && editing() && edit_wants_cell() && x >= l.hw && y >= l.hh) {
        drag.what = D_POINT;
        timer = mgf_timer(60, 1, pulled, NULL);
        edit_reference(sheet, (ShRange){ r, c, r, c });
        return 1;
    }
    if (editing() && edit_commit() != 0)
        return 1;
    mgf_set_focus(grid);
    l = lie_of();
    if (y < l.hh && x < l.hw) {
        act(A_ALL);
        return 1;
    }
    if (y < l.hh || x < l.hw) {
        int cols = y < l.hh, at = cols ? c : r;
        if (ev->button == 1) {          /* near a line between two: its size */
            int a = cols ? col_x(&l, at) : row_y(&l, at), b = cols ? col_x(&l, at + 1) : row_y(&l, at + 1), p = cols ? x : y;
            if (p - a < 4 && at > 0 && p < b - 4) at--;
            else if (b - p > 4) at = -1;
            if (at >= 0) {
                /* Of hidden ones the last; it opens again. */
                if (twice) {
                    if (cols) { drag.col = at; select_range((ShRange){ 0, at, SH_ROWS - 1, at }, 0); act(A_FIT_COLS); }
                    else { select_range((ShRange){ at, 0, at, SH_COLS - 1 }, 0); act(A_FIT_ROWS); }
                    return 1;
                }
                drag.what = cols ? D_WIDTH : D_HEIGHT;
                drag.col = drag.row = at;
                return 1;
            }
        }
        if (ev->button == 3)
            return 0;
        if (ev->button == 2 && (cols ? c >= s.c0 && c <= s.c1 && s.r1 == SH_ROWS - 1 : r >= s.r0 && r <= s.r1 && s.c1 == SH_COLS - 1))
            return 0;
        ShRange line = cols ? (ShRange){ 0, c, SH_ROWS - 1, c } : (ShRange){ r, 0, r, SH_COLS - 1 };
        if (shift) {
            if (cols) line.c0 = v->col, line.c1 = c;
            else line.r0 = v->row, line.r1 = r;
        }
        select_range(line, 0);
        if (ev->button == 2)
            return 0;
        drag.what = cols ? D_COLS : D_ROWS;
        timer = mgf_timer(60, 1, pulled, NULL);
        return 1;
    }
    if ((k = chart_at(&l, x, y, &edges)) >= 0) {
        chart_on = k;
        sh_chart(sheet, k, &drag.chart);
        mgf_update(grid);
        if (ev->button != 1)
            return 0;
        if (twice) {
            dlg_chart(k);
            return 1;
        }
        drag.what = edges ? D_CHART_SIZE : D_CHART;
        drag.edges = edges;
        return 1;
    }
    chart_on = -1;
    ShRange f;
    if (ev->button == 1 && sh_filter(sheet, &f) && r == f.r0 && c >= f.c0 && c <= f.c1 && x >= col_x(&l, c + 1) - BUTTON - 1 && y >= row_y(&l, r + 1) - BUTTON - 1) {
        filter_menu(c);
        return 1;
    }
    if (ev->button == 2) {
        if (r < s.r0 || r > s.r1 || c < s.c0 || c > s.c1)
            go_to_cell(r, c, 0);
        return 0;
    }
    if (ev->button != 1)
        return 0;
    /* The selection's corner and its frame. */
    int ex = col_x(&l, s.c1 + 1), ey = row_y(&l, s.r1 + 1), sx = col_x(&l, s.c0), sy = row_y(&l, s.r0);
    if (s.c1 < SH_COLS - 1 || s.r1 < SH_ROWS - 1) {
        if (abs(x - ex) <= 5 && abs(y - ey) <= 5) {
            drag.what = D_FILL;
            drag.target = s;
            timer = mgf_timer(60, 1, pulled, NULL);
            return 1;
        }
        if (!shift && !twice && x >= sx - 2 && x <= ex + 2 && y >= sy - 2 && y <= ey + 2 && (abs(x - sx) <= 2 || abs(x - ex) <= 2 || abs(y - sy) <= 2 || abs(y - ey) <= 2)) {
            drag.what = D_MOVE;
            drag.target = s;
            drag.row = imax(s.r0, imin(r, s.r1));
            drag.col = imax(s.c0, imin(c, s.c1));
            timer = mgf_timer(60, 1, pulled, NULL);
            return 1;
        }
    }
    if (twice) {
        edit_start(NULL, 1);
        return 1;
    }
    tab_col = -1;
    go_to_cell(r, c, shift);
    drag.what = D_SELECT;
    timer = mgf_timer(60, 1, pulled, NULL);
    return 1;
}

static int grid_event(MgfWidget *w, const MgfEvent *ev)
{
    (void)w;
    switch (ev->type) {
    case MGF_EV_PRESS: return press(ev);
    case MGF_EV_MOVE:
        if (drag.what == D_EDIT) edit_press(ev->x, ev->y, MGF_EV_MOVE);
        else if (drag.what) drag_to(ev->x, ev->y);
        return drag.what != D_NONE;
    case MGF_EV_RELEASE:
        if (drag.what == D_EDIT) drag.what = D_NONE;
        else if (drag.what) drop();
        return 1;
    case MGF_EV_WHEEL:
        if (ev->mods & MGF_MOD_CTRL) act(ev->wheel > 0 ? A_ZOOM_OUT : A_ZOOM_IN);
        else if (ev->mods & MGF_MOD_SHIFT) scroll(0, ev->wheel);
        else scroll(ev->wheel * 3, 0);
        return 1;
    case MGF_EV_KEY: return grid_key(ev);
    case MGF_EV_FOCUS_IN:
    case MGF_EV_FOCUS_OUT: mgf_update(grid); return 0;
    }
    return 0;
}

void show_sheet(ShSheet *s)
{
    sheet = s;
    chart_on = -1;
    tab_col = -1;
    drag.what = D_NONE;
    state_changed();
    mgf_update(grid);
}

static void grid_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 400;
    *height = 200;
}

void grid_init(MgfWidget *parent)
{
    static const MgfClass grid_class = { "cells", 0, NULL, NULL, grid_paint, grid_event, grid_hint, NULL, NULL };
    grid = mgf_widget_new(parent, &grid_class);
    mgf_set_flags(grid, MGF_FOCUSABLE, 1);
    mgf_set_stretch(grid, 1);
}
