/*
 * pages.c - the layout: a document's blocks set into pages.
 *
 * A flow takes blocks one after the other and puts them, as pieces, on
 * pages (the body) or on an endless strip (a table's cell, a header, a
 * footnote), which is then put on a page itself. What cannot stay together
 * with what follows (a heading at the foot of a page) is taken back and
 * done again on the next page: a mark says where to go back to.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wctype.h>

#include "model.h"
#include "pdfout.h"

#define EPS 0.01
#define MOST_PAGES 20000                /* more: a damaged file; the rest is not shown */
#define MOST_DEPTH 24                   /* tables in cells */

struct obstacle { double x, y, w, h; int side; };       /* the text keeps to its right (PLACE_LEFT), left, or below */
struct hold { struct strip s; };                        /* a footnote waiting for the page's end */

struct mark {
    const struct block *block;
    struct piece *last;
    double y, after;
    const struct para *before;
    size_t ntext;
    int page, nholds, nobstacles, nanchors, nheadings;
};

struct flow {
    OfDoc *d;
    struct strip *to;
    int body;                           /* it has pages */
    double left, width, top, bottom, y;
    double after;                       /* the space below the last block */
    const struct para *before;          /* the last block, if a paragraph */
    int fresh;                          /* nothing on this page yet */
    int forced;                         /* the page began because it had to: spaces above stay */
    int break_next;
    struct section *section;
    struct obstacle obstacle[32];
    int nobstacles;
    struct hold hold[64];
    int nholds;
    double hold_h;
    struct mark mark;
    int number, total;                  /* in headers: the page's, and how many */
    const char *number_format;
    double note_width;                  /* on a strip: how wide the page's footnotes are */
    int silent;                         /* its text is not the document's (headers) */
    int depth;
};

enum { DONE, RETRY };

/* ---- Pieces ------------------------------------------------------------------- */

static struct piece *add(struct flow *f, int kind, int layer, double x, double y, double w, double h)
{
    struct piece *p = doc_new(f->d, sizeof *p);
    *p = (struct piece){ .kind = kind, .layer = layer, .x = x, .y = y, .w = w, .h = h, .offset = -1 };
    if (f->to->last)
        f->to->last->next = p;
    else
        f->to->first = p;
    f->to->last = p;
    return p;
}

static void area(struct flow *f, double x, double y, double w, double h, uint32_t color)
{
    if (color && w > 0 && h > 0)
        add(f, PIECE_AREA, LAYER_AREA, x, y, w, h)->color = color;
}

static void line(struct flow *f, double x, double y, double w, double h, const struct border *b)
{
    if (b->width > 0)
        add(f, PIECE_LINE, LAYER_LINE, x, y, w, h)->line = *b;
}

/* ---- The document's text --------------------------------------------------------- */

static long add_text(struct flow *f, const TlText *t)
{
    OfDoc *d = f->d;
    size_t n;
    const char *s = tl_string(t, &n);
    if (f->silent)
        return -1;
    if (d->ntext + n + 2 > d->captext) {
        size_t cap = d->captext ? d->captext : 4096;
        while (cap < d->ntext + n + 2)
            cap *= 2;
        char *p = realloc(d->text, cap);
        if (!p) {
            d->failed = 1;
            return -1;
        }
        d->text = p;
        d->captext = cap;
    }
    long at = (long)d->ntext;
    memcpy(d->text + d->ntext, s, n);
    d->ntext += n;
    d->text[d->ntext++] = '\n';
    d->text[d->ntext] = '\0';
    return at;
}

/* ---- Pages ---------------------------------------------------------------------------- */

static struct strip lay_strip(struct flow *f, const struct block *b, double width, int silent);
static void put_strip(struct flow *f, const struct strip *s, double x, double y);

static struct page *page_now(struct flow *f) { return &f->d->pages[f->d->npages - 1]; }

static struct block *edge(const struct page *p, struct block *const which[3])
{
    const struct section *s = p->section;
    if (s->first_page && p->first)
        return which[FIRST];
    if (s->even_pages && p->number % 2 == 0)
        return which[EVEN];
    return which[DEFAULT];
}

/* A footnote (or a list of them), for the foot of this page. */
static void hold(struct flow *f, const struct strip *n, int all)
{
    for (; n && f->nholds < 64; n = all ? n->next : NULL) {
        if (!f->nholds)
            f->hold_h = 8;
        f->hold_h += n->h;
        f->hold[f->nholds++].s = *n;
    }
}

static void end_page(struct flow *f)
{
    if (!f->nholds)
        return;
    static const struct border rule = { 0.5, 0xFF000000, LINE_SINGLE };
    double y = f->bottom - f->hold_h;
    line(f, f->left, y + 4, fmin(144, f->width), 0, &rule);
    y += 8;
    for (int i = 0; i < f->nholds; i++) {
        put_strip(f, &f->hold[i].s, f->left, y);
        y += f->hold[i].s.h;
    }
    f->nholds = 0;
    f->hold_h = 0;
}

/* The room between header and footer on the page now last. */
static void set_room(struct flow *f)
{
    struct page *p = page_now(f);
    struct section *s = p->section;
    f->left = s->left;
    f->width = s->w - s->left - s->right;
    f->top = s->top;
    f->bottom = s->h - s->bottom;
    struct block *head = edge(p, s->head), *foot = edge(p, s->foot);
    if (head)
        f->top = fmax(f->top, s->header_at + lay_strip(f, head, f->width, 1).h);
    if (foot)
        f->bottom = fmin(f->bottom, s->h - s->footer_at - lay_strip(f, foot, f->width, 1).h);
    if (f->bottom - f->top < 36) {      /* a header as large as the page */
        f->top = fmin(s->top, s->h / 4);
        f->bottom = s->h * 3 / 4;
    }
}

static void new_page(struct flow *f, struct section *s, int forced)
{
    OfDoc *d = f->d;
    int number = d->npages ? page_now(f)->number + 1 : 1, first = s != NULL;
    if (d->npages)
        end_page(f);
    if (!s && f->section->after) {
        f->section = f->section->after;
        first = 1;
    }
    if (s) {
        f->section = s;
        if (s->number)
            number = s->number;
    }
    if (doc_room(d, (void **)&d->pages, d->npages, &d->cappages, sizeof *d->pages) != 0) {
        if (!d->npages)
            return;
        d->npages--;                    /* (over the last one; doc_layout says it failed) */
    }
    d->pages[d->npages++] = (struct page){ .section = f->section, .number = number, .first = first };
    f->to = &page_now(f)->s;
    set_room(f);
    f->y = f->top;
    f->after = 0;
    f->before = NULL;
    f->fresh = 1;
    f->forced = forced;
    f->nobstacles = 0;
    f->mark.block = NULL;
}

static double limit(const struct flow *f) { return f->bottom - f->hold_h; }

/* ---- A paragraph -------------------------------------------------------------------------- */

struct noted { size_t at; struct note *note; };

static TlStyle style_of(const struct cprops *c, const char *link)
{
    double size = c->size > 0 ? c->size : 12;
    return (TlStyle){ .family = c->family, .size = c->vert ? size * 0.62 : size, .bold = c->bold, .italic = c->italic,
                      .underline = c->underline, .strike = c->strike, .color = c->color ? c->color : 0xFF000000,
                      .background = c->background, .rise = c->rise * size, .spacing = c->spacing,
                      .lang = c->hyphenate ? c->lang : NULL, .link = link };
}

static uint32_t next_char(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    uint32_t c = *p++;
    int more = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
    if (more)
        c &= 0x3Fu >> more;
    while (more-- && (*p & 0xC0) == 0x80)
        c = c << 6 | (*p++ & 63);
    *s = (const char *)p;
    return c;
}

/* Text in capitals; with small ones, what was small is. */
static void add_caps(TlText *t, const char *s, TlStyle st, int small)
{
    TlStyle less = st;
    less.size *= 0.8;
    while (*s) {
        const char *p = s;
        uint32_t c = next_char(&p), up = (uint32_t)towupper((wint_t)c);
        char out[8];
        if (c == 0xDF)
            strcpy(out, "SS");
        else
            doc_encode(up, out);
        tl_add(t, out, small && (up != c || c == 0xDF) ? &less : &st);
        s = p;
    }
}

static void draw_picture(void *data, L2dCanvas *c, double x, double y, double w, double h);
struct shown { OfDoc *d; struct picture *p; };

static int around_side(const struct flow *f, const struct obstacle *o)
{
    if (o->side == PLACE_BLOCK || o->w > f->width - 72)
        return PLACE_BLOCK;
    double left = o->x - f->left, right = f->left + f->width - o->x - o->w;
    return right >= left ? PLACE_LEFT : PLACE_RIGHT;
}

struct where { struct flow *f; double y; };
static void around(void *data, double *y, double h, double *left, double *right)
{
    struct where *w = data;
    struct flow *f = w->f;
    for (int again = 0; again < 32; again++) {
        double l = 0, r = 0, below = -1;
        for (int i = 0; i < f->nobstacles; i++) {
            const struct obstacle *o = &f->obstacle[i];
            if (w->y + *y + h <= o->y + EPS || w->y + *y >= o->y + o->h - EPS)
                continue;
            int side = around_side(f, o);
            if (side == PLACE_LEFT)
                l = fmax(l, o->x + o->w - f->left);
            else if (side == PLACE_RIGHT)
                r = fmax(r, f->left + f->width - o->x);
            else
                below = fmax(below, o->y + o->h);
            if (l + r > f->width - 54)
                below = fmax(below, o->y + o->h);
        }
        if (below < 0) {
            *left += l;
            *right += r;
            return;
        }
        *y = below - w->y;
    }
}

static void put_picture(struct flow *f, const struct run *r, double y)
{
    struct picture *p = r->picture;
    const struct section *s = f->section;
    double w = p->w, h = p->h, x;
    double from = f->body && s && (p->x_page & 3) == 1 ? 0 : f->left, wide = f->body && s && (p->x_page & 3) == 1 ? s->w : f->width;
    if (p->x_page & 4 || (p->place == PLACE_BLOCK && isnan(p->x) && !(p->x_page & 8)))
        x = from + (wide - w) / 2;
    else if (p->x_page & 8 || (p->place == PLACE_RIGHT && isnan(p->x)))
        x = from + wide - w;
    else
        x = from + (isnan(p->x) ? 0 : p->x);
    if (f->body && p->y_page && !isnan(p->y)) {
        double top = (p->y_page & 3) == 1 ? 0 : f->top, room = (p->y_page & 3) == 1 && s ? s->h : f->bottom - f->top;
        double at = top + p->y + (p->y_page & 4 ? (room - h) / 2 : p->y_page & 8 ? room - h : 0);
        /* Above, the lines are laid already: then beside this paragraph. */
        if (p->place == PLACE_FREE || at >= y - EPS)
            y = at;
    } else if (!isnan(p->y))
        y += p->y;
    if (f->body && y + h > f->bottom && p->place != PLACE_FREE)
        y = fmax(f->top, f->bottom - h);
    struct piece *n = add(f, PIECE_PICTURE, p->place == PLACE_FREE && p->behind ? LAYER_BEHIND : p->place == PLACE_FREE ? LAYER_FRONT : LAYER_TEXT, x, y, w, h);
    n->picture = p;
    n->link = r->link;
    if (p->place != PLACE_FREE && f->nobstacles < 32) {
        double gap = fmax(p->gap, 0);
        f->obstacle[f->nobstacles++] = (struct obstacle){ x - gap, y, w + 2 * gap, h, p->place };
    }
}

static int same_frame(const struct para *a, const struct para *b)
{
    const struct pprops *p = &a->p, *q = &b->p;
    if (p->background != q->background || p->left != q->left || p->right != q->right || p->border_gap != q->border_gap)
        return 0;
    for (int i = 0; i < 4; i++)
        if (p->border[i].width != q->border[i].width || p->border[i].color != q->border[i].color || p->border[i].style != q->border[i].style)
            return 0;
    return 1;
}

static int framed(const struct para *p)
{
    return p->p.background || p->p.border[0].width > 0 || p->p.border[1].width > 0 || p->p.border[2].width > 0 || p->p.border[3].width > 0;
}

/* The paper's part behind lines y0 to y1, and its border. */
static void frame(struct flow *f, const struct para *p, double y0, double y1, int top, int bottom)
{
    const struct border *b = p->p.border;
    int any = b[0].width > 0 || b[1].width > 0 || b[2].width > 0 || b[3].width > 0;
    double gap = any ? p->p.border_gap : 0, x = f->left + fmin(p->p.left, p->p.left + p->p.first) - gap;
    double w = f->left + f->width - p->p.right + gap - x;
    area(f, x, y0, w, y1 - y0, p->p.background);
    if (top)
        line(f, x, y0, w, 0, &b[TOP]);
    if (bottom)
        line(f, x, y1, w, 0, &b[BOTTOM]);
    line(f, x, y0, 0, y1 - y0, &b[LEFT]);
    line(f, x + w, y0, 0, y1 - y0, &b[RIGHT]);
}

static struct strip lay_note(struct flow *f, const struct note *n)
{
    return lay_strip(f, n->blocks, f->note_width > 0 ? f->note_width : f->width, f->silent);
}

/* A paragraph's text (from `from` to its end or the next page break) and
   what else its runs hold. */
struct built {
    TlText *t;
    struct noted noted[32];
    struct { const char *name; size_t at; } names[64];
    int nnoted, nnames, npictures;
    int some;                           /* there is something to see */
    const struct run *stop;             /* the page break it ended at */
};

static int build(struct flow *f, const struct para *p, const struct run *from, struct built *b)
{
    OfDoc *d = f->d;
    TlStyle base = style_of(&p->c, NULL);
    TlText *t = tl_new(f->d->fonts, &base);
    const struct run *r;
    memset(b, 0, sizeof *b);
    if (!t || doc_room(d, (void **)&d->texts, d->ntexts, &d->captexts, sizeof *d->texts) != 0) {
        tl_free(t);
        d->failed = 1;
        return -1;
    }
    d->texts[d->ntexts++] = b->t = t;

    if (from == p->runs && p->label) {
        TlStyle l = style_of(&p->label_c, NULL);
        tl_add(t, p->label, &l);
        if (p->label_tab >= 0)
            tl_add(t, p->label_tab ? "\t" : " ", &l);
    }
    for (r = from; r && r->kind != R_BREAK; r = r->next) {
        TlStyle s = style_of(&r->c, r->link);
        size_t at;
        char num[32];
        tl_string(t, &at);
        if (r->c.hidden && r->kind != R_ANCHOR)
            continue;
        b->some |= r->kind != R_ANCHOR;
        switch (r->kind) {
        case R_TEXT:
            if (r->c.caps)
                add_caps(t, r->text, s, r->c.caps == CAPS_SMALL);
            else
                tl_add(t, r->text, &s);
            break;
        case R_IMAGE:
            if (r->picture->w <= 0 || r->picture->h <= 0)
                r->picture->w = r->picture->h = 72;
            if (r->picture->place == PLACE_INLINE) {
                /* No larger than the page: it would hang over. */
                double k = fmin(1, f->body ? (f->bottom - f->top - 24) / r->picture->h : 1);
                struct shown *sh = doc_new(d, sizeof *sh);
                *sh = (struct shown){ d, r->picture };
                k = fmin(k, r->picture->w > f->width * 1.5 ? f->width / r->picture->w : 1);
                tl_add_object(t, r->picture->w * k, r->picture->h * k, 0, draw_picture, sh);
            } else {
                b->npictures++;
            }
            break;
        case R_NOTE:
            if (b->nnoted < 32)
                b->noted[b->nnoted++] = (struct noted){ at, r->note };
            tl_add(t, r->text, &s);
            break;
        case R_PAGE:
            doc_number(f->number ? f->number : f->body ? page_now(f)->number : 1, f->number_format, num, sizeof num);
            tl_add(t, num, &s);
            break;
        case R_PAGES:
            snprintf(num, sizeof num, "%d", f->total ? f->total : 1);
            tl_add(t, num, &s);
            break;
        case R_ANCHOR:
            if (b->nnames < 64) {
                b->names[b->nnames].name = r->text;
                b->names[b->nnames++].at = at;
            }
            break;
        }
    }
    b->stop = r;
    return 0;
}

/* A large first letter: the lines after it go around it. */
static int lay_drop(struct flow *f, const struct para *p)
{
    struct built b;
    struct para plain = *p;
    double most, least;
    if (build(f, p, p->runs, &b) != 0)
        return DONE;
    tl_natural_width(b.t, &most, &least);
    plain.drop = 0;
    plain.p.before = plain.p.after = plain.p.left = plain.p.right = plain.p.first = 0;
    struct block one = { .kind = B_PARA, .para = &plain };
    size_t text = f->d->ntext;
    struct strip s = lay_strip(f, &one, most + 1, f->silent);
    f->y += f->after;
    f->after = 0;
    if (f->body && !f->fresh && f->y + s.h > limit(f)) {
        f->d->ntext = text;
        if (f->mark.block)
            return RETRY;
        new_page(f, NULL, 0);
        s = lay_strip(f, &one, most + 1, f->silent);
    }
    put_strip(f, &s, f->left, f->y);
    hold(f, s.notes, 1);
    if (f->nobstacles < 32)
        f->obstacle[f->nobstacles++] = (struct obstacle){ f->left, f->y, most + 3, s.h - 1, PLACE_LEFT };
    f->fresh = 0;
    f->before = NULL;
    return DONE;
}

/* The same runs, laid (*rest: what follows the page break). DONE, or RETRY:
   nothing of it was placed, and the paragraphs held to it must come along
   to a new page. */
static int lay_part(struct flow *f, const struct para *p, const struct run *from, const struct run **rest, const struct para *next)
{
    OfDoc *d = f->d;
    const struct pprops *q = &p->p;
    struct built b;
    *rest = NULL;
    if (build(f, p, from, &b) != 0)
        return DONE;
    TlText *t = b.t;
    int begins = from == p->runs;
    const struct run *r = b.stop;
    *rest = r ? r->next : NULL;
    if (r && !b.some && !begins)        /* one page break after the other */
        return DONE;

    /* Tab stops count from the text's edge; the indent is one itself. */
    TlTab tabs[TABS + 1];
    int ntabs = 0, own = q->first >= 0 || !begins;
    for (int i = 0; i < q->ntabs; i++) {
        if (!own && q->tabs[i].at > q->left - EPS) {
            if (q->tabs[i].at > q->left + EPS)
                tabs[ntabs++] = (TlTab){ q->left, TL_TAB_LEFT, 0 };
            own = 1;
        }
        tabs[ntabs] = q->tabs[i];
        if (tabs[ntabs].kind != TL_TAB_LEFT && tabs[ntabs].at > f->width - q->right)
            tabs[ntabs].at = f->width - q->right;       /* (set for a wider page) */
        ntabs++;
    }
    if (!own)
        tabs[ntabs++] = (TlTab){ q->left, TL_TAB_LEFT, 0 };
    struct where where = { f, 0 };
    TlFormat fmt = { .align = q->align, .left = q->left, .right = q->right, .first = begins ? q->first : 0,
                     .line_factor = q->line_factor, .line_height = q->line_height, .line_exact = q->line_exact,
                     .tabs = tabs, .ntabs = ntabs, .tab_every = d->tab_every, .around = around, .around_data = &where };

    /* The space above. */
    int alike = f->before && q->contextual && f->before->p.contextual && f->before->style && p->style && !strcmp(f->before->style, p->style);
    double above = !begins ? 0 : alike ? 0 : q->before;
    if (alike)
        f->after = 0;
    if (f->body && f->fresh && !f->forced)
        above = 0;
    int joined = begins && f->before && framed(p) && same_frame(f->before, p);
    if (begins)
        f->y += f->after + above;
    f->after = 0;
    if (joined)
        frame(f, p, f->y - above, f->y, 0, 0);

    /* Pictures first: the lines go around them. */
    if (b.npictures) {
        double need = 0;
        for (const struct run *i = from; i != r; i = i->next)
            if (i->kind == R_IMAGE && i->picture->place != PLACE_INLINE && i->picture->place != PLACE_FREE && !i->picture->y_page)
                need = fmax(need, i->picture->h + (isnan(i->picture->y) ? 0 : fmax(i->picture->y, 0)));
        if (f->body && !f->fresh && f->y + need > limit(f) + EPS && need < f->bottom - f->top) {
            if (f->mark.block)
                return RETRY;
            new_page(f, NULL, 0);
        }
        for (const struct run *i = from; i != r; i = i->next)
            if (i->kind == R_IMAGE && i->picture->place != PLACE_INLINE && !i->c.hidden)
                put_picture(f, i, f->y);
    }

    where.y = f->y;
    int n = tl_layout(t, &fmt, f->width), i = 0, first_part = 1;
    long offset = -2;
    size_t len;
    tl_string(t, &len);

    while (i < n) {
        /* How many lines go on this page. */
        double y0 = i ? tl_line(t, i)->y : 0, notes = 0;   /* (the first line may have been moved down) */
        struct strip strips[32];
        int fit = i, nstrips = 0, seen = 0;
        while (fit < n) {
            const TlLine *l = tl_line(t, fit);
            double more = 0;
            int had = nstrips;
            for (int k = 0; k < b.nnoted && nstrips < 32; k++)
                if (b.noted[k].at >= l->start && (b.noted[k].at < l->end || fit == n - 1)) {
                    strips[nstrips] = lay_note(f, b.noted[k].note);
                    more += strips[nstrips].h + (f->nholds + nstrips == 0 ? 8 : 0);
                    nstrips++;
                }
            if (f->body && f->y + l->y + l->height - y0 > limit(f) - notes - more + EPS && !(f->fresh && fit == i)) {
                nstrips = had;
                break;
            }
            notes += more;
            fit++;
            seen = nstrips;
        }
        if (f->body && fit < n) {
            /* Never a line alone at a page's foot or head. */
            if (q->widow && n - fit == 1 && fit - i > 1)
                fit--;
            if (q->widow && fit - i == 1 && i == 0 && n > 1 && !f->fresh)
                fit = i;
            if (q->keep_lines && i == 0 && !f->fresh && tl_height(t) < f->bottom - f->top)
                fit = i;
        }
        if (fit == i) {
            if (i == 0 && f->mark.block)
                return RETRY;
            new_page(f, NULL, 0);
            if (i == 0) {               /* the lines may go elsewhere here */
                where.y = f->y;
                n = tl_layout(t, &fmt, f->width);
            }
            continue;
        }
        if (offset == -2) {
            offset = add_text(f, t);
            for (int k = 0; k < b.nnames && offset >= 0; k++)
                if (doc_room(d, (void **)&d->anchors, d->nanchors, &d->capanchors, sizeof *d->anchors) == 0)
                    d->anchors[d->nanchors++] = (struct anchor){ b.names[k].name, (size_t)offset + b.names[k].at };
            if (q->outline && offset >= 0 && len && begins &&
                doc_room(d, (void **)&d->headings, d->nheadings, &d->capheadings, sizeof *d->headings) == 0) {
                char *title = doc_strn(d, d->text + offset, len);
                for (char *s = title; *s; s++)
                    if (*s == '\t' || *s == '\n')
                        *s = ' ';
                d->headings[d->nheadings++] = (struct heading){ q->outline - 1, (size_t)offset, title };
            }
        }
        for (int k = 0; k < seen && fit > i; k++) {
            /* (a widow's note went along with it: laid again there) */
            const TlLine *l = tl_line(t, fit - 1);
            int here = 0, c = 0;
            for (int m = 0; m < b.nnoted; m++)
                if (b.noted[m].at >= tl_line(t, i)->start && c++ == k)
                    here = b.noted[m].at < l->end || fit == n;
            if (!here || f->nholds == 64)
                break;
            hold(f, &strips[k], 0);
        }
        const TlLine *l = tl_line(t, fit - 1);
        double h = l->y + l->height - y0;
        if (framed(p)) {
            int goes_on = next && fit == n && framed(next) && same_frame(p, next) && !next->p.page_break;
            frame(f, p, f->y, f->y + h + (goes_on ? q->after : 0), first_part && !joined, fit == n && !goes_on);
        }
        double down = tl_line(t, i)->y - y0;
        struct piece *k = add(f, PIECE_TEXT, LAYER_TEXT, f->left, f->y + down, f->width, h - down);
        k->t = t;
        k->first = i;
        k->last = fit - 1;
        k->offset = offset;
        f->y += h;
        f->fresh = 0;
        first_part = 0;
        i = fit;
        if (i < n)
            new_page(f, NULL, 0);
    }
    f->after = r ? 0 : q->after;
    f->before = p;
    return DONE;
}

static int lay_para(struct flow *f, const struct para *p, const struct para *next)
{
    const struct run *from = p->runs, *rest;
    if (p->drop)
        return lay_drop(f, p);
    if (lay_part(f, p, from, &rest, next) == RETRY)
        return RETRY;
    /* Page breaks inside it. */
    for (const struct run *r = from; r && f->d->npages < MOST_PAGES; r = r->next) {
        if (r->kind != R_BREAK)
            continue;
        const struct run *more = r->next;
        while (more && more->kind == R_ANCHOR)
            more = more->next;
        if (!more) {
            f->break_next = 1;          /* the next paragraph begins the page */
            break;
        }
        if (f->body)                    /* (in a cell or a header there is no other page) */
            new_page(f, NULL, 1);
        lay_part(f, p, r->next, &rest, next);
    }
    return DONE;
}

/* ---- Tables --------------------------------------------------------------------------------- */

/* The least a cell can be wide without dividing a word. */
static double least_width(struct flow *f, const struct cell *c)
{
    double w = 0;
    for (const struct block *k = c->blocks; k; k = k->next) {
        if (k->kind == B_TABLE) {
            double sum = 0;
            for (int i = 0; i < k->table->ncols; i++)
                sum += fmax(k->table->width[i], 0);
            w = fmax(w, sum);
            continue;
        }
        struct built b;
        double most, least;
        if (build(f, k->para, k->para->runs, &b) != 0)
            break;
        tl_natural_width(b.t, &most, &least);
        const struct pprops *p = &k->para->p;
        w = fmax(w, fmin(least, 200) + p->left + p->right + fmax(p->first, 0));
        tl_free(b.t);
        f->d->ntexts--;
    }
    return w + c->pad[LEFT] + c->pad[RIGHT] + 0.5;
}

/* Columns too narrow for a word grow; what the page then lacks, those give
   that have more than they need. */
static void fit_columns(struct flow *f, const struct table *t, double *w)
{
    double *need = calloc((size_t)t->ncols, sizeof *need), sum = 0, before = 0, spare = 0;
    if (!need)
        return;
    for (const struct row *r = t->rows; r; r = r->next)
        for (const struct cell *c = r->cells; c; c = c->next)
            if (c->span == 1)
                need[c->col] = fmax(need[c->col], least_width(f, c));
    /* What a cell over several columns needs more, they share by their widths. */
    for (const struct row *r = t->rows; r; r = r->next)
        for (const struct cell *c = r->cells; c; c = c->next) {
            if (c->span < 2)
                continue;
            double have = 0, wide = 0, lack;
            for (int i = c->col; i < c->col + c->span; i++) {
                have += need[i];
                wide += w[i];
            }
            lack = least_width(f, c) - have;
            for (int i = c->col; lack > 0 && wide > 0 && i < c->col + c->span; i++)
                need[i] += lack * w[i] / wide;
        }
    for (int i = 0; i < t->ncols; i++) {
        before += w[i];
        w[i] = fmax(w[i], need[i]);
        sum += w[i];
        spare += w[i] - need[i];
    }
    double over = sum - fmax(before, f->width);
    for (int i = 0; i < t->ncols && over > 0 && spare > 0; i++)
        w[i] -= (w[i] - need[i]) * fmin(1, over / spare);
    free(need);
}

struct open_cell {
    const struct cell *c;
    struct strip s;
    double done, top, x, w;             /* done: of the strip; top: where its part on this page begins */
    int until;                          /* the last row it covers */
    int first;                          /* nothing of it placed yet */
};

/* The strip's pieces between a and b, at x, y (where a comes to lie). */
static void put_part(struct flow *f, const struct strip *s, double a, double b, double x, double y)
{
    for (const struct piece *p = s->first; p; p = p->next) {
        double top = p->y, h = p->h;
        struct piece q = *p;
        if (p->kind == PIECE_TEXT) {
            double y0 = tl_line(p->t, p->first)->y;
            int i = p->first, j;
            while (i <= p->last && p->y + tl_line(p->t, i)->y - y0 < a - EPS)
                i++;
            for (j = i; j <= p->last && p->y + tl_line(p->t, j)->y - y0 < b - EPS; )
                j++;
            if (i == j)
                continue;
            q.first = i;
            q.last = j - 1;
            top = p->y + tl_line(p->t, i)->y - y0;
            h = tl_line(p->t, j - 1)->y + tl_line(p->t, j - 1)->height - tl_line(p->t, i)->y;
        } else if (p->kind == PIECE_PICTURE) {
            if (top < a - EPS || top >= b - EPS)
                continue;
        } else {
            double e = top + h;
            if (e < a - EPS || top > b + EPS || (h > 0 && (e <= a + EPS || top >= b - EPS)) || (h == 0 && top >= b - EPS && b < s->h - EPS))
                continue;
            top = fmax(top, a);
            h = fmin(e, b) - top;
        }
        struct piece *n = add(f, q.kind, q.layer, x + q.x, y + top - a, q.w, h);
        struct piece *next = n->next;
        double nx = n->x, ny = n->y;
        *n = q;
        n->x = nx;
        n->y = ny;
        n->h = h;
        n->next = next;
    }
}

static void put_strip(struct flow *f, const struct strip *s, double x, double y) { put_part(f, s, -1e9, 1e9, x, y - 1e9); }

/* Where the strip may be cut so that no line is cut through: at most at b. */
static double cut(const struct strip *s, double a, double b)
{
    for (int again = 1, k = 0; again && k < 50; k++) {
        again = 0;
        for (const struct piece *p = s->first; p; p = p->next) {
            if (p->y + p->h <= a + EPS || p->y >= b - EPS)
                continue;
            if (p->kind == PIECE_PICTURE && p->y + p->h > b + EPS && p->y > a + EPS) {
                b = p->y;
                again = 1;
            } else if (p->kind == PIECE_TEXT) {
                double y0 = tl_line(p->t, p->first)->y;
                for (int i = p->first; i <= p->last; i++) {
                    const TlLine *l = tl_line(p->t, i);
                    double t = p->y + l->y - y0;
                    if (t < b - EPS && t + l->height > b + EPS && t >= a - EPS) {
                        b = t;
                        again = 1;
                    }
                }
            }
        }
    }
    return b;
}

/* Something to see lies between a and b. */
static int shows(const struct strip *s, double a, double b)
{
    for (const struct piece *p = s->first; p; p = p->next)
        if ((p->kind == PIECE_TEXT || p->kind == PIECE_PICTURE) && p->y < b - EPS && p->y + p->h > a + EPS)
            return 1;
    return 0;
}

static double left_of(const struct open_cell *o) { return fmax(0, o->s.h - o->done); }

/* The cell's part on this page ends at y; last: and the cell with it. */
static void close_part(struct flow *f, struct open_cell *o, double y, int last)
{
    const struct cell *c = o->c;
    double h = y - o->top, room = h - c->pad[TOP] - c->pad[BOTTOM], to = o->s.h, down = 0;
    if (h <= 0 && !last)
        return;
    if (!last && left_of(o) > room + EPS)
        to = cut(&o->s, o->done, o->done + fmax(room, 0));
    else if (o->first && c->valign && room > left_of(o))
        down = (room - left_of(o)) * (c->valign == 1 ? 0.5 : 1);
    if (c->background)
        area(f, o->x, o->top, o->w, h, c->background);
    line(f, o->x, o->top, o->w, 0, &c->border[TOP]);
    line(f, o->x, y, o->w, 0, &c->border[BOTTOM]);
    line(f, o->x, o->top, 0, h, &c->border[LEFT]);
    line(f, o->x + o->w, o->top, 0, h, &c->border[RIGHT]);
    if (to > o->done + EPS)
        put_part(f, &o->s, o->done <= 0 ? -1e6 : o->done, to >= o->s.h ? 1e9 : to, o->x + c->pad[LEFT],
                 o->top + c->pad[TOP] + down - (o->done <= 0 ? 1e6 : 0));
    if (to > o->done)
        o->done = to;
    o->first = 0;
}

static double needs(const struct open_cell *o, double y)
{
    if (!o->first && left_of(o) <= EPS)
        return 0;                       /* all of it is on the page before */
    return o->top + left_of(o) + o->c->pad[TOP] + o->c->pad[BOTTOM] - y;
}

static int lay_table(struct flow *f, const struct table *t)
{
    OfDoc *d = f->d;
    double sum = 0, x0, *at = calloc((size_t)t->ncols + 1, sizeof *at);
    struct open_cell *open = calloc((size_t)t->ncols, sizeof *open);
    int unknown = 0, nopen = 0, rn = 0, nheads = 0;
    if (!at || !open || f->depth > MOST_DEPTH) {
        d->failed |= !at || !open;
        free(at);
        free(open);
        return DONE;
    }
    for (int i = 0; i < t->ncols; i++) {
        sum += fmax(t->width[i], 0);
        unknown += t->width[i] <= 0;
    }
    /* Columns without a width share what is left. */
    double share = unknown ? fmax(f->width - sum, unknown * 36.0) / unknown : 0;
    double scale = f->body || sum <= f->width + 1 || unknown ? 1 : f->width / sum;
    for (int i = 0; i < t->ncols; i++)
        at[i + 1] = at[i] + (t->width[i] > 0 ? t->width[i] * scale : share);
    if (t->fits) {
        double *w = calloc((size_t)t->ncols, sizeof *w);
        for (int i = 0; w && i < t->ncols; i++)
            w[i] = at[i + 1] - at[i];
        if (w)
            fit_columns(f, t, w);
        for (int i = 0; w && i < t->ncols; i++)
            at[i + 1] = at[i] + w[i];
        free(w);
    }
    double wide = at[t->ncols];
    if (t->place && wide < f->width - 90 && f->nobstacles < 32) {       /* the text goes around it */
        struct flow *g = calloc(1, sizeof *g);
        struct table still = *t;
        struct strip s = { 0 };
        size_t text = d->ntext;
        free(at);
        free(open);
        still.place = still.fits = still.align = 0;
        still.indent = still.before = still.after = 0;
        if (!g) {
            d->failed = 1;
            return DONE;
        }
        *g = (struct flow){ .d = d, .to = &s, .width = wide, .bottom = INFINITY, .silent = f->silent, .depth = f->depth + 1,
                            .section = f->section, .number = f->number, .note_width = f->note_width > 0 ? f->note_width : f->width };
        still.width = doc_new(d, (size_t)t->ncols * sizeof *still.width);
        for (int i = 0; i < t->ncols; i++)
            still.width[i] = t->width[i] * wide / fmax(sum, 1);
        still.fits = t->fits;
        lay_table(g, &still);
        double h = g->y, y = f->y + f->after + t->y;
        if (f->body && y + h > limit(f) && !f->fresh && h < f->bottom - f->top) {
            d->ntext = text;
            free(g);
            if (f->mark.block)
                return RETRY;
            new_page(f, NULL, 0);
            return lay_table(f, t);
        }
        for (int i = 0; i < g->nholds; i++)
            hold(f, &g->hold[i].s, 0);
        free(g);
        double x = t->place == PLACE_RIGHT ? f->left + f->width - wide : f->left + t->indent;
        put_strip(f, &s, x, y);
        f->obstacle[f->nobstacles++] = (struct obstacle){ x - t->gap, y, wide + 2 * t->gap, h + t->gap / 2, t->place };
        f->fresh = 0;
        return DONE;
    }
    x0 = f->left + (t->align == TL_CENTER ? (f->width - wide) / 2 : t->align == TL_RIGHT ? f->width - wide : t->indent);

    double start = f->y;
    int was_fresh = f->fresh;
    double space = f->fresh && !f->forced && f->body ? 0 : f->after + t->before;
    f->y += space;
    f->after = 0;
    for (const struct row *r = t->rows; r && r->header; r = r->next)
        nheads++;

    for (const struct row *r = t->rows; r && d->npages < MOST_PAGES; r = r->next, rn++) {
        int again = 0;
        for (const struct cell *c = r->cells; c; c = c->next) {
            if (c->col + c->span > t->ncols || nopen == t->ncols)
                continue;
            struct open_cell *o = &open[nopen++];
            *o = (struct open_cell){ .c = c, .x = x0 + at[c->col], .w = at[c->col + c->span] - at[c->col], .until = rn + c->rows - 1,
                                     .top = f->y, .first = 1 };
            o->s = lay_strip(f, c->blocks, fmax(o->w - c->pad[LEFT] - c->pad[RIGHT], 8), f->silent);
        }
        for (;;) {
            double h = again ? 0 : r->height;
            for (int i = 0; i < nopen; i++)
                if (open[i].until == rn && !(r->exact && r->height > 0))
                    h = fmax(h, needs(&open[i], f->y));
            double room = f->body ? limit(f) - f->y : INFINITY, notes = 0;
            for (int i = 0; i < nopen; i++)
                for (const struct strip *n = open[i].s.notes; n; n = n->next)
                    notes += n->h + (notes <= 0 && !f->nholds ? 8 : 0);
            if (h <= room + EPS && (f->fresh || h + notes <= room + EPS)) {
                f->y += h;
                break;
            }
            /* It does not fit: cut it, or take it to the next page whole. */
            int split = h > room + EPS && !r->together && !(r->exact && r->height > 0) && !(r->header && rn < nheads);
            for (int i = 0; i < nopen && split; i++) {
                const struct open_cell *o = &open[i];
                double to = o->done + room + f->y - o->top - o->c->pad[TOP] - o->c->pad[BOTTOM];
                if (o->until == rn && left_of(o) > EPS && shows(&o->s, o->done, o->s.h) && !shows(&o->s, o->done, cut(&o->s, o->done, to)))
                    split = 0;
            }
            if (!split && !f->fresh && rn == 0 && f->mark.block) {
                f->y = start;
                f->fresh = was_fresh;
                free(at);
                free(open);
                return RETRY;
            }
            double was = 0, is = 0;
            for (int i = 0; i < nopen; i++)
                was += open[i].done;
            int alone = f->fresh;       /* the page is empty, and still it does not fit */
            double end = split || alone ? limit(f) : f->y;
            for (int i = 0; i < nopen; i++)
                if (split || alone || open[i].top < f->y - EPS)
                    close_part(f, &open[i], end, 0);
            again |= split || alone;
            for (int i = 0; i < nopen; i++)
                is += open[i].done;
            for (int i = 0; i < nopen && alone && is <= was + EPS; i++)     /* a line larger than a page: it is cut off */
                open[i].done = fmin(open[i].s.h, open[i].done + fmax(room, 36));
            new_page(f, NULL, 0);
            if (rn >= nheads && nheads) {       /* the header rows again */
                struct table heads = *t;
                struct flow g = *f;
                int silent = f->silent;
                struct row *copy = NULL, **e = &copy;
                int k = 0;
                for (const struct row *hr = t->rows; k < nheads; hr = hr->next, k++) {
                    struct row *c = doc_new(d, sizeof *c);
                    *c = *hr;
                    c->header = 0;
                    c->next = NULL;
                    *e = c;
                    e = &c->next;
                }
                heads.rows = copy;
                heads.before = heads.after = 0;
                heads.indent = x0 - f->left;
                heads.align = TL_LEFT;
                g.body = 0;
                g.silent = 1;
                g.depth++;
                lay_table(&g, &heads);
                if (g.y - f->y < (f->bottom - f->top) / 2)
                    f->y = g.y;
                f->silent = silent;
                f->to = g.to;
            }
            for (int i = 0; i < nopen; i++)
                open[i].top = f->y;
        }
        f->fresh = 0;
        int k = 0;
        for (int i = 0; i < nopen; i++) {
            hold(f, open[i].s.notes, 1);
            open[i].s.notes = NULL;
        }
        for (int i = 0; i < nopen; i++) {
            if (open[i].until <= rn || !r->next)
                close_part(f, &open[i], f->y, 1);
            else
                open[k++] = open[i];
        }
        nopen = k;
    }
    f->after = t->after;
    f->before = NULL;
    free(at);
    free(open);
    return DONE;
}

/* ---- Blocks ------------------------------------------------------------------------------------ */

static struct strip lay_strip(struct flow *f, const struct block *b, double width, int silent)
{
    struct strip s = { 0 };
    struct flow *g = calloc(1, sizeof *g);
    if (!g || f->depth > MOST_DEPTH) {
        f->d->failed |= !g;
        free(g);
        return s;
    }
    g->d = f->d;
    g->to = &s;
    g->width = width;
    g->bottom = INFINITY;
    g->silent = silent;
    g->depth = f->depth + 1;
    g->note_width = f->note_width > 0 ? f->note_width : f->width;
    g->number = f->number;
    g->total = f->total;
    g->number_format = f->number_format;
    g->section = f->section;
    if (!f->number && f->body && f->d->npages) {
        g->number = page_now(f)->number;
        g->number_format = page_now(f)->section->number_format;
    }
    for (; b; b = b->next) {
        if (b->kind == B_PARA)
            lay_para(g, b->para, b->next && b->next->kind == B_PARA ? b->next->para : NULL);
        else
            lay_table(g, b->table);
        /* An empty paragraph must follow a table in Word's cells: it is not seen. */
        if (b->kind == B_TABLE && b->next && !b->next->next && b->next->kind == B_PARA && !b->next->para->runs)
            break;
    }
    s.h = g->y + g->after;
    for (int i = 0; i < g->nobstacles; i++)
        s.h = fmax(s.h, g->obstacle[i].y + g->obstacle[i].h);
    struct strip **to = &s.notes;
    for (int i = 0; i < g->nholds && !silent; i++) {
        *to = doc_new(f->d, sizeof **to);
        **to = g->hold[i].s;
        (*to)->next = NULL;
        to = &(*to)->next;
    }
    free(g);
    return s;
}

static void set_mark(struct flow *f, const struct block *b)
{
    f->mark = (struct mark){ b, f->to->last, f->y, f->after, f->before, f->d->ntext, f->d->npages, f->nholds, f->nobstacles,
                             f->d->nanchors, f->d->nheadings };
}

static const struct block *go_back(struct flow *f)
{
    struct mark m = f->mark;
    f->to->last = m.last;
    if (m.last)
        m.last->next = NULL;
    else
        f->to->first = NULL;
    f->d->ntext = m.ntext;
    if (f->d->text)
        f->d->text[m.ntext] = '\0';
    f->d->nanchors = m.nanchors;
    f->d->nheadings = m.nheadings;
    f->nobstacles = m.nobstacles;
    f->nholds = m.nholds;
    f->hold_h = m.nholds ? 8 : 0;
    for (int i = 0; i < m.nholds; i++)
        f->hold_h += f->hold[i].s.h;
    return m.block;
}

/* Header and footer of every page, once their number is known. */
static void lay_edges(struct flow *f)
{
    OfDoc *d = f->d;
    f->total = d->npages;
    for (int i = 0; i < d->npages; i++) {
        struct page *p = &d->pages[i];
        struct section *s = p->section;
        struct block *head = edge(p, s->head), *foot = edge(p, s->foot);
        f->to = &p->s;
        f->number = p->number;
        f->number_format = s->number_format;
        f->section = s;
        double w = s->w - s->left - s->right;
        if (head) {
            struct strip h = lay_strip(f, head, w, 1);
            put_strip(f, &h, s->left, s->header_at);
        }
        if (foot) {
            struct strip h = lay_strip(f, foot, w, 1);
            put_strip(f, &h, s->left, s->h - s->footer_at - h.h);
        }
    }
}

int doc_layout(OfDoc *d, TlFonts *fonts)
{
    struct flow *f = calloc(1, sizeof *f);
    if (!f || !fonts || !d->body.first) {
        free(f);
        return -1;
    }
    for (int i = 0; i < d->ntexts; i++)
        tl_free(d->texts[i]);
    d->ntexts = d->npages = d->nanchors = d->nheadings = 0;
    d->ntext = 0;
    d->fonts = fonts;
    f->d = d;
    f->body = 1;
    const struct section *now = NULL;
    int held = 0;                       /* the block before is to stay with this one */
    for (const struct block *b = d->body.first; b && !d->failed && d->npages < MOST_PAGES; ) {
        int new_section = b->section != now;
        if (new_section) {
            if (!d->npages || !b->section->same_page) {
                new_page(f, b->section, 1);
            } else {
                f->section = b->section;
                f->mark.block = NULL;
                f->left = b->section->left;
                f->width = b->section->w - b->section->left - b->section->right;
            }
            now = b->section;
        } else if ((f->break_next || (b->kind == B_PARA ? b->para->p.page_break : b->table->page_break)) && !(f->fresh && f->forced)) {
            new_page(f, NULL, 1);
        }
        f->break_next = 0;
        if (!d->npages)
            break;
        const struct block *next = b->next && b->next->section == b->section ? b->next : NULL;
        int keep = b->kind == B_PARA && b->para->p.keep_next && next;
        /* (Not in the middle of a row of them: that is longer than a page.) */
        if (keep && !held && !f->mark.block && !f->fresh)
            set_mark(f, b);
        int page = d->npages, r = b->kind == B_PARA ? lay_para(f, b->para, next && next->kind == B_PARA ? next->para : NULL)
                                                    : lay_table(f, b->table);
        if (r == RETRY) {
            b = go_back(f);
            new_page(f, NULL, 0);
            held = 0;
            continue;
        }
        held = keep;
        if (!keep || page != d->npages)
            f->mark.block = NULL;
        b = b->next;
    }
    if (d->npages)
        end_page(f);
    lay_edges(f);
    free(f);
    return d->failed || !d->npages ? -1 : 0;
}

/* ---- Pictures ---------------------------------------------------------------------------------- */

#define PIXELS_KEPT (12u << 20)         /* 48 MiB */

static void close_pictures(OfDoc *d)
{
    for (struct picture *p = d->open; p; p = p->next_open) {
        l2d_surface_free(p->pixels);
        p->pixels = NULL;
        p->tried = 0;
    }
    d->open = NULL;
    d->pixels = 0;
}

static void draw_picture(void *data, L2dCanvas *c, double x, double y, double w, double h)
{
    struct shown *s = data;
    struct picture *p = s->p;
    OfDoc *d = s->d;
    if (!p->tried) {
        size_t n;
        uint8_t *file = !p->file ? NULL : d->zip ? of_zip_read(d->zip, p->file, &n) : d->fetch ? d->fetch(d->fetch_data, p->file, &n) : NULL;
        p->pixels = file ? doc_decode(file, n) : NULL;
        p->tried = 1;
        free(file);
        if (p->pixels) {
            d->pixels += (size_t)p->pixels->width * (size_t)p->pixels->height;
            p->next_open = d->open;
            d->open = p;
        }
    }
    if (!p->pixels) {                   /* not a kind we can show */
        L2dPath *q = l2d_path_new();
        L2dPaint gray = l2d_color(0xFF999999);
        L2dStroke thin = { .width = 0.75 };
        l2d_fill_rect(c, x, y, w, h, 0xFFEEEEEE);
        l2d_path_rect(q, x, y, w, h);
        l2d_path_move(q, x, y);
        l2d_path_line(q, x + w, y + h);
        l2d_path_move(q, x + w, y);
        l2d_path_line(q, x, y + h);
        l2d_stroke(c, q, &thin, &gray);
        l2d_path_free(q);
        return;
    }
    double kx = 1 - p->crop[LEFT] - p->crop[RIGHT], ky = 1 - p->crop[TOP] - p->crop[BOTTOM];
    if (kx > 0.001 && ky > 0.001 && (fabs(kx - 1) > 1e-4 || fabs(ky - 1) > 1e-4)) {
        l2d_save(c);
        l2d_clip_rect(c, x, y, w, h);
        l2d_image(c, p->pixels, x - w / kx * p->crop[LEFT], y - h / ky * p->crop[TOP], w / kx, h / ky);
        l2d_restore(c);
    } else {
        l2d_image(c, p->pixels, x, y, w, h);
    }
    if (d->pixels > PIXELS_KEPT)        /* they are read again when next seen */
        close_pictures(d);
}

/* ---- Drawing, and the way back -------------------------------------------------------------------- */

static void draw_line(L2dCanvas *c, const struct piece *p)
{
    L2dPath *q = l2d_path_new();
    L2dPaint ink = l2d_color(p->line.color);
    double w = p->line.width;
    L2dStroke s = { .width = w, .cap = L2D_SQUARE };
    if (p->line.style == LINE_DASHED) {
        s.cap = L2D_BUTT;
        s.dash[0] = fmax(3 * w, 2);
        s.dash[1] = fmax(2 * w, 1.5);
        s.ndash = 2;
    } else if (p->line.style == LINE_DOTTED) {
        s.cap = L2D_ROUND_CAP;
        s.dash[1] = 2 * w;
        s.ndash = 2;
    }
    if (p->line.style == LINE_DOUBLE) {
        double dx = p->w > 0 ? 0 : w, dy = p->w > 0 ? w : 0;
        s.width = fmax(w * 0.7, 0.35);
        l2d_path_move(q, p->x - dx, p->y - dy);
        l2d_path_line(q, p->x + p->w - dx, p->y + p->h - dy);
        l2d_path_move(q, p->x + dx, p->y + dy);
        l2d_path_line(q, p->x + p->w + dx, p->y + p->h + dy);
    } else {
        l2d_path_move(q, p->x, p->y);
        l2d_path_line(q, p->x + p->w, p->y + p->h);
    }
    l2d_stroke(c, q, &s, &ink);
    l2d_path_free(q);
}

static const struct page *page_at(const OfDoc *d, int i) { return i >= 0 && i < d->npages ? &d->pages[i] : NULL; }

int doc_pages(const OfDoc *d) { return d->npages; }

void doc_page_size(const OfDoc *d, int i, double *w, double *h)
{
    const struct page *p = page_at(d, i);
    *w = p ? p->section->w : 0;
    *h = p ? p->section->h : 0;
}

double doc_page_used(const OfDoc *d, int i)
{
    const struct page *pg = page_at(d, i);
    double y = 0;
    for (const struct piece *p = pg ? pg->s.first : NULL; p; p = p->next)
        y = fmax(y, p->y + p->h);
    return y;
}

void doc_draw(OfDoc *d, int i, L2dCanvas *c) { doc_draw_part(d, i, c, 0, INFINITY); }

void doc_draw_part(OfDoc *d, int i, L2dCanvas *c, double top, double bottom)
{
    const struct page *pg = page_at(d, i);
    if (!pg)
        return;
    l2d_fill_rect(c, 0, 0, pg->section->w, pg->section->h, d->paper ? d->paper : 0xFFFFFFFF);
    for (int layer = 0; layer < LAYERS; layer++)
        for (const struct piece *p = pg->s.first; p; p = p->next) {
            if (p->layer != layer || p->y > bottom + 40 || p->y + p->h < top - 40)    /* (letters reach out of their lines) */
                continue;
            if (p->kind == PIECE_AREA) {
                l2d_fill_rect(c, p->x, p->y, p->w, p->h, p->color);
            } else if (p->kind == PIECE_LINE) {
                draw_line(c, p);
            } else if (p->kind == PIECE_PICTURE) {
                struct shown s = { d, p->picture };
                draw_picture(&s, c, p->x, p->y, p->w, p->h);
                if (p->link)
                    l2d_link(c, p->x, p->y, p->w, p->h, p->link);
            } else {
                tl_draw(p->t, c, p->x, p->y, p->first, p->last);
            }
        }
}

const char *doc_text(const OfDoc *d, size_t *n)
{
    if (n)
        *n = d->ntext;
    return d->text ? d->text : "";
}

/* What y in a piece is in its text's own lines. */
static double text_y(const struct piece *p, double y) { return y - p->y + tl_line(p->t, p->first)->y; }

long doc_hit(const OfDoc *d, int i, double x, double y)
{
    const struct page *pg = page_at(d, i);
    const struct piece *best = NULL;
    double near = INFINITY;
    for (const struct piece *p = pg ? pg->s.first : NULL; p; p = p->next) {
        if (p->kind != PIECE_TEXT || p->offset < 0)
            continue;
        double dx = x < p->x ? p->x - x : x > p->x + p->w ? x - p->x - p->w : 0;
        double dy = y < p->y ? p->y - y : y > p->y + p->h ? y - p->y - p->h : 0, far = dy * 1000 + dx;
        if (far < near) {
            near = far;
            best = p;
        }
    }
    if (!best)
        return -1;
    const TlLine *a = tl_line(best->t, best->first), *b = tl_line(best->t, best->last);
    double ty = fmin(fmax(text_y(best, y), a->y + EPS), b->y + b->height - EPS);
    return best->offset + (long)tl_hit(best->t, x - best->x, ty);
}

struct boxes { const struct piece *p; void (*box)(void *, double, double, double, double); void *data; };
static void one_box(void *data, double x, double y, double w, double h)
{
    struct boxes *b = data;
    const TlLine *first = tl_line(b->p->t, b->p->first), *last = tl_line(b->p->t, b->p->last);
    if (y + h / 2 < first->y || y + h / 2 > last->y + last->height)
        return;
    b->box(b->data, b->p->x + x, b->p->y + y - first->y, w, h);
}

void doc_boxes(const OfDoc *d, int i, size_t from, size_t to, void (*box)(void *, double, double, double, double), void *data)
{
    const struct page *pg = page_at(d, i);
    for (const struct piece *p = pg ? pg->s.first : NULL; p; p = p->next) {
        size_t n;
        if (p->kind != PIECE_TEXT || p->offset < 0)
            continue;
        tl_string(p->t, &n);
        size_t at = (size_t)p->offset;
        if (to <= at || from >= at + n)
            continue;
        struct boxes b = { p, box, data };
        tl_boxes(p->t, from > at ? from - at : 0, to < at + n ? to - at : n, one_box, &b);
    }
}

int doc_page_of(const OfDoc *d, size_t offset, double *y)
{
    int found = -1;
    size_t best = 0;
    for (int i = 0; i < d->npages; i++)
        for (const struct piece *p = d->pages[i].s.first; p; p = p->next) {
            if (p->kind != PIECE_TEXT || p->offset < 0)
                continue;
            for (int k = p->first; k <= p->last; k++) {
                const TlLine *l = tl_line(p->t, k);
                size_t at = (size_t)p->offset + l->start;
                if (at > offset || (found >= 0 && at < best))
                    continue;
                best = at;
                found = i;
                if (y)
                    *y = p->y + l->y - tl_line(p->t, p->first)->y;
            }
        }
    return found;
}

const char *doc_link_at(const OfDoc *d, int i, double x, double y)
{
    const struct page *pg = page_at(d, i);
    for (const struct piece *p = pg ? pg->s.first : NULL; p; p = p->next) {
        if (x < p->x || y < p->y || x > p->x + p->w || y > p->y + p->h)
            continue;
        const char *l = p->kind == PIECE_PICTURE ? p->link : p->kind == PIECE_TEXT ? tl_link_at(p->t, x - p->x, text_y(p, y)) : NULL;
        if (l)
            return l;
    }
    return NULL;
}

int doc_anchor(const OfDoc *d, const char *name, double *y)
{
    name += *name == '#';
    for (int i = 0; i < d->nanchors; i++)
        if (!strcmp(d->anchors[i].name, name))
            return doc_page_of(d, d->anchors[i].offset, y);
    return -1;
}

int doc_heading(const OfDoc *d, int i, DocHeading *h)
{
    if (i < 0 || i >= d->nheadings)
        return -1;
    h->level = d->headings[i].level;
    h->title = d->headings[i].title;
    h->y = 0;
    h->page = doc_page_of(d, d->headings[i].offset, &h->y);
    return 0;
}

/* ---- Finding ---------------------------------------------------------------------------------------- */

static size_t match(const char *s, const char *what)
{
    const char *p = s;
    while (*what) {
        if (!*p)
            return 0;
        uint32_t a = next_char(&p), b = next_char(&what);
        if (a == 0xAD && b != 0xAD) {   /* a soft hyphen in the word is not seen */
            if (!*p)
                return 0;
            a = next_char(&p);
        }
        if (a == 0xA0 || a == '\t' || a == '\n')
            a = ' ';
        if (a != b && towlower((wint_t)a) != towlower((wint_t)b))
            return 0;
    }
    return (size_t)(p - s);
}

long doc_find(const OfDoc *d, const char *what, size_t from, int backward, size_t *length)
{
    if (!*what || !d->text)
        return -1;
    for (long i = (long)from - (backward ? 1 : 0); i >= 0 && i < (long)d->ntext; i += backward ? -1 : 1) {
        if ((d->text[i] & 0xC0) == 0x80)
            continue;
        size_t n = match(d->text + i, what);
        if (n) {
            if (length)
                *length = n;
            return i;
        }
    }
    return -1;
}

/* ---- As a PDF ----------------------------------------------------------------------------------------- */

int doc_export_pdf(OfDoc *d, const char *path)
{
    PdfOut *o = pdf_create(path);
    if (!o)
        return -1;
    PdfInfo info = { .title = d->title, .author = d->author, .subject = d->subject, .creator = "LeptOS Documents", .lang = d->lang };
    pdf_info(o, &info);
    for (int i = 0; i < d->npages; i++) {
        L2dCanvas *c = pdf_page(o, d->pages[i].section->w, d->pages[i].section->h);
        if (!c) {
            pdf_cancel(o);
            return -1;
        }
        doc_draw(d, i, c);
    }
    for (int i = 0; i < d->nanchors; i++) {
        double y = 0;
        int p = doc_page_of(d, d->anchors[i].offset, &y);
        if (p >= 0)
            pdf_anchor(o, d->anchors[i].name, p + 1, y);
    }
    int level = -1;
    for (int i = 0; i < d->nheadings; i++) {
        DocHeading h;
        doc_heading(d, i, &h);
        level = h.level > level + 1 ? level + 1 : h.level;
        if (h.page >= 0)
            pdf_outline(o, level, h.title, h.page + 1, h.y);
    }
    return pdf_finish(o);
}

void doc_close(OfDoc *d)
{
    if (!d)
        return;
    close_pictures(d);
    for (int i = 0; i < d->ntexts; i++)
        tl_free(d->texts[i]);
    for (struct mem *m = d->mem, *next; m; m = next) {
        next = m->next;
        free(m);
    }
    of_zip_close(d->zip);
    free(d->texts);
    free(d->pages);
    free(d->text);
    free(d->anchors);
    free(d->headings);
    free(d->spare);
    free(d);
}
