/*
 * sh: $((expression)) - integer arithmetic, as in C (see sh.h).
 *
 * By the time it gets here $X and $(...) inside it have been expanded;
 * a bare name is a variable too (unset or empty: 0). Numbers are long:
 * 42, 0x2A, 052. Operators, loosest first:
 *
 *   = += -= *= /= %= <<= >>= &= ^= |=   ?:   ||   &&   |   ^   &
 *   == !=   < <= > >=   << >>   + -   * / %   unary + - ! ~, ++ -- (both sides)
 *
 * Recursive descent, one function per level. The side not taken by
 * && || ?: is parsed with evaluation off, so "x && y/0" is no error when
 * x is 0, and "n > 0 && n-=1" assigns only when it should.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh.h"

struct arith {
    const char *s;
    int error;
};

static long assign(struct arith *a, int ev);

static void blanks(struct arith *a)
{
    while (isspace((unsigned char)*a->s))
        a->s++;
}

static int accept(struct arith *a, const char *op)
{
    blanks(a);
    size_t n = strlen(op);
    if (strncmp(a->s, op, n))
        return 0;
    /* "<" must not take the start of "<<" or "<=", "&" of "&&", ... */
    if (n == 1 && strchr("<>&|=!*/%+-^", op[0]) &&
        (a->s[1] == '=' || (a->s[1] == op[0] && strchr("<>&|+-", op[0]))))
        return 0;
    if (n == 2 && (op[0] == '<' || op[0] == '>') && op[1] == op[0] && a->s[2] == '=')
        return 0;
    a->s += n;
    return 1;
}

static void fail(struct arith *a, const char *why)
{
    if (!a->error)
        fprintf(stderr, "sh: arithmetic: %s\n", why);
    a->error = 1;
}

/* A variable's number; one that holds something else (08, abc) is an
   error, not 0. */
static long var_value(struct arith *a, const char *name, int ev)
{
    const char *v = var_get(name);
    if (!v)
        return 0;
    char *end;
    long n = strtol(v, &end, 0);
    while (isspace((unsigned char)*end))
        end++;
    if (*end && ev && !a->error) {
        fprintf(stderr, "sh: arithmetic: %s: '%s' is not a number\n", name, v);
        a->error = 1;
    }
    return n;
}

/* Two's complement, whatever the numbers are: too big wraps around. */
static long wrap(char op, long x, long y)
{
    unsigned long a = (unsigned long)x, b = (unsigned long)y;
    switch (op) {
    case '+': return (long)(a + b);
    case '-': return (long)(a - b);
    case '*': return (long)(a * b);
    case '/': return y == -1 ? (long)(0 - a) : x / y;   /* the smallest / -1: no fault */
    default:  return y == -1 ? 0 : x % y;
    }
}

static void var_store(const char *name, long value)
{
    char num[32];
    snprintf(num, sizeof num, "%ld", value);
    var_set(name, num);
}

/* A name at the cursor, copied into buf; 0 if there is none. */
static int read_name(struct arith *a, char *buf, size_t size)
{
    blanks(a);
    size_t n = (size_t)var_name_len(a->s);
    if (!n || n >= size)
        return 0;
    memcpy(buf, a->s, n);
    buf[n] = '\0';
    a->s += n;
    return 1;
}

static long primary(struct arith *a, int ev)
{
    char name[128];
    blanks(a);
    if (accept(a, "(")) {
        long v = assign(a, ev);
        if (!accept(a, ")"))
            fail(a, "missing )");
        return v;
    }
    if (isdigit((unsigned char)*a->s)) {
        char *end;
        long v = strtol(a->s, &end, 0);
        if (isalnum((unsigned char)*end))
            fail(a, "bad number");
        a->s = end;
        return v;
    }
    if (read_name(a, name, sizeof name)) {
        long v = var_value(a, name, ev);
        if (accept(a, "++")) {          /* x++: the old value */
            if (ev)
                var_store(name, wrap('+', v, 1));
        } else if (accept(a, "--")) {
            if (ev)
                var_store(name, wrap('-', v, 1));
        }
        return v;
    }
    fail(a, *a->s ? "syntax error" : "an operand is missing");
    return 0;
}

static long unary(struct arith *a, int ev)
{
    blanks(a);
    if (!strncmp(a->s, "++", 2) || !strncmp(a->s, "--", 2)) {
        int up = a->s[0] == '+';
        a->s += 2;
        char name[128];
        if (!read_name(a, name, sizeof name)) {
            fail(a, "++ and -- need a variable");
            return 0;
        }
        long v = wrap('+', var_value(a, name, ev), up ? 1 : -1);
        if (ev)
            var_store(name, v);
        return v;
    }
    if (accept(a, "-"))
        return wrap('-', 0, unary(a, ev));
    if (accept(a, "+"))
        return unary(a, ev);
    if (accept(a, "!"))
        return !unary(a, ev);
    if (accept(a, "~"))
        return ~unary(a, ev);
    return primary(a, ev);
}

static long mul(struct arith *a, int ev)
{
    long v = unary(a, ev);
    for (;;) {
        int op = accept(a, "*") ? '*' : accept(a, "/") ? '/' : accept(a, "%") ? '%' : 0;
        if (!op)
            return v;
        long r = unary(a, ev);
        if (!ev)
            continue;
        if (op != '*' && r == 0) {
            fail(a, "division by zero");
            return 0;
        }
        v = wrap((char)op, v, r);
    }
}

static long add(struct arith *a, int ev)
{
    long v = mul(a, ev);
    for (;;) {
        if (accept(a, "+"))
            v = wrap('+', v, mul(a, ev));
        else if (accept(a, "-"))
            v = wrap('-', v, mul(a, ev));
        else
            return v;
    }
}

static long shift(struct arith *a, int ev)
{
    long v = add(a, ev);
    for (;;) {
        if (accept(a, "<<"))
            v = (long)((unsigned long)v << (add(a, ev) & 63));
        else if (accept(a, ">>"))
            v >>= add(a, ev) & 63;
        else
            return v;
    }
}

static long compare(struct arith *a, int ev)
{
    long v = shift(a, ev);
    for (;;) {
        if (accept(a, "<="))
            v = v <= shift(a, ev);
        else if (accept(a, ">="))
            v = v >= shift(a, ev);
        else if (accept(a, "<"))
            v = v < shift(a, ev);
        else if (accept(a, ">"))
            v = v > shift(a, ev);
        else
            return v;
    }
}

static long equality(struct arith *a, int ev)
{
    long v = compare(a, ev);
    for (;;) {
        if (accept(a, "=="))
            v = v == compare(a, ev);
        else if (accept(a, "!="))
            v = v != compare(a, ev);
        else
            return v;
    }
}

static long band(struct arith *a, int ev)
{
    long v = equality(a, ev);
    while (accept(a, "&"))
        v &= equality(a, ev);
    return v;
}

static long bxor(struct arith *a, int ev)
{
    long v = band(a, ev);
    while (accept(a, "^"))
        v ^= band(a, ev);
    return v;
}

static long bor(struct arith *a, int ev)
{
    long v = bxor(a, ev);
    while (accept(a, "|"))
        v |= bxor(a, ev);
    return v;
}

static long land(struct arith *a, int ev)
{
    long v = bor(a, ev);
    while (accept(a, "&&")) {
        long r = bor(a, ev && v);
        v = v && r;
    }
    return v;
}

static long lor(struct arith *a, int ev)
{
    long v = land(a, ev);
    while (accept(a, "||")) {
        long r = land(a, ev && !v);
        v = v || r;
    }
    return v;
}

static long ternary(struct arith *a, int ev)
{
    long c = lor(a, ev);
    if (!accept(a, "?"))
        return c;
    long t = assign(a, ev && c);
    if (!accept(a, ":")) {
        fail(a, "? without :");
        return 0;
    }
    long f = ternary(a, ev && !c);
    return c ? t : f;
}

static long assign(struct arith *a, int ev)
{
    static const char *const ops[] = { "=", "+=", "-=", "*=", "/=", "%=", "<<=", ">>=", "&=",
                                       "^=", "|=" };
    const char *save = a->s;
    char name[128];
    if (read_name(a, name, sizeof name)) {
        blanks(a);
        for (size_t i = 0; i < sizeof ops / sizeof ops[0]; i++) {
            size_t n = strlen(ops[i]);
            if (strncmp(a->s, ops[i], n) || (n == 1 && a->s[1] == '='))
                continue;
            a->s += n;
            long r = assign(a, ev), v = var_value(a, name, ev && ops[i][0] != '=');
            if (!ev)
                return 0;
            switch (ops[i][0]) {
            case '=': v = r; break;
            case '+': case '-': case '*': v = wrap(ops[i][0], v, r); break;
            case '/': case '%':
                if (r == 0) {
                    fail(a, "division by zero");
                    return 0;
                }
                v = wrap(ops[i][0], v, r);
                break;
            case '<': v = (long)((unsigned long)v << (r & 63)); break;
            case '>': v >>= r & 63; break;
            case '&': v &= r; break;
            case '^': v ^= r; break;
            case '|': v |= r; break;
            }
            var_store(name, v);
            return v;
        }
        a->s = save;                    /* only a name: read it again as an operand */
    }
    return ternary(a, ev);
}

int arith_eval(const char *expr, long *out)
{
    struct arith a = { expr, 0 };
    blanks(&a);
    if (!*a.s) {
        *out = 0;                       /* $(( )) is 0 */
        return 0;
    }
    *out = assign(&a, 1);
    blanks(&a);
    if (*a.s && !a.error)
        fail(&a, "syntax error");
    return a.error ? -1 : 0;
}
