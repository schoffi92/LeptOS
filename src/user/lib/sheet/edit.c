/*
 * edit.c - rows and columns in and out, copy, paste, move, fill, sort, find.
 */
#include <math.h>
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
static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }

/* ---- Rows and columns ------------------------------------------------------------------ */

/* The merged cells after n were put in at `at`, or -n taken out. */
static void shift_merges(ShSheet *s, int cols, int at, int n)
{
    ShRange *m = need(malloc((size_t)(s->nmerge + 1) * sizeof *m));
    int count = 0, moved = 0;
    for (int i = 0; i < s->nmerge; i++) {
        ShRange r = s->merge[i];
        int *a = cols ? &r.c0 : &r.r0, *b = cols ? &r.c1 : &r.r1;
        if (n > 0) {
            if (*a >= at) *a += n;
            if (*b >= at) *b += n;
        } else {
            int end = at - n;           /* the first that stays */
            *a = *a >= end ? *a + n : least(*a, at);
            *b = *b >= end ? *b + n : least(*b, at - 1);
        }
        moved |= memcmp(&r, &s->merge[i], sizeof r) != 0;
        if (*a <= *b && (r.r0 != r.r1 || r.c0 != r.c1))
            m[count++] = r;
    }
    if (moved)
        put_merges(s, m, count);
    free(m);
}

static void empty(ShSheet *s, ShRange r);

/* The last n rows (columns) are pushed over the edge: -1 if something is in
   them; looks alone just go. */
static int edge_free(const ShSheet *s, int cols, int at, int n)
{
    int from = most(at, (cols ? SH_COLS : SH_ROWS) - n);
    for (int i = 0; i < s->nmerge; i++)
        if ((cols ? s->merge[i].c1 : s->merge[i].r1) >= from)
            return -1;
    if (!cols)
        return sh_next_row(s, from - 1) >= 0 ? -1 : 0;
    for (int i = 0; i < s->nrow; i++)
        if (s->row[i] && sh_next_col(s, i, from - 1) >= 0)
            return -1;
    return 0;
}
static void edge_clear(ShSheet *s, int cols, int at, int n)
{
    int from = most(at, (cols ? SH_COLS : SH_ROWS) - n);
    empty(s, cols ? (ShRange){ 0, from, SH_ROWS - 1, SH_COLS - 1 } : (ShRange){ from, 0, SH_ROWS - 1, SH_COLS - 1 });
    for (int i = from; cols && i < s->ncol; i++)
        put_colprop(s, i, 0, 0);
    for (int i = from; !cols && i < s->nrow; i++)
        put_rowprop(s, i, 0, 0);
}

int sh_insert_rows(ShSheet *s, int at, int n)
{
    if (at < 0 || n < 1 || at >= SH_ROWS || n > SH_ROWS || edge_free(s, 0, at, n) != 0)
        return -1;
    n = least(n, SH_ROWS - at);
    sh_begin(s->book);
    edge_clear(s, 0, at, n);
    shift_merges(s, 0, at, n);
    put_structure(s, 0, at, n);
    /* Between two rows that look alike the new ones do too. */
    struct row *a = at > 0 && at - 1 < s->nrow ? s->row[at - 1] : NULL, *b = at + n < s->nrow ? s->row[at + n] : NULL;
    if (a && b && n <= 1000) {
        if (a->style == b->style && a->style)
            for (int i = 0; i < n; i++)
                put_rowprop(s, at + i, 0, a->style);
        for (int j = 0; j < a->n; j++) {
            int col = a->cell[j]->col, style = a->cell[j]->style;
            if (style == style_of(s, at + n, col))
                for (int i = 0; i < n; i++)
                    put_style(s, at + i, col, style);
        }
    }
    sh_end(s->book);
    return 0;
}

int sh_insert_cols(ShSheet *s, int at, int n)
{
    if (at < 0 || n < 1 || at >= SH_COLS || n > SH_COLS || edge_free(s, 1, at, n) != 0)
        return -1;
    n = least(n, SH_COLS - at);
    sh_begin(s->book);
    edge_clear(s, 1, at, n);
    shift_merges(s, 1, at, n);
    put_structure(s, 1, at, n);
    if (at > 0)
        for (int i = 0; i < n; i++)
            if (style_of(s, SH_ROWS - 1, at - 1) == style_of(s, SH_ROWS - 1, at + n))
                put_colprop(s, at + i, 0, style_of(s, SH_ROWS - 1, at - 1));
    for (int r = 0; at > 0 && r < s->nrow; r++) {
        struct cell *a = cell_at(s, r, at - 1);
        if (a && a->style && a->style == style_of(s, r, at + n))
            for (int i = 0; i < n; i++)
                put_style(s, r, at + i, a->style);
    }
    sh_end(s->book);
    return 0;
}

/* Nothing left in the cells there, not even how they look. */
static void empty(ShSheet *s, ShRange r)
{
    for (int i = r.r0; i <= r.r1 && i < s->nrow; i++) {
        struct row *w = s->row[i];
        for (int j = w ? row_from(w, r.c0) : 0; w && j < w->n && w->cell[j]->col <= r.c1;) {
            int n = w->n, col = w->cell[j]->col;
            if (w->cell[j]->k.kind != SH_EMPTY)
                put_content(s, i, col, (struct content){ 0 });
            if (w->n == n)
                put_style(s, i, col, w->style ? w->style : col < s->ncol ? s->col[col].style : 0);
            if (w->n == n)
                j++;
        }
    }
}

void sh_delete_rows(ShSheet *s, int at, int n)
{
    if (at < 0 || n < 1 || at >= SH_ROWS)
        return;
    n = least(n, SH_ROWS - at);
    sh_begin(s->book);
    empty(s, (ShRange){ at, 0, at + n - 1, SH_COLS - 1 });
    for (int i = at; i < at + n && i < s->nrow; i++)
        put_rowprop(s, i, 0, 0);
    shift_merges(s, 0, at, -n);
    put_structure(s, 0, at, -n);
    sh_end(s->book);
}

void sh_delete_cols(ShSheet *s, int at, int n)
{
    if (at < 0 || n < 1 || at >= SH_COLS)
        return;
    n = least(n, SH_COLS - at);
    sh_begin(s->book);
    empty(s, (ShRange){ 0, at, SH_ROWS - 1, at + n - 1 });
    for (int i = at; i < at + n && i < s->ncol; i++)
        put_colprop(s, i, 0, 0);
    /* Cells that looked like their column have gone; those of styled rows
       go with it. */
    shift_merges(s, 1, at, -n);
    put_structure(s, 1, at, -n);
    sh_end(s->book);
}

/* ---- Copy and paste ------------------------------------------------------------------------ */

struct copied { int r, c, src, style; struct content k; ShValue value; };    /* src: the row it was in; value.text: its own */
struct prop { int at, style; float size; };

struct ShClip {
    unsigned long book;                 /* which: formulas mean its sheets */
    int r0, c0, rows, cols;
    int whole_rows, whole_cols;
    struct copied *v;
    int n, cap;
    struct prop *prop;                  /* of whole rows or columns */
    int nprop;
    ShStyle *style;
    int nstyle, *from;                  /* from: the book's number of each */
    ShRange *merge;
    int nmerge;
};

static int clip_style(ShClip *c, const ShBook *b, int id)
{
    for (int i = c->nstyle - 1; i >= 0; i--)
        if (c->from[i] == id)
            return i;
    c->style = need(realloc(c->style, (size_t)(c->nstyle + 1) * sizeof *c->style));
    c->from = need(realloc(c->from, (size_t)(c->nstyle + 1) * sizeof *c->from));
    c->style[c->nstyle] = b->style[id];
    c->from[c->nstyle] = id;
    return c->nstyle++;
}

static struct copied *clip_cell(ShClip *c, int r, int col)
{
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 64;
        c->v = need(realloc(c->v, (size_t)c->cap * sizeof *c->v));
    }
    struct copied *x = &c->v[c->n++];
    memset(x, 0, sizeof *x);
    x->r = x->src = r;
    x->c = col;
    return x;
}

static void clip_prop(ShClip *c, int at, int style, float size)
{
    if (!style && size == 0)
        return;
    c->prop = need(realloc(c->prop, (size_t)(c->nprop + 1) * sizeof *c->prop));
    c->prop[c->nprop++] = (struct prop){ at, style, size };
}

static ShRange ordered(ShRange r)
{
    ShRange o = { most(0, least(r.r0, r.r1)), most(0, least(r.c0, r.c1)), least(SH_ROWS - 1, most(r.r0, r.r1)), least(SH_COLS - 1, most(r.c0, r.c1)) };
    return o;
}

ShClip *sh_copy(const ShSheet *s, ShRange r)
{
    ShBook *b = s->book;
    ShClip *c = need(calloc(1, sizeof *c));
    r = ordered(r);
    c->book = b->id;
    c->r0 = r.r0;
    c->c0 = r.c0;
    c->rows = r.r1 - r.r0 + 1;
    c->cols = r.c1 - r.c0 + 1;
    c->whole_cols = c->rows == SH_ROWS;
    c->whole_rows = c->cols == SH_COLS;
    if (c->whole_cols)
        for (int i = r.c0; i <= r.c1 && i < s->ncol; i++)
            clip_prop(c, i - r.c0, clip_style(c, b, s->col[i].style), s->col[i].width);
    if (c->whole_rows)
        for (int i = r.r0; i <= r.r1 && i < s->nrow; i++)
            if (s->row[i])
                clip_prop(c, i - r.r0, clip_style(c, b, s->row[i]->style), s->row[i]->height);
    for (int i = r.r0; i <= r.r1 && i < s->nrow; i++) {
        const struct row *w = s->row[i];
        for (int j = w ? row_from(w, r.c0) : 0; w && j < w->n && w->cell[j]->col <= r.c1; j++) {
            const struct cell *a = w->cell[j];
            struct copied *x = clip_cell(c, i - r.r0, a->col - r.c0);
            x->style = clip_style(c, b, a->style);
            content_copy(&x->k, &a->k);
            x->value = sh_value(s, i, a->col);
            if (x->value.type == SH_TEXT)
                x->value.text = need(strdup(x->value.text));
        }
    }
    /* A part of a styled column has its style in every cell. */
    if (!c->whole_cols && !c->whole_rows && (double)c->rows * c->cols <= 4e6)
        for (int i = r.r0; i <= r.r1; i++)
            for (int j = r.c0; j <= r.c1; j++) {
                int style = style_of(s, i, j);
                if (style && !cell_at(s, i, j))
                    clip_cell(c, i - r.r0, j - r.c0)->style = clip_style(c, b, style);
            }
    for (int i = 0; i < s->nmerge; i++) {
        ShRange m = s->merge[i];
        if (m.r0 < r.r0 || m.r1 > r.r1 || m.c0 < r.c0 || m.c1 > r.c1)
            continue;
        c->merge = need(realloc(c->merge, (size_t)(c->nmerge + 1) * sizeof *c->merge));
        c->merge[c->nmerge++] = (ShRange){ m.r0 - r.r0, m.c0 - r.c0, m.r1 - r.r0, m.c1 - r.c0 };
    }
    return c;
}

void sh_clip_free(ShClip *c)
{
    if (!c)
        return;
    for (int i = 0; i < c->n; i++) {
        content_free(&c->v[i].k);
        if (c->v[i].value.type == SH_TEXT)
            free((char *)(uintptr_t)c->v[i].value.text);
    }
    free(c->v);
    free(c->prop);
    free(c->style);
    free(c->from);
    free(c->merge);
    free(c);
}

void sh_clip_size(const ShClip *c, int *rows, int *cols)
{
    if (rows) *rows = c->rows;
    if (cols) *cols = c->cols;
}

/* Where row r of the clip is among those taken, or -1. */
static int taken(const int *row, int n, int r)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (row[mid] < r) lo = mid + 1;
        else hi = mid;
    }
    return lo < n && row[lo] == r ? lo : -1;
}

ShClip *sh_clip_rows(const ShClip *c, const int *row, int n)
{
    for (int i = 0; i < n; i++)
        if (row[i] < (i ? row[i - 1] + 1 : 0) || row[i] >= c->rows)
            return NULL;
    if (n < 1)
        return NULL;
    ShClip *o = need(calloc(1, sizeof *o));
    o->book = c->book;
    o->r0 = c->r0;
    o->c0 = c->c0;
    o->rows = n;
    o->cols = c->cols;
    o->whole_rows = c->whole_rows;
    o->whole_cols = c->whole_cols && n == c->rows;
    for (int i = 0; i < c->nprop && (o->whole_rows || o->whole_cols); i++) {
        int at = o->whole_cols ? c->prop[i].at : taken(row, n, c->prop[i].at);
        if (at >= 0)
            clip_prop(o, at, c->prop[i].style, c->prop[i].size);
    }
    o->style = need(malloc((size_t)(c->nstyle + 1) * sizeof *o->style));
    o->from = need(malloc((size_t)(c->nstyle + 1) * sizeof *o->from));
    o->nstyle = c->nstyle;
    if (c->nstyle) {
        memcpy(o->style, c->style, (size_t)c->nstyle * sizeof *o->style);
        memcpy(o->from, c->from, (size_t)c->nstyle * sizeof *o->from);
    }
    for (int i = 0; i < c->n; i++) {
        const struct copied *a = &c->v[i];
        int at = taken(row, n, a->r);
        if (at < 0)
            continue;
        struct copied *x = clip_cell(o, at, a->c);
        x->src = a->src;
        x->style = a->style;
        content_copy(&x->k, &a->k);
        x->value = a->value;
        if (a->value.type == SH_TEXT)
            x->value.text = need(strdup(a->value.text));
    }
    for (int i = 0; i < c->nmerge; i++) {
        ShRange m = c->merge[i];
        int a = taken(row, n, m.r0), z = taken(row, n, m.r1);
        if (a < 0 || z - a != m.r1 - m.r0)
            continue;
        o->merge = need(realloc(o->merge, (size_t)(o->nmerge + 1) * sizeof *o->merge));
        o->merge[o->nmerge++] = (ShRange){ a, m.c0, z, m.c1 };
    }
    return o;
}

static struct content content_of(const ShValue *v)
{
    struct content k = { .kind = (uint8_t)v->type, .error = (uint8_t)v->error, .number = v->number };
    if (v->type == SH_TEXT)
        k.text = need(strdup(v->text));
    return k;
}

static void to_plain(void *data, ShStyle *st) { (void)data; sh_style_init(st); }

/* The clip once, with its first cell at row, col; nothing after r1, c1.
   shift: formulas move along, as copies do. */
static void put_clip(ShSheet *s, int row, int col, int r1, int c1, const ShClip *c, int values, int what, int shift)
{
    ShBook *b = s->book;
    ShRange r = { row, col, least(r1, row + c->rows - 1), least(c1, col + c->cols - 1) };
    int *style = need(malloc((size_t)(c->nstyle + 1) * sizeof *style));
    for (int i = 0; i < c->nstyle; i++)
        style[i] = c->book == b->id ? c->from[i] : style_id(b, &c->style[i]);
    if (what & SH_FORMATS) {
        if (c->whole_cols || c->whole_rows || s->ncol > r.c0 || s->nrow > r.r0)
            sh_restyle(s, c->whole_cols || c->whole_rows ? r : (ShRange){ r.r0, r.c0, s->ncol > r.c0 ? r.r1 : least(r.r1, s->nrow - 1), r.c1 }, to_plain, NULL);
        for (int i = 0; i < c->nprop; i++) {
            const struct prop *p = &c->prop[i];
            if (c->whole_cols && col + p->at <= r.c1)
                put_colprop(s, col + p->at, p->size, style[p->style]);
            if (c->whole_rows && !c->whole_cols && row + p->at <= r.r1)
                put_rowprop(s, row + p->at, p->size, style[p->style]);
        }
        sh_unmerge(s, r);
        for (int i = 0; i < c->nmerge; i++) {
            ShRange m = c->merge[i];
            if (row + m.r1 <= r.r1 && col + m.c1 <= r.c1)
                sh_merge(s, (ShRange){ row + m.r0, col + m.c0, row + m.r1, col + m.c1 });
        }
    }
    if (what & SH_CONTENTS)
        sh_clear(s, r, SH_CONTENTS);
    for (int i = 0; i < c->n; i++) {
        const struct copied *x = &c->v[i];
        int y = row + x->r, z = col + x->c;
        if (y > r.r1 || z > r.c1)
            continue;
        if ((what & SH_CONTENTS) && x->k.kind != SH_EMPTY) {
            struct content k;
            if (x->k.kind == K_FORMULA && (values || c->book != b->id)) {
                k = content_of(&x->value);
            } else {
                content_copy(&k, &x->k);
                if (k.kind == K_FORMULA && shift) {
                    if (y != c->r0 + x->src || z != c->c0 + x->c)
                        expr_remember(k.expr, NULL);    /* it means other cells here */
                    expr_shift(k.expr, y - (c->r0 + x->src), z - (c->c0 + x->c));
                }
            }
            put_content(s, y, z, k);
        }
        if (what & SH_FORMATS)
            put_style(s, y, z, style[x->style]);
    }
    free(style);
}

void sh_paste(ShSheet *s, int row, int col, const ShRange *area, const ShClip *c, int values, int what)
{
    int r1 = least(SH_ROWS - 1, row + c->rows - 1), c1 = least(SH_COLS - 1, col + c->cols - 1);
    if (row < 0 || col < 0 || row >= SH_ROWS || col >= SH_COLS)
        return;
    if (area) {
        r1 = most(r1, least(SH_ROWS - 1, area->r1));
        c1 = most(c1, least(SH_COLS - 1, area->c1));
    }
    sh_begin(s->book);
    for (int y = row; y <= r1; y += c->rows)
        for (int x = col; x <= c1; x += c->cols)
            put_clip(s, y, x, r1, c1, c, values, what, 1);
    sh_end(s->book);
}

/* ---- Moving --------------------------------------------------------------------------------- */

struct trip { ShSheet *from, *to, *own; ShRange r; int dr, dc, hit, inside; };

static void sent(void *data, struct ref *r)
{
    struct trip *t = data;
    ShSheet *s = r->sheet ? r->sheet : t->own;
    if (r->flags & R_BAD)
        return;
    if (s == t->from && r->r0 >= t->r.r0 && r->r1 <= t->r.r1 && r->c0 >= t->r.c0 && r->c1 <= t->r.c1) {
        r->r0 += t->dr;
        r->r1 += t->dr;
        r->c0 += t->dc;
        r->c1 += t->dc;
        if (t->to != t->from || r->sheet)
            r->sheet = t->to == (t->inside ? t->to : t->own) && !r->sheet ? NULL : t->to;
        t->hit = 1;
    } else if (t->inside && !r->sheet && t->to != t->from) {
        r->sheet = t->from;             /* it stayed behind */
        t->hit = 1;
    }
}

static int sent_chart(void *data, struct expr *e, ShSheet *own)
{
    struct trip *t = data;
    t->own = own;
    t->hit = 0;
    expr_each_ref(e->root, sent, t);
    return t->hit;
}

static void send_formula(void *data, struct cell *c)
{
    struct trip *t = data;
    t->own = c->sheet;
    if (t->inside && !(c->sheet == t->to && c->row >= t->r.r0 + t->dr && c->row <= t->r.r1 + t->dr && c->col >= t->r.c0 + t->dc &&
                       c->col <= t->r.c1 + t->dc))
        return;
    if (!t->inside && c->sheet == t->to && c->row >= t->r.r0 + t->dr && c->row <= t->r.r1 + t->dr && c->col >= t->r.c0 + t->dc &&
        c->col <= t->r.c1 + t->dc)
        return;                         /* moved: in the other pass */
    if (t->inside)
        t->own = t->from;               /* what it meant when it was written */
    struct expr *e = need(expr_copy(c->k.expr));
    t->hit = 0;
    expr_each_ref(e->root, sent, t);
    if (t->hit)
        put_content(c->sheet, c->row, c->col, (struct content){ .kind = K_FORMULA, .expr = e });
    else
        expr_free(e);
}

int sh_move(ShSheet *from, ShRange r, ShSheet *to, int row, int col)
{
    ShBook *b = from->book;
    r = ordered(r);
    if (to->book != b || row < 0 || col < 0 || row + (r.r1 - r.r0) >= SH_ROWS || col + (r.c1 - r.c0) >= SH_COLS)
        return -1;
    if (from == to && row == r.r0 && col == r.c0)
        return 0;
    struct trip t = { .from = from, .to = to, .r = r, .dr = row - r.r0, .dc = col - r.c0 };
    ShClip *c = sh_copy(from, r);
    sh_begin(b);
    sh_clear(from, r, SH_ALL);
    put_clip(to, row, col, SH_ROWS - 1, SH_COLS - 1, c, 0, SH_ALL, 0);
    sh_clip_free(c);
    each_formula(b, send_formula, &t);
    t.inside = 1;
    each_formula(b, send_formula, &t);
    /* Names follow too. */
    struct named *v = need(calloc((size_t)b->nname + 1, sizeof *v));
    int any = 0;
    t.inside = 0;
    t.own = NULL;
    for (int i = 0; i < b->nname; i++) {
        v[i] = (struct named){ need(strdup(b->name[i].name)), b->name[i].sheet, need(expr_copy(b->name[i].expr)) };
        t.hit = 0;
        expr_each_ref(v[i].expr->root, sent, &t);
        any |= t.hit;
    }
    props_follow(b, sent_chart, &t);
    if (any) {
        put_names(b, v, b->nname);
    } else {
        for (int i = 0; i < b->nname; i++) {
            free(v[i].name);
            expr_free(v[i].expr);
        }
        free(v);
    }
    sh_end(b);
    return 0;
}

/* ---- Going on with a series --------------------------------------------------------------------- */

/* "Item 7 b" is "Item ", 7 and " b"; the last number counts. 0: none. */
struct numbered { size_t before, digits; double n; };
static int numbered(const char *s, struct numbered *x)
{
    size_t end = strlen(s), a;
    while (end > 0 && !(s[end - 1] >= '0' && s[end - 1] <= '9'))
        end--;
    for (a = end; a > 0 && s[a - 1] >= '0' && s[a - 1] <= '9'; a--)
        ;
    if (end == a || end - a > 15)
        return 0;
    x->before = a;
    x->digits = end - a;
    x->n = strtod(s + a, NULL);
    return 1;
}

/* January, Jan, Monday, Mon in the book's language or English: the list, how
   long it is and which it is. */
static int listed(const ShBook *b, const char *s, const char *const **list, int *n)
{
    const struct lang *l[2] = { b->lang, sh_lang("en") };
    for (int i = 0; i < 2; i++) {
        const char *const *all[4] = { l[i]->months, l[i]->mon, l[i]->days, l[i]->day };
        for (int k = 0; k < 4; k++)
            for (int j = 0; j < (k < 2 ? 12 : 7); j++)
                if (!text_cmp(all[k][j], s)) {
                    *list = all[k];
                    *n = k < 2 ? 12 : 7;
                    return j;
                }
    }
    return -1;
}

/* Written as big or small as the one it follows. */
static char *like(const char *word, const char *model)
{
    char *o = need(calloc(strlen(word) * 2 + 5, 1)), *p = o;
    uint32_t c, first = 0, second = 0;
    size_t n = utf8_get(model, &first);
    utf8_get(model + n, &second);
    int big = upper(first) == first && fold(first) != first, all = big && upper(second) == second && fold(second) != second;
    for (int i = 0; *word; i++) {
        word += utf8_get(word, &c);
        p += utf8_put(p, all || (i == 0 && big) ? upper(c) : i == 0 ? fold(c) : c);
    }
    return o;
}

enum { G_REPEAT, G_LINE, G_MONTHS, G_LIST, G_NUMBERED };
struct series { int how, n, list_n, list_at; double at, step; const char *const *list; int day; };

/* What the n cells are the beginning of. */
static struct series series(const ShBook *b, const struct content *k, const int *style, int n)
{
    struct series g = { .how = G_REPEAT, .n = n };
    int numbers = 1, texts = 1, dates = 1;
    for (int i = 0; i < n; i++) {
        numbers &= k[i].kind == SH_NUMBER;
        texts &= k[i].kind == SH_TEXT;
        dates &= k[i].kind == SH_NUMBER && (sh_format_dates(b->style[style[i]].format) & SH_DAYS) != 0;
    }
    if (numbers) {
        int y, m, d, y0, m0, d0, months = 0;
        if (dates && n > 1) {           /* the same day of each month? */
            day_parts((long)(k[0].number + b->epoch), &y0, &m0, &d0);
            day_parts((long)(k[1].number + b->epoch), &y, &m, &d);
            months = (y - y0) * 12 + m - m0;
            for (int i = 1; i < n && months; i++) {
                day_parts((long)(k[i].number + b->epoch), &y, &m, &d);
                if (d != d0 || (y - y0) * 12 + m - m0 != months * i)
                    months = 0;
            }
            if (months) {
                g.how = G_MONTHS;
                g.at = k[0].number;
                g.step = months;
                return g;
            }
        }
        if (n == 1 && !dates)
            return g;                   /* one number: the same again */
        /* The line nearest to them: exactly them if their steps are equal. */
        double sx = 0, sy = 0, xx = 0, xy = 0;
        int equal = 1;
        for (int i = 0; i < n; i++) {
            sx += i;
            sy += k[i].number;
            xx += (double)i * i;
            xy += i * k[i].number;
            if (i > 1 && fabs((k[i].number - k[i - 1].number) - (k[1].number - k[0].number)) > 1e-9 * (1 + fabs(k[i].number)))
                equal = 0;
        }
        g.how = G_LINE;
        g.step = n == 1 ? 1 : equal ? k[1].number - k[0].number : (n * xy - sx * sy) / (n * xx - sx * sx);
        g.at = n == 1 || equal ? k[0].number : (sy - g.step * sx) / n;
        return g;
    }
    if (!texts)
        return g;
    int same = 1, count = 0, step = 1;
    for (int i = 0; i < n && same; i++) {
        const char *const *list;
        int c, at = listed(b, k[i].text, &list, &c);
        if (at < 0 || (i && list != g.list)) {
            same = 0;
        } else if (!i) {
            g.list = list;
            g.list_n = count = c;
            g.list_at = at;
        } else {
            if (i == 1)
                step = (at - g.list_at + count) % count;
            if ((g.list_at + step * i) % count != at)
                same = 0;
        }
    }
    if (same && step) {
        g.how = G_LIST;
        g.step = step;
        return g;
    }
    struct numbered a, x;
    if (!numbered(k[0].text, &a))
        return g;
    g.at = a.n;
    g.step = 1;
    for (int i = 1; i < n; i++) {
        size_t rest = a.before + a.digits;
        if (!numbered(k[i].text, &x) || x.before != a.before || memcmp(k[0].text, k[i].text, a.before) ||
            strcmp(k[0].text + rest, k[i].text + x.before + x.digits))
            return g;
        if (i == 1)
            g.step = x.n - a.n;
        if (x.n != a.n + g.step * i)
            return g;
    }
    g.how = G_NUMBERED;
    return g;
}

static struct content with_number(const char *text, double n)
{
    struct numbered x;
    struct content k = { .kind = SH_TEXT };
    size_t size = strlen(text) + 40;
    k.text = need(malloc(size));
    numbered(text, &x);
    snprintf(k.text, size, "%.*s%0*.0f%s", (int)x.before, text, text[x.before] == '0' ? (int)x.digits : 0, fabs(n), text + x.before + x.digits);
    return k;
}

void sh_fill(ShSheet *s, ShRange from, ShRange to)
{
    ShBook *b = s->book;
    from = ordered(from);
    to = ordered(to);
    int down = to.r0 != from.r0 || to.r1 != from.r1, n = down ? from.r1 - from.r0 + 1 : from.c1 - from.c0 + 1;
    int lanes = down ? from.c1 - from.c0 + 1 : from.r1 - from.r0 + 1;
    int first = down ? to.r0 - from.r0 : to.c0 - from.c0, last = down ? to.r1 - from.r0 : to.c1 - from.c0;
    if (first > 0 || last < n - 1 || n > 100000)
        return;
    struct content *k = need(calloc((size_t)n, sizeof *k));
    int *style = need(calloc((size_t)n, sizeof *style));
    sh_begin(b);
    for (int l = 0; l < lanes; l++) {
        int row = down ? from.r0 : from.r0 + l, col = down ? from.c0 + l : from.c0;
        if (l >= 1000 && !down) {       /* whole columns: as far as something is */
            int used;
            sh_used(s, &used, NULL);
            if (row >= used)
                break;
        }
        for (int i = 0; i < n; i++) {
            int y = down ? row + i : row, x = down ? col : col + i;
            const struct cell *c = cell_at(s, y, x);
            style[i] = style_of(s, y, x);
            if (c)
                content_copy(&k[i], &c->k);
        }
        struct series g = series(b, k, style, n);
        for (int p = first; p <= last; p++) {
            if (p >= 0 && p < n)
                continue;
            int i = (p % n + n) % n, turn = (p - i) / n, y = down ? row + p : row, x = down ? col : col + p;
            struct content v = { 0 };
            struct numbered num;
            char t[40];
            switch (g.how) {
            case G_LINE:
                snprintf(t, sizeof t, "%.15g", g.at + g.step * p);
                v = (struct content){ .kind = SH_NUMBER, .number = strtod(t, NULL) };
                break;
            case G_MONTHS: {
                int yy, m, d;
                long day = (long)floor(g.at);
                day_parts(day + (long)b->epoch, &yy, &m, &d);
                long end = days_of(yy, m + (int)g.step * p + 1, 1) - 1, at = days_of(yy, m + (int)g.step * p, d);
                v = (struct content){ .kind = SH_NUMBER, .number = (double)(at > end ? end : at) - b->epoch + (g.at - (double)day) };
                break;
            }
            case G_LIST: {
                int at = (int)((g.list_at + (long)g.step * p) % g.list_n);
                v = (struct content){ .kind = SH_TEXT, .text = like(g.list[at < 0 ? at + g.list_n : at], k[i].text) };
                break;
            }
            case G_NUMBERED:
                v = with_number(k[i].text, g.at + g.step * p);
                break;
            default:
                if (k[i].kind == SH_TEXT && numbered(k[i].text, &num)) {
                    v = with_number(k[i].text, num.n + turn);
                    break;
                }
                content_copy(&v, &k[i]);
                if (v.kind == K_FORMULA) {
                    expr_remember(v.expr, NULL);
                    expr_shift(v.expr, down ? p - i : 0, down ? 0 : p - i);
                }
            }
            put_content(s, y, x, v);
            put_style(s, y, x, style[i]);
        }
        for (int i = 0; i < n; i++)
            content_free(&k[i]);
    }
    free(k);
    free(style);
    sh_end(b);
}

/* ---- Sorting ------------------------------------------------------------------------------------------- */

struct sorting { struct calc k; int n; const int *down; };
struct line { const struct sorting *by; int row; struct val key[3]; };

static int by_keys(const void *a, const void *b)
{
    const struct line *x = a, *y = b;
    for (int i = 0; i < x->by->n; i++) {
        const struct val *p = &x->key[i], *q = &y->key[i];
        int e = (p->t == V_EMPTY) - (q->t == V_EMPTY), d;
        if (e)
            return e;                   /* the empty ones last, either way */
        if (p->t == V_EMPTY)
            continue;
        if (p->t == V_ERR || q->t == V_ERR)
            d = (p->t == V_ERR) - (q->t == V_ERR);
        else
            d = compare((struct calc *)(uintptr_t)&x->by->k, *p, *q);
        if (d)
            return x->by->down[i] ? -d : d;
    }
    return x->row < y->row ? -1 : 1;    /* else as they were */
}

void sh_sort(ShSheet *s, ShRange r, const int *cols, const int *down, int n, int header)
{
    int rows;
    ShBook *b = s->book;
    r = ordered(r);
    sh_used(s, &rows, NULL);
    r.r1 = least(r.r1, rows - 1);
    r.r0 += header != 0;
    int count = r.r1 - r.r0 + 1;
    if (count < 2 || n < 1 || n > 3)
        return;
    struct sorting by = { .k = { .b = b, .sheet = s, .pool = &b->scratch }, .n = n, .down = down };
    struct line *l = need(calloc((size_t)count, sizeof *l));
    for (int i = 0; i < count; i++) {
        l[i].by = &by;
        l[i].row = r.r0 + i;
        for (int j = 0; j < n; j++)
            l[i].key[j] = cell_val(&by.k, s, r.r0 + i, cols[j]);
    }
    qsort(l, (size_t)count, sizeof *l, by_keys);
    /* Take out all that moves, then put it where it goes. */
    ShClip *c = sh_copy(s, r);
    int *to = need(malloc((size_t)count * sizeof *to));
    for (int i = 0; i < count; i++)
        to[l[i].row - r.r0] = i;
    sh_begin(b);
    sh_unmerge(s, r);
    for (int i = 0; i < count; i++)
        if (to[i] != i)
            empty(s, (ShRange){ r.r0 + i, r.c0, r.r0 + i, r.c1 });
    for (int i = 0; i < c->n; i++) {
        struct copied *x = &c->v[i];
        if (to[x->r] == x->r)
            continue;
        if (x->k.kind == K_FORMULA)
            expr_shift(x->k.expr, to[x->r] - x->r, 0);
        if (x->k.kind != SH_EMPTY)
            put_content(s, r.r0 + to[x->r], r.c0 + x->c, x->k);
        memset(&x->k, 0, sizeof x->k);
        put_style(s, r.r0 + to[x->r], r.c0 + x->c, c->from[x->style]);
    }
    sh_clip_free(c);
    free(to);
    free(l);
    sh_end(b);
}

/* ---- As text ------------------------------------------------------------------------------------------------ */

/* The cell as it is shown, whole however long. */
static char *shown(const ShSheet *s, int row, int col, char *room, size_t size)
{
    size_t n = sh_shown(s, row, col, room, size, NULL);
    if (n < size)
        return room;
    char *t = need(malloc(n + 1));
    sh_shown(s, row, col, t, n + 1, NULL);
    return t;
}

char *sh_copy_text(const ShSheet *s, ShRange r)
{
    struct out o = { 0 };
    char room[SH_SHOWN];
    int rows, cols;
    r = ordered(r);
    sh_used(s, &rows, &cols);
    r.r1 = most(r.r0, least(r.r1, rows - 1));
    r.c1 = most(r.c0, least(r.c1, cols - 1));
    out_str(&o, "");
    for (int i = r.r0; i <= r.r1; i++) {
        for (int j = r.c0; j <= r.c1; j++) {
            char *t = shown(s, i, j, room, sizeof room);
            if (j > r.c0)
                out_char(&o, '\t');
            if (strpbrk(t, "\t\n\"")) {
                out_char(&o, '"');
                for (const char *p = t; *p; p++) {
                    if (*p == '"')
                        out_char(&o, '"');
                    out_char(&o, *p);
                }
                out_char(&o, '"');
            } else {
                out_str(&o, t);
            }
            if (t != room)
                free(t);
        }
        if (i < r.r1)
            out_char(&o, '\n');
    }
    out_bytes(&o, "", 1);
    if (o.failed) {
        free(o.p);
        return NULL;
    }
    return o.p;
}

int sh_paste_text(ShSheet *s, int row, int col, const char *text, ShRange *where)
{
    int r = row, c = col, widest = col;
    if (!*text)
        return -1;
    sh_begin(s->book);
    for (const char *p = text;;) {
        struct out o = { 0 };
        out_str(&o, "");
        const char *q = *p == '"' ? strchr(p + 1, '"') : NULL;
        while (q && q[1] == '"')
            q = strchr(q + 2, '"');
        if (q && (!q[1] || strchr("\t\r\n", q[1]))) {
            for (p++; p < q; p++) {
                out_char(&o, *p);
                p += *p == '"';
            }
            p = q + 1;
        }
        size_t n = strcspn(p, "\t\r\n");
        out_bytes(&o, p, n);
        out_bytes(&o, "", 1);
        p += n;
        if (r < SH_ROWS && c < SH_COLS && sh_enter(s, r, c, o.p) != 0)
            sh_set_text(s, r, c, o.p);  /* a formula that is none */
        free(o.p);
        if (c > widest)
            widest = c;
        if (*p == '\t') {
            p++;
            c++;
            continue;
        }
        p += *p == '\r' && p[1] == '\n';
        if (!*p || !p[1])
            break;
        p++;
        r++;
        c = col;
    }
    sh_end(s->book);
    if (where)
        *where = (ShRange){ row, col, least(r, SH_ROWS - 1), least(widest, SH_COLS - 1) };
    return 0;
}

/* ---- Finding ------------------------------------------------------------------------------------------------------ */

static size_t begins(const char *s, const char *what, int flags)
{
    const char *p = s;
    while (*what) {
        uint32_t a = 0, b;
        p += utf8_get(p, &a);
        what += utf8_get(what, &b);
        if (flags & SH_FIND_CASE ? a != b : fold(a) != fold(b))
            return 0;
    }
    return (size_t)(p - s);
}

static int has(const char *s, const char *what, int flags)
{
    if (flags & SH_FIND_WHOLE)
        return begins(s, what, flags) == strlen(s);
    for (; *s; s++)
        if (((unsigned char)*s & 0xC0) != 0x80 && begins(s, what, flags))
            return 1;
    return 0;
}

static int hit(const ShSheet *s, int row, int col, const char *what, int flags)
{
    char room[SH_SHOWN], *t = room;
    if (flags & SH_FIND_FORMULAS) {
        size_t n = sh_input(s, row, col, room, sizeof room);
        if (n >= sizeof room) {
            t = need(malloc(n + 1));
            sh_input(s, row, col, t, n + 1);
        }
    } else {
        t = shown(s, row, col, room, sizeof room);
    }
    int yes = has(t, what, flags);
    if (t != room)
        free(t);
    return yes;
}

int sh_find(const ShSheet *s, const char *what, int flags, int *row, int *col)
{
    int r0 = -1, c0 = 0;                /* the first (back: the last) of all */
    int r1 = -1, c1 = 0;                /* back: the last before here */
    if (!*what)
        return -1;
    for (int r = sh_next_row(s, -1); r >= 0; r = sh_next_row(s, r))
        for (int c = sh_next_col(s, r, -1); c >= 0; c = sh_next_col(s, r, c)) {
            int after = r > *row || (r == *row && c > *col), before = r < *row || (r == *row && c < *col);
            if (flags & SH_FIND_BACK) {
                if (hit(s, r, c, what, flags)) {
                    r0 = r;
                    c0 = c;
                    if (before) {
                        r1 = r;
                        c1 = c;
                    }
                }
            } else if ((after || r0 < 0) && hit(s, r, c, what, flags)) {
                if (after) {
                    *row = r;
                    *col = c;
                    return 0;
                }
                r0 = r;
                c0 = c;
            }
        }
    if (r0 < 0)
        return -1;
    *row = r1 >= 0 ? r1 : r0;
    *col = r1 >= 0 ? c1 : c0;
    return 0;
}

int sh_replace(ShSheet *s, int row, int col, const char *what, const char *with, int flags)
{
    size_t n = sh_input(s, row, col, NULL, 0);
    char *t = need(malloc(n + 1));
    struct out o = { 0 };
    int times = 0;
    sh_input(s, row, col, t, n + 1);
    if (*what && (!(flags & SH_FIND_WHOLE) || has(t, what, flags))) {
        for (const char *p = t; *p;) {
            size_t m = ((unsigned char)*p & 0xC0) != 0x80 ? begins(p, what, flags) : 0;
            if (m) {
                out_str(&o, with);
                p += m;
                times++;
            } else {
                out_char(&o, *p++);
            }
        }
    }
    out_bytes(&o, "", 1);
    if (times && sh_enter(s, row, col, o.p) != 0)
        times = 0;
    free(o.p);
    free(t);
    return times;
}
