/*
 * props.c - what a sheet has besides cells: its paper, filter and charts;
 * and the book's font.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sheet_in.h"

static void *need(void *p)
{
    if (!p)
        abort();
    return p;
}

struct props *props_new(void)
{
    struct props *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->page = (ShPage){ .width = 595.3, .height = 841.9, .left = 50, .right = 50, .top = 54, .bottom = 54, .scale = 1, .title0 = -1, .title1 = -1 };
    p->width = 64;
    p->height = 14;
    return p;
}

struct props *props_copy(const struct props *p)
{
    struct props *c = need(malloc(sizeof *c));
    *c = *p;
    c->chart = p->nchart ? need(malloc((size_t)p->nchart * sizeof *c->chart)) : NULL;
    for (int i = 0; i < p->nchart; i++) {
        c->chart[i] = p->chart[i];
        for (int j = 0; j < SH_SERIES * 3; j++)
            if (p->chart[i].e[j / 3][j % 3])
                c->chart[i].e[j / 3][j % 3] = need(expr_copy(p->chart[i].e[j / 3][j % 3]));
    }
    return c;
}

static void chart_free(struct chart *c)
{
    for (int j = 0; j < SH_SERIES * 3; j++)
        expr_free(c->e[j / 3][j % 3]);
}

void props_free(struct props *p)
{
    if (!p)
        return;
    for (int i = 0; i < p->nchart; i++)
        chart_free(&p->chart[i]);
    free(p->chart);
    free(p);
}

void props_follow(ShBook *b, int (*fn)(void *data, struct expr *e, ShSheet *own), void *data)
{
    for (int i = 0; i < b->nsheet; i++) {
        ShSheet *s = b->sheet[i];
        if (!s->p->nchart)
            continue;
        struct props *p = props_copy(s->p);
        int hit = 0;
        for (int k = 0; k < p->nchart; k++)
            for (int j = 0; j < SH_SERIES * 3; j++)
                if (p->chart[k].e[j / 3][j % 3])
                    hit |= fn(data, p->chart[k].e[j / 3][j % 3], s);
        if (hit)
            put_props(s, p);
        else
            props_free(p);
    }
}

/* ---- One by one -------------------------------------------------------------------- */

#define CHANGE(s, what)                                 \
    do {                                                \
        struct props *p_ = props_copy((s)->p);          \
        what;                                           \
        put_props(s, p_);                               \
        changed((s)->book);                             \
    } while (0)

int  sh_hidden(const ShSheet *s) { return s->p->hidden; }
void sh_set_hidden(ShSheet *s, int on) { CHANGE(s, p_->hidden = on != 0); }
int  sh_gridlines(const ShSheet *s) { return !s->p->nogrid; }
void sh_set_gridlines(ShSheet *s, int on) { CHANGE(s, p_->nogrid = !on); }
void sh_page(const ShSheet *s, ShPage *out) { *out = s->p->page; }
void sh_set_page(ShSheet *s, const ShPage *g) { CHANGE(s, p_->page = *g); }

int sh_filter(const ShSheet *s, ShRange *out)
{
    if (out && s->p->filter)
        *out = s->p->fr;
    return s->p->filter;
}
void sh_set_filter(ShSheet *s, const ShRange *r)
{
    CHANGE(s, (p_->filter = r != NULL, p_->fr = r ? *r : (ShRange){ 0, 0, 0, 0 }));
}

void sh_default_size(const ShSheet *s, double *width, double *height)
{
    if (width) *width = s->p->width;
    if (height) *height = s->p->height;
}

void sh_book_font(const ShBook *b, const char **name, double *size)
{
    if (name) *name = b->font;
    if (size) *size = b->size;
}
void sh_set_book_font(ShBook *b, const char *name, double size)
{
    if (name && *name)
        snprintf(b->font, sizeof b->font, "%s", name);
    if (size > 0)
        b->size = size;
    b->serial++;
}

unsigned sh_lost(const ShBook *b) { return b->lost; }

/* ---- Charts --------------------------------------------------------------------------- */

/* Hues that people who see colours differently tell apart, in this order. */
long sh_chart_color(int i)
{
    static const long palette[8] = { 0x257DE0, 0xF47230, 0x00B894, 0xF2A600, 0xEE7FAC, 0x008A17, 0x6A4CE2, 0xEC4647 };
    return palette[(unsigned)i % 8];
}

int sh_charts(const ShSheet *s) { return s->p->nchart; }

int sh_chart(const ShSheet *s, int i, ShChart *out)
{
    if (i < 0 || i >= s->p->nchart)
        return -1;
    const struct chart *c = &s->p->chart[i];
    *out = c->c;
    for (int k = 0; k < c->c.n; k++) {
        char *to[3] = { out->series[k].name, out->series[k].values, out->series[k].labels };
        for (int j = 0; j < 3; j++) {
            struct out o = { 0 };
            if (c->e[k][j])
                expr_print(&o, s->book, c->e[k][j], D_USER);
            snprintf(to[j], sizeof out->series[k].name, "%.*s", (int)o.n, o.p ? o.p : "");
            free(o.p);
        }
    }
    return 0;
}

int sh_set_chart(ShSheet *s, int i, const ShChart *c)
{
    if (i < 0 || i > s->p->nchart || (!c && i == s->p->nchart) || (c && (c->n < 0 || c->n > SH_SERIES)))
        return -1;
    struct chart n;
    memset(&n, 0, sizeof n);
    if (c) {
        n.c = *c;
        for (int k = 0; k < c->n; k++) {
            const char *from[3] = { c->series[k].name, c->series[k].values, c->series[k].labels };
            for (int j = 0; j < 3; j++) {
                const char *t = from[j] + (*from[j] == '=');
                if (*t && !(n.e[k][j] = expr_parse(s->book, t, D_USER, NULL, 0))) {
                    chart_free(&n);
                    return -1;
                }
                int op = n.e[k][j] ? n.e[k][j]->root->op : X_REF;
                if (op != X_REF && !(j == 0 && op == X_STR)) {
                    chart_free(&n);
                    return -1;
                }
                if (n.e[k][j] && op == X_REF && n.e[k][j]->root->ref.sheet == s)
                    n.e[k][j]->root->ref.sheet = NULL;  /* its own: need not be said */
            }
            n.c.series[k].name[0] = n.c.series[k].values[0] = n.c.series[k].labels[0] = '\0';
        }
    }
    struct props *p = props_copy(s->p);
    if (i == p->nchart) {
        p->chart = need(realloc(p->chart, (size_t)(p->nchart + 1) * sizeof *p->chart));
        p->chart[p->nchart++] = n;
    } else {
        chart_free(&p->chart[i]);
        if (c)
            p->chart[i] = n;
        else
            memmove(&p->chart[i], &p->chart[i + 1], (size_t)(--p->nchart - i) * sizeof *p->chart);
    }
    put_props(s, p);
    changed(s->book);
    return 0;
}

int sh_parse_area(ShSheet *own, const char *text, ShSheet **sheet, ShRange *out)
{
    struct ref r;
    size_t n = ref_parse(own->book, text + (*text == '='), D_USER, &r);
    if (!n || text[n + (*text == '=')] || r.flags & R_BAD)
        return -1;
    if (sheet)
        *sheet = r.sheet ? r.sheet : own;
    *out = (ShRange){ r.r0, r.c0, r.r1, r.c1 };
    return 0;
}
