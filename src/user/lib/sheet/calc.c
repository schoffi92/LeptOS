/*
 * calc.c - what depends on what, and recalculating it.
 *
 * Each range a formula names is an "area" with the cells that listen to it;
 * formulas that name the same range share one. To find who listens to a
 * cell, areas are hung up in tiles of 128 rows and 8 columns; the big ones
 * are in a list of their own.
 *
 * A change marks its listeners, their listeners and so on as dirty. Then
 * each dirty cell is calculated, those it needs before it, with a stack of
 * our own: a chain may be a million cells long.
 */
#include <stdlib.h>
#include <string.h>

#include "sheet_in.h"

#define TILE_ROWS 128
#define TILE_COLS 8
#define MOST_TILES 32                   /* in more of them: a "wide" area */
#define HASH 1024                       /* tiles' slots, per sheet */

struct listener { struct cell *c; int need; };
struct area {
    ShSheet *s;
    int r0, c0, r1, c1;
    struct listener *who;
    int n, cap;
    unsigned mark, clean;               /* the pass it was visited, found calculated in */
    int hash;                           /* its slot in the book's table */
    struct area *next;
};
struct tile { int row, col; struct area **a; int n, cap; struct tile *next; };

static void *more(void *p, int n, int *cap, size_t size)
{
    if (n < *cap)
        return p;
    *cap = *cap ? *cap * 2 : 4;
    p = realloc(p, (size_t)*cap * size);
    if (!p)
        abort();
    return p;
}

/* ---- Areas ----------------------------------------------------------------------------- */

static unsigned area_hash(const ShSheet *s, int r0, int c0, int r1, int c1)
{
    unsigned h = (unsigned)((uintptr_t)s >> 4);
    h = h * 31 + (unsigned)r0;
    h = h * 1000003 + (unsigned)c0;
    h = h * 1000003 + (unsigned)r1;
    h = h * 1000003 + (unsigned)c1;
    return h ^ h >> 15;
}

static struct tile *tile_at(ShSheet *s, int row, int col, int make)
{
    if (!s->tile) {
        if (!make)
            return NULL;
        s->tile = calloc(HASH, sizeof *s->tile);
        if (!s->tile)
            abort();
    }
    unsigned h = ((unsigned)row * 37 + (unsigned)col) % HASH;
    struct tile *t = s->tile[h];
    while (t && (t->row != row || t->col != col))
        t = t->next;
    if (!t && make) {
        t = calloc(1, sizeof *t);
        if (!t)
            abort();
        t->row = row;
        t->col = col;
        t->next = s->tile[h];
        s->tile[h] = t;
    }
    return t;
}

static int is_wide(const struct area *a)
{
    long rows = a->r1 / TILE_ROWS - a->r0 / TILE_ROWS + 1, cols = a->c1 / TILE_COLS - a->c0 / TILE_COLS + 1;
    return rows * cols > MOST_TILES;
}

static void take_out(struct area **v, int *n, const struct area *a)
{
    for (int i = *n - 1; i >= 0; i--)
        if (v[i] == a) {
            v[i] = v[--*n];
            return;
        }
}

static void hang(struct area *a, int on)
{
    if (is_wide(a)) {
        if (on) {
            a->s->wide = more(a->s->wide, a->s->nwide, &a->s->capwide, sizeof *a->s->wide);
            a->s->wide[a->s->nwide++] = a;
        } else {
            take_out(a->s->wide, &a->s->nwide, a);
        }
        return;
    }
    for (int r = a->r0 / TILE_ROWS; r <= a->r1 / TILE_ROWS; r++)
        for (int c = a->c0 / TILE_COLS; c <= a->c1 / TILE_COLS; c++) {
            struct tile *t = tile_at(a->s, r, c, on);
            if (on) {
                t->a = more(t->a, t->n, &t->cap, sizeof *t->a);
                t->a[t->n++] = a;
            } else if (t) {
                take_out(t->a, &t->n, a);
            }
        }
}

static struct area *area_get(ShBook *b, ShSheet *s, int r0, int c0, int r1, int c1)
{
    if (b->narea >= b->nareahash) {
        int n = b->nareahash ? b->nareahash * 4 : 256;
        struct area **h = calloc((size_t)n, sizeof *h);
        if (!h)
            abort();
        for (int i = 0; i < b->nareahash; i++)
            for (struct area *a = b->areahash[i], *next; a; a = next) {
                next = a->next;
                a->hash = (int)(area_hash(a->s, a->r0, a->c0, a->r1, a->c1) % (unsigned)n);
                a->next = h[a->hash];
                h[a->hash] = a;
            }
        free(b->areahash);
        b->areahash = h;
        b->nareahash = n;
    }
    int h = (int)(area_hash(s, r0, c0, r1, c1) % (unsigned)b->nareahash);
    for (struct area *a = b->areahash[h]; a; a = a->next)
        if (a->s == s && a->r0 == r0 && a->c0 == c0 && a->r1 == r1 && a->c1 == c1)
            return a;
    struct area *a = calloc(1, sizeof *a);
    if (!a)
        abort();
    a->s = s;
    a->r0 = r0; a->c0 = c0; a->r1 = r1; a->c1 = c1;
    a->hash = h;
    a->next = b->areahash[h];
    b->areahash[h] = a;
    b->narea++;
    hang(a, 1);
    return a;
}

/* ---- Listening ------------------------------------------------------------------------------ */

struct binding { struct cell *c; int depth; };

static void listen(void *data, struct ref *r)
{
    struct binding *x = data;
    struct cell *c = x->c;
    ShSheet *s = r->sheet ? r->sheet : c->sheet;
    if (r->flags & R_BAD || s->gone)
        return;
    struct area *a = area_get(s->book, s, r->r0, r->c0, r->r1, r->c1);
    for (int i = 0; i < c->nneeds; i++)
        if (c->needs[i].area == a)
            return;
    struct need *n = realloc(c->needs, (size_t)(c->nneeds + 1) * sizeof *n);
    if (!n)
        abort();
    c->needs = n;
    a->who = more(a->who, a->n, &a->cap, sizeof *a->who);
    a->who[a->n] = (struct listener){ c, c->nneeds };
    c->needs[c->nneeds++] = (struct need){ a, a->n++ };
}

static void listen_all(struct binding *x, struct node *n);
static void listen_name(struct binding *x, const char *name)
{
    const struct named *d = find_name(x->c->sheet->book, x->c->sheet, name);
    if (d && x->depth < 20) {
        x->depth++;
        x->c->isvolatile |= d->expr->isvolatile != 0;
        listen_all(x, d->expr->root);
        x->depth--;
    }
}
/* A1:B2 made of two references that stand alone ("Data!A1:Data!A9"): all
   between them. 0: it takes a calculation to know. */
static int listen_between(struct binding *x, const struct node *n)
{
    const struct node *a = n->kid[0], *b = n->kid[1];
    while (a->op == X_PAREN) a = a->kid[0];
    while (b->op == X_PAREN) b = b->kid[0];
    if (a->op != X_REF || b->op != X_REF)
        return 0;
    struct ref r = a->ref;
    const struct ref *o = &b->ref;
    if (o->sheet && o->sheet != (r.sheet ? r.sheet : x->c->sheet))
        return 1;                       /* two sheets: an error, whatever is there */
    if (o->flags & R_BAD)
        return 1;
    if (o->r0 < r.r0) r.r0 = o->r0;
    if (o->c0 < r.c0) r.c0 = o->c0;
    if (o->r1 > r.r1) r.r1 = o->r1;
    if (o->c1 > r.c1) r.c1 = o->c1;
    listen(x, &r);
    return 1;
}

/* SUMIF(A1:A9;1;B1): what is added is as big as what is looked at. */
static int listen_grown(struct binding *x, const struct node *n)
{
    const struct node *a = n->kid[0], *b = n->kid[2];
    if (b->op == X_MISSING)
        return 1;
    if (a->op != X_REF || b->op != X_REF)
        return 0;
    struct ref r = b->ref;
    if (r.flags & R_BAD || a->ref.flags & R_BAD)
        return 1;
    int rows = a->ref.r1 - a->ref.r0, cols = a->ref.c1 - a->ref.c0;
    r.r1 = rows < SH_ROWS - r.r0 ? r.r0 + rows : SH_ROWS - 1;
    r.c1 = cols < SH_COLS - r.c0 ? r.c0 + cols : SH_COLS - 1;
    listen(x, &r);
    return 1;
}

static void listen_all(struct binding *x, struct node *n)
{
    if (n->op == X_RANGE && !listen_between(x, n))
        x->c->isvolatile = 1;           /* INDEX(...):B9 and the like */
    if (n->op == X_FUNC && n->fn && n->n > 2 && (!strcmp(n->fn->name, "SUMIF") || !strcmp(n->fn->name, "AVERAGEIF")) && !listen_grown(x, n))
        x->c->isvolatile = 1;
    if (n->op == X_REF)
        listen(x, &n->ref);
    else if (n->op == X_NAME)
        listen_name(x, n->str);
    else if (n->op != X_ARRAY)
        for (int i = 0; i < n->n; i++)
            listen_all(x, n->kid[i]);
}

void calc_bind(struct cell *c)
{
    ShBook *b = c->sheet->book;
    if (b->stale)
        return;                         /* all are bound later */
    struct binding x = { c, 0 };
    c->isvolatile = c->k.expr->isvolatile != 0;
    listen_all(&x, c->k.expr->root);
    if (c->isvolatile) {
        b->vol = more(b->vol, b->nvol, &b->capvol, sizeof *b->vol);
        b->vol[b->nvol++] = c;
    }
    c->bound = 1;
}

void calc_unbind(struct cell *c)
{
    ShBook *b = c->sheet->book;
    if (b->stale || !c->bound) {
        c->nneeds = 0;                  /* the areas go all together */
        c->bound = 0;
        return;
    }
    for (int i = 0; i < c->nneeds; i++) {
        struct area *a = c->needs[i].area;
        int at = c->needs[i].at;
        a->who[at] = a->who[--a->n];
        if (at < a->n)
            a->who[at].c->needs[a->who[at].need].at = at;
        if (a->n == 0) {
            hang(a, 0);
            struct area **p = &b->areahash[a->hash];
            while (*p != a)
                p = &(*p)->next;
            *p = a->next;
            b->narea--;
            free(a->who);
            free(a);
        }
    }
    c->nneeds = 0;
    if (c->isvolatile)
        for (int i = 0; i < b->nvol; i++)
            if (b->vol[i] == c) {
                b->vol[i] = b->vol[--b->nvol];
                break;
            }
    c->bound = 0;
}

static void drop_areas(ShBook *b)
{
    for (int i = 0; i < b->nareahash; i++)
        for (struct area *a = b->areahash[i], *next; a; a = next) {
            next = a->next;
            free(a->who);
            free(a);
        }
    free(b->areahash);
    b->areahash = NULL;
    b->nareahash = b->narea = b->nvol = 0;
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < (pass ? b->ngone : b->nsheet); i++) {
            ShSheet *s = pass ? b->gone[i] : b->sheet[i];
            for (int h = 0; s->tile && h < HASH; h++)
                for (struct tile *t = s->tile[h], *next; t; t = next) {
                    next = t->next;
                    free(t->a);
                    free(t);
                }
            free(s->tile);
            free(s->wide);
            s->tile = NULL;
            s->wide = NULL;
            s->nwide = s->capwide = 0;
            for (int r = 0; pass && r < s->nrow; r++)   /* (the others are bound again) */
                for (int j = 0; s->row[r] && j < s->row[r]->n; j++)
                    s->row[r]->cell[j]->nneeds = s->row[r]->cell[j]->bound = 0;
        }
}

void calc_stale(ShBook *b) { b->stale = 1; }

void calc_free(ShBook *b)
{
    drop_areas(b);
    free(b->vol);
    free(b->changed);
}

static void bind_one(void *data, struct cell *c)
{
    (void)data;
    c->nneeds = 0;
    calc_bind(c);
}

/* ---- Marking ---------------------------------------------------------------------------------------- */

void calc_changed(ShSheet *s, int row, int col)
{
    ShBook *b = s->book;
    if (b->all)
        return;
    if (b->nchanged >= 50000) {
        b->all = 1;
        return;
    }
    b->changed = more(b->changed, b->nchanged, &b->capchanged, sizeof *b->changed);
    b->changed[b->nchanged].s = s;
    b->changed[b->nchanged].r = row;
    b->changed[b->nchanged++].c = col;
}

struct queue { struct cell **c; int n, cap; long work; };

static void add(struct queue *q, struct cell *c)
{
    if (c->dirty)
        return;
    c->dirty = 1;
    q->c = more(q->c, q->n, &q->cap, sizeof *q->c);
    q->c[q->n++] = c;
}
static void add_formula(void *data, struct cell *c) { add(data, c); }

static void wake(struct queue *q, struct area *a, unsigned pass, int row, int col)
{
    q->work++;
    if (a->mark == pass || row < a->r0 || row > a->r1 || col < a->c0 || col > a->c1)
        return;
    a->mark = pass;
    for (int i = 0; i < a->n; i++)
        add(q, a->who[i].c);
}

static void tell(struct queue *q, ShSheet *s, int row, int col)
{
    struct tile *t = tile_at(s, row / TILE_ROWS, col / TILE_COLS, 0);
    for (int i = 0; t && i < t->n; i++)
        wake(q, t->a[i], s->book->pass, row, col);
    for (int i = 0; i < s->nwide; i++)
        wake(q, s->wide[i], s->book->pass, row, col);
}

/* ---- Calculating ----------------------------------------------------------------------------------------- */

struct frame { struct cell *c; int need, row, i; int asked; };  /* asked: the one below really wants it */

void set_result(struct cell *c, const ShValue *v)
{
    char *t = NULL;
    if (v->type == SH_TEXT) {
        t = strdup(v->text ? v->text : "");
        if (!t)
            abort();
    }
    free(c->vtext);
    c->vtext = t;
    c->value = *v;
    c->value.text = t;
}

/* The next cell c needs that is not calculated yet. Cells being calculated
   are passed over: whether that is a circle shows when their value is
   really asked for. */
static struct cell *next_need(struct frame *f, unsigned pass)
{
    for (; f->need < f->c->nneeds; f->need++) {
        struct area *a = f->c->needs[f->need].area;
        if (a->clean == pass)
            continue;
        const ShSheet *s = a->s;
        if (f->row < a->r0) {
            f->row = a->r0;
            f->i = -1;
        }
        int skipped = 0;
        for (; f->row <= a->r1 && f->row < s->nrow; f->row++, f->i = -1) {
            const struct row *w = s->row[f->row];
            if (!w)
                continue;
            if (f->i < 0)
                f->i = row_from(w, a->c0);
            for (; f->i < w->n && w->cell[f->i]->col <= a->c1; f->i++) {
                struct cell *c = w->cell[f->i];
                if (c->dirty && !c->busy) {
                    f->i++;
                    return c;
                }
                skipped |= c->dirty;
            }
        }
        if (!skipped)
            a->clean = pass;
        f->row = -1;
        f->i = -1;
    }
    return NULL;
}

struct stack { struct frame *f; int n, cap; };

static void enter(struct stack *t, struct cell *c, int asked)
{
    t->f = more(t->f, t->n, &t->cap, sizeof *t->f);
    t->f[t->n++] = (struct frame){ c, 0, -1, -1, asked };
    c->busy = 1;
}

static void finish(struct stack *t, const ShValue *v)
{
    struct cell *c = t->f[--t->n].c;
    if (v) {
        set_result(c, v);
        c->dirty = 0;
    }
    c->busy = 0;
}

static ShValue result(struct calc *k, struct val v)
{
    ShValue r = { SH_NUMBER, 0, 0, NULL };
    v = scalar(k, v);
    switch (v.t) {
    case V_NUM:
        r.number = v.n;
        if (v.n - v.n != 0) {
            r.type = SH_ERROR;
            r.error = SH_ERR_NUM;
        }
        break;
    case V_BOOL: r.type = SH_BOOL; r.number = v.n; break;
    case V_STR: r.type = SH_TEXT; r.text = v.s; break;
    case V_ERR: r.type = SH_ERROR; r.error = v.e; break;
    default: break;                     /* an empty cell is 0 */
    }
    return r;
}

static void calculate(ShBook *b, struct cell *first, struct stack *t)
{
    static const ShValue circle = { SH_ERROR, 0, SH_ERR_CIRC, NULL };
    enter(t, first, 1);
    while (t->n) {
        struct frame *f = &t->f[t->n - 1];
        struct cell *c = f->c, *before = next_need(f, b->pass);
        if (before) {
            enter(t, before, 0);
            continue;
        }
        if (c->k.expr->unknown) {       /* its saved value stays */
            ShValue name = { SH_ERROR, 0, SH_ERR_NAME, NULL };
            finish(t, c->value.type == SH_EMPTY ? &name : NULL);
            c->dirty = 0;
            continue;
        }
        pool_reset(&b->scratch);
        struct calc k = { .b = b, .sheet = c->sheet, .row = c->row, .col = c->col, .pool = &b->scratch };
        ShValue v = result(&k, eval(&k, c->k.expr->root, c->k.expr->array));
        if (!k.want) {
            finish(t, &v);
            continue;
        }
        if (!k.want->busy) {            /* one no reference said: OFFSET, INDIRECT, or passed over */
            enter(t, k.want, 1);
            continue;
        }
        /* It wants a cell that waits for something above it here. If all
           between were asked for, that is a circle; else somebody was only
           calculated ahead of time, and can wait. */
        int at = t->n - 1, ahead = 0;
        while (t->f[at].c != k.want) {
            if (!t->f[at].asked && !ahead)
                ahead = at;
            at--;
        }
        if (ahead) {
            while (t->n > ahead)
                finish(t, NULL);
        } else {
            while (t->n > at)
                finish(t, &circle);
        }
    }
}

void calc_run(ShBook *b)
{
    struct queue q = { 0 };
    struct stack t = { 0 };
    if (!b->all && !b->nchanged && !b->stale && !b->nvol)
        return;
    if (b->stale) {
        drop_areas(b);
        b->stale = 0;
        each_formula(b, bind_one, NULL);
    }
    b->pass++;
    if (!b->all) {
        for (int i = 0; i < b->nvol; i++)
            add(&q, b->vol[i]);
        for (int i = 0; i < b->nchanged; i++) {
            ShSheet *s = b->changed[i].s;
            if (s->gone)
                continue;
            struct cell *c = cell_at(s, b->changed[i].r, b->changed[i].c);
            if (c && c->k.kind == K_FORMULA)
                add(&q, c);
            tell(&q, s, b->changed[i].r, b->changed[i].c);
        }
        for (int i = 0; i < q.n && !b->all; i++) {
            tell(&q, q.c[i]->sheet, q.c[i]->row, q.c[i]->col);
            if (q.work > 30000000)
                b->all = 1;             /* looking for them takes longer than doing all */
        }
    }
    if (b->all)
        each_formula(b, add_formula, &q);
    b->all = 0;
    b->nchanged = 0;
    for (int i = 0; i < q.n; i++)
        if (q.c[i]->dirty)
            calculate(b, q.c[i], &t);
    free(q.c);
    free(t.f);
    pool_reset(&b->scratch);
}

void sh_recalc(ShBook *b)
{
    b->all = 1;
    calc_run(b);
}
