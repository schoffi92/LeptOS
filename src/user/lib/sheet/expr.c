/*
 * expr.c - formulas as trees: read from text, written back in the user's,
 * XLSX's or ODF's dialect, and shifted when cells move.
 *
 * A formula is not kept as text: what the user sees is written from the
 * tree, so that renamed sheets and moved cells are right by themselves.
 */
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sheet_in.h"

#define DEEP 200                        /* brackets in brackets */
#define LONG 1500                       /* a+b+c... */

/* ---- Memory freed all at once ------------------------------------------------------ */

struct chunk { struct chunk *next; size_t n, cap; _Alignas(16) char b[]; };

void *pool_get(struct pool *p, size_t n)
{
    n = (n + 15) & ~(size_t)15;
    struct chunk *c = p->first;
    if (!c || c->cap - c->n < n) {
        size_t cap = !c ? 240 : c->cap < 100000 ? c->cap * 2 : c->cap;
        if (cap < n)
            cap = n;
        c = malloc(sizeof *c + cap);
        if (!c)
            abort();                    /* like the C library's own small things: no way on */
        c->next = p->first;
        c->n = 0;
        c->cap = cap;
        p->first = c;
    }
    void *out = c->b + c->n;
    c->n += n;
    memset(out, 0, n);
    return out;
}

char *pool_str(struct pool *p, const char *s, size_t n)
{
    char *out = pool_get(p, n + 1);
    memcpy(out, s, n);
    return out;
}

void pool_free(struct pool *p)
{
    while (p->first) {
        struct chunk *c = p->first;
        p->first = c->next;
        free(c);
    }
}

void pool_reset(struct pool *p)
{
    struct chunk *keep = p->first;
    if (!keep)
        return;
    p->first = keep->next;
    pool_free(p);
    if (keep->cap > 4000000) {
        free(keep);
        return;
    }
    keep->next = NULL;
    keep->n = 0;
    p->first = keep;
}

/* ---- Text being made -------------------------------------------------------------------- */

void out_bytes(struct out *o, const char *s, size_t n)
{
    if (o->n + n + 1 > o->cap) {
        size_t cap = o->cap ? o->cap * 2 : 64;
        while (cap < o->n + n + 1)
            cap *= 2;
        char *p = realloc(o->p, cap);
        if (!p) {
            o->failed = 1;
            return;
        }
        o->p = p;
        o->cap = cap;
    }
    memcpy(o->p + o->n, s, n);
    o->n += n;
    o->p[o->n] = '\0';
}
void out_str(struct out *o, const char *s) { out_bytes(o, s, strlen(s)); }
void out_char(struct out *o, char c) { out_bytes(o, &c, 1); }
void out_num(struct out *o, double v, char decimal)
{
    char s[40];
    num_text(v, s, sizeof s, decimal);
    out_str(o, s);
}

/* ---- Names of cells ------------------------------------------------------------------------- */

static void col_name(int col, char out[8])
{
    char t[8];
    int n = 0;
    for (col++; col > 0 && n < 7; col = (col - 1) / 26)
        t[n++] = (char)('A' + (col - 1) % 26);
    for (int i = 0; i < n; i++)
        out[i] = t[n - 1 - i];
    out[n] = '\0';
}

char *sh_cell_name(int row, int col, int absolute, char out[24])
{
    char c[8];
    col_name(col, c);
    if (row < 0)
        snprintf(out, 24, "%s%s", absolute ? "$" : "", c);
    else
        snprintf(out, 24, "%s%s%s%d", absolute ? "$" : "", c, absolute ? "$" : "", row + 1);
    return out;
}

/* "$B$12", "$B" or "12" at s: its length, 0 for none; row or col -1: not
   said. */
static size_t one_place(const char *s, int *row, int *col, unsigned *abs_r, unsigned *abs_c)
{
    const char *p = s, *q;
    long c = 0, r = 0;
    *abs_r = *abs_c = 0;
    *row = *col = -1;
    int dollar = *p == '$';
    q = p + dollar;
    int letters = 0;
    while (isalpha((unsigned char)q[letters]) && letters < 4) {
        c = c * 26 + (toupper((unsigned char)q[letters]) - 'A' + 1);
        letters++;
    }
    if (letters) {
        if (letters > 3 || c > SH_COLS)
            return 0;
        *col = (int)c - 1;
        *abs_c = (unsigned)dollar;
        p = q + letters;
        dollar = *p == '$';
        q = p + dollar;
    }
    int digits = 0;
    while (isdigit((unsigned char)q[digits]) && digits < 8) {
        r = r * 10 + (q[digits] - '0');
        digits++;
    }
    if (digits) {
        if (r < 1 || r > SH_ROWS)
            return 0;
        *row = (int)r - 1;
        *abs_r = (unsigned)dollar;
        p = q + digits;
    }
    return letters || digits ? (size_t)(p - s) : 0;
}

static int word_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == '.' || (c & 0x80); }

/* "A1", "A1:B2", "A:B", "3:4" at s. odf: a dot before each. */
static size_t place(const char *s, int odf, struct ref *r)
{
    int r0, c0, r1, c1;
    unsigned ar0, ac0, ar1, ac1;
    const char *p = s;
    if (odf && *p == '.')
        p++;
    size_t n = one_place(p, &r0, &c0, &ar0, &ac0);
    if (!n)
        return 0;
    p += n;
    const char *q = p;
    if (*q == ':') {
        q++;
        if (odf && *q == '.')
            q++;
        size_t m = one_place(q, &r1, &c1, &ar1, &ac1);
        if (m && !word_char(q[m]) && q[m] != '(' && (r0 < 0) == (r1 < 0) && (c0 < 0) == (c1 < 0)) {
            unsigned t;
            int u;
            r->flags = R_AREA | (c0 < 0 ? R_ROWS : 0) | (r0 < 0 ? R_COLS : 0);
            if (r0 > r1) { u = r0; r0 = r1; r1 = u; t = ar0; ar0 = ar1; ar1 = t; }
            if (c0 > c1) { u = c0; c0 = c1; c1 = u; t = ac0; ac0 = ac1; ac1 = t; }
            r->r0 = r0 < 0 ? 0 : r0;
            r->r1 = r0 < 0 ? SH_ROWS - 1 : r1;
            r->c0 = c0 < 0 ? 0 : c0;
            r->c1 = c0 < 0 ? SH_COLS - 1 : c1;
            r->flags |= (ar0 ? R_ABS_R0 : 0) | (ac0 ? R_ABS_C0 : 0) | (ar1 ? R_ABS_R1 : 0) | (ac1 ? R_ABS_C1 : 0);
            return (size_t)(q + m - s);
        }
    }
    if (r0 < 0 || c0 < 0 || word_char(*p) || *p == '(')
        return 0;
    r->r0 = r->r1 = r0;
    r->c0 = r->c1 = c0;
    r->flags = (ar0 ? R_ABS_R0 | R_ABS_R1 : 0) | (ac0 ? R_ABS_C0 | R_ABS_C1 : 0);
    return (size_t)(p - s);
}

int sh_parse_range(const char *text, ShRange *out)
{
    struct ref r = { 0 };
    while (*text == ' ')
        text++;
    size_t n = place(text, 0, &r);
    if (!n || text[n + strspn(text + n, " ")])
        return -1;
    *out = (ShRange){ r.r0, r.c0, r.r1, r.c1 };
    return 0;
}

/* A sheet's name with its '!' (ODF: '.') at s: the length with it, the
   sheet in *sheet (NULL: there is none of that name). 0: none here. */
static size_t sheet_prefix(ShBook *b, const char *s, enum dialect d, ShSheet **sheet, int *said)
{
    char name[128];
    size_t n = 0;
    const char *p = s;
    char end = d == D_ODF ? '.' : '!';
    if (d == D_ODF && *p == '$')
        p++;
    if (*p == '\'') {
        for (p++; *p; p++) {
            if (*p == '\'') {
                if (p[1] != '\'')
                    break;
                p++;
            }
            if (n < sizeof name - 1)
                name[n++] = *p;
        }
        if (*p != '\'')
            return 0;
        p++;
    } else {
        while (*p && (isalnum((unsigned char)*p) || *p == '_' || (*p & 0x80) || (*p == '.' && d != D_ODF)) &&
               n < sizeof name - 1)
            name[n++] = *p++;
    }
    if (*p != end || !n)
        return 0;
    name[n] = '\0';
    *sheet = sh_sheet_named(b, name);
    *said = 1;
    return (size_t)(p + 1 - s);
}

size_t ref_parse(ShBook *b, const char *s, enum dialect d, struct ref *r)
{
    const char *p = s;
    int said = 0;
    ShSheet *sheet = NULL;
    memset(r, 0, sizeof *r);
    if (d == D_ODF) {
        if (*p != '[')
            return 0;
        p++;
    }
    p += sheet_prefix(b, p, d, &sheet, &said);
    if (d == D_ODF && said)
        p--;                            /* the dot is the place's */
    size_t n = place(p, d == D_ODF, r);
    if (!n) {
        const char *q = p + (d == D_ODF && *p == '.');
        if (strncmp(q, "#REF!", 5) || (d != D_ODF && !said))
            return 0;
        r->flags = R_BAD;
        n = (size_t)(q + 5 - p);
        if (d == D_ODF)
            n += strcspn(p + n, "]");
    }
    p += n;
    if (said && !sheet)
        r->flags |= R_BAD;
    r->sheet = sheet;
    if (d == D_ODF) {
        /* "[.A1:Sheet2.B2]", a range over sheets: not known here. */
        if (*p != ']')
            return 0;
        p++;
        /* Whole columns and rows are written with their ends. */
        if (r->flags & R_AREA && !(r->flags & (R_ROWS | R_COLS))) {
            if (r->r0 == 0 && r->r1 == SH_ROWS - 1)
                r->flags |= R_COLS;
            else if (r->c0 == 0 && r->c1 == SH_COLS - 1)
                r->flags |= R_ROWS;
        }
    }
    return (size_t)(p - s);
}

/* ---- Reading ------------------------------------------------------------------------------------- */

struct parse {
    ShBook *b;
    struct expr *e;
    const char *start, *s;
    enum dialect d;
    int deep, chain;
    char *why;
    size_t nwhy;
    int failed;
    char decimal, arg, arrcol, arrrow;
};

static struct node *fail(struct parse *p, const char *why)
{
    if (!p->failed && p->why && p->nwhy)
        snprintf(p->why, p->nwhy, "%s", why);
    p->failed = 1;
    return NULL;
}

static void blanks(struct parse *p)
{
    while (*p->s == ' ' || *p->s == '\t' || *p->s == '\n' || *p->s == '\r' || !strncmp(p->s, "\xC2\xA0", 2))
        p->s += (*p->s & 0x80) ? 2 : 1;
}

static struct node *node(struct parse *p, enum op op, int kids)
{
    struct node *n = pool_get(&p->e->pool, sizeof *n);
    n->op = (uint8_t)op;
    n->n = kids;
    if (kids)
        n->kid = pool_get(&p->e->pool, (size_t)kids * sizeof *n->kid);
    return n;
}

static struct node *expression(struct parse *p, int level);

static const char *const errors[] = { "", "#NULL!", "#DIV/0!", "#VALUE!", "#REF!", "#NAME?", "#NUM!", "#N/A", "#CIRC!" };
const char *sh_error_name(int e)
{
    return e > 0 && e < (int)(sizeof errors / sizeof *errors) ? errors[e] : "#VALUE!";
}

static struct node *string(struct parse *p)
{
    struct out o = { 0 };
    for (p->s++; *p->s; p->s++) {
        if (*p->s == '"') {
            if (p->s[1] != '"')
                break;
            p->s++;
        }
        out_char(&o, *p->s);
    }
    if (*p->s != '"') {
        free(o.p);
        return fail(p, "a \" is missing");
    }
    p->s++;
    struct node *n = node(p, X_STR, 0);
    n->str = pool_str(&p->e->pool, o.p ? o.p : "", o.n);
    free(o.p);
    return n;
}

/* A number at s; its length, 0 for none. */
static size_t number(const char *s, char decimal, double *v)
{
    char t[64];
    size_t n = 0, digits = 0, i = 0;
    for (; n < sizeof t - 1; i++) {
        if (isdigit((unsigned char)s[i])) {
            t[n++] = s[i];
            digits++;
        } else if (s[i] == decimal && !memchr(t, '.', n)) {
            t[n++] = '.';
        } else {
            break;
        }
    }
    if (!digits)
        return 0;
    if ((s[i] == 'e' || s[i] == 'E') && n < sizeof t - 8) {
        size_t j = i + 1;
        if (s[j] == '+' || s[j] == '-')
            j++;
        if (isdigit((unsigned char)s[j])) {
            t[n++] = 'e';
            for (i++; i < j || isdigit((unsigned char)s[i]); i++)
                if (n < sizeof t - 1)
                    t[n++] = s[i];
        }
    }
    t[n] = '\0';
    *v = strtod(t, NULL);
    return isfinite(*v) ? i : 0;
}

static struct node *array(struct parse *p)
{
    struct node *item[4096];
    int n = 0, cols = 0, col = 0, rows = 1;
    p->s++;
    for (;;) {
        blanks(p);
        int neg = 0;
        if (*p->s == '-' || *p->s == '+')
            neg = *p->s++ == '-';
        struct node *x;
        double v;
        size_t len;
        if (*p->s == '"') {
            x = string(p);
            if (!x)
                return NULL;
        } else if ((len = number(p->s, p->decimal, &v))) {
            x = node(p, X_NUM, 0);
            x->num = neg ? -v : v;
            p->s += len;
        } else if (!strncasecmp(p->s, "TRUE", 4) || !strncasecmp(p->s, "FALSE", 5)) {
            x = node(p, X_BOOL, 0);
            x->num = toupper((unsigned char)*p->s) == 'T';
            p->s += x->num ? 4 : 5;
        } else if (*p->s == '#') {
            x = node(p, X_ERR, 0);
            for (int i = 1; i < 9 && !x->num; i++)
                if (!strncasecmp(p->s, errors[i], strlen(errors[i])))
                    x->num = i;
            if (!x->num)
                return fail(p, "not a value in { }");
            p->s += strlen(errors[(int)x->num]);
        } else {
            return fail(p, "only values may be in { }");
        }
        if (n == 4096)
            return fail(p, "too many values in { }");
        item[n++] = x;
        col++;
        blanks(p);
        if (*p->s == p->arrcol) {
            p->s++;
            continue;
        }
        if (rows == 1)
            cols = col;
        if (col != cols)
            return fail(p, "rows of different lengths in { }");
        if (*p->s == '}')
            break;
        if (*p->s != p->arrrow)
            return fail(p, "a } is missing");
        p->s++;
        rows++;
        col = 0;
    }
    p->s++;
    struct node *a = node(p, X_ARRAY, n);
    memcpy(a->kid, item, (size_t)n * sizeof *item);
    a->n = cols;
    a->rows = rows;
    return a;
}

/* What programs write before the names of functions that came late. */
static const char *const before[] = { "_xlfn._xlws.", "_xlfn.", "_xlws.", "COM.MICROSOFT.", "ORG.OPENOFFICE.",
                                      "ORG.LIBREOFFICE.", "COM.SUN.STAR.SHEET.ADDIN.ANALYSIS.GET" };
#define OF_EXCEL 3                      /* the first ones: in XLSX */

static struct node *call(struct parse *p, const char *name, size_t len)
{
    struct node *kid[256], *f;
    int n = 0;
    p->s++;                             /* '(' */
    for (;;) {
        blanks(p);
        if (*p->s == ')' && n == 0)
            break;
        if (*p->s == p->arg || (*p->s == ';' && p->d == D_USER) || *p->s == ')') {
            kid[n++] = node(p, X_MISSING, 0);
        } else {
            struct node *x = expression(p, 0);
            if (!x)
                return NULL;
            kid[n++] = x;
            blanks(p);
        }
        if (*p->s == ')')
            break;
        if (*p->s != p->arg && !(*p->s == ';' && p->d == D_USER))
            return fail(p, *p->s ? "something is missing between two arguments" : "a ) is missing");
        p->s++;
        if (n == 255)
            return fail(p, "too many arguments");
    }
    p->s++;
    int prefix = 0;
    for (size_t i = 0; i < sizeof before / sizeof *before; i++) {
        size_t k = strlen(before[i]);
        if (len > k && !strncasecmp(name, before[i], k)) {
            name += k;
            len -= k;
            prefix = (int)i + 1;
            break;
        }
    }
    f = node(p, X_FUNC, n);
    if (n)
        memcpy(f->kid, kid, (size_t)n * sizeof *kid);
    f->fn = func_find(name, len);
    char *up = pool_str(&p->e->pool, name, len);
    for (char *c = up; *c; c++)
        *c = (char)toupper((unsigned char)*c);
    f->str = up;
    if (!f->fn) {
        p->e->unknown = 1;
        f->num = prefix;                /* it has to be written again */
    }
    else if (f->fn->flags & F_VOLATILE)
        p->e->isvolatile = 1;
    p->e->subtotal |= f->fn && !strcmp(up, "SUBTOTAL");
    if (f->fn && (!strcmp(up, "TRUE") || !strcmp(up, "FALSE")) && !n) {
        f = node(p, X_BOOL, 0);
        f->num = *up == 'T';
    }
    return f;
}

static struct node *atom(struct parse *p)
{
    struct ref r;
    double v;
    size_t len;
    blanks(p);
    const char *s = p->s;
    if (*s == '(') {
        if (++p->deep > DEEP)
            return fail(p, "too many brackets inside each other");
        p->s++;
        struct node *x = expression(p, 0);
        if (!x)
            return NULL;
        blanks(p);
        if (*p->s != ')')
            return fail(p, "a ) is missing");
        p->s++;
        p->deep--;
        struct node *n = node(p, X_PAREN, 1);
        n->kid[0] = x;
        return n;
    }
    if (*s == '"')
        return string(p);
    if (*s == '{')
        return array(p);
    if ((len = ref_parse(p->b, s, p->d, &r))) {
        struct node *n = node(p, X_REF, 0);
        n->ref = r;
        p->s += len;
        return n;
    }
    if (*s == '#') {
        for (int i = 1; i < 9; i++)
            if (!strncasecmp(s, errors[i], strlen(errors[i]))) {
                struct node *n = node(p, X_ERR, 0);
                n->num = i;
                p->s += strlen(errors[i]);
                return n;
            }
        return fail(p, "# begins no formula");
    }
    if ((len = number(s, p->decimal, &v))) {
        if (word_char(s[len]) && s[len] != '.')
            return fail(p, "not a number");
        struct node *n = node(p, X_NUM, 0);
        n->num = v;
        p->s += len;
        return n;
    }
    /* A word: a function, TRUE, a name. ODF writes names plain too. */
    len = 0;
    while (word_char(s[len]) || (s[len] == '\\' && len == 0))
        len++;
    if (!len)
        return fail(p, *s ? "something is missing, or too much" : "the formula is not finished");
    if (s[len] == '(') {
        if (++p->deep > DEEP)
            return fail(p, "too many functions inside each other");
        p->s += len;
        struct node *n = call(p, s, len);
        p->deep--;
        return n;
    }
    if (s[len] == '!' || s[len] == '[')
        return fail(p, "not a cell on a sheet");
    p->s += len;
    if ((len == 4 && !strncasecmp(s, "TRUE", 4)) || (len == 5 && !strncasecmp(s, "FALSE", 5))) {
        struct node *n = node(p, X_BOOL, 0);
        n->num = len == 4;
        return n;
    }
    struct node *n = node(p, X_NAME, 0);
    n->str = pool_str(&p->e->pool, s, len);
    p->e->named = 1;
    return n;
}

static struct node *one(struct parse *p)
{
    blanks(p);
    if (*p->s == '-' || *p->s == '+') {
        enum op op = *p->s == '-' ? X_NEG : X_PLUS;
        if (++p->deep > DEEP)
            return fail(p, "too many signs");
        p->s++;
        struct node *x = one(p);
        if (!x)
            return NULL;
        p->deep--;
        struct node *n = node(p, op, 1);
        n->kid[0] = x;
        return n;
    }
    struct node *x = atom(p);
    while (x) {
        blanks(p);
        if (*p->s == '%') {
            struct node *n = node(p, X_PERCENT, 1);
            n->kid[0] = x;
            x = n;
            p->s++;
            if (++p->chain > LONG)
                return fail(p, "the formula is too long");
        } else if (*p->s == ':') {
            p->s++;
            struct node *y = atom(p), *n = y ? node(p, X_RANGE, 2) : NULL;
            if (!n)
                return NULL;
            n->kid[0] = x;
            n->kid[1] = y;
            x = n;
            if (++p->chain > LONG)
                return fail(p, "the formula is too long");
        } else {
            break;
        }
    }
    return x;
}

static const struct { char s[3]; uint8_t op, level; } operators[] = {
    { "<>", X_NE, 1 }, { "<=", X_LE, 1 }, { ">=", X_GE, 1 }, { "=", X_EQ, 1 }, { "<", X_LT, 1 }, { ">", X_GT, 1 },
    { "&", X_CAT, 2 }, { "+", X_ADD, 3 }, { "-", X_SUB, 3 }, { "*", X_MUL, 4 }, { "/", X_DIV, 4 }, { "^", X_POW, 5 },
};

/* Operators of a level above `level`; all go from left to right. */
static struct node *expression(struct parse *p, int level)
{
    struct node *x = one(p);
    while (x) {
        blanks(p);
        size_t i = 0, n = sizeof operators / sizeof *operators;
        while (i < n && strncmp(p->s, operators[i].s, strlen(operators[i].s)))
            i++;
        if (i == n || operators[i].level <= level)
            break;
        if (++p->chain > LONG)
            return fail(p, "the formula is too long");
        p->s += strlen(operators[i].s);
        struct node *y = expression(p, operators[i].level), *o = y ? node(p, operators[i].op, 2) : NULL;
        if (!o)
            return NULL;
        o->kid[0] = x;
        o->kid[1] = y;
        x = o;
    }
    return x;
}

struct expr *expr_parse(ShBook *b, const char *text, enum dialect d, char *why, size_t n)
{
    struct expr *e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    struct parse p = { .b = b, .e = e, .start = text, .s = text, .d = d, .why = why, .nwhy = n };
    p.decimal = d == D_USER ? b->lang->decimal : '.';
    p.arg = d == D_USER ? b->lang->arg : d == D_ODF ? ';' : ',';
    p.arrcol = d == D_USER ? b->lang->arrcol : d == D_ODF ? ';' : ',';
    p.arrrow = d == D_USER ? b->lang->arrrow : d == D_ODF ? '|' : ';';
    e->root = expression(&p, 0);
    if (e->root) {
        blanks(&p);
        if (*p.s)
            e->root = fail(&p, *p.s == ')' ? "a ) too many" : "something is missing, or too much");
    }
    if (!e->root) {
        expr_free(e);
        return NULL;
    }
    return e;
}

struct expr *expr_raw(const char *text)
{
    struct expr *e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    e->root = pool_get(&e->pool, sizeof *e->root);
    e->root->op = X_RAW;
    e->root->str = pool_str(&e->pool, text, strlen(text));
    e->unknown = 1;
    return e;
}

void expr_free(struct expr *e)
{
    if (e)
        pool_free(&e->pool);
    free(e);
}

static struct node *copy_node(struct pool *p, const struct node *n)
{
    struct node *c = pool_get(p, sizeof *c);
    *c = *n;
    if (n->str)
        c->str = pool_str(p, n->str, strlen(n->str));
    int kids = n->op == X_ARRAY ? n->n * n->rows : n->n;
    if (kids) {
        c->kid = pool_get(p, (size_t)kids * sizeof *c->kid);
        for (int i = 0; i < kids; i++)
            c->kid[i] = copy_node(p, n->kid[i]);
    }
    return c;
}

void expr_remember(struct expr *e, const ShValue *v)
{
    memset(&e->last, 0, sizeof e->last);
    if (!v || v->type == SH_EMPTY)
        return;
    e->last = *v;
    e->last.text = v->type == SH_TEXT ? pool_str(&e->pool, v->text ? v->text : "", v->text ? strlen(v->text) : 0) : NULL;
}

struct expr *expr_copy(const struct expr *e)
{
    struct expr *c = e ? calloc(1, sizeof *c) : NULL;
    if (!c)
        return NULL;
    c->isvolatile = e->isvolatile;
    c->unknown = e->unknown;
    c->subtotal = e->subtotal;
    expr_remember(c, &e->last);
    c->named = e->named;
    c->array = e->array;
    c->root = copy_node(&c->pool, e->root);
    return c;
}

/* ---- References, all of a formula's ------------------------------------------------------------------ */

void expr_each_ref(struct node *n, void (*fn)(void *data, struct ref *r), void *data)
{
    if (n->op == X_REF)
        fn(data, &n->ref);
    if (n->op != X_ARRAY)
        for (int i = 0; i < n->n; i++)
            expr_each_ref(n->kid[i], fn, data);
}

struct shift { int rows, cols; };
static void shift(void *data, struct ref *r)
{
    const struct shift *by = data;
    if (r->flags & R_BAD)
        return;
    if (!(r->flags & R_COLS)) {
        if (!(r->flags & R_ABS_R0)) r->r0 += by->rows;
        if (!(r->flags & R_ABS_R1)) r->r1 += by->rows;
    }
    if (!(r->flags & R_ROWS)) {
        if (!(r->flags & R_ABS_C0)) r->c0 += by->cols;
        if (!(r->flags & R_ABS_C1)) r->c1 += by->cols;
    }
    if (r->r0 < 0 || r->r1 < 0 || r->c0 < 0 || r->c1 < 0 || r->r0 >= SH_ROWS || r->r1 >= SH_ROWS || r->c0 >= SH_COLS ||
        r->c1 >= SH_COLS) {
        r->flags = R_BAD;
        return;
    }
    int t;
    unsigned f = r->flags;
    if (r->r0 > r->r1) {                /* "A$5:A2" turned over */
        t = r->r0; r->r0 = r->r1; r->r1 = t;
        f = (f & ~(unsigned)(R_ABS_R0 | R_ABS_R1)) | (f & R_ABS_R0 ? R_ABS_R1 : 0) | (f & R_ABS_R1 ? R_ABS_R0 : 0);
    }
    if (r->c0 > r->c1) {
        t = r->c0; r->c0 = r->c1; r->c1 = t;
        f = (f & ~(unsigned)(R_ABS_C0 | R_ABS_C1)) | (f & R_ABS_C0 ? R_ABS_C1 : 0) | (f & R_ABS_C1 ? R_ABS_C0 : 0);
    }
    r->flags = f;
}

void expr_shift(struct expr *e, int rows, int cols)
{
    struct shift by = { rows, cols };
    if (rows || cols)
        expr_each_ref(e->root, shift, &by);
}

struct adjust { ShSheet *own, *sheet; int cols, at, n, result; };
static void adjust(void *data, struct ref *r)
{
    struct adjust *a = data;
    if (r->flags & R_BAD || (r->sheet ? r->sheet : a->own) != a->sheet || r->flags & (a->cols ? R_ROWS : R_COLS))
        return;
    int *p = a->cols ? &r->c0 : &r->r0, *q = a->cols ? &r->c1 : &r->r1, end = a->cols ? SH_COLS : SH_ROWS;
    int was0 = *p, was1 = *q, lost = 0;
    if (a->n > 0) {
        if (*p >= a->at) *p += a->n;
        if (*q >= a->at) *q += a->n;
        if (*p >= end)
            r->flags = R_BAD;
        else if (*q >= end)
            *q = end - 1;
        lost = r->flags & R_BAD || *q - *p < was1 - was0;
    } else {
        int stop = a->at - a->n;
        if (*p >= a->at && *q < stop) {
            r->flags = R_BAD;
            a->result = 2;
            return;
        }
        if (*p >= stop) *p += a->n;
        else if (*p >= a->at) { *p = a->at; lost = 1; }
        if (*q >= stop) *q += a->n;
        else if (*q >= a->at) { *q = a->at - 1; lost = 1; }
    }
    if (lost)
        a->result = 2;
    else if ((*p != was0 || *q != was1) && a->result < 1)
        a->result = 1;
}

int expr_adjust(struct expr *e, ShSheet *own, ShSheet *sheet, int cols, int at, int n)
{
    struct adjust a = { own, sheet, cols, at, n, 0 };
    expr_each_ref(e->root, adjust, &a);
    return a.result;
}

/* ---- Writing ---------------------------------------------------------------------------------------------- */

/* Does a sheet's name need quotes? */
static int plain_name(const char *s)
{
    struct ref r;
    if (isdigit((unsigned char)*s))
        return 0;
    for (const char *p = s; *p; p++)
        if (!isalnum((unsigned char)*p) && *p != '_' && !(*p & 0x80))
            return 0;
    return !place(s, 0, &r) && *s && strcasecmp(s, "TRUE") && strcasecmp(s, "FALSE");
}

static void sheet_print(struct out *o, const ShSheet *s, enum dialect d)
{
    if (d == D_ODF)
        out_char(o, '$');
    if (plain_name(s->name)) {
        out_str(o, s->name);
    } else {
        out_char(o, '\'');
        for (const char *p = s->name; *p; p++) {
            if (*p == '\'')
                out_char(o, '\'');
            out_char(o, *p);
        }
        out_char(o, '\'');
    }
    out_char(o, d == D_ODF ? '.' : '!');
}

static void place_print(struct out *o, int row, int col, int abs_r, int abs_c)
{
    char s[16];
    if (col >= 0) {
        if (abs_c)
            out_char(o, '$');
        col_name(col, s);
        out_str(o, s);
    }
    if (row >= 0) {
        if (abs_r)
            out_char(o, '$');
        snprintf(s, sizeof s, "%d", row + 1);
        out_str(o, s);
    }
}

void ref_print(struct out *o, const struct ref *r, enum dialect d)
{
    int odf = d == D_ODF;
    if (odf)
        out_char(o, '[');
    if (r->sheet && !r->sheet->gone)
        sheet_print(o, r->sheet, d);
    else if (odf)
        out_char(o, '.');
    if (r->flags & R_BAD || (r->sheet && r->sheet->gone)) {
        out_str(o, "#REF!");
    } else {
        int rows = !(r->flags & R_COLS), cols = !(r->flags & R_ROWS);
        if (odf)
            rows = cols = 1;
        place_print(o, rows ? r->r0 : -1, cols ? r->c0 : -1, (r->flags & R_ABS_R0) != 0, (r->flags & R_ABS_C0) != 0);
        if (r->flags & R_AREA) {
            out_str(o, odf ? ":." : ":");
            place_print(o, rows ? r->r1 : -1, cols ? r->c1 : -1, (r->flags & R_ABS_R1) != 0, (r->flags & R_ABS_C1) != 0);
        }
    }
    if (odf)
        out_char(o, ']');
}

static void print(struct out *o, const ShBook *b, const struct node *n, enum dialect d)
{
    char decimal = d == D_USER ? b->lang->decimal : '.', arg = d == D_USER ? b->lang->arg : d == D_ODF ? ';' : ',';
    char arrcol = d == D_USER ? b->lang->arrcol : d == D_ODF ? ';' : ',', arrrow = d == D_USER ? b->lang->arrrow : d == D_ODF ? '|' : ';';
    switch (n->op) {
    case X_NUM:
        out_num(o, n->num, decimal);
        break;
    case X_STR:
        out_char(o, '"');
        for (const char *p = n->str; *p; p++) {
            if (*p == '"')
                out_char(o, '"');
            out_char(o, *p);
        }
        out_char(o, '"');
        break;
    case X_BOOL:
        out_str(o, n->num ? "TRUE" : "FALSE");
        if (d == D_ODF)
            out_str(o, "()");
        break;
    case X_ERR:
        out_str(o, sh_error_name((int)n->num));
        break;
    case X_REF:
        ref_print(o, &n->ref, d);
        break;
    case X_NAME:
    case X_RAW:
        out_str(o, n->str);
        break;
    case X_MISSING:
        break;
    case X_FUNC:
        if (n->fn && n->fn->flags & F_NEW && d != D_USER)
            out_str(o, d == D_XLSX ? "_xlfn." : "COM.MICROSOFT.");
        if (!n->fn && n->num > 0) {     /* unknown: as it was, or as the other kind of file has it */
            int which = (int)n->num - 1, excel = which < OF_EXCEL;
            out_str(o, d == D_ODF && excel ? "COM.MICROSOFT." : d == D_XLSX && which == OF_EXCEL ? "_xlfn." : before[which]);
        }
        out_str(o, n->str);
        out_char(o, '(');
        for (int i = 0; i < n->n; i++) {
            if (i)
                out_char(o, arg);
            print(o, b, n->kid[i], d);
        }
        out_char(o, ')');
        break;
    case X_ARRAY:
        out_char(o, '{');
        for (int r = 0; r < n->rows; r++)
            for (int c = 0; c < n->n; c++) {
                if (r || c)
                    out_char(o, c ? arrcol : arrrow);
                print(o, b, n->kid[r * n->n + c], d);
            }
        out_char(o, '}');
        break;
    case X_PAREN:
        out_char(o, '(');
        print(o, b, n->kid[0], d);
        out_char(o, ')');
        break;
    case X_NEG:
    case X_PLUS:
        out_char(o, n->op == X_NEG ? '-' : '+');
        print(o, b, n->kid[0], d);
        break;
    case X_PERCENT:
        print(o, b, n->kid[0], d);
        out_char(o, '%');
        break;
    case X_RANGE:
        print(o, b, n->kid[0], d);
        out_char(o, ':');
        print(o, b, n->kid[1], d);
        break;
    default:
        print(o, b, n->kid[0], d);
        for (size_t i = 0; i < sizeof operators / sizeof *operators; i++)
            if (operators[i].op == n->op)
                out_str(o, operators[i].s);
        print(o, b, n->kid[1], d);
    }
}

void expr_print(struct out *o, const ShBook *b, const struct expr *e, enum dialect d) { print(o, b, e->root, d); }
