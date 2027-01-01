/*
 * sh: from text to tokens (see sh.h).
 *
 * A word is kept as it was written, quotes and all: what "$X" or '*'
 * means is decided when it runs (expand.c), and only then is it known
 * how many fields it makes. The lexer only has to find where a word
 * ends, which means stepping over quotes, $(...), ${...} and `...` as a
 * whole, since a ';' or a space inside them does not end it.
 *
 * Input may stop in the middle of a command (an open quote, a line
 * ending in '|', a here-document still missing its last line): unless
 * the parser was told the text is final, that is P_INCOMPLETE, and the
 * shell reads another line and tries again from the start.
 */

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "sh.h"

_Noreturn void parse_fail(struct parser *p, int code, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->err, sizeof p->err, fmt, ap);
    va_end(ap);
    longjmp(p->fail, code);
}

/* Running out of text: more may come, unless this is all there is. */
static _Noreturn void at_end(struct parser *p, const char *what)
{
    if (p->final)
        parse_fail(p, P_ERROR, "unexpected end of input (%s)", what);
    parse_fail(p, P_INCOMPLETE, "%s", what);
}

/* ---- stepping over quoted parts ----------------------------------------- */

static size_t skip_quote(const char *s, size_t n, size_t i);
static size_t skip_dquote(const char *s, size_t n, size_t i);
static size_t skip_back(const char *s, size_t n, size_t i);
static size_t skip_dollar(const char *s, size_t n, size_t i, int dq);

/* '...': nothing inside means anything. */
static size_t skip_quote(const char *s, size_t n, size_t i)
{
    for (i++; i < n; i++)
        if (s[i] == '\'')
            return i + 1;
    return n + 1;
}

/* "...": \ escapes, $ and ` still work. */
static size_t skip_dquote(const char *s, size_t n, size_t i)
{
    for (i++; i < n;) {
        char c = s[i];
        if (c == '"')
            return i + 1;
        if (c == '\\')
            i += 2;
        else if (c == '$')
            i = skip_dollar(s, n, i, 1);
        else if (c == '`')
            i = skip_back(s, n, i);
        else
            i++;
    }
    return n + 1;
}

/* `...` */
static size_t skip_back(const char *s, size_t n, size_t i)
{
    for (i++; i < n;) {
        if (s[i] == '\\')
            i += 2;
        else if (s[i] == '`')
            return i + 1;
        else
            i++;
    }
    return n + 1;
}

/* To the ) that closes a (, counting: the inside of $((...)), and a
   $(...) whose commands do not parse. */
static size_t skip_parens(const char *s, size_t n, size_t i)
{
    int depth = 1;
    while (i < n) {
        char c = s[i];
        if (c == '\\')
            i += 2;
        else if (c == '\'')
            i = skip_quote(s, n, i);
        else if (c == '"')
            i = skip_dquote(s, n, i);
        else if (c == '`')
            i = skip_back(s, n, i);
        else if (c == '$' && i + 1 < n && (s[i + 1] == '{' || s[i + 1] == '('))
            i = skip_dollar(s, n, i, 0);
        else if (c == '(')
            depth++, i++;
        else if (c == ')' && --depth == 0)
            return i + 1;
        else
            i++;
    }
    return n + 1;
}

/* The inside of ${...}, from i to past its }. A lone { means nothing.
   Inside "..." (dq) a ' is a character like any other, except in the
   pattern of # and %, which the quotes around it do not quote. */
static size_t skip_brace(const char *s, size_t n, size_t i, int dq)
{
    size_t k = i;
    if (k < n && strchr("?$!#@*-", s[k]))
        k++;
    else
        while (k < n && ((s[k] >= '0' && s[k] <= '9') || s[k] == '_' ||
                         ((s[k] | 32) >= 'a' && (s[k] | 32) <= 'z')))
            k++;
    if (k > i && k < n && (s[k] == '#' || s[k] == '%'))
        dq = 0;
    while (i < n) {
        char c = s[i];
        if (c == '}')
            return i + 1;
        if (c == '\\')
            i += 2;
        else if (c == '\'' && !dq)
            i = skip_quote(s, n, i);
        else if (c == '"')
            i = skip_dquote(s, n, i);
        else if (c == '`')
            i = skip_back(s, n, i);
        else if (c == '$')
            i = skip_dollar(s, n, i, dq);
        else
            i++;
    }
    return n + 1;
}

/* $((...)) at s[i]: its end (n + 1: still open), or 0: it is a $(...)
   whose first command is a ( ). */
static size_t skip_arith(const char *s, size_t n, size_t i)
{
    size_t e = skip_parens(s, n, i + 3);
    return e >= n ? n + 1 : s[e] == ')' ? e + 1 : 0;
}

size_t lex_arith(const char *s, size_t n, size_t i)
{
    size_t e = i + 2 < n && s[i + 1] == '(' && s[i + 2] == '(' ? skip_arith(s, n, i) : 0;
    return e > n ? 0 : e;
}

/* $name, ${...}, $(...), $((...)) */
static size_t skip_dollar(const char *s, size_t n, size_t i, int dq)
{
    if (i + 1 < n && s[i + 1] == '{')
        return skip_brace(s, n, i + 2, dq);
    if (i + 1 < n && s[i + 1] == '(') {
        size_t e = 0;
        if (i + 2 < n && s[i + 2] == '(')
            e = skip_arith(s, n, i);
        /* only the parser knows which ) ends it: a case has some of its
           own, and comments and here-documents hold any text */
        if (!e)
            e = parse_subst(s, n, i + 2);
        return e ? e : skip_parens(s, n, i + 2);    /* (the new sh says what is wrong) */
    }
    return i + 1;               /* the name itself is ordinary text */
}

size_t lex_skip(const char *s, size_t n, size_t i, int dq)
{
    size_t r;
    switch (s[i]) {
    case '\'': r = skip_quote(s, n, i); break;
    case '"':  r = skip_dquote(s, n, i); break;
    case '`':  r = skip_back(s, n, i); break;
    default:   r = skip_dollar(s, n, i, dq); break;
    }
    return r > n ? n : r;
}

/* ---- here-documents ------------------------------------------------------- */

/* The delimiter with its quotes taken off; *quoted if it had any. */
static char *delimiter(const char *word, int *quoted)
{
    size_t n = strlen(word);
    char *d = ar_alloc(n + 1);
    size_t k = 0;
    *quoted = 0;
    for (size_t i = 0; i < n; i++) {
        if (word[i] == '\'' || word[i] == '"') {
            *quoted = 1;
            continue;
        }
        if (word[i] == '\\' && i + 1 < n) {
            *quoted = 1;
            i++;
        }
        d[k++] = word[i];
    }
    return d;
}

/* After a newline: the bodies of the here-documents its line started, in
   order, each up to a line holding only its delimiter. */
static void read_heredocs(struct parser *p)
{
    for (int h = 0; h < p->npending; h++) {
        struct redir *r = p->pending[h];
        int strip = r->op == T_DLESSDASH;
        const char *delim = delimiter(r->word, &r->quoted);
        size_t dlen = strlen(delim);
        r->delim = (char *)delim;
        r->body_at = p->pos;
        struct sbuf body = { 0 };
        for (;;) {
            if (p->pos >= p->len) {
                sb_free(&body);
                at_end(p, "here-document");
            }
            const char *line = p->src + p->pos;
            const char *nl = memchr(line, '\n', p->len - p->pos);
            if (!nl && !p->final) {
                sb_free(&body);
                at_end(p, "here-document");
            }
            size_t llen = nl ? (size_t)(nl - line) : p->len - p->pos;
            p->pos += llen + (nl != NULL);
            if (strip)
                while (llen && *line == '\t')
                    line++, llen--;
            if (llen == dlen && !memcmp(line, delim, dlen))
                break;
            sb_addn(&body, line, llen);
            sb_addc(&body, '\n');
        }
        r->body = ar_strndup(sb_str(&body), body.len);
        sb_free(&body);
    }
    p->npending = 0;
}

/* ---- tokens ----------------------------------------------------------------- */

static int is_meta(char c)
{
    return c == ' ' || c == '\t' || c == '\n' || c == ';' || c == '&' || c == '|' ||
           c == '<' || c == '>' || c == '(' || c == ')';
}

static const struct {
    const char *text;
    int type;
} operators[] = {           /* longest first */
    { "<<-", T_DLESSDASH }, { "&&", T_ANDIF }, { "||", T_ORIF }, { ";;", T_DSEMI },
    { "<<", T_DLESS }, { ">>", T_DGREAT }, { "<&", T_LESSAND }, { ">&", T_GREATAND },
    { "<>", T_LESSGREAT }, { ">|", T_CLOBBER }, { "&", T_AMP }, { "|", T_PIPE },
    { ";", T_SEMI }, { "<", T_LESS }, { ">", T_GREAT }, { "(", T_LPAREN },
    { ")", T_RPAREN },
};

void lex_next(struct parser *p, struct token *t)
{
    const char *s = p->src;
    size_t n = p->len;

    /* blanks, line continuations, a comment */
    for (;;) {
        if (p->pos < n && (s[p->pos] == ' ' || s[p->pos] == '\t'))
            p->pos++;
        else if (p->pos + 1 < n && s[p->pos] == '\\' && s[p->pos + 1] == '\n')
            p->pos += 2;
        else if (p->pos + 1 == n && s[p->pos] == '\\' && !p->final)
            at_end(p, "line continues");
        else
            break;
    }
    if (p->pos < n && s[p->pos] == '#')
        while (p->pos < n && s[p->pos] != '\n')
            p->pos++;

    memset(t, 0, sizeof *t);
    t->start = p->pos;
    if (p->pos >= n) {
        t->type = T_EOF;
        t->end = p->pos;
        return;
    }
    if (s[p->pos] == '\n') {
        p->pos++;
        t->type = T_NEWLINE;
        t->end = p->pos;
        read_heredocs(p);
        return;
    }
    for (size_t k = 0; k < sizeof operators / sizeof operators[0]; k++) {
        size_t ol = strlen(operators[k].text);
        if (p->pos + ol <= n && !memcmp(s + p->pos, operators[k].text, ol)) {
            p->pos += ol;
            t->type = operators[k].type;
            t->end = p->pos;
            return;
        }
    }

    /* a word */
    size_t i = p->pos;
    while (i < n && !is_meta(s[i])) {
        char c = s[i];
        if (c == '\\') {
            if (i + 1 >= n)
                at_end(p, "backslash at the end");
            i += 2;
        } else if (c == '\'' || c == '"' || c == '`' || c == '$') {
            size_t e = c == '\'' ? skip_quote(s, n, i) : c == '"' ? skip_dquote(s, n, i)
                     : c == '`' ? skip_back(s, n, i) : skip_dollar(s, n, i, 0);
            if (e > n)
                at_end(p, c == '\'' ? "open '" : c == '"' ? "open \"" : c == '`' ? "open `"
                                                                       : "open ${ or $(");
            i = e;
        } else {
            i++;
        }
    }
    t->type = T_WORD;
    t->text = ar_strndup(s + p->pos, i - p->pos);
    t->end = i;
    p->pos = i;

    /* 2>file: digits right before < or > name the descriptor */
    if (i < n && (s[i] == '<' || s[i] == '>') && strspn(t->text, "0123456789") == strlen(t->text))
        t->type = T_IONUM;
}
