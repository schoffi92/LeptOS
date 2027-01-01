/*
 * draw.c - cells drawn with liblept2d. The same code draws the screen and
 * the paper; units are points times the geometry's scale.
 */
#include <math.h>

#include "app.h"

#define PAD 2.0                         /* between a cell's edge and its text, points */

/* ---- Fonts ----------------------------------------------------------------------- */

L2dFont *cell_font(const ShStyle *st, double *size, int *fake)
{
    static struct { char family[64]; int bold, italic, fake; L2dFont *f; } last[16];
    static int n;
    const char *family;
    sh_book_font(book, &family, size);
    if (st && *st->font) family = st->font;
    if (st && st->size > 0) *size = st->size;
    int bold = st && st->bold, italic = st && st->italic;
    for (int i = 0; i < 16; i++)
        if (last[i].f && last[i].bold == bold && last[i].italic == italic && !strcmp(last[i].family, family)) {
            *fake = last[i].fake;
            return last[i].f;
        }
    int i = n++ % 16;
    snprintf(last[i].family, sizeof last[i].family, "%s", family);
    last[i].bold = bold;
    last[i].italic = italic;
    last[i].fake = 0;
    last[i].f = tl_fonts_find(fonts, family, bold, italic, &last[i].fake);
    *fake = last[i].fake;
    return last[i].f;
}

L2dFont *ui_font(int bold)
{
    static L2dFont *f[2];
    int fake;
    if (!f[bold != 0])
        f[bold != 0] = tl_fonts_find(fonts, "DejaVu Sans", bold, 0, &fake);
    return f[bold != 0];
}

double text_width(L2dFont *f, double size, const char *s) { return f ? l2d_text_width(f, size, s) : 0; }

void draw_line(L2dCanvas *c, L2dFont *f, int fake, double size, double x, double y, int align, const char *s, uint32_t argb)
{
    if (!f || !*s)
        return;
    if (align >= 0)
        x -= text_width(f, size, s) * (align ? 1 : 0.5);
    if (fake & TL_FAKE_ITALIC) {
        L2dMatrix lean = { 1, 0, -0.2, 1, 0.2 * y, 0 };
        l2d_save(c);
        l2d_transform(c, lean);
    }
    l2d_text(c, f, size, x, y, s, argb);
    if (fake & TL_FAKE_BOLD)
        l2d_text(c, f, size, x + size * 0.035, y, s, argb);
    if (fake & TL_FAKE_ITALIC)
        l2d_restore(c);
}

/* ---- Where things lie --------------------------------------------------------------------- */

static TlStyle tl_style(const ShStyle *st, double scale)
{
    static char family[64];
    const char *book_font;
    double size;
    sh_book_font(book, &book_font, &size);
    snprintf(family, sizeof family, "%s", *st->font ? st->font : book_font);
    return (TlStyle){ .family = family, .size = (st->size > 0 ? st->size : size) * scale, .bold = st->bold, .italic = st->italic, .underline = st->underline,
                      .strike = st->strike, .color = st->color >= 0 ? 0xFF000000 | (uint32_t)st->color : 0xFF000000 };
}

/* A wrapped text's height, remembered: it is asked for at every change. */
static double wrapped_height(const ShStyle *st, const char *text, double width)
{
    static struct { uint64_t key; float h; } known[4096];
    uint64_t key = 1469598103934665603u;
    for (const char *p = text; *p; p++)
        key = (key ^ (unsigned char)*p) * 1099511628211u;
    for (const char *p = st->font; *p; p++)
        key = (key ^ (unsigned char)*p) * 1099511628211u;
    key = (key ^ (uint64_t)(width * 16) ^ (uint64_t)(st->size * 8) << 32 ^ (uint64_t)st->bold << 60) * 1099511628211u | 1;
    int i = (int)(key >> 20 & 4095);
    if (known[i].key == key)
        return known[i].h;
    TlStyle s = tl_style(st, 1);
    TlText *t = tl_new(fonts, &s);
    if (!t)
        return 0;
    tl_add(t, text, NULL);
    tl_layout(t, NULL, width > 4 ? width : 4);
    double h = tl_height(t);
    tl_free(t);
    known[i].key = key;
    known[i].h = (float)h;
    return h;
}

static double width_points(ShSheet *s, int col)
{
    double w = sh_col_width(s, col), d;
    sh_default_size(s, &d, NULL);
    return w < 0 ? 0 : w > 0 ? w : d;
}

double needed_height(ShSheet *s, int row)
{
    double h, normal;
    ShRange m;
    char text[SH_SHOWN];
    sh_default_size(s, NULL, &h);
    sh_book_font(book, NULL, &normal);
    for (int c = sh_next_col(s, row, -1); c >= 0; c = sh_next_col(s, row, c)) {
        const ShStyle *st = sh_style(s, row, c);
        double size = st->size > 0 ? st->size : normal, need = size * 1.22 + 1;
        if (!st->wrap && size <= normal)
            continue;
        if (sh_merged(s, row, c, &m) && (m.r1 > m.r0 || st->wrap))
            continue;
        if (st->wrap) {
            ShValue v = sh_value(s, row, c);
            const char *t = v.text;
            if (v.type != SH_TEXT) {
                sh_shown(s, row, c, text, sizeof text, NULL);
                t = text;
            }
            need = wrapped_height(st, t, width_points(s, c) - 2 * PAD) + 1;
        }
        if (need > h)
            h = need;
    }
    return h > 409 ? 409 : h;
}

double needed_width(ShSheet *s, int col)
{
    double w = 0;
    int rows, n = 0;
    char text[SH_SHOWN];
    ShRange m;
    sh_used(s, &rows, NULL);
    for (int r = 0; r < rows && n < 20000; r++) {
        ShValue v = sh_value(s, r, col);
        if (v.type == SH_EMPTY || (sh_merged(s, r, col, &m) && m.c1 > m.c0))
            continue;
        const ShStyle *st = sh_style(s, r, col);
        double size;
        int fake;
        n++;
        if (st->wrap && v.type == SH_TEXT)
            continue;
        L2dFont *f = cell_font(st, &size, &fake);
        sh_shown(s, r, col, text, sizeof text, NULL);
        double is = text_width(f, size, text) + 2 * PAD + 2 + st->indent * 10;
        if (is > w)
            w = is;
    }
    return w > 600 ? 600 : w;
}

void geom_free(struct geom *g)
{
    free(g->row);
    free(g->col);
    memset(g, 0, sizeof *g);
}

void geom_make(struct geom *g, ShSheet *s, double scale, int whole)
{
    double w, h, at = 0;
    geom_free(g);
    g->sheet = s;
    g->scale = scale;
    sh_default_size(s, &w, &h);
    g->rowh = whole ? floor(h * scale + 0.5) : h * scale;
    g->colw = whole ? floor(w * scale + 0.5) : w * scale;
    sh_extent(s, &g->nrow, &g->ncol);
    g->row = malloc((size_t)(g->nrow + 1) * sizeof *g->row);
    g->col = malloc((size_t)(g->ncol + 1) * sizeof *g->col);
    if (!g->row || !g->col)
        abort();
    int tall = sh_next_tall(s, -1);
    for (int i = 0; i < g->nrow; i++) {
        double is = g->rowh;
        if (i == tall) {
            double own = sh_row_height(s, i);
            if (own == 0) own = needed_height(s, i);
            is = own < 0 ? 0 : whole ? floor(own * scale + 0.5) : own * scale;
            if (own > 0 && is < 1 && whole) is = 1;
            tall = sh_next_tall(s, i);
        }
        g->row[i] = at;
        at += is;
    }
    g->row[g->nrow] = at;
    at = 0;
    for (int i = 0; i < g->ncol; i++) {
        double own = sh_col_width(s, i), is = own < 0 ? 0 : own == 0 ? g->colw : whole ? floor(own * scale + 0.5) : own * scale;
        if (own > 0 && is < 1 && whole) is = 1;
        g->col[i] = at;
        at += is;
    }
    g->col[g->ncol] = at;
}

double geom_y(const struct geom *g, int row) { return row <= g->nrow ? g->row[row < 0 ? 0 : row] : g->row[g->nrow] + (row - g->nrow) * g->rowh; }
double geom_x(const struct geom *g, int col) { return col <= g->ncol ? g->col[col < 0 ? 0 : col] : g->col[g->ncol] + (col - g->ncol) * g->colw; }

static int where(const double *start, int n, double each, double at, int most)
{
    if (at < 0)
        return 0;
    if (at >= start[n]) {
        double i = n + floor((at - start[n]) / each);
        return i >= most ? most - 1 : (int)i;
    }
    int a = 0, b = n;                   /* start[a] <= at < start[b] */
    while (b - a > 1) {
        int m = (a + b) / 2;
        if (start[m] <= at) a = m;
        else b = m;
    }
    return a;
}
int geom_row(const struct geom *g, double y) { return where(g->row, g->nrow, g->rowh, y, SH_ROWS); }
int geom_col(const struct geom *g, double x) { return where(g->col, g->ncol, g->colw, x, SH_COLS); }

/* ---- One cell's content --------------------------------------------------------------------------- */

struct box { double x0, y0, x1, y1; };

/* How a value is aligned: -1, 0, 1. */
static int side_of(const ShStyle *st, int type)
{
    switch (st->align) {
    case SH_ALIGN_LEFT: case SH_ALIGN_JUSTIFY: return -1;
    case SH_ALIGN_CENTER: return 0;
    case SH_ALIGN_RIGHT: return 1;
    }
    return type == SH_NUMBER ? 1 : type == SH_TEXT ? -1 : 0;
}

/* A number too wide for its cell: with fewer digits if it has no format of
   its own, else "###". */
static void squeeze(L2dFont *f, double size, double room, double v, int general, char *text, size_t n)
{
    if (text_width(f, size, text) <= room)
        return;
    for (int digits = 9; general && digits > 0; digits--) {
        char t[64], shown[64];
        long color;
        snprintf(t, sizeof t, "%.*g", digits > 40 ? 40 : digits, v);
        sh_format(book, strtod(t, NULL), "", shown, sizeof shown, &color);
        if (text_width(f, size, shown) <= room && fabs(strtod(t, NULL) - v) <= fabs(v) * 0.5 &&
            (fabs(v) < pow(10, digits) || strpbrk(shown, "eE"))) {      /* never fewer before the decimal sign */
            snprintf(text, n, "%s", shown);
            return;
        }
        snprintf(shown, sizeof shown, "%.*E", digits > 2 ? digits - 2 : 0, v);
        if (fabs(v) >= 1e9 && text_width(f, size, shown) <= room) {
            snprintf(text, n, "%s", shown);
            return;
        }
    }
    int k = (int)(room / (text_width(f, size, "#") + 0.001));
    k = k < 1 ? 1 : k > (int)n - 1 ? (int)n - 1 : k > 60 ? 60 : k;
    memset(text, '#', (size_t)k);
    text[k] = '\0';
}

/* b: the cell; left, right: how far its text may go. */
static void draw_content(L2dCanvas *c, ShSheet *s, int row, int col, struct box b, double left, double right, double scale)
{
    char text[SH_SHOWN];
    long color = -1;
    ShValue v = sh_value(s, row, col);
    const ShStyle *st = sh_style(s, row, col);
    double size, pad = PAD * scale;
    int fake;
    if (v.type == SH_EMPTY)
        return;
    L2dFont *f = cell_font(st, &size, &fake);
    if (!f)
        return;
    size *= scale;
    sh_shown(s, row, col, text, sizeof text, &color);
    uint32_t ink = 0xFF000000 | (uint32_t)(color >= 0 ? color : st->color >= 0 ? st->color : 0);
    int side = side_of(st, v.type);
    double indent = st->indent * 10 * scale;
    l2d_save(c);
    if (st->wrap && v.type == SH_TEXT) {
        TlStyle ts = tl_style(st, scale);
        ts.color = ink;
        TlText *t = tl_new(fonts, &ts);
        if (t) {
            TlFormat how = { .align = st->align == SH_ALIGN_JUSTIFY ? TL_JUSTIFY : side < 0 ? TL_LEFT : side ? TL_RIGHT : TL_CENTER };
            tl_add(t, strlen(v.text) < sizeof text ? text : v.text, NULL);
            tl_layout(t, &how, b.x1 - b.x0 - 2 * pad - indent);
            double h = tl_height(t), y = st->valign == SH_VALIGN_TOP ? b.y0 : st->valign == SH_VALIGN_MIDDLE ? (b.y0 + b.y1 - h) / 2 : b.y1 - h;
            if (y < b.y0) y = b.y0;
            l2d_clip_rect(c, b.x0, b.y0, b.x1 - b.x0, b.y1 - b.y0);
            tl_draw(t, c, b.x0 + pad + (side < 0 ? indent : 0), y, 0, -1);
            tl_free(t);
        }
        l2d_restore(c);
        return;
    }
    for (char *p = text; *p; p++)       /* one line: Alt+Enter without wrapping */
        if (*p == '\n')
            *p = ' ';
    double room = b.x1 - b.x0 - 2 * pad - indent;
    if (v.type == SH_NUMBER)
        squeeze(f, size, room, v.number, !*st->format, text, sizeof text);
    double w = text_width(f, size, text);
    double x = side < 0 ? b.x0 + pad + indent : side ? b.x1 - pad - indent - w : (b.x0 + b.x1 - w) / 2;
    L2dFontMetrics m;
    l2d_font_metrics(f, &m);
    double up = m.ascent * size, down = m.descent * size, h = up + down;
    double y = st->valign == SH_VALIGN_TOP ? b.y0 + up + 0.5 * scale : st->valign == SH_VALIGN_MIDDLE ? (b.y0 + b.y1 - h) / 2 + up : b.y1 - down - 0.5 * scale;
    if (v.type != SH_TEXT || (x >= b.x0 && x + w <= b.x1))
        left = b.x0, right = b.x1;
    if (x < left || x + w > right || h > b.y1 - b.y0)
        l2d_clip_rect(c, left, b.y0, right - left, b.y1 - b.y0);
    draw_line(c, f, fake, size, x, y, -1, text, ink);
    double thick = size / 14 < 0.5 ? 0.5 : size / 14;
    if (st->underline)
        l2d_fill_rect(c, x, y + size * 0.1, w, thick, ink);
    if (st->strike)
        l2d_fill_rect(c, x, y - size * 0.28, w, thick, ink);
    l2d_restore(c);
}

/* ---- Many ------------------------------------------------------------------------------------------- */

static void draw_border(L2dCanvas *c, const ShBorder *b, double x0, double y0, double x1, double y1, double scale)
{
    static const double widths[] = { 0, 0.75, 1.5, 2.25, 0.75, 0.75, 0.75 };
    uint32_t argb = 0xFF000000 | b->color;
    double w = widths[b->line % 7] * scale;
    int flat = y0 == y1;
    if (w < 1) w = 1;
    if (b->line == SH_LINE_DASHED || b->line == SH_LINE_DOTTED) {
        L2dPath *p = l2d_path_new();
        L2dPaint paint = l2d_color(argb);
        double on = b->line == SH_LINE_DASHED ? 4 * w : w;
        L2dStroke how = { .width = w, .dash = { on, on }, .ndash = 2 };
        if (!p)
            return;
        l2d_path_move(p, x0 + (flat ? 0 : -0.5), y0 + (flat ? -0.5 : 0));
        l2d_path_line(p, x1 + (flat ? 0 : -0.5), y1 + (flat ? -0.5 : 0));
        l2d_stroke(c, p, &how, &paint);
        l2d_path_free(p);
        return;
    }
    if (b->line == SH_LINE_DOUBLE) {
        for (int i = -1; i <= 1; i += 2) {
            if (flat) l2d_fill_rect(c, x0 - w, y0 - w / 2 + i * w - 0.5, x1 - x0 + 2 * w, w, argb);
            else l2d_fill_rect(c, x0 - w / 2 + i * w - 0.5, y0 - w, w, y1 - y0 + 2 * w, argb);
        }
        return;
    }
    double before = floor(w / 2 + 0.5);
    if (flat) l2d_fill_rect(c, x0 - before, y0 - before, x1 - x0 + w, w, argb);
    else l2d_fill_rect(c, x0 - before, y0 - before, w, y1 - y0 + w, argb);
}

static int is_empty(ShSheet *s, int row, int col)
{
    ShRange m;
    return sh_value(s, row, col).type == SH_EMPTY && !sh_merged(s, row, col, &m);
}

void draw_cells(L2dCanvas *c, const struct geom *g, ShRange r, double x, double y, int flags)
{
    ShSheet *s = g->sheet;
    double ox = x - geom_x(g, r.c0), oy = y - geom_y(g, r.r0), x1 = geom_x(g, r.c1 + 1) + ox, y1 = geom_y(g, r.r1 + 1) + oy;
    const double line = 1;
    int cols = r.c1 - r.c0 + 1;
    if (cols < 1 || r.r1 < r.r0 || x1 <= x || y1 <= y)
        return;
    uint8_t *open = calloc((size_t)cols + 1, 1);        /* text runs over the line after this column */
    if (!open)
        return;
    l2d_save(c);
    l2d_clip_rect(c, x, y, x1 - x, y1 - y);

    /* 1. The paper's colours. */
    for (int i = r.r0; i <= r.r1; i++) {
        double top = geom_y(g, i) + oy, bottom = geom_y(g, i + 1) + oy;
        if (bottom <= top)
            continue;
        for (int j = r.c0; j <= r.c1;) {
            long fill = sh_style(s, i, j)->fill;
            int k = j + 1;
            while (k <= r.c1 && sh_style(s, i, k)->fill == fill)
                k++;
            if (fill >= 0)
                l2d_fill_rect(c, geom_x(g, j) + ox, top, geom_x(g, k) - geom_x(g, j), bottom - top, 0xFF000000 | (uint32_t)fill);
            j = k;
        }
    }

    /* 2. Texts, and the lines beside them. */
    for (int i = r.r0; i <= r.r1; i++) {
        double top = geom_y(g, i) + oy, bottom = geom_y(g, i + 1) + oy;
        if (bottom <= top)
            continue;
        memset(open, 0, (size_t)cols + 1);
        /* The nearest cells beside the range may reach into it. */
        int from = r.c0, to = r.c1;
        for (int j = r.c0 - 1; j >= 0 && j > r.c0 - 40; j--)
            if (!is_empty(s, i, j)) {
                from = j;
                break;
            }
        for (int j = r.c1 + 1; j < SH_COLS && j < r.c1 + 40; j++)
            if (!is_empty(s, i, j)) {
                to = j;
                break;
            }
        for (int j = sh_next_col(s, i, from - 1); j >= 0 && j <= to; j = sh_next_col(s, i, j)) {
            ShRange m;
            if (geom_x(g, j + 1) <= geom_x(g, j) || sh_merged(s, i, j, &m))
                continue;
            struct box b = { geom_x(g, j) + ox, top, geom_x(g, j + 1) + ox, bottom };
            const ShStyle *st = sh_style(s, i, j);
            double left = b.x0, right = b.x1;
            ShValue v = sh_value(s, i, j);
            if (v.type == SH_TEXT && !st->wrap) {
                double size;
                int fake, side = side_of(st, v.type);
                L2dFont *f = cell_font(st, &size, &fake);
                double w = strlen(v.text) > 2000 ? 1e6 : text_width(f, size * g->scale, v.text) + (2 * PAD + st->indent * 10) * g->scale, over = w - (b.x1 - b.x0);
                if (over > 0) {
                    double lo = side < 0 ? 0 : side ? over : over / 2, hi = side < 0 ? over : side ? 0 : over / 2;
                    for (int k = j + 1; hi > 0 && k < SH_COLS && right < b.x1 + hi && k < j + 200 && is_empty(s, i, k); k++) {
                        right = geom_x(g, k + 1) + ox;
                        if (k - 1 >= r.c0 && k - 1 <= r.c1)
                            open[k - 1 - r.c0] = 1;
                    }
                    for (int k = j - 1; lo > 0 && k >= 0 && left > b.x0 - lo && is_empty(s, i, k); k--) {
                        left = geom_x(g, k) + ox;
                        if (k >= r.c0 && k <= r.c1)
                            open[k - r.c0] = 1;
                    }
                }
            } else if (j < r.c0 || j > r.c1) {
                continue;
            }
            draw_content(c, s, i, j, b, left, right, g->scale);
        }
        if (flags & DRAW_GRID) {
            const uint32_t gray = 0xFFD9D9D9;
            for (int j = r.c0; j <= r.c1; j++) {
                double at = geom_x(g, j + 1) + ox;
                if (at <= geom_x(g, j) + ox)
                    continue;
                if (!open[j - r.c0] && sh_style(s, i, j)->fill < 0 && (j + 1 >= SH_COLS || sh_style(s, i, j + 1)->fill < 0))
                    l2d_fill_rect(c, at - line, top, line, bottom - top, gray);
                if (sh_style(s, i, j)->fill < 0 && (i + 1 >= SH_ROWS || sh_style(s, i + 1, j)->fill < 0))
                    l2d_fill_rect(c, geom_x(g, j) + ox, bottom - line, at - geom_x(g, j) - ox, line, gray);
            }
        }
    }
    free(open);

    /* 3. Merged cells, over all that. */
    ShRange m;
    for (int i = 0; sh_merge_at(s, i, &m) == 0; i++) {
        if (m.r1 < r.r0 || m.r0 > r.r1 || m.c1 < r.c0 || m.c0 > r.c1)
            continue;
        struct box b = { geom_x(g, m.c0) + ox, geom_y(g, m.r0) + oy, geom_x(g, m.c1 + 1) + ox, geom_y(g, m.r1 + 1) + oy };
        long fill = sh_style(s, m.r0, m.c0)->fill;
        if (b.x1 <= b.x0 || b.y1 <= b.y0)
            continue;
        l2d_fill_rect(c, b.x0, b.y0, b.x1 - b.x0 - (fill < 0 ? line : 0), b.y1 - b.y0 - (fill < 0 ? line : 0), 0xFF000000 | (fill < 0 ? 0xFFFFFF : (uint32_t)fill));
        draw_content(c, s, m.r0, m.c0, b, b.x0, b.x1, g->scale);
    }

    /* 4. Borders. */
    for (int i = r.r0; i <= r.r1; i++) {
        double top = geom_y(g, i) + oy, bottom = geom_y(g, i + 1) + oy;
        if (bottom <= top)
            continue;
        for (int j = r.c0; j <= r.c1; j++) {
            const ShStyle *st = sh_style(s, i, j);
            double l = geom_x(g, j) + ox, e = geom_x(g, j + 1) + ox;
            if (e <= l || !(st->border[0].line | st->border[1].line | st->border[2].line | st->border[3].line))
                continue;
            int in = sh_merged(s, i, j, &m);
            if (st->border[SH_LEFT].line && !(in && j > m.c0)) draw_border(c, &st->border[SH_LEFT], l, top, l, bottom, g->scale);
            if (st->border[SH_RIGHT].line && !(in && j < m.c1)) draw_border(c, &st->border[SH_RIGHT], e, top, e, bottom, g->scale);
            if (st->border[SH_TOP].line && !(in && i > m.r0)) draw_border(c, &st->border[SH_TOP], l, top, e, top, g->scale);
            if (st->border[SH_BOTTOM].line && !(in && i < m.r1)) draw_border(c, &st->border[SH_BOTTOM], l, bottom, e, bottom, g->scale);
        }
    }
    l2d_restore(c);
}
