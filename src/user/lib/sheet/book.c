/*
 * book.c - the book: sheets, cells, styles, names, and the journal.
 *
 * All changes go through the put_* functions here. Each first writes down
 * how to take it back; undoing plays those records from the last to the
 * first, through the same functions, whose own records are then the redo.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sheet_in.h"

#define MOST_STEPS 200

static void *need(void *p)              /* small things: without them there is no way on */
{
    if (!p)
        abort();
    return p;
}

/* ---- Contents ----------------------------------------------------------------------- */

void content_free(struct content *k)
{
    free(k->text);
    expr_free(k->expr);
    memset(k, 0, sizeof *k);
}

void content_copy(struct content *to, const struct content *from)
{
    *to = *from;
    if (from->text)
        to->text = need(strdup(from->text));
    if (from->expr)
        to->expr = need(expr_copy(from->expr));
}

/* ---- Cells ------------------------------------------------------------------------------ */

int row_from(const struct row *r, int col)
{
    int lo = 0, hi = r->n;
    if (hi && r->cell[hi - 1]->col < col)
        return hi;
    if (hi > col && r->cell[col]->col == col)
        return col;                     /* no gaps before it: the usual thing */
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (r->cell[mid]->col < col)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

struct cell *cell_at(const ShSheet *s, int row, int col)
{
    const struct row *r = row >= 0 && row < s->nrow ? s->row[row] : NULL;
    if (!r)
        return NULL;
    int i = row_from(r, col);
    return i < r->n && r->cell[i]->col == col ? r->cell[i] : NULL;
}

static struct row *row_make(ShSheet *s, int row)
{
    if (row >= s->nrow) {
        if (row >= s->caprow) {
            int cap = s->caprow ? s->caprow : 64;
            while (cap <= row)
                cap *= 2;
            s->row = need(realloc(s->row, (size_t)cap * sizeof *s->row));
            s->caprow = cap;
        }
        memset(s->row + s->nrow, 0, (size_t)(row + 1 - s->nrow) * sizeof *s->row);
        s->nrow = row + 1;
    }
    if (!s->row[row])
        s->row[row] = need(calloc(1, sizeof **s->row));
    return s->row[row];
}

int style_of(const ShSheet *s, int row, int col)
{
    const struct cell *c = cell_at(s, row, col);
    if (c)
        return c->style;
    if (row < s->nrow && s->row[row] && s->row[row]->style)
        return s->row[row]->style;
    return col < s->ncol ? s->col[col].style : 0;
}

struct cell *cell_make(ShSheet *s, int row, int col)
{
    struct cell *c = cell_at(s, row, col);
    if (c)
        return c;
    int style = style_of(s, row, col);
    struct row *r = row_make(s, row);
    int i = row_from(r, col);
    if (r->n == r->cap) {
        r->cap = r->cap ? r->cap * 2 : 4;
        r->cell = need(realloc(r->cell, (size_t)r->cap * sizeof *r->cell));
    }
    memmove(r->cell + i + 1, r->cell + i, (size_t)(r->n - i) * sizeof *r->cell);
    c = need(calloc(1, sizeof *c));
    c->sheet = s;
    c->row = row;
    c->col = col;
    c->style = style;
    r->cell[i] = c;
    r->n++;
    return c;
}

static void cell_free(struct cell *c)
{
    calc_unbind(c);
    content_free(&c->k);
    free(c->vtext);
    free(c->needs);
    free(c);
}

/* A cell with nothing in it that looks like its row or column need not be. */
static void cell_tidy(struct cell *c)
{
    ShSheet *s = c->sheet;
    struct row *r = s->row[c->row];
    int plain = r->style ? r->style : c->col < s->ncol ? s->col[c->col].style : 0;
    if (c->k.kind != SH_EMPTY || c->style != plain)
        return;
    int i = row_from(r, c->col);
    memmove(r->cell + i, r->cell + i + 1, (size_t)(r->n - i - 1) * sizeof *r->cell);
    r->n--;
    cell_free(c);
}

static void sheet_empty(ShSheet *s)
{
    for (int i = 0; i < s->nrow; i++) {
        struct row *r = s->row[i];
        for (int j = 0; r && j < r->n; j++)
            cell_free(r->cell[j]);
        if (r)
            free(r->cell);
        free(r);
    }
    free(s->row);
    free(s->col);
    free(s->merge);
    s->row = NULL;
    s->col = NULL;
    s->merge = NULL;
    s->nrow = s->caprow = s->ncol = s->nmerge = 0;
}

static void names_free(struct named *v, int n)
{
    for (int i = 0; i < n; i++) {
        free(v[i].name);
        expr_free(v[i].expr);
    }
    free(v);
}

/* ---- The journal ---------------------------------------------------------------------------- */

enum { J_CELL, J_STYLE, J_ROW, J_COL, J_MERGE, J_NAMES, J_STRUCT, J_SHEET, J_RENAME, J_FREEZE, J_PROPS };

struct record {
    uint8_t what;
    ShSheet *s;
    int a, b, c;                        /* row, col, style; at, n, cols... */
    double size;
    struct content k;
    char *name;
    ShRange *merge;
    struct named *names;
    struct props *props;
};

static void record_free(struct record *r)
{
    content_free(&r->k);
    free(r->name);
    free(r->merge);
    props_free(r->props);
    if (r->names)
        names_free(r->names, r->a);
}

static void step_free(struct step *t)
{
    for (int i = 0; i < t->n; i++)
        record_free(&t->r[i]);
    free(t->r);
    memset(t, 0, sizeof *t);
}

static struct record *note(ShBook *b, int what, ShSheet *s)
{
    struct step *t = &b->now;
    if (t->n == t->cap) {
        t->cap = t->cap ? t->cap * 2 : 8;
        t->r = need(realloc(t->r, (size_t)t->cap * sizeof *t->r));
    }
    struct record *r = &t->r[t->n++];
    memset(r, 0, sizeof *r);
    r->what = (uint8_t)what;
    r->s = s;
    return r;
}

static void steps_free(struct step **v, int *n)
{
    for (int i = 0; i < *n; i++)
        step_free(&(*v)[i]);
    free(*v);
    *v = NULL;
    *n = 0;
}

static void push(struct step **v, int *n, struct step t)
{
    if (*n == MOST_STEPS) {
        step_free(&(*v)[0]);
        memmove(*v, *v + 1, (size_t)(*n - 1) * sizeof **v);
        --*n;
    }
    *v = need(realloc(*v, (size_t)(*n + 1) * sizeof **v));
    (*v)[(*n)++] = t;
}

void journal_free(ShBook *b)
{
    step_free(&b->now);
    steps_free(&b->undo, &b->nundo);
    steps_free(&b->redo, &b->nredo);
}

/* A change is complete. */
void changed(ShBook *b)
{
    b->serial++;
    if (b->nest)
        return;
    if (b->now.n) {
        push(&b->undo, &b->nundo, b->now);
        memset(&b->now, 0, sizeof b->now);
        steps_free(&b->redo, &b->nredo);
    }
    if (!b->hold)
        calc_run(b);
}

void sh_begin(ShBook *b) { b->nest++; }
void sh_end(ShBook *b)
{
    if (b->nest && --b->nest == 0)
        changed(b);
}

void sh_hold(ShBook *b, int on)
{
    b->hold = on;
    if (!on && !b->nest)
        calc_run(b);
}

int sh_can_undo(const ShBook *b) { return b->nundo > 0; }
int sh_can_redo(const ShBook *b) { return b->nredo > 0; }
unsigned long sh_serial(const ShBook *b) { return b->serial; }

void sh_forget(ShBook *b)
{
    journal_free(b);
    /* Sheets removed can not come back now; formulas still know them. */
    for (int i = 0; i < b->ngone; i++)
        sheet_empty(b->gone[i]);
}

/* ---- The changes themselves ------------------------------------------------------------------------ */

void put_content(ShSheet *s, int row, int col, struct content k)
{
    ShBook *b = s->book;
    struct cell *c = cell_at(s, row, col);
    if (!c && k.kind == SH_EMPTY) {
        content_free(&k);
        return;
    }
    if (!c)
        c = cell_make(s, row, col);
    struct record *r = note(b, J_CELL, s);
    r->a = row;
    r->b = col;
    r->k = c->k;                        /* moved there */
    calc_unbind(c);
    c->k = k;
    free(c->vtext);
    c->vtext = NULL;
    memset(&c->value, 0, sizeof c->value);
    if (k.kind == K_FORMULA) {
        if (k.expr->unknown && k.expr->last.type != SH_EMPTY)
            set_result(c, &k.expr->last);
        calc_bind(c);
    }
    calc_changed(s, row, col);
    if (k.kind == SH_EMPTY)
        cell_tidy(c);
}

void put_style(ShSheet *s, int row, int col, int style)
{
    int was = style_of(s, row, col);
    if (was == style)
        return;
    struct cell *c = cell_make(s, row, col);
    struct record *r = note(s->book, J_STYLE, s);
    r->a = row;
    r->b = col;
    r->c = was;
    c->style = style;
    cell_tidy(c);
}

void put_rowprop(ShSheet *s, int row, float height, int style)
{
    struct row *w = row < s->nrow ? s->row[row] : NULL;
    float was = w ? w->height : 0;
    int st = w ? w->style : 0;
    if (was == height && st == style)
        return;
    struct record *r = note(s->book, J_ROW, s);
    r->a = row;
    r->c = st;
    r->size = was;
    w = row_make(s, row);
    w->height = height;
    w->style = style;
}

void put_colprop(ShSheet *s, int col, float width, int style)
{
    if (col >= s->ncol) {
        if (width == 0 && style == 0)
            return;
        s->col = need(realloc(s->col, (size_t)(col + 1) * sizeof *s->col));
        memset(s->col + s->ncol, 0, (size_t)(col + 1 - s->ncol) * sizeof *s->col);
        s->ncol = col + 1;
    }
    struct colprop *p = &s->col[col];
    if (p->width == width && p->style == style)
        return;
    struct record *r = note(s->book, J_COL, s);
    r->a = col;
    r->c = p->style;
    r->size = p->width;
    p->width = width;
    p->style = style;
}

void put_merges(ShSheet *s, const ShRange *m, int n)
{
    struct record *r = note(s->book, J_MERGE, s);
    r->merge = s->merge;
    r->a = s->nmerge;
    s->merge = n ? need(malloc((size_t)n * sizeof *m)) : NULL;
    if (n)
        memcpy(s->merge, m, (size_t)n * sizeof *m);
    s->nmerge = n;
}

void put_names(ShBook *b, struct named *name, int n)
{
    struct record *r = note(b, J_NAMES, NULL);
    r->names = b->name;
    r->a = b->nname;
    if (!r->names)
        r->names = need(calloc(1, sizeof *r->names));
    b->name = name;
    b->nname = n;
    calc_stale(b);
    b->all = 1;
}

void put_props(ShSheet *s, struct props *p)
{
    struct record *r = note(s->book, J_PROPS, s);
    r->props = s->p;
    s->p = p;
}

void each_formula(ShBook *b, void (*fn)(void *data, struct cell *c), void *data)
{
    for (int i = 0; i < b->nsheet; i++) {
        ShSheet *s = b->sheet[i];
        for (int r = 0; r < s->nrow; r++)
            for (int j = 0; s->row[r] && j < s->row[r]->n; j++)
                if (s->row[r]->cell[j]->k.kind == K_FORMULA)
                    fn(data, s->row[r]->cell[j]);
    }
}

struct moving { ShSheet *s; int cols, at, n; };

/* The formulas that lose something when cells go away are written down as
   they were: that is what undo puts back. */
static void write_down(void *data, struct cell *c)
{
    const struct moving *m = data;
    struct expr *e = expr_copy(c->k.expr);
    if (e && expr_adjust(e, c->sheet, m->s, m->cols, m->at, m->n) == 2) {
        struct record *r = note(m->s->book, J_CELL, c->sheet);
        r->a = c->row;
        r->b = c->col;
        content_copy(&r->k, &c->k);
    }
    expr_free(e);
}
static int follow_chart(void *data, struct expr *e, ShSheet *own)
{
    const struct moving *m = data;
    return expr_adjust(e, own, m->s, m->cols, m->at, m->n);
}
static void follow(void *data, struct cell *c)
{
    const struct moving *m = data;
    expr_adjust(c->k.expr, c->sheet, m->s, m->cols, m->at, m->n);
}

/* first..last after n were put in at `at`, or -n taken out. 0: gone. */
static int follow_span(int *first, int *last, int at, int n, int most)
{
    if (n > 0) {
        if (*first >= at) *first += n;
        if (*last >= at) *last += n;
        if (*last >= most) *last = most - 1;
    } else {
        int end = at - n;               /* the first that stays */
        *first = *first >= end ? *first + n : *first < at ? *first : at;
        *last = *last >= end ? *last + n : *last < at ? *last : at - 1;
    }
    return *first <= *last;
}

/* The filter, the title rows and where the charts are. */
static void follow_props(ShSheet *s, int cols, int at, int n)
{
    struct props *p = props_copy(s->p);
    int hit = 0;
    if (p->filter) {
        ShRange was = p->fr;
        if (!(cols ? follow_span(&p->fr.c0, &p->fr.c1, at, n, SH_COLS) : follow_span(&p->fr.r0, &p->fr.r1, at, n, SH_ROWS)))
            p->filter = 0;
        hit |= !p->filter || memcmp(&was, &p->fr, sizeof was) != 0;
    }
    if (!cols && p->page.title0 >= 0) {
        int a = p->page.title0, b = p->page.title1;
        if (!follow_span(&p->page.title0, &p->page.title1, at, n, SH_ROWS))
            p->page.title0 = p->page.title1 = -1;
        hit |= a != p->page.title0 || b != p->page.title1;
    }
    for (int i = 0; i < p->nchart; i++) {
        int *at0 = cols ? &p->chart[i].c.col : &p->chart[i].c.row, was = *at0, most = cols ? SH_COLS : SH_ROWS;
        if (n > 0) *at0 = was >= at ? was + n : was;
        else *at0 = was >= at - n ? was + n : was < at ? was : at;
        if (*at0 >= most) *at0 = most - 1;
        hit |= was != *at0;
    }
    if (hit)
        put_props(s, p);
    else
        props_free(p);
}

void put_structure(ShSheet *s, int cols, int at, int n)
{
    ShBook *b = s->book;
    struct moving m = { s, cols, at, n };
    if (!b->redoing || n < 0)
        each_formula(b, write_down, &m);
    int names = 0;
    for (int i = 0; i < b->nname; i++) {
        struct expr *e = expr_copy(b->name[i].expr);
        names |= expr_adjust(e, NULL, s, cols, at, n);
        expr_free(e);
    }
    if (names) {
        struct named *v = need(calloc((size_t)b->nname, sizeof *v));
        for (int i = 0; i < b->nname; i++) {
            v[i] = (struct named){ need(strdup(b->name[i].name)), b->name[i].sheet, need(expr_copy(b->name[i].expr)) };
            expr_adjust(v[i].expr, NULL, s, cols, at, n);
        }
        put_names(b, v, b->nname);
    }
    props_follow(b, follow_chart, &m);
    follow_props(s, cols, at, n);
    struct record *r = note(b, J_STRUCT, s);
    r->a = at;
    r->b = -n;
    r->c = cols;
    each_formula(b, follow, &m);

    int count = n < 0 ? -n : n;
    /* Cells with nothing in them that look like their row or column may
       still be there: they go without a word. */
    for (int i = cols ? 0 : at; n < 0 && i < s->nrow && (cols || i < at + count); i++) {
        struct row *w = s->row[i];
        int from = w && cols ? row_from(w, at) : 0, to = w ? cols ? row_from(w, at + count) : w->n : 0;
        for (int j = from; j < to; j++)
            cell_free(w->cell[j]);
        if (to > from) {
            memmove(w->cell + from, w->cell + to, (size_t)(w->n - to) * sizeof *w->cell);
            w->n -= to - from;
        }
    }
    if (!cols) {
        /* What would go over the edge: nothing is in it (sh_insert_rows saw to that). */
        for (; n > 0 && s->nrow > at && s->nrow > SH_ROWS - n; s->nrow--) {
            struct row *w = s->row[s->nrow - 1];
            for (int j = 0; w && j < w->n; j++)
                cell_free(w->cell[j]);
            if (w)
                free(w->cell);
            free(w);
        }
        if (n > 0 && at < s->nrow) {
            row_make(s, s->nrow + n - 1);
            free(s->row[s->nrow - 1]);  /* only the room for it was wanted */
            memmove(s->row + at + n, s->row + at, (size_t)(s->nrow - at - n) * sizeof *s->row);
            memset(s->row + at, 0, (size_t)n * sizeof *s->row);
        } else if (n < 0 && at < s->nrow) {
            int end = at + count < s->nrow ? at + count : s->nrow;
            for (int i = at; i < end; i++) {
                if (s->row[i])
                    free(s->row[i]->cell);      /* no cells are left in it */
                free(s->row[i]);
            }
            memmove(s->row + at, s->row + end, (size_t)(s->nrow - end) * sizeof *s->row);
            s->nrow -= end - at;
        }
        for (int i = at; i < s->nrow; i++)
            for (int j = 0; s->row[i] && j < s->row[i]->n; j++)
                s->row[i]->cell[j]->row = i;
        /* (row_make made the last row: an empty one is as good as none) */
    } else {
        if (n > 0 && s->ncol > SH_COLS - n)
            s->ncol = at > SH_COLS - n ? s->ncol < at ? s->ncol : at : SH_COLS - n;
        for (int i = 0; i < s->nrow; i++)
            for (int j = s->row[i] ? row_from(s->row[i], at) : 0; s->row[i] && j < s->row[i]->n; j++)
                s->row[i]->cell[j]->col += n;
        if (n > 0 && at < s->ncol) {
            s->col = need(realloc(s->col, (size_t)(s->ncol + n) * sizeof *s->col));
            memmove(s->col + at + n, s->col + at, (size_t)(s->ncol - at) * sizeof *s->col);
            memset(s->col + at, 0, (size_t)n * sizeof *s->col);
            s->ncol += n;
        } else if (n < 0 && at < s->ncol) {
            int end = at + count < s->ncol ? at + count : s->ncol;
            memmove(s->col + at, s->col + end, (size_t)(s->ncol - end) * sizeof *s->col);
            s->ncol -= end - at;
        }
    }
    calc_stale(b);
    b->all = 1;
}

/* A sheet taken out of the book (at -1), or put in. */
static void put_sheet(ShSheet *s, int at)
{
    ShBook *b = s->book;
    int was = sh_sheet_index(s);
    struct record *r = note(b, J_SHEET, s);
    r->a = was;
    if (was >= 0) {
        memmove(b->sheet + was, b->sheet + was + 1, (size_t)(b->nsheet - was - 1) * sizeof *b->sheet);
        b->nsheet--;
    } else {
        for (int i = 0; i < b->ngone; i++)
            if (b->gone[i] == s)
                b->gone[i] = b->gone[--b->ngone];
    }
    if (at >= 0) {
        b->sheet = need(realloc(b->sheet, (size_t)(b->nsheet + 1) * sizeof *b->sheet));
        if (at > b->nsheet)
            at = b->nsheet;
        memmove(b->sheet + at + 1, b->sheet + at, (size_t)(b->nsheet - at) * sizeof *b->sheet);
        b->sheet[at] = s;
        b->nsheet++;
    } else {
        b->gone = need(realloc(b->gone, (size_t)(b->ngone + 1) * sizeof *b->gone));
        b->gone[b->ngone++] = s;
    }
    s->gone = at < 0;
    if ((was < 0) != (at < 0)) {
        calc_stale(b);
        b->all = 1;
    }
}

static void put_sheet_name(ShSheet *s, char *name)
{
    struct record *r = note(s->book, J_RENAME, s);
    r->name = s->name;
    s->name = name;
}

void sh_freeze(ShSheet *s, int rows, int cols)
{
    struct record *r = note(s->book, J_FREEZE, s);
    r->a = s->frows;
    r->b = s->fcols;
    s->frows = rows < 0 ? 0 : rows;
    s->fcols = cols < 0 ? 0 : cols;
    changed(s->book);
}
void sh_frozen(const ShSheet *s, int *rows, int *cols)
{
    if (rows) *rows = s->frows;
    if (cols) *cols = s->fcols;
}

/* ---- Undo --------------------------------------------------------------------------------------------- */

static void play(ShBook *b, struct record *r)
{
    switch (r->what) {
    case J_CELL:
        put_content(r->s, r->a, r->b, r->k);
        memset(&r->k, 0, sizeof r->k);
        break;
    case J_STYLE:
        put_style(r->s, r->a, r->b, r->c);
        break;
    case J_ROW:
        put_rowprop(r->s, r->a, (float)r->size, r->c);
        break;
    case J_COL:
        put_colprop(r->s, r->a, (float)r->size, r->c);
        break;
    case J_MERGE:
        put_merges(r->s, r->merge, r->a);
        break;
    case J_NAMES:
        put_names(b, r->names, r->a);
        r->names = NULL;
        break;
    case J_STRUCT:
        put_structure(r->s, r->c, r->a, r->b);
        break;
    case J_SHEET:
        put_sheet(r->s, r->a);
        break;
    case J_RENAME:
        put_sheet_name(r->s, r->name);
        r->name = NULL;
        break;
    case J_PROPS:
        put_props(r->s, r->props);
        r->props = NULL;
        break;
    case J_FREEZE: {
        struct record *x = note(b, J_FREEZE, r->s);
        x->a = r->s->frows;
        x->b = r->s->fcols;
        r->s->frows = r->a;
        r->s->fcols = r->b;
        break;
    }
    }
}

static int play_step(ShBook *b, struct step **from, int *nfrom, struct step **to, int *nto)
{
    if (b->nest || !*nfrom)
        return -1;
    struct step t = (*from)[--*nfrom];
    b->redoing = 1;
    for (int i = t.n - 1; i >= 0; i--)
        play(b, &t.r[i]);
    b->redoing = 0;
    step_free(&t);
    push(to, nto, b->now);
    memset(&b->now, 0, sizeof b->now);
    b->serial++;
    if (!b->hold)
        calc_run(b);
    return 0;
}

int sh_undo(ShBook *b) { return play_step(b, &b->undo, &b->nundo, &b->redo, &b->nredo); }
int sh_redo(ShBook *b) { return play_step(b, &b->redo, &b->nredo, &b->undo, &b->nundo); }

/* ---- The book -------------------------------------------------------------------------------------------- */

static ShSheet *sheet_new(ShBook *b, const char *name)
{
    ShSheet *s = need(calloc(1, sizeof *s));
    s->book = b;
    s->name = need(strdup(name));
    s->gone = 1;
    s->p = need(props_new());
    return s;
}

ShBook *sh_new(void)
{
    ShBook *b = calloc(1, sizeof *b);
    if (!b)
        return NULL;
    static unsigned long ids;
    b->id = __atomic_add_fetch(&ids, 1, __ATOMIC_RELAXED);
    b->lang = sh_lang("en");
    strcpy(b->font, "Liberation Sans");
    b->size = 10;
    ShStyle plain;
    sh_style_init(&plain);
    style_id(b, &plain);
    put_sheet(sheet_new(b, "Sheet1"), 0);
    journal_free(b);
    b->all = 0;
    return b;
}

void sh_free(ShBook *b)
{
    if (!b)
        return;
    journal_free(b);
    calc_stale(b);                      /* no need to take the listeners out one by one */
    for (int pass = 0; pass < 2; pass++) {
        ShSheet **v = pass ? b->gone : b->sheet;
        for (int i = 0; i < (pass ? b->ngone : b->nsheet); i++) {
            ShSheet *s = v[i];
            sheet_empty(s);
            props_free(s->p);
            free(s->name);
        }
    }
    calc_free(b);
    for (int i = 0; i < b->nsheet; i++)
        free(b->sheet[i]);
    for (int i = 0; i < b->ngone; i++)
        free(b->gone[i]);
    names_free(b->name, b->nname);
    free(b->sheet);
    free(b->gone);
    free(b->style);
    free(b->stylehash);
    pool_free(&b->scratch);
    free(b);
}

void sh_set_locale(ShBook *b, const char *lang) { b->lang = sh_lang(lang); }
char sh_separator(const ShBook *b) { return b->lang->arg; }

int sh_sheets(const ShBook *b) { return b->nsheet; }
ShSheet *sh_sheet(const ShBook *b, int i) { return i >= 0 && i < b->nsheet ? b->sheet[i] : NULL; }
const char *sh_sheet_name(const ShSheet *s) { return s->name; }
ShBook *sh_book(const ShSheet *s) { return s->book; }

int sh_sheet_index(const ShSheet *s)
{
    for (int i = 0; i < s->book->nsheet; i++)
        if (s->book->sheet[i] == s)
            return i;
    return -1;
}

ShSheet *sh_sheet_named(const ShBook *b, const char *name)
{
    for (int i = 0; i < b->nsheet; i++)
        if (!text_cmp(b->sheet[i]->name, name))
            return b->sheet[i];
    return NULL;
}

static int good_name(const char *n)
{
    size_t len = strlen(n);
    return len > 0 && len < 100 && !strpbrk(n, "[]*?:/\\\n\t") && *n != '\'' && n[len - 1] != '\'';
}

ShSheet *sh_sheet_add(ShBook *b, int at, const char *name)
{
    char s[32];
    for (int i = b->nsheet + 1; !name; i++) {
        snprintf(s, sizeof s, "Sheet%d", i);
        if (!sh_sheet_named(b, s))
            name = s;
    }
    if (!good_name(name) || sh_sheet_named(b, name))
        return NULL;
    ShSheet *n = sheet_new(b, name);
    put_sheet(n, at < 0 || at > b->nsheet ? b->nsheet : at);
    changed(b);
    return n;
}

int sh_sheet_remove(ShSheet *s)
{
    if (s->book->nsheet < 2 || s->gone)
        return -1;
    put_sheet(s, -1);
    changed(s->book);
    return 0;
}

int sh_sheet_rename(ShSheet *s, const char *name)
{
    ShSheet *other = sh_sheet_named(s->book, name);
    if (!good_name(name) || (other && other != s))
        return -1;
    put_sheet_name(s, need(strdup(name)));
    changed(s->book);
    return 0;
}

void sh_sheet_move(ShSheet *s, int to)
{
    if (sh_sheet_index(s) == to || s->gone)
        return;
    put_sheet(s, to < 0 ? 0 : to);
    changed(s->book);
}

/* ---- Names --------------------------------------------------------------------------------------------------- */

const struct named *find_name(const ShBook *b, const ShSheet *own, const char *name)
{
    const struct named *found = NULL;
    for (int i = 0; i < b->nname; i++)
        if (!text_cmp(b->name[i].name, name)) {
            if (b->name[i].sheet == own && own)
                return &b->name[i];
            if (!b->name[i].sheet)
                found = &b->name[i];
        }
    return found;
}

int sh_name_set(ShBook *b, ShSheet *sheet, const char *name, const char *text)
{
    struct expr *e = NULL, *t;
    if (text && *text) {
        /* Alone it must read as a name: not "A1", not "TRUE", no spaces. */
        t = expr_parse(b, name, D_XLSX, NULL, 0);
        int ok = t && t->root->op == X_NAME;
        expr_free(t);
        if (!ok || !(e = expr_parse(b, text + (*text == '='), D_USER, NULL, 0)))
            return -1;
    }
    struct named *v = need(calloc((size_t)b->nname + 1, sizeof *v));
    int n = 0, found = 0;
    for (int i = 0; i < b->nname; i++) {
        if (b->name[i].sheet == sheet && !text_cmp(b->name[i].name, name)) {
            found = 1;
            continue;
        }
        v[n++] = (struct named){ need(strdup(b->name[i].name)), b->name[i].sheet, need(expr_copy(b->name[i].expr)) };
    }
    if (e)
        v[n++] = (struct named){ need(strdup(name)), sheet, e };
    else if (!found) {
        names_free(v, n);
        return 0;
    }
    put_names(b, v, n);
    changed(b);
    return 0;
}

int sh_name_get(const ShBook *b, int i, const char **name, ShSheet **sheet, char *text, size_t n)
{
    if (i < 0 || i >= b->nname)
        return -1;
    struct out o = { 0 };
    expr_print(&o, b, b->name[i].expr, D_USER);
    if (name) *name = b->name[i].name;
    if (sheet) *sheet = b->name[i].sheet;
    if (n)
        snprintf(text, n, "%s", o.p ? o.p : "");
    free(o.p);
    return 0;
}

/* ---- What is in a cell ------------------------------------------------------------------------------------------ */

ShValue sh_value(const ShSheet *s, int row, int col)
{
    ShValue v = { 0 };
    const struct cell *c = cell_at(s, row, col);
    if (!c)
        return v;
    if (c->k.kind == K_FORMULA)
        return c->value;
    v.type = c->k.kind;
    v.number = c->k.number;
    v.error = c->k.error;
    v.text = c->k.text;
    return v;
}

int sh_is_formula(const ShSheet *s, int row, int col)
{
    const struct cell *c = cell_at(s, row, col);
    return c && c->k.kind == K_FORMULA;
}

static int inside(int row, int col) { return row >= 0 && col >= 0 && row < SH_ROWS && col < SH_COLS; }

void sh_set_number(ShSheet *s, int row, int col, double v)
{
    if (inside(row, col))
        put_content(s, row, col, (struct content){ .kind = SH_NUMBER, .number = v });
    changed(s->book);
}
void sh_set_text(ShSheet *s, int row, int col, const char *text)
{
    if (inside(row, col))
        put_content(s, row, col, (struct content){ .kind = SH_TEXT, .text = need(strdup(text)) });
    changed(s->book);
}
void sh_set_bool(ShSheet *s, int row, int col, int v)
{
    if (inside(row, col))
        put_content(s, row, col, (struct content){ .kind = SH_BOOL, .number = v != 0 });
    changed(s->book);
}
void sh_set_error(ShSheet *s, int row, int col, int error)
{
    if (inside(row, col))
        put_content(s, row, col, (struct content){ .kind = SH_ERROR, .error = (uint8_t)error });
    changed(s->book);
}

void put_formula(ShSheet *s, int row, int col, const char *text, enum dialect d, const ShValue *saved)
{
    struct expr *e = expr_parse(s->book, text, d, NULL, 0);
    if (!e)
        e = need(expr_raw(text));
    if (saved && e->unknown)
        expr_remember(e, saved);
    put_content(s, row, col, (struct content){ .kind = K_FORMULA, .expr = e });
    if (saved)
        set_result(cell_at(s, row, col), saved);
}

int sh_enter_why(ShSheet *s, int row, int col, const char *typed, char *why, size_t n)
{
    ShBook *b = s->book;
    double v;
    char f[96] = "";
    if (why && n)
        *why = '\0';
    if (!inside(row, col))
        return -1;
    size_t len = strlen(typed);
    int array = len > 3 && typed[0] == '{' && typed[1] == '=' && typed[len - 1] == '}';
    if (array || (*typed == '=' && typed[1])) {
        char *t = need(strdup(typed + 1 + array));
        if (array)
            t[len - 3] = '\0';
        struct expr *e = expr_parse(b, t, D_USER, why, n);
        free(t);
        if (!e)
            return -1;
        e->array = array;
        put_content(s, row, col, (struct content){ .kind = K_FORMULA, .expr = e });
    } else if (!*typed) {
        put_content(s, row, col, (struct content){ 0 });
    } else if (*typed == '\'') {
        put_content(s, row, col, (struct content){ .kind = SH_TEXT, .text = need(strdup(typed + 1)) });
    } else if (!strcmp(b->style[style_of(s, row, col)].format, "@")) {
        put_content(s, row, col, (struct content){ .kind = SH_TEXT, .text = need(strdup(typed)) });
    } else if (!strcasecmp(typed, "TRUE") || !strcasecmp(typed, "FALSE")) {
        put_content(s, row, col, (struct content){ .kind = SH_BOOL, .number = strlen(typed) == 4 });
    } else if (parse_number(b->lang, b->epoch, typed, &v, f)) {
        put_content(s, row, col, (struct content){ .kind = SH_NUMBER, .number = v });
        ShStyle st = b->style[style_of(s, row, col)];
        if (*f && !*st.format) {
            snprintf(st.format, sizeof st.format, "%s", f);
            put_style(s, row, col, style_id(b, &st));
        }
    } else {
        int e = 0;
        for (int i = 1; i <= SH_ERR_NA && !e; i++)
            if (!strcmp(typed, sh_error_name(i)))
                e = i;
        if (e)
            put_content(s, row, col, (struct content){ .kind = SH_ERROR, .error = (uint8_t)e });
        else
            put_content(s, row, col, (struct content){ .kind = SH_TEXT, .text = need(strdup(typed)) });
    }
    changed(b);
    return 0;
}

int sh_enter(ShSheet *s, int row, int col, const char *typed) { return sh_enter_why(s, row, col, typed, NULL, 0); }

size_t sh_input(const ShSheet *s, int row, int col, char *out, size_t n)
{
    const ShBook *b = s->book;
    const struct cell *c = cell_at(s, row, col);
    struct out o = { 0 };
    out_str(&o, "");
    if (c && c->k.kind == K_FORMULA) {
        out_str(&o, c->k.expr->array ? "{=" : "=");
        expr_print(&o, b, c->k.expr, D_USER);
        if (c->k.expr->array)
            out_char(&o, '}');
    } else if (c && c->k.kind == SH_TEXT) {
        /* Text that would be read as something else has its ' before it. */
        double v;
        char f[96];
        const char *t = c->k.text;
        if (*t && strcmp(b->style[c->style].format, "@") &&
            (*t == '=' || *t == '\'' || !strcasecmp(t, "TRUE") || !strcasecmp(t, "FALSE") || *t == '#' ||
             parse_number(b->lang, b->epoch, t, &v, f)))
            out_char(&o, '\'');
        out_str(&o, t);
    } else if (c && c->k.kind == SH_BOOL) {
        out_str(&o, c->k.number ? "TRUE" : "FALSE");
    } else if (c && c->k.kind == SH_ERROR) {
        out_str(&o, sh_error_name(c->k.error));
    } else if (c && c->k.kind == SH_NUMBER) {
        /* A date as a date, 12% as 12%; if that does not say all of the
           number, the number. */
        const char *f = b->style[c->style].format;
        char t[SH_SHOWN] = "", g[96];
        double back;
        ShValue v = { SH_NUMBER, c->k.number, 0, NULL };
        if (sh_format_dates(f)) {
            const char *days = c->k.number >= 1 || c->k.number < 0 ? b->lang->date : "";
            double part = c->k.number - (double)(long)c->k.number;
            snprintf(g, sizeof g, "%s%s%s", days, *days && part != 0 ? " " : "",
                     part == 0 && *days ? "" : (long)(part * 86400 + 0.5) % 60 ? "hh:mm:ss" : "hh:mm");
            format_value(b, &v, g, t, sizeof t, NULL);
        } else if (strchr(f, '%')) {
            num_text(c->k.number * 100, t, sizeof t - 1, b->lang->decimal);
            strcat(t, "%");
        }
        if (*t && parse_number(b->lang, b->epoch, t, &back, g) && back - v.number < 1e-9 && v.number - back < 1e-9)
            out_str(&o, t);
        else
            out_num(&o, c->k.number, b->lang->decimal);
    }
    size_t len = o.n;
    if (n)
        snprintf(out, n, "%s", o.p ? o.p : "");
    free(o.p);
    return len;
}

size_t sh_shown(const ShSheet *s, int row, int col, char *out, size_t n, long *color)
{
    ShValue v = sh_value(s, row, col);
    return format_value(s->book, &v, s->book->style[style_of(s, row, col)].format, out, n, color);
}

/* ---- What is used ---------------------------------------------------------------------------------------------------- */

void sh_used(const ShSheet *s, int *rows, int *cols)
{
    int r = 0, c = 0;
    for (int i = 0; i < s->nrow; i++) {
        const struct row *w = s->row[i];
        if (!w || !w->n)
            continue;
        r = i + 1;
        if (w->cell[w->n - 1]->col >= c)
            c = w->cell[w->n - 1]->col + 1;
    }
    for (int i = 0; i < s->nmerge; i++) {
        if (s->merge[i].r1 >= r) r = s->merge[i].r1 + 1;
        if (s->merge[i].c1 >= c) c = s->merge[i].c1 + 1;
    }
    if (rows) *rows = r;
    if (cols) *cols = c;
}

int sh_next_col(const ShSheet *s, int row, int col)
{
    const struct row *r = row >= 0 && row < s->nrow ? s->row[row] : NULL;
    int i = r ? row_from(r, col + 1) : 0;
    while (r && i < r->n && r->cell[i]->k.kind == SH_EMPTY)
        i++;
    return r && i < r->n ? r->cell[i]->col : -1;
}

int sh_next_row(const ShSheet *s, int row)
{
    for (int i = row + 1; i < s->nrow; i++)
        if (s->row[i] && sh_next_col(s, i, -1) >= 0)
            return i;
    return -1;
}

void sh_extent(const ShSheet *s, int *rows, int *cols)
{
    if (rows) *rows = s->nrow;
    if (cols) *cols = s->ncol;
}

int sh_next_tall(const ShSheet *s, int row)
{
    const ShBook *b = s->book;
    for (int i = row + 1; i < s->nrow; i++) {
        const struct row *r = s->row[i];
        if (!r)
            continue;
        if (r->height != 0)
            return i;
        for (int j = 0; j < r->n; j++) {
            const ShStyle *st = &b->style[r->cell[j]->style];
            if (r->cell[j]->style && (st->wrap || st->size > b->size) && r->cell[j]->k.kind != SH_EMPTY)
                return i;
        }
    }
    return -1;
}

/* ---- Styles -------------------------------------------------------------------------------------------------------------- */

void sh_style_init(ShStyle *st)
{
    memset(st, 0, sizeof *st);
    st->color = st->fill = -1;
}

static unsigned style_hash(const ShStyle *st)
{
    const unsigned char *p = (const unsigned char *)st;
    unsigned h = 2166136261u;
    for (size_t i = 0; i < sizeof *st; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}

/* Styles are compared as bytes: what is between and behind is 0. */
static ShStyle clean(const ShStyle *st)
{
    ShStyle c;
    memset(&c, 0, sizeof c);
    snprintf(c.font, sizeof c.font, "%s", st->font);
    c.size = st->size;
    c.bold = st->bold; c.italic = st->italic; c.underline = st->underline; c.strike = st->strike;
    c.color = st->color; c.fill = st->fill;
    c.align = st->align; c.valign = st->valign; c.wrap = st->wrap; c.indent = st->indent;
    for (int i = 0; i < 4; i++)
        if (st->border[i].line) {
            c.border[i].line = st->border[i].line;
            c.border[i].color = st->border[i].color;
        }
    snprintf(c.format, sizeof c.format, "%s", strcasecmp(st->format, "General") ? st->format : "");
    c.unlocked = st->unlocked;
    return c;
}

int style_id(ShBook *b, const ShStyle *st)
{
    ShStyle c = clean(st);
    if (b->nstyle * 2 >= b->nstylehash) {
        int n = b->nstylehash ? b->nstylehash * 2 : 64;
        free(b->stylehash);
        b->stylehash = need(malloc((size_t)n * sizeof *b->stylehash));
        b->nstylehash = n;
        for (int i = 0; i < n; i++)
            b->stylehash[i] = -1;
        for (int i = 0; i < b->nstyle; i++) {
            unsigned h = style_hash(&b->style[i]) % (unsigned)n;
            while (b->stylehash[h] >= 0)
                h = (h + 1) % (unsigned)n;
            b->stylehash[h] = i;
        }
    }
    unsigned h = style_hash(&c) % (unsigned)b->nstylehash;
    for (; b->stylehash[h] >= 0; h = (h + 1) % (unsigned)b->nstylehash)
        if (!memcmp(&b->style[b->stylehash[h]], &c, sizeof c))
            return b->stylehash[h];
    if (b->nstyle == b->capstyle) {
        b->capstyle = b->capstyle ? b->capstyle * 2 : 32;
        b->style = need(realloc(b->style, (size_t)b->capstyle * sizeof *b->style));
    }
    memcpy(&b->style[b->nstyle], &c, sizeof c);
    b->stylehash[h] = b->nstyle;
    return b->nstyle++;
}

const ShStyle *sh_style(const ShSheet *s, int row, int col) { return &s->book->style[style_of(s, row, col)]; }

/* change, once for each different style. */
struct restyle { ShBook *b; void (*change)(void *data, ShStyle *st); void *data; int *to, n; };
static int restyled(struct restyle *x, int id)
{
    if (id >= x->n) {
        x->to = need(realloc(x->to, (size_t)x->b->nstyle * sizeof *x->to));
        while (x->n < x->b->nstyle)
            x->to[x->n++] = -1;
    }
    if (x->to[id] < 0) {
        ShStyle st = x->b->style[id];
        x->change(x->data, &st);
        x->to[id] = style_id(x->b, &st);
    }
    return x->to[id];
}

void sh_restyle(ShSheet *s, ShRange r, void (*change)(void *data, ShStyle *st), void *data)
{
    struct restyle x = { s->book, change, data, NULL, 0 };
    int whole_cols = r.r0 == 0 && r.r1 == SH_ROWS - 1, whole_rows = r.c0 == 0 && r.c1 == SH_COLS - 1;
    if (whole_cols) {
        if (whole_rows)
            r.c1 = SH_COLS - 1;
        for (int c = r.c0; c <= r.c1; c++)
            put_colprop(s, c, c < s->ncol ? s->col[c].width : 0, restyled(&x, c < s->ncol ? s->col[c].style : 0));
        for (int i = 0; i < s->nrow; i++) {
            if (!s->row[i])
                continue;
            if (s->row[i]->style)       /* a styled row wins over the column: cell by cell */
                for (int c = r.c0; c <= r.c1 && !whole_rows; c++)
                    put_style(s, i, c, restyled(&x, style_of(s, i, c)));
            else
                for (int j = row_from(s->row[i], r.c0); j < s->row[i]->n && s->row[i]->cell[j]->col <= r.c1; j++) {
                    struct cell *c = s->row[i]->cell[j];
                    int n = s->row[i]->n;
                    put_style(s, i, c->col, restyled(&x, c->style));
                    if (s->row[i]->n < n)
                        j--;            /* it was tidied away */
                }
            if (whole_rows && s->row[i]->style)
                put_rowprop(s, i, s->row[i]->height, restyled(&x, s->row[i]->style));
        }
    } else if (whole_rows) {
        for (int i = r.r0; i <= r.r1; i++) {
            struct row *w = i < s->nrow ? s->row[i] : NULL;
            /* Styled columns: their style, changed, becomes the cells'. */
            for (int c = 0; c < s->ncol; c++)
                if (s->col[c].style && !(w && w->style) && !cell_at(s, i, c))
                    put_style(s, i, c, restyled(&x, s->col[c].style));
            w = i < s->nrow ? s->row[i] : NULL;
            for (int j = 0; w && j < w->n; j++)
                put_style(s, i, w->cell[j]->col, restyled(&x, w->cell[j]->style));
            put_rowprop(s, i, w ? w->height : 0, restyled(&x, w ? w->style : 0));
        }
    } else {
        for (int i = r.r0; i <= r.r1; i++)
            for (int c = r.c0; c <= r.c1; c++)
                put_style(s, i, c, restyled(&x, style_of(s, i, c)));
    }
    free(x.to);
    changed(s->book);
}

double sh_col_width(const ShSheet *s, int col) { return col >= 0 && col < s->ncol ? s->col[col].width : 0; }
double sh_row_height(const ShSheet *s, int row) { return row >= 0 && row < s->nrow && s->row[row] ? s->row[row]->height : 0; }

void sh_set_col_width(ShSheet *s, int first, int last, double width)
{
    for (int c = first < 0 ? 0 : first; c <= last && c < SH_COLS; c++)
        put_colprop(s, c, (float)width, c < s->ncol ? s->col[c].style : 0);
    changed(s->book);
}
void sh_set_row_height(ShSheet *s, int first, int last, double height)
{
    for (int r = first < 0 ? 0 : first; r <= last && r < SH_ROWS; r++)
        put_rowprop(s, r, (float)height, r < s->nrow && s->row[r] ? s->row[r]->style : 0);
    changed(s->book);
}

/* ---- Merged cells ----------------------------------------------------------------------------------------------------------- */

static int touch(const ShRange *a, const ShRange *b)
{
    return a->r0 <= b->r1 && b->r0 <= a->r1 && a->c0 <= b->c1 && b->c0 <= a->c1;
}

int sh_merge(ShSheet *s, ShRange r)
{
    if (r.r0 == r.r1 && r.c0 == r.c1)
        return 0;
    ShRange *m = need(malloc((size_t)(s->nmerge + 1) * sizeof *m));
    int n = 0;
    for (int i = 0; i < s->nmerge; i++) {
        const ShRange *a = &s->merge[i];
        if (!touch(a, &r)) {
            m[n++] = *a;
        } else if (a->r0 < r.r0 || a->r1 > r.r1 || a->c0 < r.c0 || a->c1 > r.c1) {
            free(m);
            return -1;
        }
    }
    m[n++] = r;
    put_merges(s, m, n);
    free(m);
    changed(s->book);
    return 0;
}

void sh_unmerge(ShSheet *s, ShRange r)
{
    ShRange *m = need(malloc((size_t)(s->nmerge + 1) * sizeof *m));
    int n = 0;
    for (int i = 0; i < s->nmerge; i++)
        if (!touch(&s->merge[i], &r))
            m[n++] = s->merge[i];
    if (n < s->nmerge)
        put_merges(s, m, n);
    free(m);
    changed(s->book);
}

int sh_merged(const ShSheet *s, int row, int col, ShRange *out)
{
    ShRange at = { row, col, row, col };
    for (int i = 0; i < s->nmerge; i++)
        if (touch(&s->merge[i], &at)) {
            if (out)
                *out = s->merge[i];
            return 1;
        }
    return 0;
}

int sh_merge_at(const ShSheet *s, int i, ShRange *out)
{
    if (i < 0 || i >= s->nmerge)
        return -1;
    *out = s->merge[i];
    return 0;
}

/* ---- Clearing ------------------------------------------------------------------------------------------------------------------- */

static void to_plain(void *data, ShStyle *st) { (void)data; sh_style_init(st); }

void sh_clear(ShSheet *s, ShRange r, int what)
{
    sh_begin(s->book);
    if (what & SH_CONTENTS)
        for (int i = r.r0; i <= r.r1 && i < s->nrow; i++) {
            struct row *w = s->row[i];
            for (int j = w ? row_from(w, r.c0) : 0; w && j < w->n && w->cell[j]->col <= r.c1;) {
                int n = w->n;
                if (w->cell[j]->k.kind != SH_EMPTY)
                    put_content(s, i, w->cell[j]->col, (struct content){ 0 });
                if (w->n == n)
                    j++;
            }
        }
    if (what & SH_FORMATS) {
        int rows, cols;
        ShRange c = r;
        sh_used(s, &rows, &cols);
        if (!(r.r0 == 0 && r.r1 == SH_ROWS - 1) && !(r.c0 == 0 && r.c1 == SH_COLS - 1)) {
            /* Nothing to clear outside what is used, unless rows or columns have styles. */
            if (s->ncol > cols) cols = s->ncol;
            if (s->nrow > rows) rows = s->nrow;
            if (c.r1 >= rows) c.r1 = rows - 1;
            if (c.c1 >= cols && rows <= c.r0) c.c1 = cols - 1;
        }
        if (c.r1 >= c.r0 && c.c1 >= c.c0)
            sh_restyle(s, c, to_plain, NULL);
        sh_unmerge(s, r);
    }
    sh_end(s->book);
}
