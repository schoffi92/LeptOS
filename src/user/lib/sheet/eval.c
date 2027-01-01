/*
 * eval.c - formulas evaluated: values, operators, calls of functions.
 *
 * A value is a number, text, TRUE or FALSE, an error, a reference or an
 * array. What a function does with single values it does with arrays value
 * by value where one may come out: SUMPRODUCT(LEN(A1:A9)). In a cell only
 * one value shows; of a range, the one in the formula's own row or column.
 *
 * Everything made on the way is in k->pool, freed when the cell is done.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sheet_in.h"

struct val v_num(double n) { return isfinite(n) ? (struct val){ .t = V_NUM, .n = n } : v_err(SH_ERR_NUM); }
struct val v_bool(int b) { return (struct val){ .t = V_BOOL, .n = b != 0 }; }
struct val v_err(int e) { return (struct val){ .t = V_ERR, .e = e }; }
struct val v_text(const char *s) { return (struct val){ .t = V_STR, .s = s }; }
struct val v_str(struct calc *k, const char *s, size_t n) { return v_text(pool_str(k->pool, s, n)); }

struct val v_arr(struct calc *k, int rows, int cols)
{
    if (rows < 1 || cols < 1 || (double)rows * cols > 4e6)
        return v_err(SH_ERR_VALUE);
    struct arr *a = pool_get(k->pool, sizeof *a + (size_t)rows * (size_t)cols * sizeof *a->v);
    a->rows = rows;
    a->cols = cols;
    return (struct val){ .t = V_ARR, .a = a };
}

struct val cell_val(struct calc *k, ShSheet *s, int row, int col)
{
    struct cell *c = cell_at(s, row, col);
    if (!c)
        return (struct val){ .t = V_EMPTY };
    if (c->k.kind == K_FORMULA) {
        if (c->dirty) {
            if (!k->want)
                k->want = c;
            return v_err(SH_ERR_CIRC);
        }
        switch (c->value.type) {
        case SH_NUMBER: return (struct val){ .t = V_NUM, .n = c->value.number };
        case SH_TEXT: return v_text(c->value.text);
        case SH_BOOL: return v_bool(c->value.number != 0);
        case SH_ERROR: return v_err(c->value.error);
        }
        return (struct val){ .t = V_EMPTY };
    }
    switch (c->k.kind) {
    case SH_NUMBER: return (struct val){ .t = V_NUM, .n = c->k.number };
    case SH_TEXT: return v_text(c->k.text);
    case SH_BOOL: return v_bool(c->k.number != 0);
    case SH_ERROR: return v_err(c->k.error);
    }
    return (struct val){ .t = V_EMPTY };
}

static ShSheet *sheet_of(const struct calc *k, const struct ref *r) { return r->sheet ? r->sheet : k->sheet; }

void dims(struct calc *k, const struct val *v, int *rows, int *cols)
{
    *rows = *cols = 1;
    if (v->t == V_ARR) {
        *rows = v->a->rows;
        *cols = v->a->cols;
    } else if (v->t == V_REF) {
        *rows = v->r->r1 - v->r->r0 + 1;
        *cols = v->r->c1 - v->r->c0 + 1;
        if (*rows > 10000 || *cols > 1000) {    /* A:A goes as far as something is */
            int ur, uc;
            sh_used(sheet_of(k, v->r), &ur, &uc);
            if (*rows > 10000 && v->r->r0 + *rows > ur)
                *rows = ur > v->r->r0 ? ur - v->r->r0 : 1;
            if (*cols > 1000 && v->r->c0 + *cols > uc)
                *cols = uc > v->r->c0 ? uc - v->r->c0 : 1;
        }
    }
}

struct val item(struct calc *k, const struct val *v, int row, int col)
{
    if (v->t == V_ARR) {
        if (v->a->rows == 1) row = 0;           /* one row or column goes for all */
        if (v->a->cols == 1) col = 0;
        return row < v->a->rows && col < v->a->cols ? v->a->v[row * v->a->cols + col] : v_err(SH_ERR_NA);
    }
    if (v->t == V_REF) {
        const struct ref *r = v->r;
        if (r->r0 == r->r1) row = 0;
        if (r->c0 == r->c1) col = 0;
        return r->r0 + row <= r->r1 && r->c0 + col <= r->c1 ? cell_val(k, sheet_of(k, r), r->r0 + row, r->c0 + col)
                                                            : v_err(SH_ERR_NA);
    }
    return *v;
}

static int many(const struct val *v)
{
    return (v->t == V_ARR && (v->a->rows > 1 || v->a->cols > 1)) || (v->t == V_REF && (v->r->r0 != v->r->r1 || v->r->c0 != v->r->c1));
}

struct val scalar(struct calc *k, struct val v)
{
    if (v.t == V_ARR)
        return v.a->v[0];
    if (v.t != V_REF)
        return v;
    const struct ref *r = v.r;
    if (!many(&v))
        return cell_val(k, sheet_of(k, r), r->r0, r->c0);
    if (r->c0 == r->c1 && k->row >= r->r0 && k->row <= r->r1)
        return cell_val(k, sheet_of(k, r), k->row, r->c0);
    if (r->r0 == r->r1 && k->col >= r->c0 && k->col <= r->c1)
        return cell_val(k, sheet_of(k, r), r->r0, k->col);
    return v_err(SH_ERR_VALUE);
}

/* Rows and cells that are nothing to SUBTOTAL. */
static int passed_over(const struct calc *k, const ShSheet *s, int row)
{
    if (!s->row[row] || s->row[row]->height >= 0)
        return 0;
    return k->visible == 2 || (s->p->filter && row > s->p->fr.r0 && row <= s->p->fr.r1);
}

int each(struct calc *k, const struct val *v, int (*fn)(void *data, struct val x, int row, int col), void *data)
{
    int stop = 0;
    if (v->t == V_ARR) {
        for (int i = 0; i < v->a->rows * v->a->cols && !stop; i++)
            if (v->a->v[i].t != V_EMPTY)
                stop = fn(data, v->a->v[i], i / v->a->cols, i % v->a->cols);
    } else if (v->t == V_REF) {
        const ShSheet *s = sheet_of(k, v->r);
        for (int r = v->r->r0; r <= v->r->r1 && r < s->nrow && !stop; r++) {
            const struct row *w = s->row[r];
            if (k->visible && passed_over(k, s, r))
                continue;
            for (int i = w ? row_from(w, v->r->c0) : 0; w && i < w->n && w->cell[i]->col <= v->r->c1 && !stop; i++) {
                if (k->visible && w->cell[i]->k.kind == K_FORMULA && w->cell[i]->k.expr->subtotal)
                    continue;
                struct val x = cell_val(k, w->cell[i]->sheet, r, w->cell[i]->col);
                if (x.t != V_EMPTY)
                    stop = fn(data, x, r - v->r->r0, w->cell[i]->col - v->r->c0);
            }
        }
    } else if (v->t != V_EMPTY && v->t != V_MISSING) {
        stop = fn(data, *v, 0, 0);
    }
    return stop;
}

/* ---- Conversions ----------------------------------------------------------------------------------- */

double to_num(struct calc *k, struct val v, int *err)
{
    v = scalar(k, v);
    double n;
    char f[96];
    switch (v.t) {
    case V_NUM:
    case V_BOOL:
        return v.n;
    case V_ERR:
        if (!*err)
            *err = v.e;
        return 0;
    case V_STR:
        if (parse_number(k->b->lang, k->b->epoch, v.s, &n, f))
            return n;
        if (!*err)
            *err = SH_ERR_VALUE;
        return 0;
    }
    return 0;
}

const char *to_str(struct calc *k, struct val v, int *err)
{
    char s[64], f[40];
    v = scalar(k, v);
    switch (v.t) {
    case V_STR:
        return v.s;
    case V_BOOL:
        return v.n ? "TRUE" : "FALSE";
    case V_ERR:
        if (!*err)
            *err = v.e;
        return "";
    case V_NUM:
        num_text(v.n, s, sizeof s, k->b->lang->decimal);
        if (strlen(s) > 17) {           /* 0.1+0.2 is 0.3 to a reader */
            snprintf(f, sizeof f, "%.15g", v.n);
            num_text(strtod(f, NULL), s, sizeof s, k->b->lang->decimal);
        }
        return pool_str(k->pool, s, strlen(s));
    }
    return "";
}

int to_bool(struct calc *k, struct val v, int *err)
{
    v = scalar(k, v);
    if (v.t == V_STR) {
        if (!strcasecmp(v.s, "TRUE"))
            return 1;
        if (strcasecmp(v.s, "FALSE") && !*err)
            *err = SH_ERR_VALUE;
        return 0;
    }
    return to_num(k, v, err) != 0;
}

int text_cmp(const char *a, const char *b)
{
    for (;;) {
        uint32_t x = 0, y = 0;
        a += utf8_get(a, &x);
        b += utf8_get(b, &y);
        x = fold(x);
        y = fold(y);
        if (x != y)
            return x < y ? -1 : 1;
        if (!x)
            return 0;
    }
}

/* Numbers come before text, text before FALSE and TRUE. */
int compare(struct calc *k, struct val a, struct val b)
{
    (void)k;
    if (a.t == V_EMPTY || a.t == V_MISSING)
        a = b.t == V_STR ? v_text("") : b.t == V_BOOL ? v_bool(0) : (struct val){ .t = V_NUM };
    if (b.t == V_EMPTY || b.t == V_MISSING)
        b = a.t == V_STR ? v_text("") : a.t == V_BOOL ? v_bool(0) : (struct val){ .t = V_NUM };
    int ra = a.t == V_NUM ? 0 : a.t == V_STR ? 1 : 2, rb = b.t == V_NUM ? 0 : b.t == V_STR ? 1 : 2;
    if (ra != rb)
        return ra < rb ? -1 : 1;
    if (ra == 1)
        return text_cmp(a.s, b.s);
    if (a.n == b.n)
        return 0;
    /* 0.1+0.2=0.3: the last bits do not count. */
    if (ra == 0 && fabs(a.n - b.n) < fabs(a.n) * 4e-16)
        return 0;
    return a.n < b.n ? -1 : 1;
}

/* ---- Conditions ("SUMIF") ------------------------------------------------------------------------------ */

int wild(const char *p, const char *s)
{
    const char *star = NULL, *back = NULL;
    for (;;) {
        uint32_t c = 0, d = 0;
        size_t n = utf8_get(p, &c), m = utf8_get(s, &d);
        if (c == '*') {
            star = p += n;
            back = s;
            continue;
        }
        if (!m && !n)
            return 1;
        int ok = m && n;
        if (ok && c == '~' && (p[1] == '*' || p[1] == '?' || p[1] == '~')) {
            p += n;
            n = utf8_get(p, &c);
            ok = fold(c) == fold(d);
        } else if (ok) {
            ok = c == '?' || fold(c) == fold(d);
        }
        if (ok) {
            p += n;
            s += m;
            continue;
        }
        if (!star || !*back)
            return 0;
        uint32_t skip;
        back += utf8_get(back, &skip);
        s = back;
        p = star;
    }
}

void crit_read(struct calc *k, struct val v, struct crit *c)
{
    char f[96];
    memset(c, 0, sizeof *c);
    c->op = X_EQ;
    v = scalar(k, v);
    c->v = v;
    if (v.t != V_STR) {
        if (v.t == V_EMPTY || v.t == V_MISSING)
            c->v = v_num(0);
        c->isnum = 1;
        c->num = v.t == V_NUM || v.t == V_BOOL ? v.n : 0;
        return;
    }
    const char *s = v.s;
    int said = 1;
    if (!strncmp(s, "<>", 2)) { c->op = X_NE; s += 2; }
    else if (!strncmp(s, "<=", 2)) { c->op = X_LE; s += 2; }
    else if (!strncmp(s, ">=", 2)) { c->op = X_GE; s += 2; }
    else if (*s == '<') { c->op = X_LT; s++; }
    else if (*s == '>') { c->op = X_GT; s++; }
    else if (*s == '=') s++;
    else said = 0;
    c->text = s;
    if (!*s) {
        c->blank = said ? 1 : 2;        /* "=": empty cells; "": empty text too */
        return;
    }
    if (!strcasecmp(s, "TRUE") || !strcasecmp(s, "FALSE"))
        c->v = v_bool(strlen(s) == 4);
    else if (parse_number(k->b->lang, k->b->epoch, s, &c->num, f)) {
        c->isnum = 1;
        c->v = v_num(c->num);
    } else {
        c->v = v_text(s);
        c->iswild = strpbrk(s, "*?~") != NULL;
    }
}

int crit_ok(struct calc *k, const struct crit *c, struct val v)
{
    if (c->blank) {
        int empty = v.t == V_EMPTY || (c->blank == 2 && v.t == V_STR && !*v.s);
        return c->op == X_NE ? !empty : c->op == X_EQ && empty;
    }
    if (c->v.t == V_ERR || v.t == V_ERR) {
        int same = c->v.t == V_ERR && v.t == V_ERR && c->v.e == v.e;
        return c->op == X_NE ? !same : same && c->op == X_EQ;
    }
    if (v.t == V_EMPTY)
        return c->op == X_NE;
    if (c->isnum && v.t == V_STR && (c->op == X_EQ || c->op == X_NE)) {
        double n;                       /* the text "5" counts as 5 */
        char f[96];
        int same = parse_number(k->b->lang, k->b->epoch, v.s, &n, f) && n == c->num;
        return c->op == X_NE ? !same : same;
    }
    int kind = v.t == V_NUM ? 0 : v.t == V_STR ? 1 : 2, want = c->v.t == V_NUM ? 0 : c->v.t == V_STR ? 1 : 2;
    if (kind != want)
        return c->op == X_NE;
    if (want == 1 && (c->op == X_EQ || c->op == X_NE)) {
        int same = c->iswild ? wild(c->v.s, v.s) : !text_cmp(c->v.s, v.s);
        return c->op == X_NE ? !same : same;
    }
    int d = compare(k, v, c->v);
    switch (c->op) {
    case X_EQ: return d == 0;
    case X_NE: return d != 0;
    case X_LT: return d < 0;
    case X_LE: return d <= 0;
    case X_GT: return d > 0;
    }
    return d >= 0;
}

/* ---- Operators --------------------------------------------------------------------------------------------- */

static struct val operate(struct calc *k, int op, struct val a, struct val b)
{
    if (a.t == V_ERR)
        return a;
    if (b.t == V_ERR)
        return b;
    int err = 0;
    if (op == X_CAT) {
        const char *s = to_str(k, a, &err), *t = to_str(k, b, &err);
        size_t n = strlen(s), m = strlen(t);
        if (n + m > 1000000)
            return v_err(SH_ERR_VALUE);
        char *o = pool_get(k->pool, n + m + 1);
        memcpy(o, s, n);
        memcpy(o + n, t, m);
        return v_text(o);
    }
    if (op >= X_EQ && op <= X_GE) {
        int d = compare(k, a, b);
        return v_bool(op == X_EQ ? d == 0 : op == X_NE ? d != 0 : op == X_LT ? d < 0 : op == X_LE ? d <= 0 : op == X_GT ? d > 0 : d >= 0);
    }
    double x = to_num(k, a, &err), y = to_num(k, b, &err), r = 0;
    if (err)
        return v_err(err);
    switch (op) {
    case X_ADD:
    case X_SUB:
        r = op == X_ADD ? x + y : x - y;
        /* 1.1-1-0.1 is 0, not 8E-17. */
        if (r != 0 && fabs(r) < fabs(x) * 1e-15 && fabs(r) < fabs(y) * 1e-15)
            r = 0;
        break;
    case X_MUL: r = x * y; break;
    case X_DIV:
        if (y == 0)
            return v_err(SH_ERR_DIV0);
        r = x / y;
        break;
    case X_POW:
        if (x == 0 && y == 0)
            return v_err(SH_ERR_NUM);
        if (x == 0 && y < 0)
            return v_err(SH_ERR_DIV0);
        r = pow(x, y);
        break;
    }
    return v_num(r);
}

/* A place as INDEX and OFFSET give it, for ':'. */
static struct val range(struct calc *k, struct val a, struct val b)
{
    if (a.t == V_ERR) return a;
    if (b.t == V_ERR) return b;
    if (a.t != V_REF || b.t != V_REF || sheet_of(k, a.r) != (b.r->sheet ? b.r->sheet : sheet_of(k, a.r)))
        return v_err(SH_ERR_VALUE);
    struct ref *r = pool_get(k->pool, sizeof *r);
    *r = *a.r;
    if (b.r->r0 < r->r0) r->r0 = b.r->r0;
    if (b.r->c0 < r->c0) r->c0 = b.r->c0;
    if (b.r->r1 > r->r1) r->r1 = b.r->r1;
    if (b.r->c1 > r->c1) r->c1 = b.r->c1;
    r->flags = R_AREA;
    return (struct val){ .t = V_REF, .r = r };
}

/* fn over arrays, value by value. */
static struct val lift(struct calc *k, const struct func *f, int op, struct val *a, int n, const char *each_one)
{
    int rows = 1, cols = 1;
    for (int i = 0; i < n; i++) {
        int r, c;
        if (!each_one[i])
            continue;
        dims(k, &a[i], &r, &c);
        if (r > rows) rows = r;
        if (c > cols) cols = c;
    }
    struct val out = v_arr(k, rows, cols), one[256];
    if (out.t == V_ERR)
        return out;
    for (int r = 0; r < rows; r++)
        for (int c = 0; c < cols; c++) {
            for (int i = 0; i < n; i++)
                one[i] = each_one[i] ? item(k, &a[i], r, c) : a[i];
            struct val v = f ? f->fn(k, one, n) : operate(k, op, one[0], one[1]);
            out.a->v[r * cols + c] = scalar(k, v);
        }
    return out;
}

/* ---- Calls ------------------------------------------------------------------------------------------------------ */

/* The kind of the i-th of n arguments: 's', 'a', or 0: one too many. */
static char spec_at(const char *spec, int i)
{
    char s[24];
    int n = 0, repeat = 0;
    for (; *spec; spec++) {
        if (*spec == 's' || *spec == 'a')
            s[n++] = *spec;
        else if (*spec == '+')
            repeat = repeat ? repeat : 1;
        else if (*spec >= '2' && *spec <= '9')
            repeat = *spec - '0';
    }
    if (i < n)
        return s[i];
    return repeat ? s[n - repeat + (i - n) % repeat] : 0;
}

static int least(const char *spec)
{
    int n = 0;
    for (; *spec && *spec != '|' && *spec != '+' && !(*spec >= '2' && *spec <= '9'); spec++)
        n += *spec == 's' || *spec == 'a';
    return n;
}

static struct val call(struct calc *k, const struct node *n, int any)
{
    const struct func *f = n->fn;
    if (!f)
        return v_err(SH_ERR_NAME);
    if (n->n < least(f->spec) || (n->n && !spec_at(f->spec, n->n - 1)))
        return v_err(SH_ERR_VALUE);
    if (f->lazy)
        return f->lazy(k, n->kid, n->n, any);
    struct val *a = pool_get(k->pool, (size_t)(n->n + 1) * sizeof *a);
    char *each_one = pool_get(k->pool, (size_t)n->n + 1);
    int arrays = 0;
    for (int i = 0; i < n->n; i++) {
        int s = spec_at(f->spec, i) == 's';
        a[i] = eval(k, n->kid[i], any || !s);
        if (k->want)
            return v_err(SH_ERR_CIRC);
        if (s) {
            each_one[i] = 1;
            if (any && many(&a[i]))
                arrays = 1;
            else
                a[i] = scalar(k, a[i]);
        }
    }
    return arrays ? lift(k, f, 0, a, n->n, each_one) : f->fn(k, a, n->n);
}

struct val eval(struct calc *k, const struct node *n, int any)
{
    struct val a, b;
    if (k->want)
        return v_err(SH_ERR_CIRC);
    switch (n->op) {
    case X_NUM: return v_num(n->num);
    case X_STR: return v_text(n->str);
    case X_BOOL: return v_bool(n->num != 0);
    case X_ERR: return v_err((int)n->num);
    case X_MISSING: return (struct val){ .t = V_MISSING };
    case X_PAREN: return eval(k, n->kid[0], any);
    case X_REF:
        if (n->ref.flags & R_BAD || (n->ref.sheet && n->ref.sheet->gone))
            return v_err(SH_ERR_REF);
        a = (struct val){ .t = V_REF, .r = (struct ref *)(uintptr_t)&n->ref };
        return any ? a : scalar(k, a);
    case X_NAME: {
        const struct named *d = find_name(k->b, k->sheet, n->str);
        if (!d || k->depth > 20)
            return v_err(SH_ERR_NAME);
        k->depth++;
        a = eval(k, d->expr->root, any);
        k->depth--;
        return a;
    }
    case X_ARRAY:
        a = v_arr(k, n->rows, n->n);
        if (a.t == V_ARR)
            for (int i = 0; i < n->rows * n->n; i++)
                a.a->v[i] = eval(k, n->kid[i], 0);
        return any ? a : scalar(k, a);
    case X_FUNC:
        a = call(k, n, any);
        return any ? a : scalar(k, a);
    case X_RANGE:
        a = eval(k, n->kid[0], 1);
        b = eval(k, n->kid[1], 1);
        a = range(k, a, b);
        return any ? a : scalar(k, a);
    case X_NEG:
    case X_PLUS:
    case X_PERCENT:
        b = eval(k, n->kid[0], any);
        if (n->op == X_PLUS)
            return b;
        a = v_num(n->op == X_NEG ? 0 : 100);
        if (many(&b)) {
            struct val two[2] = { n->op == X_NEG ? a : b, n->op == X_NEG ? b : a };
            return lift(k, NULL, n->op == X_NEG ? X_SUB : X_DIV, two, 2, "\1\1");
        }
        b = scalar(k, b);
        return n->op == X_NEG ? operate(k, X_SUB, a, b) : operate(k, X_DIV, b, a);
    case X_RAW:
        return v_err(SH_ERR_NAME);
    default:
        a = eval(k, n->kid[0], any);
        b = eval(k, n->kid[1], any);
        if (many(&a) || many(&b)) {
            struct val two[2] = { a, b };
            return lift(k, NULL, n->op, two, 2, "\1\1");
        }
        return operate(k, n->op, scalar(k, a), scalar(k, b));
    }
}
