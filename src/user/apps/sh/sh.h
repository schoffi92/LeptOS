/*
 * sh - the LeptOS shell: what its parts share.
 *
 * A command line goes through four stages, one file each:
 *
 *   lex.c      text -> tokens (words keep their quotes: "a b" stays "a b")
 *   parse.c    tokens -> a tree (pipelines, && ||, lists, redirections)
 *   expand.c   a word -> fields ($X, ~, globbing, quote removal)
 *   exec.c     the tree -> programs started with posix_spawn, built-ins
 *
 * var.c keeps the variables, sh.c reads the input and starts it all.
 * There is no fork(): a part that must run in a process of its own (a
 * built-in in a pipeline, a background list) is given to a new /bin/sh
 * as "sh -c text", with our variables written in front of it.
 */

#ifndef SH_H
#define SH_H

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

extern const size_t posix_stack_size;   /* and how much there is */

/* ---- memory (util.c) ---------------------------------------------------- */

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);

/* The arena: everything one command's parse needs, freed in one go by
   ar_reset once the command has run. */
void *ar_alloc(size_t n);
char *ar_strndup(const char *s, size_t n);
void ar_reset(void);
/* A nested parse (a function, eval, ".") gives back only what it took. */
struct ar_mark {
    void *block;
    size_t used;
};
struct ar_mark ar_mark(void);
void ar_release(struct ar_mark m);

/* A growing string. */
struct sbuf {
    char *s;
    size_t len, cap;
};
void sb_addc(struct sbuf *b, char c);
void sb_addn(struct sbuf *b, const char *s, size_t n);
void sb_adds(struct sbuf *b, const char *s);
void sb_printf(struct sbuf *b, const char *fmt, ...);
const char *sb_str(struct sbuf *b);     /* never NULL, '\0'-ended */
char *sb_take(struct sbuf *b);          /* the malloc'd string; b is empty */
void sb_free(struct sbuf *b);

/* A growing list of malloc'd strings, NULL-ended. */
struct strlist {
    char **v;
    int n, cap;
};
void sl_add(struct strlist *l, char *s);    /* takes s */
void sl_free(struct strlist *l);

/* 'text' with every ' made safe, in single quotes: for sh -c scripts. */
void sh_quote(struct sbuf *b, const char *text);

/* ---- tokens and the tree (lex.c, parse.c) ------------------------------ */

enum token_type {
    T_EOF, T_NEWLINE, T_WORD, T_IONUM,
    T_ANDIF, T_ORIF, T_PIPE, T_AMP, T_SEMI, T_DSEMI, T_LPAREN, T_RPAREN,
    T_LESS, T_GREAT, T_DGREAT, T_DLESS, T_DLESSDASH,
    T_LESSAND, T_GREATAND, T_LESSGREAT, T_CLOBBER,
};

struct token {
    int type;
    char *text;             /* T_WORD, T_IONUM: the raw text, quotes kept */
    size_t start, end;      /* where it is in the source */
};

/* One redirection: [fd]op word. */
struct redir {
    struct redir *next;
    int fd;                 /* the descriptor it changes */
    int op;                 /* T_LESS ... T_CLOBBER */
    char *word;             /* raw: a file, a descriptor, or a delimiter */
    char *body;             /* a here-document's text, raw */
    int quoted;             /* its delimiter was quoted: no expansion */
    char *delim;            /* ... its delimiter, quotes removed */
    size_t body_at;         /* where the body starts in the source */
};

/* One "pattern | pattern) list ;;" of a case. */
struct case_item {
    struct case_item *next;
    char **patterns;        /* raw */
    int npatterns;
    struct node *body;      /* NULL: nothing to do */
};

enum node_kind {
    N_CMD,                  /* a simple command */
    N_PIPE,                 /* kids[0] | kids[1] | ... */
    N_AND,                  /* left && right */
    N_OR,                   /* left || right */
    N_NOT,                  /* ! left */
    N_LIST,                 /* kids[0] ; kids[1] ... (each may be bg) */
    N_IF,                   /* if left; then right; else els; fi */
    N_WHILE,                /* while left; do right; done */
    N_UNTIL,                /* until left; do right; done */
    N_FOR,                  /* for name in words; do right; done */
    N_CASE,                 /* case name in items esac */
    N_GROUP,                /* { left; } */
    N_SUBSHELL,             /* ( left ) */
    N_FUNC,                 /* name() left */
};

struct node {
    int kind;
    int bg;                 /* ended with '&': do not wait for it */
    const char *src;        /* the source text, for "sh -c" */
    size_t start, end;
    /* N_CMD */
    char **assigns;         /* NAME=value words in front, raw */
    int nassigns;
    char **words;           /* the command and its arguments, raw */
    int nwords;
    struct redir *redirs;   /* in the order written */
    /* N_PIPE, N_LIST */
    struct node **kids;
    int nkids;
    /* N_AND, N_OR, N_NOT and the compound commands (see above) */
    struct node *left, *right, *els;
    char *name;             /* N_FOR: the variable; N_CASE: the word (raw); N_FUNC */
    int has_in;             /* N_FOR: "in words" was written (else "$@") */
    struct case_item *items;
};

#define MAX_HEREDOCS 16

struct parser {
    const char *src;
    size_t len, pos;
    int final;              /* no more input will come: the end is the end */
    struct token tok;       /* the lookahead */
    int have;
    size_t last_end;        /* the end of the last token taken */
    int depth;              /* commands inside commands */
    struct redir *pending[MAX_HEREDOCS];    /* here-documents to read */
    int npending;
    jmp_buf fail;
    char err[160];
};

enum {
    P_OK = 0,
    P_EMPTY = 1,            /* nothing more: the end of the input */
    P_ERROR = -1,           /* a syntax error (message in err) */
    P_INCOMPLETE = -2,      /* the command goes on: read another line */
};

/* lex.c */
void lex_next(struct parser *p, struct token *t);
/* The index just past a quoted part or $... that starts at s[i] (a quote,
   a backquote or '$'); n if it does not end before n. dq: inside "..." */
size_t lex_skip(const char *s, size_t n, size_t i, int dq);
/* Is it a $((...))? Its end, else 0. */
size_t lex_arith(const char *s, size_t n, size_t i);
_Noreturn void parse_fail(struct parser *p, int code, const char *fmt, ...);

/* parse.c */
void parser_init(struct parser *p, const char *src, size_t len, int final);
int parse_command(struct parser *p, struct node **out);
/* The commands of a $(...) that start at s[at]: where the text after its
   ) begins; n + 1 if it is still open; 0 after a syntax error. */
size_t parse_subst(const char *s, size_t n, size_t at);

/* ---- variables (var.c) -------------------------------------------------- */

int var_name_len(const char *s);        /* length of a NAME at s, 0 if none */
const char *var_get(const char *name);
void var_setn(const char *name, size_t nlen, const char *value);
void var_set(const char *name, const char *value);
void var_export(const char *name);
void var_unset(const char *name);
int var_exported(const char *name);
void var_import(char **env);
/* NAME=VALUE for every exported variable, then 'extra' (also NAME=VALUE,
   which win): malloc'd, free with var_free_env. */
char **var_environ(char **extra, int nextra);
void var_free_env(char **env);
void var_print(int exported_only);
/* Functions: kept as their source text, parsed again for each call. */
void func_set(const char *name, const char *text);
const char *func_get(const char *name);
void func_unset(const char *name);
/* local: the variable gets its old value back when the function ends. */
int var_frame(void);                    /* where the current call's locals start */
void var_local(const char *name);
void var_unwind(int frame);
/* For X=1 command: what X was, put back by var_restore. */
struct saved_var {
    char *name;
    char *value;                        /* NULL: it was not set */
    int exported;
};
void var_save(const char *name, struct saved_var *sv);
void var_restore(struct saved_var *sv);
/* Our state for a new sh: the functions, the variables it would not get
   through the environment, $? $$ $! and the options. */
void var_state(struct sbuf *b);

/* ---- expansion (expand.c) ----------------------------------------------- */

/* Every word to fields: tildes, parameters, field splitting, globbing,
   quote removal. -1 after an error (already reported). */
int expand_words(char **raw, int n, struct strlist *out);
/* The same for a simple command's words (export X=$Y does not split). */
int expand_command(char **raw, int n, struct strlist *out);
/* NAME=value with the value expanded (no splitting, no globbing). */
char *expand_assignment(const char *raw);
/* One word to one string (no splitting, no globbing): assignments,
   redirection targets. NULL after an error. */
char *expand_string(const char *raw);
/* A here-document: only $ and \ mean anything. */
char *expand_heredoc(const char *body);
/* A case pattern or ${X%pattern}: quoted characters escaped with \. */
char *expand_pattern(const char *raw);

/* ---- running (exec.c) --------------------------------------------------- */

struct shell {
    int status;             /* $? */
    uintptr_t stack_base;   /* where main's stack frame is, */
    pid_t pid;              /* $$: the first shell's, in ( ) and $(...) too */
    pid_t last_bg;          /* $! (0: none yet) */
    int interactive;
    int monitor;            /* job control: interactive, on a terminal of ours */
    volatile int interrupted;   /* Ctrl+C: drop the rest of what runs */
    int tty_fd;             /* the terminal (stdin may be redirected for a while) */
    char *arg0;             /* $0 */
    char **args;            /* $1 ... */
    int nargs;
    int noglob;             /* set -f */
    int xtrace;             /* set -x */
    int errexit;            /* set -e */
    int nounset;            /* set -u */
    int fresh;              /* the state of the shell that started us was just set */
    /* where we are, for break/continue/return and set -e */
    int loops;              /* loops we are inside */
    int funcs;              /* function calls we are inside */
    int sourced;            /* "." files we are inside */
    int breaking;           /* break n: loops still to leave */
    int continuing;         /* continue n */
    int returning;          /* return: leave the function or "." file */
    int cond;               /* in a condition: set -e does not apply */
    int cs_status;          /* the last $(...)'s status */
    unsigned cs_count;      /* how many $(...) have run */
};
extern struct shell sh;

/* break, continue or return is on its way out: stop running lists */
#define SH_UNWINDING() (sh.breaking || sh.continuing || sh.returning || sh.interrupted)

/* The end of the shell: the EXIT trap (which sees code as $?), then exit. */
_Noreturn void shell_exit(int code);
void on_interrupt(int sig);             /* Ctrl+C on an interactive shell itself */
void base_action(int sig);              /* what sig does without a trap */
int set_option(char c, int on);         /* -e -f -u -x; -1: no such option */

int run_node(struct node *n);
int run_text(const char *text, size_t len);     /* -c, a script, eval, . */
void jobs_reap(int report);
void jobs_print(void);
int jobs_wait(pid_t pid);
int jobs_wait_job(int j);
int job_find(const char *spec, const char *who);
int job_signal(int j, int sig);
int jobs_continue(int argc, char **argv, int front);
int jobs_at_exit(int exit_check);
void jobs_hangup(void);

/* trap.c */
int sig_number(const char *s);
const char *sig_name(int sig);
int trap_pending(void);
int trap_last_signal(void);
void traps_run(void);
void trap_exit(void);
int b_trap(int argc, char **argv);
void set_args(char **v, int n);
/* The output of a command (what $(...) gives), trailing newlines cut. */
char *command_output(const char *text, size_t len);
int run_file(const char *path, int must_exist);

/* builtin.c */
typedef int builtin_fn(int argc, char **argv);
builtin_fn *find_builtin(const char *name);
int is_builtin(const char *name);
int find_program(const char *name, char *out, size_t size);

/* line.c: the interactive line. 1 with the line (and '\n') added to
   'line', 0 at the end of input (Ctrl-D), -1 for Ctrl-C. */
int line_read(const char *prompt, struct sbuf *line);
void line_history_load(void);

/* arith.c: $((...)), already expanded. 0, or -1 after an error (reported). */
int arith_eval(const char *expr, long *out);

#endif
