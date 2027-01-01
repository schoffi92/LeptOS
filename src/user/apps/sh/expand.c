/*
 * sh: from a word as written to the fields a command gets (see sh.h).
 *
 * One walk over the raw word does every step POSIX lists, in its order:
 *
 *   ~ and ~user            a home directory (only at the very start)
 *   $X ${X} ${X:-word}...  parameters: variables, $? $$ $! $# $0..$9 $@ $*
 *   $(...) `...`           a command's output (exec.c runs it in a new sh)
 *   $((...))               arithmetic (arith.c)
 *   field splitting        an unquoted expansion's result is cut at
 *                          spaces, tabs and newlines (or $IFS)
 *   globbing               a field with an unquoted * ? [ becomes the
 *                          file names it matches (sorted), or stays as it
 *                          is if none do
 *   quote removal          the quotes themselves are not part of the result
 *
 * The walk keeps two copies of the field it is building: the text itself,
 * and a glob pattern in which every character that came from inside quotes
 * is escaped with a backslash, so that "*" stays a star.
 */

#include <ctype.h>
#include <fnmatch.h>
#include <glob.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "sh.h"

enum {
    XM_FIELDS,              /* split and glob: a command's words */
    XM_STRING,              /* one string: assignments, redirections */
    XM_PATTERN,             /* one pattern: ${X%pattern} */
};

/* Where in the word we are. */
enum {
    Q_NONE,                 /* unquoted */
    Q_DOUBLE,               /* inside "..." */
    Q_HEREDOC,              /* a here-document: quotes are just characters */
};

struct xctx {
    int mode;
    struct strlist *out;    /* XM_FIELDS */
    struct sbuf cur;        /* the field */
    struct sbuf pat;        /* the field as a glob pattern */
    int have;               /* a field has begun (an empty "" is one) */
    int globby;             /* it has an unquoted * ? or [ */
    int after_ws;           /* white space ended the last one: a : after it adds none */
    int in_brace;           /* the word of a ${X:-word}: quotes and spaces mean something */
    int assign;             /* NAME=value: a ~ after a : is a home directory too */
    int error;
};

static void xwalk(struct xctx *x, const char *s, size_t n, int q);

static void emit(struct xctx *x, char c, int quoted)
{
    sb_addc(&x->cur, c);
    if (quoted && strchr("*?[]\\", c))
        sb_addc(&x->pat, '\\');
    sb_addc(&x->pat, c);
    if (!quoted && strchr("*?[", c))
        x->globby = 1;
    x->have = 1;
    x->after_ws = 0;
}

static void end_field(struct xctx *x)
{
    if (!x->have)
        return;
    if (x->mode == XM_FIELDS) {
        glob_t g;
        if (x->globby && !sh.noglob && glob(sb_str(&x->pat), 0, NULL, &g) == 0) {
            for (size_t i = 0; i < (size_t)g.gl_pathc; i++)
                sl_add(x->out, xstrdup(g.gl_pathv[i]));
            globfree(&g);
        } else {
            sl_add(x->out, xstrdup(sb_str(&x->cur)));
        }
    }
    x->cur.len = x->pat.len = 0;
    if (x->cur.s)
        x->cur.s[0] = '\0';
    if (x->pat.s)
        x->pat.s[0] = '\0';
    x->have = x->globby = 0;
}

/* The result of an expansion: unquoted, it is split into fields. */
static void emit_value(struct xctx *x, const char *v, size_t len, int quoted)
{
    if (quoted || x->mode != XM_FIELDS) {
        for (size_t i = 0; i < len; i++)
            emit(x, v[i], quoted);
        return;
    }
    const char *ifs = var_get("IFS");
    if (!ifs)
        ifs = " \t\n";
    for (size_t i = 0; i < len; i++) {
        char c = v[i];
        if (c && *ifs && strchr(ifs, c)) {
            int ws = c == ' ' || c == '\t' || c == '\n';
            if (!ws && !(x->after_ws && !x->have))
                x->have = 1;            /* "a::b" with IFS=: has an empty field */
            int ended = x->have;
            end_field(x);
            x->after_ws = ws && (ended || x->after_ws);
        } else {
            emit(x, c, 0);
        }
    }
}

static size_t name_len(const char *s, size_t n)
{
    if (!n || !(isalpha((unsigned char)s[0]) || s[0] == '_'))
        return 0;
    size_t k = 1;
    while (k < n && (isalnum((unsigned char)s[k]) || s[k] == '_'))
        k++;
    return k;
}

/* A parameter's value into v; 0 if it is not set. */
static int param(const char *name, size_t len, struct sbuf *v)
{
    if (len == 1 && !isalnum((unsigned char)name[0]) && name[0] != '_') {
        switch (name[0]) {
        case '?': sb_printf(v, "%d", sh.status); return 1;
        case '$': sb_printf(v, "%d", (int)sh.pid); return 1;
        case '#': sb_printf(v, "%d", sh.nargs); return 1;
        case '!':
            if (!sh.last_bg)
                return 0;
            sb_printf(v, "%d", (int)sh.last_bg);
            return 1;
        case '-':
            if (sh.noglob) sb_addc(v, 'f');
            if (sh.xtrace) sb_addc(v, 'x');
            if (sh.errexit) sb_addc(v, 'e');
            if (sh.nounset) sb_addc(v, 'u');
            if (sh.interactive) sb_addc(v, 'i');
            return 1;
        case '@':
        case '*': {
            /* joined by the first character of $IFS (a space when IFS is
               unset, nothing when it is empty): "$*" with IFS=, is a,b,c,
               and unquoted, splitting at $IFS cuts it where it was joined */
            const char *ifs = var_get("IFS");
            for (int k = 0; k < sh.nargs; k++) {
                if (k && (!ifs || *ifs))
                    sb_addc(v, ifs ? *ifs : ' ');
                sb_adds(v, sh.args[k]);
            }
            return sh.nargs > 0;
        }
        }
        return 0;
    }
    if (isdigit((unsigned char)name[0])) {
        int k = 0;
        for (size_t i = 0; i < len && k <= sh.nargs; i++)
            k = k * 10 + (name[i] - '0');
        if (k == 0) {
            sb_adds(v, sh.arg0 ? sh.arg0 : "sh");
            return 1;
        }
        if (k > sh.nargs)
            return 0;
        sb_adds(v, sh.args[k - 1]);
        return 1;
    }
    char tmp[128];
    if (len >= sizeof tmp)
        return 0;
    memcpy(tmp, name, len);
    tmp[len] = '\0';
    const char *val = var_get(tmp);
    if (!val)
        return 0;
    sb_adds(v, val);
    return 1;
}

/* "$@": every argument a field of its own, even with spaces in it; where
   there is only one string (X="$@"), a space between them. */
static void quoted_args(struct xctx *x)
{
    for (int k = 0; k < sh.nargs; k++) {
        if (k && x->mode == XM_FIELDS)
            end_field(x);
        else if (k)
            emit(x, ' ', 1);
        x->have = 1;
        for (const char *c = sh.args[k]; *c; c++)
            emit(x, *c, 1);
    }
}

/* $@ and $* without quotes: every argument split on its own. */
static void split_args(struct xctx *x)
{
    for (int k = 0; k < sh.nargs; k++) {
        if (k)
            end_field(x);
        emit_value(x, sh.args[k], strlen(sh.args[k]), 0);
    }
}

/* A parameter that is not set, with set -u: a script stops. */
static int unset_error(struct xctx *x, const char *name, size_t len)
{
    if (!sh.nounset || *name == '@' || *name == '*')
        return 0;
    fprintf(stderr, "sh: %.*s: parameter not set\n", (int)len, name);
    x->error = 1;
    if (!sh.interactive)
        shell_exit(1);
    return 1;
}

/* A parameter's value into the word. */
static void put_param(struct xctx *x, const char *name, size_t len, struct sbuf *v, int q)
{
    if (*name == '@' && q == Q_DOUBLE)
        quoted_args(x);
    else if ((*name == '@' || *name == '*') && q == Q_NONE && x->mode == XM_FIELDS)
        split_args(x);
    else
        emit_value(x, sb_str(v), v->len, q != Q_NONE);
    (void)len;
}

/* The word of ${X:-word}, as a part of the word around it. */
static void walk_word(struct xctx *x, const char *w, size_t n, int q)
{
    int was = x->in_brace;
    x->in_brace = 1;
    xwalk(x, w, n, q);
    x->in_brace = was;
}

/* A word inside ${...} on its own: for := and :? and patterns. */
static char *sub_expand(struct xctx *x, const char *w, size_t n, int mode, int q)
{
    struct xctx y = { .mode = mode, .in_brace = mode == XM_STRING && q != Q_HEREDOC };
    xwalk(&y, w, n, q);
    if (y.error)
        x->error = 1;
    char *r = sb_take(mode == XM_PATTERN ? &y.pat : &y.cur);
    sb_free(&y.cur);
    sb_free(&y.pat);
    return r;
}

/* ${X#pat} ${X##pat} ${X%pat} ${X%%pat}: cut the shortest or longest
   match off the front or the back. */
static char *trim(const char *v, const char *pat, char op, int longest)
{
    size_t len = strlen(v);
    if (op == '#') {
        for (size_t i = 0; i <= len; i++) {
            size_t k = longest ? len - i : i;
            char *head = xstrndup(v, k);
            int m = fnmatch(pat, head, 0) == 0;
            free(head);
            if (m)
                return xstrdup(v + k);
        }
    } else {
        for (size_t i = 0; i <= len; i++) {
            size_t k = longest ? i : len - i;
            if (fnmatch(pat, v + k, 0) == 0)
                return xstrndup(v, k);
        }
    }
    return xstrdup(v);
}

static void bad_substitution(struct xctx *x, const char *s, size_t n)
{
    fprintf(stderr, "sh: ${%.*s}: bad substitution\n", (int)n, s);
    x->error = 1;
}

/* The inside of ${...}. */
static void brace(struct xctx *x, const char *s, size_t n, int q)
{
    int quoted = q != Q_NONE;
    struct sbuf val = { 0 };

    if (n > 1 && s[0] == '#') {                 /* ${#X}: its length */
        size_t nl = name_len(s + 1, n - 1);
        if (!nl && (n == 2 || strspn(s + 1, "0123456789") >= n - 1))
            nl = n - 1;
        if (nl != n - 1) {
            bad_substitution(x, s, n);
            return;
        }
        if (!param(s + 1, nl, &val) && unset_error(x, s + 1, nl)) {
            sb_free(&val);
            return;
        }
        char num[24];
        snprintf(num, sizeof num, "%zu", val.len);
        emit_value(x, num, strlen(num), quoted);
        sb_free(&val);
        return;
    }

    size_t nl = name_len(s, n);
    if (!nl && n && isdigit((unsigned char)s[0]))
        for (nl = 0; nl < n && isdigit((unsigned char)s[nl]); nl++)
            ;
    else if (!nl && n && strchr("?$!#@*-", s[0]))
        nl = 1;
    if (!nl) {
        bad_substitution(x, s, n);
        return;
    }
    const char *rest = s + nl;
    size_t rlen = n - nl;
    int set = param(s, nl, &val);

    if (rlen == 0) {
        if (set || !unset_error(x, s, nl))
            put_param(x, s, nl, &val, q);
        sb_free(&val);
        return;
    }

    int colon = rest[0] == ':';
    char op = rest[colon];
    const char *w = rest + colon + 1;
    size_t wlen = rlen - (size_t)colon - 1;
    int use = colon ? set && val.len : set;     /* := and friends: empty counts as unset */
    if (rlen < (size_t)colon + 1)
        op = 0;

    switch (op) {
    case '-':
        if (use)
            put_param(x, s, nl, &val, q);
        else
            walk_word(x, w, wlen, q);
        break;
    case '+':
        if (use)
            walk_word(x, w, wlen, q);
        break;
    case '=':
        if (use) {
            emit_value(x, sb_str(&val), val.len, quoted);
        } else if (!name_len(s, nl)) {
            fprintf(stderr, "sh: $%.*s: cannot be assigned\n", (int)nl, s);
            x->error = 1;
        } else {
            char *nv = sub_expand(x, w, wlen, XM_STRING, q);
            var_setn(s, nl, nv);
            emit_value(x, nv, strlen(nv), quoted);
            free(nv);
        }
        break;
    case '?':
        if (use) {
            emit_value(x, sb_str(&val), val.len, quoted);
        } else {
            char *msg = sub_expand(x, w, wlen, XM_STRING, q);
            fprintf(stderr, "sh: %.*s: %s\n", (int)nl, s, *msg ? msg : "parameter not set");
            free(msg);
            x->error = 1;
            if (!sh.interactive)        /* POSIX: a script stops here */
                shell_exit(1);
        }
        break;
    case '#':
    case '%':
        if (colon) {
            bad_substitution(x, s, n);
            break;
        } else {
            int longest = wlen > 0 && w[0] == op;
            /* Quotes around the ${...} do not quote its pattern (POSIX
               2.6.2); quotes inside it do. */
            char *pat = sub_expand(x, w + longest, wlen - (size_t)longest, XM_PATTERN, Q_NONE);
            char *r = trim(sb_str(&val), pat, op, longest);
            emit_value(x, r, strlen(r), quoted);
            free(pat);
            free(r);
        }
        break;
    default:
        bad_substitution(x, s, n);
    }
    sb_free(&val);
}

/* $((expr)): the expression is expanded first ($X, $(...)), then worked out. */
static void arithmetic(struct xctx *x, const char *s, size_t n, int quoted)
{
    char *expr = sub_expand(x, s, n, XM_STRING, Q_HEREDOC);
    long v;
    if (!x->error && arith_eval(expr, &v) == 0) {
        char num[32];
        snprintf(num, sizeof num, "%ld", v);
        emit_value(x, num, strlen(num), quoted);
    } else {
        x->error = 1;
    }
    free(expr);
}

/* $... at s[i]; returns where the text goes on. */
static size_t dollar(struct xctx *x, const char *s, size_t n, size_t i, int q)
{
    int quoted = q != Q_NONE;
    if (i + 1 >= n) {
        emit(x, '$', quoted);
        return i + 1;
    }
    char c = s[i + 1];
    if (c == '{') {
        size_t e = lex_skip(s, n, i, quoted);   /* a here-document may leave it open */
        brace(x, s + i + 2, e > i + 2 && s[e - 1] == '}' ? e - i - 3 : e - i - 2, q);
        return e;
    }
    if (c == '(') {
        size_t e = lex_skip(s, n, i, quoted);
        if (e > i + 2 && s[e - 1] != ')') {
            fprintf(stderr, "sh: $( without )\n");
            x->error = 1;
            return e;
        }
        const char *in = s + i + 2;
        size_t len = e - i - 3;
        if (len >= 2 && lex_arith(s, n, i) == e) {
            arithmetic(x, in + 1, len - 2, quoted);
            return e;
        }
        char *out = command_output(in, len);
        emit_value(x, out, strlen(out), quoted);
        free(out);
        return e;
    }
    if (strchr("?$!#@*-", c) || isdigit((unsigned char)c)) {
        struct sbuf v = { 0 };
        if (param(s + i + 1, 1, &v) || !unset_error(x, s + i + 1, 1))
            put_param(x, s + i + 1, 1, &v, q);
        sb_free(&v);
        return i + 2;
    }
    size_t nl = name_len(s + i + 1, n - i - 1);
    if (!nl) {
        emit(x, '$', quoted);           /* a lone $ is just a dollar sign */
        return i + 1;
    }
    struct sbuf v = { 0 };
    if (param(s + i + 1, nl, &v) || !unset_error(x, s + i + 1, nl))
        emit_value(x, sb_str(&v), v.len, quoted);
    sb_free(&v);
    return i + 1 + nl;
}

/* ~ or ~name at the start of a word, up to the first '/'. Returns how
   much it used (0: not a home directory, the ~ is just a character). */
static size_t tilde(struct xctx *x, const char *s, size_t n)
{
    size_t j = 1;
    while (j < n && s[j] != '/' && !(x->assign && s[j] == ':')) {
        if (strchr("'\"\\$`", s[j]))
            return 0;
        j++;
    }
    const char *dir = NULL;
    if (j == 1) {
        dir = var_get("HOME");
    } else {
        char name[64];
        if (j - 1 >= sizeof name)
            return 0;
        memcpy(name, s + 1, j - 1);
        name[j - 1] = '\0';
        struct passwd *pw = getpwnam(name);
        dir = pw ? pw->pw_dir : NULL;
    }
    if (!dir)
        return 0;
    for (const char *c = dir; *c; c++)
        emit(x, *c, 1);
    return j;
}

/* The end of a quoted part starting at s[i], and the length inside it. */
static size_t closing(const char *s, size_t n, size_t i, size_t *inner)
{
    size_t e = lex_skip(s, n, i, 0);
    *inner = e > i + 1 && s[e - 1] == s[i] ? e - i - 2 : e - i - 1;
    return e;
}

static void xwalk(struct xctx *x, const char *s, size_t n, int q)
{
    size_t i = 0;
    if (q == Q_NONE && n && s[0] == '~')
        i = tilde(x, s, n);
    while (i < n && !x->error) {
        char c = s[i];
        if (c == '\\') {
            if (i + 1 >= n) {
                emit(x, '\\', 1);
                i++;
                continue;
            }
            char d = s[i + 1];
            if (d == '\n')
                ;                       /* a line continuation: nothing */
            else if (q == Q_NONE || (d == '}' && x->in_brace) || strchr(q == Q_DOUBLE ? "$`\"\\" : "$`\\", d))
                emit(x, d, 1);
            else {
                emit(x, '\\', 1);       /* "\n" in quotes keeps its backslash */
                emit(x, d, 1);
            }
            i += 2;
        } else if (c == '\'' && q == Q_NONE) {
            size_t inner, e = closing(s, n, i, &inner);
            x->have = 1;
            for (size_t k = 0; k < inner; k++)
                emit(x, s[i + 1 + k], 1);
            i = e;
        } else if (c == '"' && (q == Q_NONE || x->in_brace)) {
            size_t inner, e = closing(s, n, i, &inner);
            const char *in = s + i + 1;
            int only_args = (inner == 2 && !memcmp(in, "$@", 2)) ||
                            (inner == 4 && !memcmp(in, "${@}", 4));
            if (!(only_args && sh.nargs == 0))
                x->have = 1;            /* "" is an (empty) field; "$@" with no arguments none */
            int was = x->in_brace;
            x->in_brace = 0;
            xwalk(x, in, inner, Q_DOUBLE);
            x->in_brace = was;
            i = e;
        } else if (c == '$') {
            i = dollar(x, s, n, i, q);
        } else if (c == '`') {
            /* `...`: the old $(...). Inside, \ only escapes $ ` and \
               (and " in double quotes). */
            size_t inner, e = closing(s, n, i, &inner);
            struct sbuf text = { 0 };
            for (size_t k = i + 1; k < i + 1 + inner; k++) {
                if (s[k] == '\\' && k + 1 < i + 1 + inner &&
                    strchr(q == Q_DOUBLE ? "$`\\\"" : "$`\\", s[k + 1]))
                    k++;
                sb_addc(&text, s[k]);
            }
            char *out = command_output(sb_str(&text), text.len);
            emit_value(x, out, strlen(out), q != Q_NONE);
            free(out);
            sb_free(&text);
            i = e;
        } else if (x->in_brace && q == Q_NONE) {
            emit_value(x, &c, 1, 0);    /* ${X:-a b}: two fields */
            i++;
        } else {
            emit(x, c, q != Q_NONE);
            i++;
            if (c == ':' && x->assign && q == Q_NONE && i < n && s[i] == '~')
                i += tilde(x, s + i, n - i);
        }
    }
}

int expand_words(char **raw, int n, struct strlist *out)
{
    for (int i = 0; i < n; i++) {
        struct xctx x = { .mode = XM_FIELDS, .out = out };
        xwalk(&x, raw[i], strlen(raw[i]), Q_NONE);
        end_field(&x);
        sb_free(&x.cur);
        sb_free(&x.pat);
        if (x.error)
            return -1;
    }
    return 0;
}

static char *expand_one(const char *raw, int q, int assign)
{
    struct xctx x = { .mode = XM_STRING, .assign = assign };
    xwalk(&x, raw, strlen(raw), q);
    sb_free(&x.pat);
    if (x.error) {
        sb_free(&x.cur);
        return NULL;
    }
    return sb_take(&x.cur);
}

char *expand_string(const char *raw)
{
    return expand_one(raw, Q_NONE, 0);
}

char *expand_assignment(const char *raw)
{
    const char *eq = strchr(raw, '=');
    char *v = expand_one(eq + 1, Q_NONE, 1);
    if (!v)
        return NULL;
    struct sbuf b = { 0 };
    sb_addn(&b, raw, (size_t)(eq - raw) + 1);
    sb_adds(&b, v);
    free(v);
    return sb_take(&b);
}

/* export and local take assignments among their words: those are one
   word each, whatever the value holds (export X=$Y). */
int expand_command(char **raw, int n, struct strlist *out)
{
    int decl = n > 1 && (!strcmp(raw[0], "export") || !strcmp(raw[0], "local"));
    for (int i = 0; i < n; i++) {
        size_t nl = decl && i ? name_len(raw[i], strlen(raw[i])) : 0;
        if (nl && raw[i][nl] == '=') {
            char *v = expand_assignment(raw[i]);
            if (!v)
                return -1;
            sl_add(out, v);
        } else if (expand_words(raw + i, 1, out) < 0) {
            return -1;
        }
    }
    return 0;
}

char *expand_heredoc(const char *body)
{
    return expand_one(body, Q_HEREDOC, 0);
}

char *expand_pattern(const char *raw)
{
    struct xctx x = { .mode = XM_PATTERN };
    xwalk(&x, raw, strlen(raw), Q_NONE);
    sb_free(&x.cur);
    if (x.error) {
        sb_free(&x.pat);
        return NULL;
    }
    return sb_take(&x.pat);
}
