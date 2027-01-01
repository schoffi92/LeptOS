/*
 * sed - edit a stream of lines with a script.
 *
 *   sed [-nEs] [-i[suffix]] script [file...]
 *   sed [-nEs] [-i[suffix]] -e script [-e script]... [-f file]... [file...]
 *
 *   -n  print only what the script prints     -E (-r)  extended regexes
 *   -i  edit the files in place (a backup with the suffix, if one is given)
 *   -s  each file on its own ($ and line numbers start again)
 *
 * Addresses: N, $, /re/ (\cREc with another delimiter c; I after it: no
 * case), first~step, and two of them for a range "a,b" (b may be +N).
 * ! after them: the lines that do not match.
 *
 * Commands:
 *   s/re/repl/flags   g p N I (and w is not here); & \1..\9 \n in repl
 *   y/abc/xyz/        d D p P n N = q[code] Q[code]
 *   a text, i text, c text (also a\ with the text on the following lines)
 *   h H g G x         hold space          r file   the file after the line
 *   : label, b [label], t [label], T [label]       { ... }   l is not here
 *
 * GNU's one-line forms are accepted (a text; commands after "}" and ";").
 */

#include <ctype.h>
#include <sys/types.h>     /* before regex.h, which uses off_t (newlib) */
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tool.h"
#include "toolre.h"

/* ---- a growing string ---------------------------------------------------- */

struct str {
    char *s;
    size_t len, cap;
};

static void str_add(struct str *b, const char *s, size_t n)
{
    if (b->len + n + 1 > b->cap) {
        b->cap = (b->len + n + 1) * 2;
        b->s = tool_grow(b->s, b->cap);
    }
    memcpy(b->s + b->len, s, n);
    b->len += n;
    b->s[b->len] = '\0';
}

static void str_set(struct str *b, const char *s, size_t n)
{
    b->len = 0;
    str_add(b, s, n);
}

static void str_addc(struct str *b, char c)
{
    str_add(b, &c, 1);
}

/* ---- the script ------------------------------------------------------------ */

enum { A_NONE, A_LINE, A_LAST, A_RE, A_STEP, A_PLUS };

struct addr {
    int type;
    long n, step;
    regex_t *re;            /* NULL with A_RE: the last regex used */
};

struct cmd {
    struct addr a1, a2;
    int neg;
    char c;
    int in_range;           /* a range that has begun */
    long range_end;         /* for A_PLUS: its last line */
    /* s */
    regex_t *re;
    char *repl;
    int global, nth, print;
    /* a i c r : b t T */
    char *text;
    /* y */
    unsigned char map[256];
    /* { : the matching }; b t T: where to go (-1: the end) */
    int jump;
    int code;               /* q Q */
};

static struct cmd *cmds;
static int ncmds;
static int opt_n, opt_E, opt_s, opt_i;
static const char *suffix;
static struct str script;
static size_t sp;           /* where the parser is in it */

static void fail(const char *msg)
{
    fprintf(stderr, "sed: -e expression, char %zu: %s\n", sp, msg);
    exit(1);
}

static int peek(void)
{
    return sp < script.len ? (unsigned char)script.s[sp] : -1;
}

static int next(void)
{
    return sp < script.len ? (unsigned char)script.s[sp++] : -1;
}

static void skip_blanks(void)
{
    while (peek() == ' ' || peek() == '\t')
        sp++;
}

/* Text up to an unescaped delimiter: \delim becomes delim, \n a newline.
   In a regex a bracket expression is copied whole (the delimiter may
   be in it). */
static char *delimited(int delim, int is_re)
{
    struct str b = { 0 };
    str_add(&b, "", 0);
    for (;;) {
        int c = next();
        if (c < 0 || (c == '\n' && is_re))
            fail("unterminated address regex or command");
        if (c == delim)
            break;
        if (c == '\\') {
            int d = next();
            if (d < 0)
                fail("unterminated `s' command");
            if (d == delim)
                str_addc(&b, (char)d);
            else if (d == 'n')
                str_addc(&b, '\n');
            else if (d == 't' && !is_re)
                str_addc(&b, '\t');
            else if (d == '\n' && !is_re)
                str_addc(&b, '\n');
            else
                str_addc(&b, '\\'), str_addc(&b, (char)d);
            continue;
        }
        if (c == '[' && is_re) {
            str_addc(&b, '[');
            if (peek() == '^')
                str_addc(&b, (char)next());
            if (peek() == ']')
                str_addc(&b, (char)next());
            while (peek() >= 0 && peek() != ']') {
                int d = next();
                str_addc(&b, (char)d);
                if (d == '[' && (peek() == ':' || peek() == '.' || peek() == '=')) {
                    int kind = next();
                    str_addc(&b, (char)kind);
                    while (peek() >= 0 && !(script.s[sp] == kind && sp + 1 < script.len && script.s[sp + 1] == ']'))
                        str_addc(&b, (char)next());
                    if (peek() >= 0)
                        str_addc(&b, (char)next()), str_addc(&b, (char)next());
                }
            }
            if (peek() == ']')
                str_addc(&b, (char)next());
            continue;
        }
        str_addc(&b, (char)c);
    }
    return b.s;
}

static regex_t *compile(const char *pat, int icase)
{
    if (!*pat)
        return NULL;            /* the empty regex: the last one used */
    regex_t *re = tool_alloc(sizeof *re);
    char msg[128];
    if (tool_regcomp(re, pat, opt_E, 1, icase ? REG_ICASE : 0, msg, sizeof msg) != 0)
        fail(msg);
    return re;
}

static long number(void)
{
    long n = 0;
    if (!isdigit(peek()))
        fail("expected a number");
    while (isdigit(peek()))
        n = n * 10 + (next() - '0');
    return n;
}

static int parse_addr(struct addr *a)
{
    int c = peek();
    if (isdigit(c)) {
        a->type = A_LINE;
        a->n = number();
        if (peek() == '~') {
            sp++;
            a->type = A_STEP;
            a->step = number();
        }
        return 1;
    }
    if (c == '$') {
        sp++;
        a->type = A_LAST;
        return 1;
    }
    if (c == '/' || c == '\\') {
        sp++;
        if (c == '\\')
            c = next();
        char *pat = delimited(c, 1);
        int icase = 0;
        while (peek() == 'I' || peek() == 'M')
            icase |= next() == 'I';
        a->type = A_RE;
        a->re = compile(pat, icase);
        free(pat);
        return 1;
    }
    return 0;
}

/* The text of a, i, c: "a\" then lines (each but the last ending in \),
   or GNU's "a text" to the end of the line. */
static char *parse_text(void)
{
    struct str b = { 0 };
    str_add(&b, "", 0);
    skip_blanks();
    if (peek() == '\\') {
        size_t at = ++sp;
        skip_blanks();
        if (peek() == '\n')
            sp++;
        else
            sp = at;                    /* a\  text: with the blanks before it */
    }
    for (;;) {
        int c = next();
        if (c < 0 || c == '\n')
            break;
        if (c == '\\') {
            c = next();
            if (c < 0)
                break;
            if (c == 'n')
                c = '\n';
            else if (c == 't')
                c = '\t';
        }
        str_addc(&b, (char)c);
    }
    return b.s;
}

/* A file name (to the end of the line), a label (1: to a ';' too) or a
   branch's label (2: to a ';' or '}'). */
static char *parse_word(int kind)
{
    skip_blanks();
    struct str b = { 0 };
    str_add(&b, "", 0);
    while (peek() >= 0 && peek() != '\n' && !(kind && peek() == ';') && !(kind == 2 && peek() == '}'))
        str_addc(&b, (char)next());
    while (b.len && (b.s[b.len - 1] == ' ' || b.s[b.len - 1] == '\t'))
        b.s[--b.len] = '\0';
    return b.s;
}

static void parse_s(struct cmd *k)
{
    int delim = next();
    if (delim < 0 || delim == '\n' || delim == '\\')
        fail("unterminated `s' command");
    char *pat = delimited(delim, 1);
    k->repl = delimited(delim, 0);
    int icase = 0;
    for (;;) {
        int c = peek();
        if (c == 'g')
            k->global = 1, sp++;
        else if (c == 'p')
            k->print = 1, sp++;
        else if (c == 'i' || c == 'I')
            icase = 1, sp++;
        else if (isdigit(c))
            k->nth = (int)number();
        else
            break;
    }
    k->re = compile(pat, icase);
    free(pat);
}

static void parse_y(struct cmd *k)
{
    int delim = next();
    char *from = delimited(delim, 0), *to = delimited(delim, 0);
    for (int i = 0; i < 256; i++)
        k->map[i] = (unsigned char)i;
    /* \\ in either is a backslash */
    for (char *s = from, *d = from; ; s++) {
        if (*s == '\\' && s[1] == '\\')
            s++;
        if (!(*d++ = *s))
            break;
    }
    for (char *s = to, *d = to; ; s++) {
        if (*s == '\\' && s[1] == '\\')
            s++;
        if (!(*d++ = *s))
            break;
    }
    if (strlen(from) != strlen(to))
        fail("strings for `y' command are different lengths");
    for (size_t i = 0; from[i]; i++)
        k->map[(unsigned char)from[i]] = (unsigned char)to[i];
    free(from);
    free(to);
}

static void parse_script(void)
{
    int *open = NULL, nopen = 0;
    for (;;) {
        while (peek() == ' ' || peek() == '\t' || peek() == '\n' || peek() == ';')
            sp++;
        if (peek() < 0)
            break;
        if (peek() == '#') {
            while (peek() >= 0 && peek() != '\n')
                sp++;
            continue;
        }
        cmds = tool_grow(cmds, (size_t)(ncmds + 1) * sizeof *cmds);
        struct cmd *k = &cmds[ncmds];
        memset(k, 0, sizeof *k);
        k->jump = -1;
        if (parse_addr(&k->a1)) {
            skip_blanks();
            if (peek() == ',') {
                sp++;
                skip_blanks();
                if (peek() == '+') {
                    sp++;
                    k->a2.type = A_PLUS;
                    k->a2.n = number();
                } else if (!parse_addr(&k->a2)) {
                    fail("unexpected `,'");
                }
            }
        }
        skip_blanks();
        while (peek() == '!') {
            sp++;
            k->neg = 1;
            skip_blanks();
        }
        int c = next();
        if (c < 0)
            fail("missing command");
        k->c = (char)c;
        switch (c) {
        case '{':
            open = tool_grow(open, (size_t)(nopen + 1) * sizeof *open);
            open[nopen++] = ncmds;
            break;
        case '}':
            if (!nopen)
                fail("unexpected `}'");
            if (k->a1.type)
                fail("} doesn't want any addresses");
            cmds[open[--nopen]].jump = ncmds;
            break;
        case 's': parse_s(k); break;
        case 'y': parse_y(k); break;
        case 'a': case 'i': case 'c': k->text = parse_text(); break;
        case 'r': k->text = parse_word(0); break;
        case ':':
            if (k->a1.type)
                fail(": doesn't want any addresses");
            k->text = parse_word(1);
            if (!*k->text)
                fail("\":\" lacks a label");
            break;
        case 'b': case 't': case 'T': k->text = parse_word(2); break;
        case 'q': case 'Q':
            skip_blanks();
            if (isdigit(peek()))
                k->code = (int)number();
            break;
        case 'd': case 'D': case 'p': case 'P': case 'n': case 'N': case '=':
        case 'h': case 'H': case 'g': case 'G': case 'x': case 'z':
            break;
        default: {
            char msg[40];
            snprintf(msg, sizeof msg, "unknown command: `%c'", c);
            fail(msg);
        }
        }
        ncmds++;
        /* after a command: blanks, then the end, a newline, ';' or '}' */
        if (strchr("aicr:{", c))
            continue;
        skip_blanks();
        if (peek() >= 0 && peek() != '\n' && peek() != ';' && peek() != '}' && peek() != '#')
            fail("extra characters after command");
    }
    if (nopen)
        fail("unmatched `{'");
    free(open);
    /* branches: to their label, or the end */
    for (int i = 0; i < ncmds; i++) {
        if (!strchr("btT", cmds[i].c) || !*cmds[i].text)
            continue;
        int j;
        for (j = 0; j < ncmds; j++)
            if (cmds[j].c == ':' && !strcmp(cmds[j].text, cmds[i].text))
                break;
        if (j == ncmds) {
            fprintf(stderr, "sed: can't find label for jump to `%s'\n", cmds[i].text);
            exit(1);
        }
        cmds[i].jump = j;
    }
}

/* ---- input ------------------------------------------------------------------ */

static char **files;
static int nfiles, file_at;
static FILE *in;
static const char *in_name;
static struct str ahead;    /* the next line, read before it is needed */
static int have_ahead;
static int ahead_nl;        /* it ended with a newline */
static int ps_nl = 1;       /* the pattern space's last line did */
static int owe_nl;          /* a line went out without its newline */
static long lineno;
static int status;
static FILE *out;
static char *tmp_path;      /* -i: the file being written */

static int open_next_file(void)
{
    while (file_at < nfiles) {
        in_name = files[file_at++];
        in = tool_open(in_name);
        if (in)
            return 1;
        status = 2;
    }
    in = NULL;
    return 0;
}

/* Read a line into ahead (without its '\n'); 0 at the end of this unit
   (all the input, or with -s/-i one file). */
static int fill_ahead(int cross_files)
{
    static char *buf;
    static size_t cap;
    for (;;) {
        if (!in)
            return 0;
        ssize_t r = tool_getline(&buf, &cap, in);
        if (r >= 0) {
            ahead_nl = r && buf[r - 1] == '\n';
            if (ahead_nl)
                r--;
            str_set(&ahead, buf, (size_t)r);
            return 1;
        }
        if (!cross_files)
            return 0;
        tool_close(in);
        in = NULL;
        if (!open_next_file())
            return 0;
    }
}

static int separate(void)
{
    return opt_s || opt_i;
}

/* The next line into ps; 0 if there is none. */
static int next_line(struct str *ps)
{
    if (!have_ahead)
        return 0;
    str_set(ps, ahead.s, ahead.len);
    ps_nl = ahead_nl;
    lineno++;
    have_ahead = fill_ahead(!separate());
    return 1;
}

static int is_last(void)
{
    return !have_ahead;
}

/* ---- running -------------------------------------------------------------- */

static regex_t *last_re;

static regex_t *use_re(regex_t *re)
{
    if (re)
        last_re = re;
    if (!last_re) {
        fprintf(stderr, "sed: no previous regular expression\n");
        exit(1);
    }
    return last_re;
}

static int addr_match(struct addr *a, struct str *ps)
{
    switch (a->type) {
    case A_LINE: return lineno == a->n;
    case A_LAST: return is_last();
    case A_STEP: return a->step <= 0 ? lineno == a->n : lineno >= a->n && (lineno - a->n) % a->step == 0;
    case A_RE: return regexec(use_re(a->re), ps->s, 0, NULL, 0) == 0;
    }
    return 0;
}

static int selected(struct cmd *k, struct str *ps)
{
    int m;
    if (!k->a1.type) {
        m = 1;
    } else if (!k->a2.type) {
        m = addr_match(&k->a1, ps);
    } else if (k->in_range && k->a2.type == A_LINE && lineno > k->a2.n) {
        k->in_range = 0;                /* n or N went past its end */
        m = addr_match(&k->a1, ps);
    } else if (k->in_range) {
        m = 1;
        if (k->a2.type == A_PLUS)
            k->in_range = lineno < k->range_end;
        else if (k->a2.type == A_LINE)
            k->in_range = lineno < k->a2.n;
        else
            k->in_range = !addr_match(&k->a2, ps);
    } else {
        m = addr_match(&k->a1, ps);
        if (m) {
            if (k->a2.type == A_PLUS)
                k->range_end = lineno + k->a2.n, k->in_range = k->a2.n > 0;
            else if (k->a2.type == A_LINE)
                k->in_range = k->a2.n > lineno;
            else if (k->a2.type == A_LAST)
                k->in_range = !is_last();
            else
                k->in_range = 1;    /* /re/ is looked for from the next line */
        }
    }
    if (k->a2.type == A_LAST && k->in_range && is_last())
        k->in_range = 0;
    return m != k->neg;
}

/* What is printed after the line: a's text and r's files. */
struct later {
    int file;
    char *text;
};
static struct later *queue;
static int nqueue;

/* Before anything else is written: the newline a last line without one
   was printed without (GNU keeps such a line's end as it was). */
static void pay_nl(void)
{
    if (owe_nl)
        fputc('\n', out);
    owe_nl = 0;
}

static void flush_queue(void)
{
    if (nqueue)
        pay_nl();
    for (int i = 0; i < nqueue; i++) {
        if (!queue[i].file) {
            fputs(queue[i].text, out);
            fputc('\n', out);
            continue;
        }
        FILE *f = fopen(queue[i].text, "r");
        if (!f)
            continue;           /* r: a missing file is no error */
        char buf[4096];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0)
            fwrite(buf, 1, n, out);
        fclose(f);
    }
    nqueue = 0;
}

static void enqueue(int file, char *text)
{
    queue = tool_grow(queue, (size_t)(nqueue + 1) * sizeof *queue);
    queue[nqueue].file = file;
    queue[nqueue++].text = text;
}

static void print_ps(struct str *ps)
{
    pay_nl();
    fwrite(ps->s, 1, ps->len, out);
    if (ps_nl)
        fputc('\n', out);
    else
        owe_nl = 1;
}

/* \U \L \u \l \E in a replacement: the case of what comes after them. */
static char case_all, case_one;

static void put_cased(struct str *r, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char how = case_one ? case_one : case_all, c = s[i];
        case_one = 0;
        str_addc(r, how == 'U' ? (char)toupper((unsigned char)c)
                    : how == 'L' ? (char)tolower((unsigned char)c) : c);
    }
}

/* s: 1 if anything was replaced. */
static int substitute(struct cmd *k, struct str *ps)
{
    regex_t *re = use_re(k->re);
    regmatch_t m[10];
    struct str r = { 0 };
    str_add(&r, "", 0);
    size_t at = 0, prev_end = (size_t)-1;
    int count = 0, done = 0;
    while (at <= ps->len) {
        m[0].rm_so = (regoff_t)at;
        m[0].rm_eo = (regoff_t)ps->len;
        if (regexec(re, ps->s, 10, m, REG_STARTEND | (at ? REG_NOTBOL : 0)) != 0)
            break;
        size_t so = (size_t)m[0].rm_so, eo = (size_t)m[0].rm_eo;
        if (so == eo && so == prev_end) {
            /* empty, just where the last match ended: not a match */
            if (so < ps->len)
                str_addc(&r, ps->s[so]);
            at = so + 1;
            continue;
        }
        prev_end = eo;
        count++;
        str_add(&r, ps->s + at, so - at);
        if (count >= (k->nth ? k->nth : 1)) {
            case_all = case_one = 0;
            for (const char *p = k->repl; *p; p++) {
                if (*p == '&') {
                    put_cased(&r, ps->s + so, eo - so);
                } else if (*p == '\\' && p[1]) {
                    p++;
                    if (*p >= '0' && *p <= '9') {
                        int g = *p - '0';
                        if (m[g].rm_so >= 0)
                            put_cased(&r, ps->s + m[g].rm_so, (size_t)(m[g].rm_eo - m[g].rm_so));
                    } else if (*p == 'U' || *p == 'L') {
                        case_all = *p;
                    } else if (*p == 'u' || *p == 'l') {
                        case_one = (char)toupper((unsigned char)*p);
                    } else if (*p == 'E') {
                        case_all = case_one = 0;
                    } else {
                        put_cased(&r, p, 1);    /* \& \\ \/ and the like */
                    }
                } else {
                    put_cased(&r, p, 1);
                }
            }
            done = 1;
        } else {
            str_add(&r, ps->s + so, eo - so);
        }
        if (eo == so) {         /* an empty match: the next character stays */
            if (so < ps->len)
                str_addc(&r, ps->s[so]);
            at = so + 1;
        } else {
            at = eo;
        }
        if (done && !k->global)
            break;
    }
    if (!done) {
        free(r.s);
        return 0;
    }
    if (at < ps->len)
        str_add(&r, ps->s + at, ps->len - at);
    free(ps->s);
    *ps = r;
    return 1;
}

/* Run the script over all the input of one unit (see fill_ahead). */
static int run(void)
{
    struct str ps = { 0 }, hs = { 0 };
    int hs_nl = 1;
    str_add(&ps, "", 0);
    str_add(&hs, "", 0);
    int quit = -1, over = 0;    /* over: n or N on the last line, not a q */
    int reread = 1;
    for (int i = 0; i < ncmds; i++)     /* 0,/re/ has begun before the first line */
        cmds[i].in_range = cmds[i].a1.type == A_LINE && cmds[i].a1.n == 0;
    while (quit < 0 && !over) {
        if (reread && !next_line(&ps))
            break;
        reread = 1;
        int autoprint = !opt_n, substituted = 0;
        int pc = 0;
        while (pc < ncmds) {
            struct cmd *k = &cmds[pc];
            if (k->c == '}' || k->c == ':') {
                pc++;
                continue;
            }
            if (!selected(k, &ps)) {
                pc = k->c == '{' ? k->jump + 1 : pc + 1;
                continue;
            }
            pc++;
            switch (k->c) {
            case '{': break;
            case 's':
                if (substitute(k, &ps)) {
                    substituted = 1;
                    if (k->print)
                        print_ps(&ps);
                }
                break;
            case 'y':
                for (size_t i = 0; i < ps.len; i++)
                    ps.s[i] = (char)k->map[(unsigned char)ps.s[i]];
                break;
            case 'p': print_ps(&ps); break;
            case 'P': {
                pay_nl();
                char *nl = memchr(ps.s, '\n', ps.len);
                fwrite(ps.s, 1, nl ? (size_t)(nl - ps.s) : ps.len, out);
                fputc('\n', out);
                break;
            }
            case '=': pay_nl(); fprintf(out, "%ld\n", lineno); break;
            case 'a': enqueue(0, k->text); break;
            case 'r': enqueue(1, k->text); break;
            case 'i': pay_nl(); fprintf(out, "%s\n", k->text); break;
            case 'c':
                if (!k->in_range) {
                    pay_nl();
                    fprintf(out, "%s\n", k->text);
                }
                autoprint = 0;
                pc = ncmds;
                break;
            case 'd':
                autoprint = 0;
                pc = ncmds;
                break;
            case 'D': {
                char *nl = memchr(ps.s, '\n', ps.len);
                if (!nl) {
                    autoprint = 0;
                    pc = ncmds;
                    break;
                }
                size_t cut = (size_t)(nl - ps.s) + 1;
                memmove(ps.s, ps.s + cut, ps.len - cut + 1);
                ps.len -= cut;
                autoprint = 0;
                reread = 0;     /* the script again, on what is left */
                pc = ncmds;
                break;
            }
            case 'n':
                if (is_last()) {
                    over = 1;
                    pc = ncmds;
                    break;
                }
                if (!opt_n)
                    print_ps(&ps);
                flush_queue();
                next_line(&ps);
                break;
            case 'N':
                if (is_last()) {
                    over = 1;
                    pc = ncmds;
                    break;
                }
                flush_queue();
                {
                    struct str more = { 0 };
                    next_line(&more);       /* sets ps_nl for the line added */
                    str_addc(&ps, '\n');
                    str_add(&ps, more.s, more.len);
                    free(more.s);
                }
                break;
            /* the newline flag goes with the text, as in GNU's sed */
            case 'h': str_set(&hs, ps.s, ps.len); hs_nl = ps_nl; break;
            case 'H': str_addc(&hs, '\n'); str_add(&hs, ps.s, ps.len); hs_nl = ps_nl; break;
            case 'g': str_set(&ps, hs.s, hs.len); ps_nl = hs_nl; break;
            case 'G': str_addc(&ps, '\n'); str_add(&ps, hs.s, hs.len); ps_nl = hs_nl; break;
            case 'x': {
                struct str t = ps;
                ps = hs;
                hs = t;
                int n = ps_nl;
                ps_nl = hs_nl;
                hs_nl = n;
                break;
            }
            case 'z': str_set(&ps, "", 0); break;
            case 'b': pc = k->jump < 0 ? ncmds : k->jump; break;
            case 't':
                if (substituted) {
                    substituted = 0;
                    pc = k->jump < 0 ? ncmds : k->jump;
                }
                break;
            case 'T':
                if (!substituted)
                    pc = k->jump < 0 ? ncmds : k->jump;
                else
                    substituted = 0;
                break;
            case 'q':
                quit = k->code;
                pc = ncmds;
                break;
            case 'Q':
                quit = k->code;
                autoprint = 0;
                nqueue = 0;
                pc = ncmds;
                break;
            }
        }
        if (autoprint)
            print_ps(&ps);
        flush_queue();
    }
    free(ps.s);
    free(hs.s);
    return quit;
}

/* -i: the file's lines go to a new file beside it, which then takes its
   place (the old one kept under name+suffix if a suffix was given). If
   anything goes wrong the file stays as it was. -1, or q's status. */
static int edit_in_place(const char *name)
{
    struct stat st;
    if (stat(name, &st) != 0 || !S_ISREG(st.st_mode)) {
        fprintf(stderr, "sed: couldn't edit %s: not a regular file\n", name);
        status = 4;
        return -1;
    }
    in = tool_open(name);
    if (!in) {
        status = 2;
        return -1;
    }
    out = tool_rewrite(name, &tmp_path);
    if (!out) {
        tool_close(in);
        status = 4;
        return -1;
    }
    lineno = 0;
    owe_nl = 0;
    have_ahead = fill_ahead(0);
    int q = run();
    int cut_short = tool_close(in) != 0;
    in = NULL;
    if (cut_short) {                    /* what could not be read must not get lost */
        fclose(out);
        unlink(tmp_path);
        free(tmp_path);
        status = 4;
        return -1;
    }
    char *bak = NULL;
    if (suffix && *suffix) {
        bak = tool_alloc(strlen(name) + strlen(suffix) + 1);
        sprintf(bak, "%s%s", name, suffix);
    }
    if (tool_replace(out, tmp_path, name, &st, bak) != 0)
        status = 4;
    free(bak);
    return q;
}

static void add_script(const char *s)
{
    if (script.len)
        str_addc(&script, '\n');
    str_add(&script, s, strlen(s));
}

static void usage(void)
{
    fprintf(stderr, "usage: sed [-nEs] [-i[suffix]] [-e script]... [-f file]... [script] [file...]\n");
    exit(1);
}

int main(int argc, char **argv)
{
    tool_name = "sed";
    int have_script = 0;
    /* by hand: -i takes its suffix only when attached (-i.bak) */
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        for (char *o = argv[i] + 1; *o; o++) {
            if (*o == 'n') {
                opt_n = 1;
            } else if (*o == 'E' || *o == 'r') {
                opt_E = 1;
            } else if (*o == 's') {
                opt_s = 1;
            } else if (*o == 'i') {
                opt_i = 1;
                suffix = o + 1;
                break;
            } else if (*o == 'e' || *o == 'f') {
                const char *arg = o[1] ? o + 1 : (i + 1 < argc ? argv[++i] : NULL);
                if (!arg)
                    usage();
                if (*o == 'e') {
                    add_script(arg);
                } else {
                    FILE *f = tool_open(arg);
                    if (!f)
                        return 1;
                    char *line = NULL;
                    size_t cap = 0;
                    ssize_t r;
                    struct str all = { 0 };
                    str_add(&all, "", 0);
                    while ((r = tool_getline(&line, &cap, f)) >= 0)
                        str_add(&all, line, (size_t)r);
                    if (all.len && all.s[all.len - 1] == '\n')
                        all.s[--all.len] = '\0';
                    add_script(all.s);
                    free(all.s);
                    free(line);
                    tool_close(f);
                }
                have_script = 1;
                break;
            } else {
                usage();
            }
        }
    }
    if (!have_script) {
        if (i >= argc)
            usage();
        add_script(argv[i++]);
    }
    if (!script.s)
        str_add(&script, "", 0);
    parse_script();

    files = argv + i;
    nfiles = argc - i;
    static char *dash[] = { "-" };
    if (!nfiles) {
        if (opt_i) {
            fprintf(stderr, "sed: no input files\n");
            return 1;
        }
        files = dash;
        nfiles = 1;
    }
    if (opt_i) {
        for (int f = 0; f < nfiles; f++) {
            int q = edit_in_place(files[f]);
            if (q >= 0)
                return status ? status : q;
        }
        return status;
    }
    out = stdout;
    int q = -1;
    if (opt_s) {
        while (q < 0 && open_next_file()) {
            lineno = 0;
            have_ahead = fill_ahead(0);
            q = run();
            tool_close(in);
            in = NULL;
        }
    } else {
        if (open_next_file())
            have_ahead = fill_ahead(1);
        q = run();
    }
    return tool_end(q > 0 ? q : status, 4);
}
