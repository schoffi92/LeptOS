/*
 * sh: from tokens to a tree (see sh.h).
 *
 * The grammar, as far as this shell goes (POSIX's, less a few corners):
 *
 *   command   : list (NEWLINE | EOF)
 *   list      : and_or ((';' | '&' | NEWLINE*) and_or)*    NEWLINE only
 *                                                         inside compounds
 *   and_or    : pipeline (('&&' | '||') newlines pipeline)*
 *   pipeline  : ['!'] unit ('|' newlines unit)*
 *   unit      : simple
 *             | compound redirection*
 *             | NAME '(' ')' newlines compound              a function
 *   compound  : '{' list '}' | '(' list ')'
 *             | if list then list (elif list then list)* [else list] fi
 *             | while list do list done | until list do list done
 *             | for NAME [in word*] (';' | NEWLINE) do list done
 *             | case word in (['('] pattern ('|' pattern)* ')' [list] ';;')* esac
 *   simple    : (NAME=value)* (word | redirection)+
 *
 * The reserved words (if, then, do, {, }...) are ordinary words the lexer
 * hands over like any other: they mean something only where a command
 * starts, so "echo fi" prints fi. One token of lookahead, except for
 * "name (" which needs two (the name is taken, then the parser looks).
 *
 * A command is parsed whole before any of it runs, as in other shells,
 * so "a; b |" runs nothing until b's pipe has its other side, and a loop
 * typed over several lines runs once its done has come. Errors jump
 * straight back to parse_command (parse_fail).
 */

#include <stdlib.h>
#include <string.h>

#include "sh.h"

void parser_init(struct parser *p, const char *src, size_t len, int final)
{
    memset(p, 0, sizeof *p);
    p->src = src;
    p->len = len;
    p->final = final;
}

static struct token *peek(struct parser *p)
{
    if (!p->have) {
        lex_next(p, &p->tok);
        p->have = 1;
    }
    return &p->tok;
}

static void take(struct parser *p)
{
    p->last_end = p->tok.end;
    p->have = 0;
}

static const char *describe(const struct token *t)
{
    static const char *names[] = {
        [T_EOF] = "end of input", [T_NEWLINE] = "newline", [T_ANDIF] = "&&",
        [T_ORIF] = "||", [T_PIPE] = "|", [T_AMP] = "&", [T_SEMI] = ";", [T_DSEMI] = ";;",
        [T_LPAREN] = "(", [T_RPAREN] = ")", [T_LESS] = "<", [T_GREAT] = ">",
        [T_DGREAT] = ">>", [T_DLESS] = "<<", [T_DLESSDASH] = "<<-", [T_LESSAND] = "<&",
        [T_GREATAND] = ">&", [T_LESSGREAT] = "<>", [T_CLOBBER] = ">|",
    };
    return t->text ? t->text : names[t->type];
}

static _Noreturn void unexpected(struct parser *p)
{
    struct token *t = peek(p);
    if (t->type == T_EOF && !p->final)
        parse_fail(p, P_INCOMPLETE, "more to come");
    if (t->type == T_EOF)
        parse_fail(p, P_ERROR, "unexpected end of input");
    parse_fail(p, P_ERROR, "syntax error near '%s'", describe(t));
}

/* After && || | and in compounds: the command goes on on the next line. */
static void newlines(struct parser *p)
{
    while (peek(p)->type == T_NEWLINE)
        take(p);
}

static int is_word(struct parser *p, const char *w)
{
    struct token *t = peek(p);
    return t->type == T_WORD && !strcmp(t->text, w);
}

static void expect_word(struct parser *p, const char *w)
{
    if (!is_word(p, w))
        unexpected(p);
    take(p);
}

static void expect(struct parser *p, int type)
{
    if (peek(p)->type != type)
        unexpected(p);
    take(p);
}

/* Where a list inside a compound command ends. */
static int at_list_end(struct parser *p)
{
    static const char *const ends[] = { "then", "else", "elif", "fi", "do", "done", "esac", "}" };
    struct token *t = peek(p);
    if (t->type == T_EOF || t->type == T_RPAREN || t->type == T_DSEMI)
        return 1;
    if (t->type != T_WORD)
        return 0;
    for (size_t i = 0; i < sizeof ends / sizeof ends[0]; i++)
        if (!strcmp(t->text, ends[i]))
            return 1;
    return 0;
}

static struct node *new_node(struct parser *p, int kind, size_t start)
{
    struct node *n = ar_alloc(sizeof *n);
    n->kind = kind;
    n->src = p->src;
    n->start = start;
    return n;
}

/* Arrays grow in the arena (the old one is simply left there): room for
   4 at first, then doubled each time it is full, at 4, 8, 16... */
static void *grow(void *old, int count, size_t size)
{
    int full = count == 0 || (count >= 4 && (count & (count - 1)) == 0);
    if (!full)
        return old;
    void *n = ar_alloc((size_t)(count == 0 ? 4 : count * 2) * size);
    if (old)
        memcpy(n, old, (size_t)count * size);
    return n;
}

#define PUSH(arr, count, value)                                              \
    do {                                                                     \
        (arr) = grow((arr), (count), sizeof *(arr));                         \
        (arr)[(count)++] = (value);                                          \
    } while (0)

static int is_redirection(int type)
{
    return type >= T_LESS && type <= T_CLOBBER;
}

static int is_assignment(const char *w)
{
    int n = var_name_len(w);
    return n > 0 && w[n] == '=';
}

static int is_name(const char *w)
{
    int n = var_name_len(w);
    return n > 0 && w[n] == '\0';
}

static void parse_redirection(struct parser *p, struct node *cmd, int fd)
{
    int op = peek(p)->type;
    take(p);
    struct token *t = peek(p);
    if (t->type != T_WORD)
        unexpected(p);
    struct redir *r = ar_alloc(sizeof *r);
    r->op = op;
    r->fd = fd >= 0 ? fd
          : (op == T_LESS || op == T_DLESS || op == T_DLESSDASH || op == T_LESSAND ||
             op == T_LESSGREAT) ? 0 : 1;
    r->word = t->text;
    take(p);
    if (op == T_DLESS || op == T_DLESSDASH) {
        if (p->npending == MAX_HEREDOCS)
            parse_fail(p, P_ERROR, "too many here-documents on one line");
        p->pending[p->npending++] = r;  /* read after this line's newline */
    }
    struct redir **tail = &cmd->redirs;
    while (*tail)
        tail = &(*tail)->next;
    *tail = r;
}

/* Redirections are where the parser is: [n]op word. 1 if one was read. */
static int try_redirection(struct parser *p, struct node *n)
{
    struct token *t = peek(p);
    if (t->type == T_IONUM) {
        int fd = atoi(t->text);
        take(p);
        if (!is_redirection(peek(p)->type))
            unexpected(p);
        parse_redirection(p, n, fd);
        return 1;
    }
    if (is_redirection(t->type)) {
        parse_redirection(p, n, -1);
        return 1;
    }
    return 0;
}

/* 'first': a word already taken (looking for "name ("), or NULL. */
static struct node *parse_simple(struct parser *p, char *first, size_t start)
{
    struct node *n = new_node(p, N_CMD, start);
    if (first) {
        if (is_assignment(first))
            PUSH(n->assigns, n->nassigns, first);
        else
            PUSH(n->words, n->nwords, first);
    }
    for (;;) {
        if (try_redirection(p, n))
            continue;
        struct token *t = peek(p);
        if (t->type != T_WORD)
            break;
        if (n->nwords == 0 && is_assignment(t->text))
            PUSH(n->assigns, n->nassigns, t->text);
        else
            PUSH(n->words, n->nwords, t->text);
        take(p);
    }
    if (!n->nwords && !n->nassigns && !n->redirs)
        unexpected(p);
    n->end = p->last_end;
    return n;
}

static struct node *parse_list(struct parser *p, int compound);
static struct node *parse_unit(struct parser *p);

/* After "if" or "elif": cond; then list [elif ... | else list] fi. The
   innermost elif takes the fi. */
static struct node *parse_if_rest(struct parser *p, size_t start)
{
    struct node *n = new_node(p, N_IF, start);
    n->left = parse_list(p, 1);
    expect_word(p, "then");
    n->right = parse_list(p, 1);
    if (is_word(p, "elif")) {
        size_t at = peek(p)->start;
        take(p);
        n->els = parse_if_rest(p, at);
    } else {
        if (is_word(p, "else")) {
            take(p);
            n->els = parse_list(p, 1);
        }
        expect_word(p, "fi");
    }
    n->end = p->last_end;
    return n;
}

static struct node *parse_for(struct parser *p, size_t start)
{
    struct node *n = new_node(p, N_FOR, start);
    struct token *t = peek(p);
    if (t->type != T_WORD || !is_name(t->text))
        unexpected(p);
    n->name = t->text;
    take(p);
    newlines(p);
    if (is_word(p, "in")) {
        take(p);
        n->has_in = 1;
        while (peek(p)->type == T_WORD) {
            PUSH(n->words, n->nwords, peek(p)->text);
            take(p);
        }
        if (peek(p)->type == T_SEMI)
            take(p);
        else if (peek(p)->type != T_NEWLINE)
            unexpected(p);
    } else if (peek(p)->type == T_SEMI) {
        take(p);
    }
    newlines(p);
    expect_word(p, "do");
    n->right = parse_list(p, 1);
    expect_word(p, "done");
    n->end = p->last_end;
    return n;
}

static struct node *parse_case(struct parser *p, size_t start)
{
    struct node *n = new_node(p, N_CASE, start);
    if (peek(p)->type != T_WORD)
        unexpected(p);
    n->name = peek(p)->text;
    take(p);
    newlines(p);
    expect_word(p, "in");
    newlines(p);
    struct case_item **tail = &n->items;
    while (!is_word(p, "esac")) {
        struct case_item *it = ar_alloc(sizeof *it);
        if (peek(p)->type == T_LPAREN)
            take(p);
        for (;;) {
            if (peek(p)->type != T_WORD)
                unexpected(p);
            PUSH(it->patterns, it->npatterns, peek(p)->text);
            take(p);
            if (peek(p)->type != T_PIPE)
                break;
            take(p);
        }
        expect(p, T_RPAREN);
        newlines(p);
        if (!is_word(p, "esac") && peek(p)->type != T_DSEMI)
            it->body = parse_list(p, 1);
        *tail = it;
        tail = &it->next;
        if (peek(p)->type == T_DSEMI) {
            take(p);
            newlines(p);
        } else if (!is_word(p, "esac")) {
            unexpected(p);
        }
    }
    take(p);
    n->end = p->last_end;
    return n;
}

static struct node *parse_unit_in(struct parser *p);

/* One element of a pipeline. */
static struct node *parse_unit(struct parser *p)
{
    if (p->depth >= 200)
        parse_fail(p, P_ERROR, "commands nested too deep");
    p->depth++;
    struct node *n = parse_unit_in(p);
    p->depth--;
    return n;
}

static struct node *parse_unit_in(struct parser *p)
{
    struct token *t = peek(p);
    size_t start = t->start;
    struct node *n = NULL;

    if (t->type == T_LPAREN) {
        take(p);
        n = new_node(p, N_SUBSHELL, start);
        n->left = parse_list(p, 1);
        expect(p, T_RPAREN);
    } else if (t->type == T_WORD) {
        const char *w = t->text;
        if (!strcmp(w, "{")) {
            take(p);
            n = new_node(p, N_GROUP, start);
            n->left = parse_list(p, 1);
            expect_word(p, "}");
        } else if (!strcmp(w, "if")) {
            take(p);
            n = parse_if_rest(p, start);
        } else if (!strcmp(w, "while") || !strcmp(w, "until")) {
            take(p);
            n = new_node(p, w[0] == 'w' ? N_WHILE : N_UNTIL, start);
            n->left = parse_list(p, 1);
            expect_word(p, "do");
            n->right = parse_list(p, 1);
            expect_word(p, "done");
        } else if (!strcmp(w, "for")) {
            take(p);
            n = parse_for(p, start);
        } else if (!strcmp(w, "case")) {
            take(p);
            n = parse_case(p, start);
        } else if (at_list_end(p)) {
            unexpected(p);              /* then, fi, done... where a command should be */
        } else if (is_name(w)) {
            char *name = t->text;
            take(p);
            if (peek(p)->type != T_LPAREN)
                return parse_simple(p, name, start);
            take(p);                    /* name ( ) body */
            expect(p, T_RPAREN);
            newlines(p);
            n = new_node(p, N_FUNC, start);
            n->name = name;
            struct token *b = peek(p);
            if (b->type != T_LPAREN && !(b->type == T_WORD &&
                (!strcmp(b->text, "{") || !strcmp(b->text, "if") || !strcmp(b->text, "while") ||
                 !strcmp(b->text, "until") || !strcmp(b->text, "for") || !strcmp(b->text, "case"))))
                unexpected(p);          /* a function's body is a compound command */
            n->left = parse_unit(p);
            n->end = p->last_end;
            return n;
        }
    }
    if (!n)
        return parse_simple(p, NULL, start);
    while (try_redirection(p, n))
        ;
    n->end = p->last_end;
    return n;
}

static struct node *parse_pipeline(struct parser *p)
{
    size_t start = peek(p)->start;
    int negate = 0;
    if (is_word(p, "!")) {
        negate = 1;
        take(p);
    }
    struct node *first = parse_unit(p);
    struct node *n = first;
    if (peek(p)->type == T_PIPE) {
        n = new_node(p, N_PIPE, start);
        PUSH(n->kids, n->nkids, first);
        while (peek(p)->type == T_PIPE) {
            take(p);
            newlines(p);
            PUSH(n->kids, n->nkids, parse_unit(p));
        }
        n->end = p->last_end;
    }
    if (negate) {
        struct node *neg = new_node(p, N_NOT, start);
        neg->left = n;
        neg->end = p->last_end;
        n = neg;
    }
    return n;
}

static struct node *parse_and_or(struct parser *p)
{
    size_t start = peek(p)->start;
    struct node *left = parse_pipeline(p);
    for (;;) {
        int type = peek(p)->type;
        if (type != T_ANDIF && type != T_ORIF)
            return left;
        take(p);
        newlines(p);
        struct node *n = new_node(p, type == T_ANDIF ? N_AND : N_OR, start);
        n->left = left;
        n->right = parse_pipeline(p);
        n->end = p->last_end;
        left = n;
    }
}

/* At the top a list ends at its line's end; inside a compound command
   newlines separate its commands too, and a reserved word ends it. */
static struct node *parse_list(struct parser *p, int compound)
{
    if (compound)
        newlines(p);
    struct node *list = new_node(p, N_LIST, peek(p)->start);
    for (;;) {
        if (compound && at_list_end(p))
            break;
        struct node *n = parse_and_or(p);
        PUSH(list->kids, list->nkids, n);
        int type = peek(p)->type;
        if (type == T_SEMI || type == T_AMP) {
            n->bg = type == T_AMP;
            take(p);
        } else if (!(compound && type == T_NEWLINE)) {
            break;
        }
        if (compound) {
            newlines(p);
        } else {
            type = peek(p)->type;
            if (type == T_NEWLINE || type == T_EOF)
                break;
        }
    }
    if (list->nkids == 0)
        unexpected(p);                  /* "if then", "{ }": a list cannot be empty */
    list->end = p->last_end;
    if (list->nkids == 1 && !list->kids[0]->bg)
        return list->kids[0];
    return list;
}

int parse_command(struct parser *p, struct node **out)
{
    int code = setjmp(p->fail);
    if (code)
        return code;
    p->depth = 0;
    newlines(p);
    if (peek(p)->type == T_EOF)
        return P_EMPTY;
    struct node *n = parse_list(p, 0);
    int type = peek(p)->type;
    if (type == T_NEWLINE)
        take(p);
    else if (type != T_EOF)
        unexpected(p);
    *out = n;
    return P_OK;
}

size_t parse_subst(const char *s, size_t n, size_t at)
{
    static int nested;
    if (nested >= 40)
        return 0;
    struct ar_mark m = ar_mark();       /* the tree is not kept: only its end counts */
    struct parser p;
    parser_init(&p, s, n, 0);
    p.pos = at;
    nested++;
    int code = setjmp(p.fail);
    if (!code) {
        newlines(&p);
        if (peek(&p)->type != T_RPAREN)
            parse_list(&p, 1);
        expect(&p, T_RPAREN);
    }
    nested--;
    ar_release(m);
    return !code ? p.last_end : code == P_INCOMPLETE ? n + 1 : 0;
}
