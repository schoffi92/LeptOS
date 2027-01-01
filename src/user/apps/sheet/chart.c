/*
 * chart.c - charts drawn with liblept2d, on the screen and on paper.
 *
 * Marks are thin, lines and grid quiet; text is always dark, the colour is
 * beside it. Neighbours that touch have a gap of the paper between them.
 */
#include <math.h>

#include "app.h"

#define INK    0xFF1F1F1F
#define DIM    0xFF5F5F5F
#define RULE   0xFFE2E2E2
#define AXIS   0xFFA8A8A8
#define MOST   4000                     /* points of a series */

struct data { int n; double *v; uint8_t *has; };        /* a range's numbers */

struct plot {
    L2dCanvas *c;
    ShSheet *s;
    const ShChart *ch;
    double k;                           /* the scale: units in a point */
    double x0, y0, x1, y1;              /* where the marks go */
    double lo, hi, step;                /* the values' axis */
    struct data d[SH_SERIES], xs[SH_SERIES];
    int n, most;                        /* series; the longest one's points */
    char format[96];
};

static uint32_t color_of(const ShChart *ch, int i)
{
    long c = i < SH_SERIES && ch->series[i].color >= 0 ? ch->series[i].color : sh_chart_color(i);
    return 0xFF000000 | (uint32_t)c;
}

/* The cells of a range, as far as there is anything. */
static int area_of(ShSheet *own, const char *text, ShSheet **s, ShRange *r)
{
    int rows, cols;
    if (!*text || sh_parse_area(own, text, s, r) != 0)
        return -1;
    sh_used(*s, &rows, &cols);
    if (r->r1 >= rows && r->r1 > r->r0) r->r1 = imax(r->r0, rows - 1);
    if (r->c1 >= cols && r->c1 > r->c0) r->c1 = imax(r->c0, cols - 1);
    return 0;
}

static struct data numbers(ShSheet *own, const char *text)
{
    struct data d = { 0 };
    ShSheet *s;
    ShRange r;
    if (area_of(own, text, &s, &r) != 0)
        return d;
    long n = (long)(r.r1 - r.r0 + 1) * (r.c1 - r.c0 + 1);
    if (n > MOST) n = MOST;
    d.v = calloc((size_t)n, sizeof *d.v);
    d.has = calloc((size_t)n, 1);
    if (!d.v || !d.has)
        return d;
    for (int i = r.r0; i <= r.r1; i++)
        for (int j = r.c0; j <= r.c1 && d.n < n; j++, d.n++) {
            ShValue v = sh_value(s, i, j);
            d.has[d.n] = v.type == SH_NUMBER || v.type == SH_BOOL;
            d.v[d.n] = d.has[d.n] ? v.number : 0;
        }
    return d;
}

static void label_of(ShSheet *own, const char *text, int i, char *out, size_t n)
{
    ShSheet *s;
    ShRange r;
    snprintf(out, n, "%d", i + 1);
    if (area_of(own, text, &s, &r) != 0)
        return;
    int w = r.c1 - r.c0 + 1;
    *out = '\0';
    if (i / w <= r.r1 - r.r0)
        sh_shown(s, r.r0 + i / w, r.c0 + i % w, out, n, NULL);
}

static void name_of(ShSheet *own, const ShChart *ch, int i, char *out, size_t n)
{
    const char *t = ch->series[i].name;
    ShSheet *s;
    ShRange r;
    *out = '\0';
    if (*t == '"')
        snprintf(out, n, "%.*s", (int)strlen(t) - 2, t + 1);
    else if (*t && sh_parse_area(own, t, &s, &r) == 0)
        sh_shown(s, r.r0, r.c0, out, n, NULL);
    if (!*out)
        /* TRANSLATORS: in a chart: a row of numbers without a name */
        snprintf(out, n, _("Series %d"), i + 1);
}

/* ---- The axis ------------------------------------------------------------------------ */

static void nice(double lo, double hi, int ticks, double *from, double *to, double *step)
{
    /* All the same, or as good as (0.3 and 0.1+0.2): steps between them
       would be too small to count with. */
    double large = fmax(fabs(lo), fabs(hi));
    if (!(hi - lo > large * 1e-9))
        hi = lo + (large > 0 ? large : 1);
    double raw = (hi - lo) / ticks, p = pow(10, floor(log10(raw))), m = raw / p;
    *step = (m <= 1 ? 1 : m <= 2 ? 2 : m <= 2.5 ? 2.5 : m <= 5 ? 5 : 10) * p;
    *from = floor(lo / *step + 1e-9) * *step;
    *to = ceil(hi / *step - 1e-9) * *step;
}

/* From lo to hi by steps. */
#define TICKS(v, lo, hi, step) \
    for (int i_ = 0; i_ <= 500 && ((v) = (lo) + i_ * (step), (v) <= (hi) + (step) / 2); i_++)

static void tick_text(const struct plot *p, double v, double step, char *out, size_t n)
{
    char code[96];
    if (fabs(v) < step * 1e-6)
        v = 0;
    if (p->ch->stacked == SH_PERCENT && p->ch->type < SH_PIE_CHART) {
        sh_format(book, v, "0%", out, n, NULL);
        return;
    }
    snprintf(code, sizeof code, "%s", p->format);
    if (!*code) {
        int places = step >= 1 || step <= 0 ? 0 : (int)ceil(-log10(step) - 1e-9);
        if (fabs(p->hi) >= 1e10 || fabs(p->lo) >= 1e10 || places > 6)
            snprintf(code, sizeof code, "0.0E+0");
        else
            snprintf(code, sizeof code, "#,##0%s%.*s", places ? "." : "", places, "000000");
        if (step * pow(10, places) != floor(step * pow(10, places) + 1e-6) && places < 6 && places)
            snprintf(code, sizeof code, "#,##0.%.*s", places + 1, "0000000");
    }
    sh_format(book, v, code, out, n, NULL);
}

static double at_y(const struct plot *p, double v) { return p->y1 - (v - p->lo) / (p->hi - p->lo) * (p->y1 - p->y0); }
static double at_x(const struct plot *p, double v) { return p->x0 + (v - p->lo) / (p->hi - p->lo) * (p->x1 - p->x0); }

static void text(const struct plot *p, double x, double y, int align, double size, const char *s, uint32_t ink, int bold)
{
    draw_line(p->c, ui_font(bold), 0, size * p->k, x, y, align, s, ink);
}

/* s cut to a width, with "...". */
static void fitted(char *s, size_t n, double size, double room)
{
    size_t l = strlen(s);
    if (text_width(ui_font(0), size, s) <= room)
        return;
    while (l > 0) {
        do
            l--;
        while (l > 0 && ((unsigned char)s[l] & 0xC0) == 0x80);
        if (l + 4 < n) {
            strcpy(s + l, "\xE2\x80\xA6");
            if (text_width(ui_font(0), size, s) <= room)
                return;
        }
    }
}

/* The axis under or beside the marks, for labels: every k-th that fits. */
static void categories(const struct plot *p, int beside)
{
    char s[SH_SHOWN];
    const char *from = p->ch->series[0].labels;
    double band = ((beside ? p->y1 - p->y0 : p->x1 - p->x0) / (p->most ? p->most : 1)), widest = 0, size = 8 * p->k;
    for (int i = 0; i < p->most && i < 400; i++) {
        label_of(p->s, from, i, s, sizeof s);
        double w = text_width(ui_font(0), size, s);
        if (w > widest) widest = w;
    }
    double most = beside ? 0 : 90 * p->k;
    if (!beside && widest > most) widest = most;
    double needs = beside ? size * 1.3 : widest + size * 0.8;
    int every = (int)ceil(needs / band - 1e-6);
    if (every < 1) every = 1;
    for (int i = 0; i < p->most; i += every) {
        label_of(p->s, from, i, s, sizeof s);
        if (beside) {
            fitted(s, sizeof s, size, 110 * p->k);
            text(p, p->x0 - 5 * p->k, p->y0 + (i + 0.5) * band + size * 0.35, 1, 8, s, DIM, 0);
        } else {
            fitted(s, sizeof s, size, band * every > widest ? widest + 1 : widest);
            text(p, p->x0 + (i + 0.5) * band, p->y1 + size * 1.5, 0, 8, s, DIM, 0);
        }
    }
}

/* ---- The marks --------------------------------------------------------------------------- */

/* A bar from the baseline to its end, whose corners are round. */
static void a_bar(L2dCanvas *c, double x0, double y0, double x1, double y1, double r, int towards, uint32_t argb)
{
    double w = fabs(x1 - x0), h = fabs(y1 - y0), most = (towards < 2 ? w : h) / 2, along = towards < 2 ? h : w;
    if (w <= 0 || h <= 0)
        return;
    if (r > most) r = most;
    if (r > along) r = along;
    L2dPath *p = l2d_path_new();
    L2dPaint paint = l2d_color(argb);
    if (!p)
        return;
    if (x0 > x1) { double t = x0; x0 = x1; x1 = t; }
    if (y0 > y1) { double t = y0; y0 = y1; y1 = t; }
    double tl = towards == 0 || towards == 3 ? r : 0, tr = towards == 0 || towards == 2 ? r : 0, br = towards == 1 || towards == 2 ? r : 0, bl = towards == 1 || towards == 3 ? r : 0;
    l2d_path_move(p, x0 + tl, y0);
    l2d_path_line(p, x1 - tr, y0);
    if (tr > 0) l2d_path_quad(p, x1, y0, x1, y0 + tr);
    l2d_path_line(p, x1, y1 - br);
    if (br > 0) l2d_path_quad(p, x1, y1, x1 - br, y1);
    l2d_path_line(p, x0 + bl, y1);
    if (bl > 0) l2d_path_quad(p, x0, y1, x0, y1 - bl);
    l2d_path_line(p, x0, y0 + tl);
    if (tl > 0) l2d_path_quad(p, x0, y0, x0 + tl, y0);
    l2d_path_close(p);
    l2d_fill(c, p, L2D_NONZERO, &paint);
    l2d_path_free(p);
}

static double total(const struct plot *p, int i)        /* of a category, for percentages */
{
    double t = 0;
    for (int k = 0; k < p->n; k++)
        if (i < p->d[k].n)
            t += fabs(p->d[k].v[i]);
    return t > 0 ? t : 1;
}

static void bars(const struct plot *p, int beside)
{
    double band = (beside ? p->y1 - p->y0 : p->x1 - p->x0) / (p->most ? p->most : 1), gap = 1.5 * p->k;
    int together = p->ch->stacked ? 1 : p->n;
    double thick = (band * 0.72 - gap * (together - 1)) / together;
    if (thick > 36 * p->k) thick = 36 * p->k;
    if (thick < gap) thick = band * 0.8 / together, gap = 0;
    double all = thick * together + gap * (together - 1), zero = p->lo > 0 ? p->lo : p->hi < 0 ? p->hi : 0;
    for (int i = 0; i < p->most; i++) {
        double up = 0, down = 0, of = p->ch->stacked == SH_PERCENT ? total(p, i) : 1;
        for (int k = 0; k < p->n; k++) {
            if (i >= p->d[k].n || !p->d[k].has[i] || p->d[k].v[i] == 0)
                continue;
            double v = p->d[k].v[i] / of, from = zero, to = v;
            int last = 1;
            if (p->ch->stacked) {
                from = v >= 0 ? up : down;
                to = from + v;
                if (v >= 0) up = to;
                else down = to;
                for (int q = k + 1; q < p->n; q++)
                    if (i < p->d[q].n && (p->d[q].v[i] > 0) == (v > 0) && p->d[q].v[i] != 0)
                        last = 0;
            }
            double side = (beside ? p->y0 : p->x0) + band * i + (band - all) / 2 + (p->ch->stacked ? 0 : k * (thick + gap));
            double a = beside ? at_x(p, from) : at_y(p, from), b = beside ? at_x(p, to) : at_y(p, to), r = last ? 3 * p->k : 0;
            if (!last && fabs(b - a) > 2 * p->k)
                b += b > a ? -1.5 * p->k : 1.5 * p->k;  /* the paper shows between them */
            if (beside) a_bar(p->c, a, side, b, side + thick, r, b >= a ? 2 : 3, color_of(p->ch, k));
            else a_bar(p->c, side, a, side + thick, b, r, b <= a ? 0 : 1, color_of(p->ch, k));
        }
    }
}

static void lines(const struct plot *p, int areas)
{
    double band = (p->x1 - p->x0) / (p->most ? p->most : 1);
    double *below = calloc((size_t)p->most + 1, sizeof *below), *top = calloc((size_t)p->most + 1, sizeof *top);
    double zero = p->lo > 0 ? p->lo : p->hi < 0 ? p->hi : 0;
    for (int k = 0; below && top && k < p->n; k++) {
        L2dPath *line = l2d_path_new(), *fill = l2d_path_new();
        int down = 0, points = 0;
        double lx = 0, ly = 0;
        for (int i = 0; line && fill && i < p->most; i++) {
            int has = i < p->d[k].n && p->d[k].has[i];
            double v = has ? p->d[k].v[i] : 0;
            if (p->ch->stacked) {
                v = v / (p->ch->stacked == SH_PERCENT ? total(p, i) : 1) + below[i];
                has = 1;
            }
            top[i] = v;
            double x = p->x0 + (i + 0.5) * band, y = at_y(p, v);
            if (!has) {                 /* a gap */
                down = 0;
                continue;
            }
            if (down) l2d_path_line(line, x, y);
            else l2d_path_move(line, x, y);
            down = 1;
            lx = x;
            ly = y;
            points++;
        }
        if (line && fill && areas && points) {
            for (int i = 0; i < p->most; i++) {
                double x = p->x0 + (i + 0.5) * band;
                if (i) l2d_path_line(fill, x, at_y(p, top[i]));
                else l2d_path_move(fill, x, at_y(p, top[i]));
            }
            for (int i = p->most - 1; i >= 0; i--)
                l2d_path_line(fill, p->x0 + (i + 0.5) * band, at_y(p, p->ch->stacked ? below[i] : zero));
            l2d_path_close(fill);
            L2dPaint wash = l2d_color((color_of(p->ch, k) & 0xFFFFFF) | (p->ch->stacked ? 0xD0000000u : 0x30000000u));
            l2d_fill(p->c, fill, L2D_NONZERO, &wash);
        }
        if (line && points) {
            L2dPaint paint = l2d_color(p->ch->stacked && areas ? 0xFFFFFFFF : color_of(p->ch, k));
            L2dStroke how = { .width = 1.6 * p->k, .cap = L2D_ROUND_CAP, .join = L2D_ROUND_JOIN };
            l2d_stroke(p->c, line, &how, &paint);
        }
        if (points == 1 && line) {
            l2d_path_reset(line);
            l2d_path_ellipse(line, lx, ly, 3 * p->k, 3 * p->k);
            L2dPaint paint = l2d_color(color_of(p->ch, k));
            l2d_fill(p->c, line, L2D_NONZERO, &paint);
        }
        l2d_path_free(line);
        l2d_path_free(fill);
        if (p->ch->stacked)
            memcpy(below, top, (size_t)p->most * sizeof *below);
    }
    free(below);
    free(top);
}

static void dots(const struct plot *p, double lo, double hi)
{
    L2dPath *q = l2d_path_new();
    for (int k = 0; q && k < p->n; k++) {
        L2dPaint paint = l2d_color(color_of(p->ch, k)), ring = l2d_color(0xFFFFFFFF);
        for (int i = 0; i < p->d[k].n; i++) {
            double x = p->xs[k].n ? (i < p->xs[k].n && p->xs[k].has[i] ? p->xs[k].v[i] : NAN) : i + 1;
            if (!p->d[k].has[i] || x != x)
                continue;
            double px = p->x0 + (x - lo) / (hi - lo) * (p->x1 - p->x0), py = at_y(p, p->d[k].v[i]);
            for (int r = 0; r < 2; r++) {
                l2d_path_reset(q);
                l2d_path_ellipse(q, px, py, (r ? 3 : 4) * p->k, (r ? 3 : 4) * p->k);
                l2d_fill(p->c, q, L2D_NONZERO, r ? &paint : &ring);
            }
        }
    }
    l2d_path_free(q);
}

/* Slices past the eighth have no colour of their own left: grays. */
static uint32_t slice_color(int i)
{
    static const uint32_t grays[] = { 0xFF8A8A8A, 0xFFB4B4B4, 0xFF6A6A6A };
    return i < 8 ? 0xFF000000 | (uint32_t)sh_chart_color(i) : grays[i % 3];
}

static void pie(const struct plot *p)
{
    const struct data *d = &p->d[0];
    double all = 0, from = -M_PI / 2, w = p->x1 - p->x0, h = p->y1 - p->y0, r = (w < h ? w : h) / 2, cx = (p->x0 + p->x1) / 2, cy = (p->y0 + p->y1) / 2;
    for (int i = 0; i < d->n; i++)
        if (d->v[i] > 0)
            all += d->v[i];
    if (all <= 0 || r <= 0)
        return;
    for (int i = 0; i < d->n; i++) {
        if (d->v[i] <= 0)
            continue;
        double turn = d->v[i] / all * 2 * M_PI;
        L2dPath *q = l2d_path_new();
        if (!q)
            return;
        if (turn > 2 * M_PI - 1e-9) {
            l2d_path_ellipse(q, cx, cy, r, r);
        } else {
            int parts = (int)ceil(turn / (M_PI / 4));
            double a = turn / parts, t = 4.0 / 3 * tan(a / 4);
            l2d_path_move(q, cx, cy);
            l2d_path_line(q, cx + r * cos(from), cy + r * sin(from));
            for (int k = 0; k < parts; k++) {
                double u = from + k * a, v = u + a;
                l2d_path_cubic(q, cx + r * (cos(u) - t * sin(u)), cy + r * (sin(u) + t * cos(u)), cx + r * (cos(v) + t * sin(v)), cy + r * (sin(v) - t * cos(v)),
                               cx + r * cos(v), cy + r * sin(v));
            }
            l2d_path_close(q);
        }
        uint32_t color = slice_color(i);
        L2dPaint paint = l2d_color(color), white = l2d_color(0xFFFFFFFF);
        L2dStroke how = { .width = 1.5 * p->k, .join = L2D_ROUND_JOIN };
        l2d_fill(p->c, q, L2D_NONZERO, &paint);
        l2d_stroke(p->c, q, &how, &white);
        l2d_path_free(q);
        char s[20];
        snprintf(s, sizeof s, "%.0f%%", d->v[i] / all * 100);
        double mid = from + turn / 2;
        if (turn * r * 0.7 > 26 * p->k) {
            double light = 0.3 * (color >> 16 & 255) + 0.59 * (color >> 8 & 255) + 0.11 * (color & 255);
            text(p, cx + r * 0.7 * cos(mid), cy + r * 0.7 * sin(mid) + 3 * p->k, 0, 8.5, s, light > 150 ? INK : 0xFFFFFFFF, 1);
        }
        from += turn;
    }
}

/* ---- All of it ----------------------------------------------------------------------------------- */

void draw_chart(L2dCanvas *c, ShSheet *s, const ShChart *ch, double x, double y, double scale)
{
    struct plot p = { .c = c, .s = s, .ch = ch, .k = scale, .n = ch->n };
    double k = scale, w = ch->width * k, h = ch->height * k;
    int beside = ch->type == SH_BARS_CHART, is_pie = ch->type == SH_PIE_CHART, scatter = ch->type == SH_SCATTER_CHART;
    char t[SH_SHOWN];
    l2d_save(c);
    l2d_clip_rect(c, x, y, w, h);
    l2d_fill_rect(c, x, y, w, h, 0xFFC8C8C8);
    l2d_fill_rect(c, x + 1, y + 1, w - 2, h - 2, 0xFFFFFFFF);

    ShSheet *own;
    ShRange r;
    if (ch->n && area_of(s, ch->series[0].values, &own, &r) == 0) {
        for (int i = r.r0; i <= r.r1 && i < r.r0 + 5 && !*p.format; i++)
            if (sh_value(own, i, r.c0).type == SH_NUMBER)
                snprintf(p.format, sizeof p.format, "%s", sh_style(own, i, r.c0)->format);
    }
    double lo = INFINITY, hi = -INFINITY, xlo = INFINITY, xhi = -INFINITY;
    for (int i = 0; i < p.n; i++) {
        p.d[i] = numbers(s, ch->series[i].values);
        if (scatter) {
            p.xs[i] = numbers(s, ch->series[i].labels);
            for (int j = 0; j < p.d[i].n; j++) {
                double v = p.xs[i].n ? (j < p.xs[i].n && p.xs[i].has[j] ? p.xs[i].v[j] : NAN) : j + 1;
                if (v < xlo) xlo = v;
                if (v > xhi) xhi = v;
            }
        }
        if (p.d[i].n > p.most)
            p.most = p.d[i].n;
    }
    for (int j = 0; j < p.most; j++) {
        double up = 0, down = 0, of = ch->stacked == SH_PERCENT ? total(&p, j) : 1;
        for (int i = 0; i < p.n; i++) {
            if (j >= p.d[i].n || !p.d[i].has[j])
                continue;
            double v = p.d[i].v[j] / of;
            if (ch->stacked && !scatter) {
                if (v >= 0) up += v;
                else down += v;
                v = v >= 0 ? up : down;
            }
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    }

    double left = x + 10 * k, right = x + w - 12 * k, top = y + 10 * k, bottom = y + h - 8 * k;
    if (*ch->title) {
        snprintf(t, sizeof t, "%s", ch->title);
        fitted(t, sizeof t, 12.5 * k, w - 20 * k);
        text(&p, x + w / 2, top + 10 * k, 0, 11.5, t, INK, 1);
        top += 20 * k;
    }
    /* The legend, on the right. */
    int entries = is_pie ? p.d[0].n : p.n;
    if (ch->legend && entries) {
        double widest = 0, most = w * 0.32;
        int fits = (int)((bottom - top) / (13 * k));
        if (entries > fits) entries = fits;
        for (int i = 0; i < entries; i++) {
            if (is_pie) label_of(s, ch->series[0].labels, i, t, sizeof t);
            else name_of(s, ch, i, t, sizeof t);
            double is = text_width(ui_font(0), 8.5 * k, t);
            if (is > widest) widest = is;
        }
        if (widest > most) widest = most;
        double lx = right - widest, ly = (top + bottom) / 2 - entries * 13 * k / 2;
        for (int i = 0; i < entries; i++) {
            if (is_pie) label_of(s, ch->series[0].labels, i, t, sizeof t);
            else name_of(s, ch, i, t, sizeof t);
            fitted(t, sizeof t, 8.5 * k, widest + 1);
            double cy = ly + (i + 0.5) * 13 * k;
            uint32_t color = is_pie ? slice_color(i) : color_of(ch, i);
            if (ch->type == SH_LINE_CHART) l2d_line(c, lx - 14 * k, cy, lx - 4 * k, cy, 2 * k, color);
            else a_bar(c, lx - 12 * k, cy + 4 * k, lx - 4 * k, cy - 4 * k, 2 * k, 0, color);
            text(&p, lx, cy + 3 * k, -1, 8.5, t, INK, 0);
        }
        right = lx - 22 * k;
    }
    if (!(hi >= lo)) {                  /* no numbers */
        text(&p, (left + right) / 2, (top + bottom) / 2, 0, 9, _("No numbers to show"), DIM, 0);
        goto done;
    }
    if (is_pie) {
        p.x0 = left, p.x1 = right, p.y0 = top + 4 * k, p.y1 = bottom - 4 * k;
        pie(&p);
        goto done;
    }
    /* Bars and areas grow from 0; lines and dots may leave it out. */
    int from_zero = ch->type != SH_LINE_CHART && !scatter;
    if (from_zero || (lo > 0 && lo < hi * 0.6)) { if (lo > 0) lo = 0; }
    if (from_zero || (hi < 0 && hi > lo * 0.6)) { if (hi < 0) hi = 0; }
    nice(lo, hi, imax(2, (int)((beside ? right - left : bottom - top) / ((beside ? 60 : 32) * k))), &p.lo, &p.hi, &p.step);
    if (ch->stacked == SH_PERCENT && p.hi > 1) p.hi = 1;

    if (*ch->ytitle) {
        L2dMatrix m = l2d_multiply(l2d_rotation(-M_PI / 2), l2d_translation(left + 8 * k, (top + bottom) / 2));
        if (beside) {
            text(&p, (left + right) / 2, bottom - 1 * k, 0, 8.5, ch->ytitle, DIM, 0);
            bottom -= 13 * k;
        } else {
            l2d_save(c);
            l2d_transform(c, m);
            text(&p, 0, 0, 0, 8.5, ch->ytitle, DIM, 0);
            l2d_restore(c);
            left += 14 * k;
        }
    }
    if (*ch->xtitle) {
        if (beside) {
            L2dMatrix m = l2d_multiply(l2d_rotation(-M_PI / 2), l2d_translation(left + 8 * k, (top + bottom) / 2));
            l2d_save(c);
            l2d_transform(c, m);
            text(&p, 0, 0, 0, 8.5, ch->xtitle, DIM, 0);
            l2d_restore(c);
            left += 14 * k;
        } else {
            text(&p, (left + right) / 2, bottom - 1 * k, 0, 8.5, ch->xtitle, DIM, 0);
            bottom -= 13 * k;
        }
    }
    /* Room for the numbers, or for the names of the bars. */
    double widest = 0;
    if (beside) {
        for (int i = 0; i < p.most && i < 400; i++) {
            label_of(s, ch->series[0].labels, i, t, sizeof t);
            double is = text_width(ui_font(0), 8 * k, t);
            if (is > widest) widest = is;
        }
        if (widest > 110 * k) widest = 110 * k;
    } else {
        double v;
        TICKS(v, p.lo, p.hi, p.step) {
            tick_text(&p, v, p.step, t, sizeof t);
            double is = text_width(ui_font(0), 8 * k, t);
            if (is > widest) widest = is;
        }
    }
    p.x0 = left + widest + 6 * k, p.x1 = right, p.y0 = top + 4 * k, p.y1 = bottom - 14 * k;
    if (p.x1 - p.x0 < 10 * k || p.y1 - p.y0 < 10 * k)
        goto done;
    double thin = k * 0.6 < 1 ? 1 : k * 0.6;
    double v;
    TICKS(v, p.lo, p.hi, p.step) {
        int zero = fabs(v) < p.step * 1e-6;
        tick_text(&p, v, p.step, t, sizeof t);
        if (beside) {
            l2d_fill_rect(c, floor(at_x(&p, v)), p.y0, thin, p.y1 - p.y0, zero ? AXIS : RULE);
            text(&p, at_x(&p, v), p.y1 + 11 * k, 0, 8, t, DIM, 0);
        } else {
            l2d_fill_rect(c, p.x0, floor(at_y(&p, v)), p.x1 - p.x0, thin, zero ? AXIS : RULE);
            text(&p, p.x0 - 5 * k, at_y(&p, v) + 3 * k, 1, 8, t, DIM, 0);
        }
    }
    if (scatter) {
        double a, b, step;
        if (xlo > 0 && xlo < xhi * 0.6) xlo = 0;
        nice(xlo, xhi, imax(2, (int)((p.x1 - p.x0) / (55 * k))), &a, &b, &step);
        struct plot q = p;
        ShSheet *of;
        *q.format = '\0';
        if (area_of(s, ch->series[0].labels, &of, &r) == 0 && sh_value(of, r.r1, r.c0).type == SH_NUMBER)
            snprintf(q.format, sizeof q.format, "%s", sh_style(of, r.r1, r.c0)->format);
        q.lo = a, q.hi = b;
        TICKS(v, a, b, step) {
            double px = p.x0 + (v - a) / (b - a) * (p.x1 - p.x0);
            l2d_fill_rect(c, floor(px), p.y0, thin, p.y1 - p.y0, fabs(v) < step * 1e-6 ? AXIS : RULE);
            tick_text(&q, v, step, t, sizeof t);
            text(&p, px, p.y1 + 11 * k, 0, 8, t, DIM, 0);
        }
        dots(&p, a, b);
    } else {
        categories(&p, beside);
        if (ch->type == SH_LINE_CHART || ch->type == SH_AREA_CHART) lines(&p, ch->type == SH_AREA_CHART);
        else bars(&p, beside);
    }
done:
    for (int i = 0; i < p.n; i++) {
        free(p.d[i].v);
        free(p.d[i].has);
        free(p.xs[i].v);
        free(p.xs[i].has);
    }
    l2d_restore(c);
}
