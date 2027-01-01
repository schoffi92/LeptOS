/*
 * layout.c - the text, its lines, drawing it and finding places in it.
 *
 * tl_add only collects bytes and styles. The first tl_layout after that
 * decodes them: each character gets its font (another one if the style's
 * has not got it), its glyph and its width; that is kept, so setting the
 * text again to another width is quick. Lines are filled one after the
 * other with as much as fits.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "tl_internal.h"

#define OBJECT 0xFFFC
#define SHY    0xAD
#define SLANT  0.2                      /* a made-up italic leans 1 in 5 */
#define BOLDER 0.035                    /* a made-up bold is drawn twice, this far apart */

struct style { TlStyle s; char *family, *lang, *link; };
struct object { size_t at; double w, above, below; TlDraw draw; void *data; };

struct item {                           /* a character */
    uint32_t ch, byte;
    L2dFont *font;
    int glyph;                          /* -1: nothing to draw */
    uint16_t style;
    uint8_t brk, fake;                  /* tl_breaks: before it */
    uint32_t leader;                    /* of a tab: the character that fills it */
    float width, x;                     /* x: from the text's left edge, once set */
};

struct line { TlLine l; int from, to; };

struct TlText {
    TlFonts *fonts;
    char *s;
    size_t len, cap;
    struct style *styles;               /* the first: tl_new's */
    int nstyles, capstyles;
    struct { size_t from; int style; } *spans;          /* styles by where they begin */
    int nspans, capspans;
    struct object *objects;
    int nobjects, capobjects;
    struct item *items;                 /* made from the above by prepare() */
    int nitems, prepared, failed;
    struct line *lines;
    int nlines, caplines;
    double height;
};

/* Room for one more of n in v; 0, or -1 (and t->failed). */
static int room(TlText *t, void **v, int n, int *cap, size_t size)
{
    if (n < *cap)
        return 0;
    int c = *cap ? *cap * 2 : 8;
    void *p = realloc(*v, (size_t)c * size);
    if (!p) {
        t->failed = 1;
        return -1;
    }
    *v = p;
    *cap = c;
    return 0;
}

static char *copy(const char *s) { return s ? strdup(s) : NULL; }
static int same(const char *a, const char *b) { return a == b || (a && b && !strcmp(a, b)); }

/* The style's number: that of an equal one, or a new one. */
static int style_number(TlText *t, const TlStyle *s)
{
    if (!s)
        return 0;
    for (int i = t->nstyles; i-- > 0;) {
        const struct style *a = &t->styles[i];
        TlStyle k = *s;
        if (!same(a->family, s->family) || !same(a->lang, s->lang) || !same(a->link, s->link))
            continue;
        if (k.size == a->s.size && k.bold == a->s.bold && k.italic == a->s.italic && k.underline == a->s.underline &&
            k.strike == a->s.strike && k.color == a->s.color && k.background == a->s.background &&
            k.rise == a->s.rise && k.spacing == a->s.spacing)
            return i;
    }
    if (t->nstyles == 65535 || room(t, (void **)&t->styles, t->nstyles, &t->capstyles, sizeof *t->styles) != 0)
        return 0;
    struct style *a = &t->styles[t->nstyles];
    *a = (struct style){ *s, copy(s->family), copy(s->lang), copy(s->link) };
    return t->nstyles++;
}

static double size_of(const struct style *s) { return s->s.size > 0 ? s->s.size : 12; }

TlText *tl_new(TlFonts *fonts, const TlStyle *style)
{
    static const TlStyle plain = { .color = 0xFF000000 };
    TlText *t = calloc(1, sizeof *t);
    if (!t)
        return NULL;
    t->fonts = fonts;
    style_number(t, style ? style : &plain);
    if (!t->nstyles || !(t->s = calloc(1, t->cap = 64))) {
        tl_free(t);
        return NULL;
    }
    return t;
}

void tl_free(TlText *t)
{
    if (!t)
        return;
    for (int i = 0; i < t->nstyles; i++) {
        free(t->styles[i].family);
        free(t->styles[i].lang);
        free(t->styles[i].link);
    }
    free(t->styles);
    free(t->spans);
    free(t->objects);
    free(t->items);
    free(t->lines);
    free(t->s);
    free(t);
}

static void add(TlText *t, const char *s, size_t n, const TlStyle *style)
{
    int k = style_number(t, style);
    if (!n)
        return;
    if (t->len + n + 1 > t->cap) {
        size_t cap = t->cap;
        while (cap < t->len + n + 1)
            cap *= 2;
        char *p = cap < UINT32_MAX ? realloc(t->s, cap) : NULL;
        if (!p) {
            t->failed = 1;
            return;
        }
        t->s = p;
        t->cap = cap;
    }
    if (!t->nspans || t->spans[t->nspans - 1].style != k) {
        if (room(t, (void **)&t->spans, t->nspans, &t->capspans, sizeof *t->spans) != 0)
            return;
        t->spans[t->nspans].from = t->len;
        t->spans[t->nspans++].style = k;
    }
    memcpy(t->s + t->len, s, n);
    t->len += n;
    t->s[t->len] = '\0';
    t->prepared = 0;
}

void tl_add(TlText *t, const char *utf8, const TlStyle *style)
{
    add(t, utf8, strlen(utf8), style);
}

void tl_add_object(TlText *t, double width, double above, double below, TlDraw draw, void *data)
{
    if (room(t, (void **)&t->objects, t->nobjects, &t->capobjects, sizeof *t->objects) != 0)
        return;
    t->objects[t->nobjects++] = (struct object){ t->len, width, above, below, draw, data };
    add(t, "\xEF\xBF\xBC", 3, NULL);
}

const char *tl_string(const TlText *t, size_t *length)
{
    if (length)
        *length = t->len;
    return t->s;
}

int tl_error(const TlText *t) { return !t || t->failed; }

/* ---- Characters ---------------------------------------------------------------- */

/* Shown as nothing at all. */
static int invisible(uint32_t c)
{
    return c < 0x20 || (c >= 0x7F && c < 0xA0) || c == SHY || (c >= 0x200B && c <= 0x200F) ||
           (c >= 0x2028 && c <= 0x202E) || (c >= 0x2060 && c <= 0x2064) || (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF;
}

static int ends_line(uint32_t c) { return (c >= 0x0A && c <= 0x0D) || c == 0x85 || c == 0x2028 || c == 0x2029; }
static int is_blank(uint32_t c) { return c == ' ' || c == '\t' || ends_line(c) || c == 0x200B; }

/* Finds the same glyph again quickly: most text is of few characters. */
struct seen { uint32_t ch; L2dFont *in, *font; int glyph; double advance; uint8_t fake; };

static int prepare(TlText *t)
{
    if (t->prepared)
        return 0;
    free(t->items);
    t->nitems = 0;
    t->items = malloc((t->len + 1) * sizeof *t->items);
    uint32_t *ch = malloc((t->len + 1) * sizeof *ch);
    uint8_t *brk = malloc(t->len + 1);
    struct seen *seen = calloc(256, sizeof *seen);
    if (!t->items || !ch || !brk || !seen) {
        free(ch);
        free(brk);
        free(seen);
        t->failed = 1;
        return -1;
    }
    size_t n = 0;
    int k, span = 0, object = 0, last_style = -1, fake = 0;
    L2dFont *font = NULL;
    for (size_t i = 0; i < t->len; i += (size_t)k, n++) {
        ch[n] = tl_decode(t->s + i, t->s + t->len, &k);
        t->items[n].byte = (uint32_t)i;
    }
    tl_break_classes(ch, n, brk);
    for (size_t i = 0; i < n; i++) {
        struct item *a = &t->items[i];
        while (span + 1 < t->nspans && t->spans[span + 1].from <= a->byte)
            span++;
        int sn = t->spans[span].style;
        const struct style *st = &t->styles[sn];
        if (sn != last_style)
            font = tl_fonts_find(t->fonts, st->family, st->s.bold, st->s.italic, &fake);
        last_style = sn;
        a->ch = ch[i];
        a->style = (uint16_t)sn;
        a->brk = brk[i];
        a->fake = (uint8_t)fake;
        a->font = font;
        a->glyph = -1;
        a->width = a->x = 0;
        a->leader = 0;
        if (a->ch == OBJECT && object < t->nobjects && t->objects[object].at == a->byte) {
            a->font = NULL;             /* the mark of an object; its number: */
            a->glyph = object;
            a->width = (float)t->objects[object++].w;
            continue;
        }
        if (!font || invisible(a->ch))
            continue;
        struct seen *q = &seen[(a->ch ^ a->ch >> 8) & 255];
        if (q->in != font || q->ch != a->ch) {
            int f = fake;
            *q = (struct seen){ .ch = a->ch, .in = font, .font = font, .glyph = l2d_font_glyph(font, a->ch) };
            if (!q->glyph && a->ch != ' ') {
                L2dFont *b = tl_fonts_fallback(t->fonts, a->ch, st->s.bold, st->s.italic, &f);
                if (b) {
                    q->font = b;
                    q->glyph = l2d_font_glyph(b, a->ch);
                }
            }
            q->fake = (uint8_t)f;
            q->advance = l2d_font_advance(q->font, q->glyph);
        }
        a->font = q->font;
        a->fake = q->fake;
        a->glyph = q->glyph;
        a->width = (float)(q->advance * size_of(st) + st->s.spacing);
        if (tl_is_mark(a->ch))
            a->width = 0;
        struct item *b = i ? a - 1 : a;
        if (i && b->font == a->font && b->style == a->style && b->glyph > 0)
            b->width += (float)(l2d_font_kerning(a->font, b->glyph, a->glyph) * size_of(st));
    }
    t->nitems = (int)n;
    free(ch);
    free(brk);
    free(seen);
    t->prepared = 1;
    return 0;
}

/* ---- Lines ----------------------------------------------------------------------- */

struct setting { const TlFormat *f; double width; };    /* what tl_layout was given */

/* The part of a tab's segment the stop aligns: its width up to the next tab
   or the end (of the text, or `end`); to the decimal point for that kind. */
static double after_tab(const TlText *t, int i, int kind)
{
    double w = 0, blanks = 0;
    for (i++; i < t->nitems; i++) {
        const struct item *a = &t->items[i];
        if (a->ch == '\t' || ends_line(a->ch) || (kind == TL_TAB_DECIMAL && (a->ch == '.' || a->ch == ',')))
            break;
        blanks = a->ch == ' ' ? blanks + a->width : 0;
        w += a->width;
    }
    w -= blanks;
    return kind == TL_TAB_CENTER ? w / 2 : w;
}

/* The width of a tab at x (from the text's left edge). */
static double tab_width(TlText *t, const TlFormat *f, int i, double x)
{
    t->items[i].leader = 0;
    for (int k = 0; k < f->ntabs; k++) {
        if (f->tabs[k].at <= x + 0.01)
            continue;
        double w = f->tabs[k].at - x;
        t->items[i].leader = f->tabs[k].leader;
        if (f->tabs[k].kind != TL_TAB_LEFT)
            w -= after_tab(t, i, f->tabs[k].kind);
        return w > 0 ? w : 0;
    }
    double every = f->tab_every > 0 ? f->tab_every : 36;
    return (floor((x + 0.01) / every) + 1) * every - x;
}

/* The hyphen a line is given at item i: its width. */
static double hyphen_width(const TlText *t, int i)
{
    const struct item *a = &t->items[i];
    if (!a->font)
        return 0;
    return l2d_font_advance(a->font, l2d_font_glyph(a->font, '-')) * size_of(&t->styles[a->style]);
}

static int is_letter(uint32_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= 0xC0 && c < 0x250 && c != 0xD7 && c != 0xF7) ||
           (c >= 0x370 && c < 0x530) || c == 0x2019;
}

/* The word around item `over`, the first that does not fit, divided: the
   first item of the next line, or -1. x: where item from is. */
static int divide(const TlText *t, int from, int over, double x, double limit)
{
    const char *lang = t->styles[t->items[over].style].lang;
    int a = over, b = over;
    uint8_t at[512];
    if (!lang || !is_letter(t->items[over].ch))
        return -1;
    while (a > from && is_letter(t->items[a - 1].ch))
        a--;
    while (b < t->nitems && is_letter(t->items[b].ch))
        b++;
    size_t start = t->items[a].byte, end = b < t->nitems ? t->items[b].byte : t->len;
    if (end - start > sizeof at || tl_hyphenate(lang, t->s + start, end - start, at) != 0)
        return -1;
    int found = -1;
    for (int i = from; i <= over; i++) {
        if (i > a && at[t->items[i].byte - start] && x + hyphen_width(t, i - 1) <= limit)
            found = i;
        x += t->items[i].width;
    }
    return found;
}

/* Fill a line from item `from`: the first item of the next. *hyphen: it
   ends with one. */
static int fill_line(TlText *t, const struct setting *g, int from, double x0, double limit, int *hyphen)
{
    double x = x0;
    int good = -1, good_hyphen = 0, i;
    *hyphen = 0;
    for (i = from; i < t->nitems; i++) {
        struct item *a = &t->items[i];
        if (i > from) {
            if (a->brk == 2)
                return i;
            if (a->brk) {
                int shy = t->items[i - 1].ch == SHY;
                if (!shy || x + hyphen_width(t, i - 1) <= limit) {
                    good = i;
                    good_hyphen = shy;
                }
            }
        }
        if (a->ch == '\t')
            a->width = (float)tab_width(t, g->f, i, x);
        if (x + a->width > limit + 0.01 && !is_blank(a->ch) && a->width > 0 && i > from)
            break;
        x += a->width;
    }
    if (i == t->nitems)
        return i;
    int cut = divide(t, from, i, x0, limit);
    if (cut > good) {
        *hyphen = 1;
        return cut;
    }
    if (good > 0) {
        *hyphen = good_hyphen;
        return good;
    }
    while (i > from + 1 && t->items[i].width == 0)      /* a mark stays with its letter */
        i--;
    return i;                           /* a part longer than the line: cut anywhere */
}

/* Give items from..to their places on a line, and the line its measures. */
static void place(TlText *t, const struct setting *g, struct line *l, double y, double x0, double limit, int last)
{
    const TlFormat *f = g->f;
    int end = l->to, blanks = 0, tab = l->from;
    double x = x0, above = 0, below = 0, gap = 0, deep = 0;     /* deep: below, had nothing been moved */
    while (end > l->from && is_blank(t->items[end - 1].ch) && t->items[end - 1].ch != '\t')
        end--;
    for (int i = l->from; i < l->to; i++) {
        struct item *a = &t->items[i];
        const struct style *st = &t->styles[a->style];
        L2dFontMetrics m;
        a->x = (float)x;
        if (i < end) {
            x += a->width;
            if (a->ch == ' ' || a->ch == 0xA0)
                blanks++;
            if (a->ch == '\t') {
                blanks = 0;             /* what is before a tab stays where it is */
                tab = i + 1;
            }
        }
        if (!a->font && a->glyph >= 0) {
            above = fmax(above, t->objects[a->glyph].above + st->s.rise);
            below = fmax(below, t->objects[a->glyph].below - st->s.rise);
        } else if (a->font && (i == l->from || a[-1].font != a->font || a[-1].style != a->style)) {
            l2d_font_metrics(a->font, &m);
            above = fmax(above, m.ascent * size_of(st) + st->s.rise);
            below = fmax(below, m.descent * size_of(st) - st->s.rise);
            deep = fmax(deep, m.descent * size_of(st));
            gap = fmax(gap, m.line_gap * size_of(st));
        }
    }
    if (l->from == l->to && t->nstyles) {               /* an empty line is as high as its letters */
        const struct style *st = &t->styles[l->from < t->nitems ? t->items[l->from].style
                                            : t->nitems ? t->items[t->nitems - 1].style : 0];
        L2dFont *font = tl_fonts_find(t->fonts, st->family, st->s.bold, st->s.italic, NULL);
        L2dFontMetrics m = { .ascent = 1, .descent = 0.25 };
        if (font)
            l2d_font_metrics(font, &m);
        above = m.ascent * size_of(st);
        below = deep = m.descent * size_of(st);
        gap = m.line_gap * size_of(st);
    }
    double hyphen = l->l.hyphen && end > l->from ? hyphen_width(t, end - 1) : 0;
    double rest = limit - x - hyphen, shift = 0;
    if (g->width > 0 && rest > 0) {
        if (f->align == TL_RIGHT)
            shift = rest;
        else if (f->align == TL_CENTER)
            shift = rest / 2;
    }
    if (f->align == TL_JUSTIFY && !last && blanks && rest > 0) {
        double each = rest / blanks, moved = 0;
        for (int i = tab; i < l->to; i++) {
            struct item *a = &t->items[i];
            a->x += (float)moved;
            if (i < end && (a->ch == ' ' || a->ch == 0xA0))
                moved += each;
        }
        x += rest;
    }
    for (int i = l->from; shift > 0 && i < l->to; i++)
        t->items[i].x += (float)shift;
    double natural = (above + below + gap) * (f->line_factor > 0 ? f->line_factor : 1), h = natural;
    if (f->line_height > 0 && (f->line_exact || h < f->line_height))
        h = f->line_height;
    l->l.start = l->from < t->nitems ? t->items[l->from].byte : t->len;
    l->l.end = l->to < t->nitems ? t->items[l->to].byte : t->len;
    l->l.x = x0 + shift;
    l->l.y = y;
    l->l.width = x - x0 + hyphen;
    l->l.height = h;
    l->l.baseline = y + h - (f->line_exact ? deep : below + gap / 2);   /* what is added goes above the letters */
}

int tl_layout(TlText *t, const TlFormat *format, double width)
{
    static const TlFormat plain;
    struct setting g = { format ? format : &plain, width };
    const TlFormat *f = g.f;
    t->nlines = 0;
    t->height = 0;
    if (prepare(t) != 0)
        t->nitems = 0;
    int from = 0, more;
    do {
        if (room(t, (void **)&t->lines, t->nlines, &t->caplines, sizeof *t->lines) != 0)
            break;
        struct line *l = &t->lines[t->nlines++];
        double x0 = f->left + (from == 0 ? f->first : 0), limit = width - f->right;
        memset(l, 0, sizeof *l);
        if (f->around) {
            const struct style *st = &t->styles[from < t->nitems ? t->items[from].style : 0];
            double left = 0, right = 0;
            f->around(f->around_data, &t->height, fmax(size_of(st) * 1.2, f->line_height), &left, &right);
            x0 += left;
            limit -= right;
        }
        l->from = from;
        l->to = fill_line(t, &g, from, x0, limit, &l->l.hyphen);
        int hard = l->to == t->nitems || t->items[l->to].brk == 2;
        place(t, &g, l, t->height, x0, limit, hard);
        t->height += l->l.height;
        /* After a last '\n' there is one more, empty line. */
        more = l->to < t->nitems || (l->to > from && ends_line(t->items[l->to - 1].ch));
        from = l->to;
    } while (more);
    return t->nlines;
}

const TlLine *tl_line(const TlText *t, int i) { return i >= 0 && i < t->nlines ? &t->lines[i].l : NULL; }
double tl_height(const TlText *t) { return t->height; }

void tl_natural_width(TlText *t, double *most, double *least)
{
    double line = 0, part = 0, blanks = 0, widest = 0, longest = 0;
    if (prepare(t) != 0)
        t->nitems = 0;
    for (int i = 0; i < t->nitems; i++) {
        const struct item *a = &t->items[i];
        if (a->brk)
            part = 0;
        if (a->brk == 2)
            line = blanks = 0;
        double w = a->ch == '\t' ? 36 : a->width;
        if (is_blank(a->ch)) {
            blanks += w;
            continue;
        }
        line += blanks + w;
        part += w;
        blanks = 0;
        widest = fmax(widest, line);
        longest = fmax(longest, part);
    }
    if (most)
        *most = widest;
    if (least)
        *least = longest;
}

/* ---- Drawing ------------------------------------------------------------------------ */

/* Items with one style and font, i up to n: their glyphs. */
static void draw_run(const TlText *t, L2dCanvas *c, double x, double base, int i, int n, int hyphen)
{
    const struct item *a = &t->items[i];
    const struct style *st = &t->styles[a->style];
    double size = size_of(st);
    L2dPaint paint = l2d_color(st->s.color);
    L2dGlyph g[128];
    int k = 0;
    l2d_save(c);
    if (a->fake & TL_FAKE_ITALIC)
        l2d_transform(c, (L2dMatrix){ 1, 0, -SLANT, 1, x + a->x, base });
    else
        l2d_translate(c, x + a->x, base);
    double x0 = a->x;
    for (; i <= n; i++) {
        if (k == 128 || (i == n && k)) {
            l2d_glyphs(c, a->font, size, g, k, &paint);
            if (a->fake & TL_FAKE_BOLD) {
                for (int j = 0; j < k; j++) {
                    g[j].x += size * BOLDER;
                    g[j].ch = 0;        /* no text of its own: a PDF has it once */
                }
                l2d_glyphs(c, a->font, size, g, k, &paint);
            }
            k = 0;
        }
        if (i == n)
            break;
        const struct item *b = &t->items[i];
        if (b->glyph >= 0)
            g[k++] = (L2dGlyph){ b->glyph, b->ch, b->x - x0, 0 };
        if (i == n - 1 && hyphen) {
            L2dGlyph h = { l2d_font_glyph(a->font, '-'), SHY, b->x + b->width - x0, 0 };
            l2d_glyphs(c, a->font, size, &h, 1, &paint);
        }
    }
    l2d_restore(c);
}

/* The dots (or what it is) of a tab: they stand in the same columns on
   every line. */
static void draw_leader(const TlText *t, L2dCanvas *c, double x, double base, const struct item *a, double end)
{
    const struct style *st = &t->styles[a->style];
    int glyph = l2d_font_glyph(a->font, a->leader);
    double w = l2d_font_advance(a->font, glyph) * size_of(st) * 1.5;
    L2dPaint paint = l2d_color(st->s.color);
    if (!(w > 0.1))
        return;
    for (double at = ceil(a->x / w + 0.5) * w; at + w <= end; at += w) {
        L2dGlyph g = { glyph, a->leader, x + at, base };
        l2d_glyphs(c, a->font, size_of(st), &g, 1, &paint);
    }
}

static void draw_line(const TlText *t, L2dCanvas *c, double x, double y, const struct line *l)
{
    double base = y + l->l.baseline;
    int end = l->to;
    while (end > l->from && ends_line(t->items[end - 1].ch))
        end--;
    while (end > l->from && t->items[end - 1].ch == ' ' && l->to < t->nitems)
        end--;
    /* Backgrounds first: they must not cover the letters beside them. */
    for (int pass = 0; pass < 2; pass++)
        for (int i = l->from, n; i < end; i = n) {
            const struct item *a = &t->items[i];
            const struct style *st = &t->styles[a->style];
            double rise = st->s.rise, size = size_of(st);
            for (n = i + 1; n < end && t->items[n].style == a->style; n++)
                ;
            const struct item *z = &t->items[n - 1];
            double x0 = x + a->x, x1 = n < end ? x + t->items[n].x : x + z->x + z->width;
            if (l->l.hyphen && n == end)
                x1 += hyphen_width(t, end - 1);
            if (pass == 0) {
                if (st->s.background >> 24)
                    l2d_fill_rect(c, x0, y + l->l.y, x1 - x0, l->l.height, st->s.background);
                continue;
            }
            const struct item *has = NULL;
            for (int j = i; j < n; j++)
                if (t->items[j].leader && t->items[j].font)
                    draw_leader(t, c, x, base - rise, &t->items[j], t->items[j].x + t->items[j].width);
            for (int j = i, m; j < n; j = m) {
                const struct item *b = &t->items[j];
                m = j + 1;
                if (!b->font && b->glyph >= 0) {
                    const struct object *o = &t->objects[b->glyph];
                    if (o->draw)
                        o->draw(o->data, c, x + b->x, base - rise - o->above, o->w, o->above + o->below);
                    continue;
                }
                while (m < n && t->items[m].font == b->font && t->items[m].fake == b->fake)
                    m++;
                if (b->font) {
                    has = has ? has : b;
                    draw_run(t, c, x, base - rise, j, m, l->l.hyphen && m == end);
                }
            }
            if (has && (st->s.underline || st->s.strike)) {
                L2dFontMetrics fm;
                l2d_font_metrics(has->font, &fm);
                double w = fmax(fm.underline_width * size, size / 24);
                if (st->s.underline)
                    l2d_fill_rect(c, x0, base - rise + fm.underline * size - w / 2, x1 - x0, w, st->s.color);
                if (st->s.strike)
                    l2d_fill_rect(c, x0, base - rise - (fm.x_height > 0 ? fm.x_height : 0.5) * size / 2 - w / 2, x1 - x0,
                                  w, st->s.color);
            }
            if (st->link)
                l2d_link(c, x0, y + l->l.y, x1 - x0, l->l.height, st->link);
        }
}

void tl_draw(const TlText *t, L2dCanvas *c, double x, double y, int first, int last)
{
    if (last < 0 || last >= t->nlines)
        last = t->nlines - 1;
    if (first < 0)
        first = 0;
    if (first <= last)
        y -= t->lines[first].l.y;
    for (int i = first; i <= last; i++)
        draw_line(t, c, x, y, &t->lines[i]);
}

/* ---- Places ---------------------------------------------------------------------------- */

static size_t byte_of(const TlText *t, int i) { return i < t->nitems ? t->items[i].byte : t->len; }

/* The end of a line where the caret can stand: before what ends it. */
static int last_place(const TlText *t, const struct line *l)
{
    int end = l->to;
    if (end > l->from && ends_line(t->items[end - 1].ch)) {
        end--;
        if (end > l->from && t->items[end].ch == '\n' && t->items[end - 1].ch == '\r')
            end--;
    } else if (end > l->from && end < t->nitems) {
        end--;                          /* the next place is the next line's first */
    }
    return end;
}

size_t tl_hit(const TlText *t, double x, double y)
{
    if (!t->nlines)
        return 0;
    int k = 0;
    while (k + 1 < t->nlines && y >= t->lines[k + 1].l.y)
        k++;
    const struct line *l = &t->lines[k];
    int end = last_place(t, l), i = l->from;
    while (i < end) {
        double w = t->items[i].width;
        if (i + 1 < l->to)
            w = t->items[i + 1].x - t->items[i].x;
        if (x < t->items[i].x + w / 2)
            break;
        i++;
        while (i < end && tl_is_mark(t->items[i].ch))
            i++;
    }
    return byte_of(t, i);
}

static int item_at(const TlText *t, size_t offset)
{
    int a = 0, b = t->nitems;
    while (a < b) {
        int m = (a + b) / 2;
        if (t->items[m].byte < offset)
            a = m + 1;
        else
            b = m;
    }
    return a;
}

/* Where item i stands on line l; i may be one past its last. */
static double place_x(const TlText *t, const struct line *l, int i)
{
    if (i < l->to)
        return t->items[i].x;
    if (l->to == l->from)
        return l->l.x;
    return t->items[l->to - 1].x + (ends_line(t->items[l->to - 1].ch) ? 0 : t->items[l->to - 1].width);
}

void tl_caret(const TlText *t, size_t offset, double *x, double *y, double *height)
{
    int i = item_at(t, offset), k = 0;
    if (!t->nlines) {
        *x = *y = *height = 0;
        return;
    }
    while (k + 1 < t->nlines && i >= t->lines[k + 1].from)
        k++;
    *x = place_x(t, &t->lines[k], i);
    *y = t->lines[k].l.y;
    *height = t->lines[k].l.height;
}

void tl_boxes(const TlText *t, size_t from, size_t to, void (*box)(void *data, double x, double y, double w, double h),
              void *data)
{
    int a = item_at(t, from), b = item_at(t, to);
    for (int k = 0; k < t->nlines; k++) {
        const struct line *l = &t->lines[k];
        int i = a > l->from ? a : l->from, n = b < l->to ? b : l->to;
        if (i >= n)
            continue;
        double x0 = place_x(t, l, i), x1 = place_x(t, l, n);
        if (x1 - x0 < 2)
            x1 = x0 + 4;                /* an empty line is seen to be chosen too */
        box(data, x0, l->l.y, x1 - x0, l->l.height);
    }
}

const char *tl_link_at(const TlText *t, double x, double y)
{
    for (int k = 0; k < t->nlines; k++) {
        const struct line *l = &t->lines[k];
        if (y < l->l.y || y >= l->l.y + l->l.height)
            continue;
        for (int i = l->from; i < l->to; i++)
            if (x >= t->items[i].x && x < place_x(t, l, i + 1))
                return t->styles[t->items[i].style].link;
    }
    return NULL;
}
