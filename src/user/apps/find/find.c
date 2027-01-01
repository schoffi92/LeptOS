/*
 * find - walk directory trees, and test or act on what is there.
 *
 *   find [path...] [expression]
 *
 * Tests:
 *   -name PAT  -iname PAT   the last part of the path matches (* ? [...])
 *   -path PAT  -ipath PAT   the whole path matches
 *   -type c                 f file, d directory, l link, c b p s
 *   -size [+-]N[ckMG]       size in 512-byte blocks (c bytes, k KiB, M MiB, G GiB)
 *   -empty                  an empty file or directory
 *   -user NAME  -group NAME -perm [-/]MODE (octal)
 *   -newer FILE  -mtime [+-]N  (a time not known is 1970)
 *   -true  -false
 * Actions:
 *   -print  -print0  -prune  -delete
 *   -exec cmd {} ;          run cmd for each ({} is the path), true if it succeeds
 *   -exec cmd {} +          run cmd with as many paths at once as fit
 * Options: -maxdepth N  -mindepth N  -depth (a directory after what is in it)
 * Operators: ( expr )  ! expr  -not  expr -a expr  expr expr  expr -o expr
 *
 * Without an action, -print is done for what the expression is true of.
 * Links are not followed. Exit status: 1 if something could not be read
 * or a "+" command failed, else 0.
 */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE         /* FNM_CASEFOLD */
#endif
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <grp.h>
#include <pwd.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "argroom.h"
#include "tool.h"

extern char **environ;

enum kind {
    K_AND, K_OR, K_NOT, K_TRUE, K_FALSE, K_NAME, K_INAME, K_PATH, K_IPATH, K_TYPE, K_SIZE, K_EMPTY,
    K_USER, K_GROUP, K_PERM, K_NEWER, K_MTIME, K_PRINT, K_PRINT0, K_PRUNE, K_DELETE, K_EXEC, K_EXECPLUS
};

struct node {
    enum kind kind;
    struct node *l, *r;
    const char *s;
    long long n;
    int cmp;                /* -size/-mtime: -1 less, 0 exactly, 1 more; -perm: 0 = exact, '-' all, '/' any */
    long long unit;
    char **argv;            /* -exec: the command, {} where the path goes */
    int argc;
    /* -exec +: the paths gathered so far */
    char **batch;
    int nbatch;
    size_t batch_bytes;
};

static char **toks;
static int ntoks, at;
static int has_action;
static int opt_depth;
static int said_depth, has_prune, has_delete;  /* -depth itself; not only by -delete */
static int opt_xdev, opt_follow;
static long maxdepth = -1, mindepth = 0;
static int status;
static time_t now;

/* ---- parsing ------------------------------------------------------------ */

static struct node *node(enum kind k)
{
    struct node *n = tool_alloc(sizeof *n);
    memset(n, 0, sizeof *n);
    n->kind = k;
    return n;
}

static const char *arg(const char *opt)
{
    if (at >= ntoks) {
        fprintf(stderr, "find: missing argument to `%s'\n", opt);
        exit(1);
    }
    return toks[at++];
}

static struct node *parse_or(void);

/* [+-]N with a unit for -size; [+-]N for -mtime. */
static void number(struct node *n, const char *s, int size)
{
    n->cmp = *s == '+' ? 1 : *s == '-' ? -1 : 0;
    if (*s == '+' || *s == '-')
        s++;
    char *end;
    n->n = strtoll(s, &end, 10);
    n->unit = 512;
    if (size && *end) {
        switch (*end++) {
        case 'c': n->unit = 1; break;
        case 'w': n->unit = 2; break;
        case 'b': n->unit = 512; break;
        case 'k': n->unit = 1024; break;
        case 'M': n->unit = 1024 * 1024; break;
        case 'G': n->unit = 1024LL * 1024 * 1024; break;
        default: end = (char *)"?"; break;
        }
    }
    if (end == s || *end) {
        fprintf(stderr, "find: invalid number `%s'\n", s);
        exit(1);
    }
}

static struct node *parse_primary(void)
{
    if (at >= ntoks) {
        fprintf(stderr, "find: expected an expression\n");
        exit(1);
    }
    const char *t = toks[at++];
    struct node *n;
    if (!strcmp(t, "(")) {
        n = parse_or();
        if (at >= ntoks || strcmp(toks[at], ")")) {
            fprintf(stderr, "find: missing `)'\n");
            exit(1);
        }
        at++;
        return n;
    }
    if (!strcmp(t, "!") || !strcmp(t, "-not")) {
        n = node(K_NOT);
        n->l = parse_primary();
        return n;
    }
    if (!strcmp(t, "-name") || !strcmp(t, "-iname") || !strcmp(t, "-path") || !strcmp(t, "-ipath")
        || !strcmp(t, "-wholename")) {
        n = node(t[1] == 'n' ? K_NAME : t[1] == 'i' ? (t[2] == 'n' ? K_INAME : K_IPATH) : K_PATH);
        n->s = arg(t);
        return n;
    }
    if (!strcmp(t, "-type")) {
        n = node(K_TYPE);
        n->s = arg(t);
        if (strlen(n->s) != 1 || !strchr("fdlcbps", n->s[0])) {
            fprintf(stderr, "find: -type: unknown type `%s'\n", n->s);
            exit(1);
        }
        return n;
    }
    if (!strcmp(t, "-size")) {
        n = node(K_SIZE);
        number(n, arg(t), 1);
        return n;
    }
    if (!strcmp(t, "-mtime")) {
        n = node(K_MTIME);
        number(n, arg(t), 0);
        return n;
    }
    if (!strcmp(t, "-empty"))
        return node(K_EMPTY);
    if (!strcmp(t, "-true"))
        return node(K_TRUE);
    if (!strcmp(t, "-false"))
        return node(K_FALSE);
    if (!strcmp(t, "-user") || !strcmp(t, "-group")) {
        n = node(t[1] == 'u' ? K_USER : K_GROUP);
        const char *who = arg(t);
        char *end;
        n->n = strtoll(who, &end, 10);
        if (*end || end == who) {
            if (n->kind == K_USER) {
                struct passwd *pw = getpwnam(who);
                n->n = pw ? (long long)pw->pw_uid : -1;
            } else {
                struct group *gr = getgrnam(who);
                n->n = gr ? (long long)gr->gr_gid : -1;
            }
            if (n->n < 0) {
                fprintf(stderr, "find: `%s' is not the name of a known %s\n", who, t + 1);
                exit(1);
            }
        }
        return n;
    }
    if (!strcmp(t, "-perm")) {
        n = node(K_PERM);
        const char *m = arg(t);
        n->cmp = *m == '-' || *m == '/' ? *m++ : 0;
        char *end;
        n->n = strtol(m, &end, 8);
        if (*end || end == m) {
            fprintf(stderr, "find: -perm: only octal modes here\n");
            exit(1);
        }
        return n;
    }
    if (!strcmp(t, "-newer")) {
        n = node(K_NEWER);
        struct stat st;
        const char *f = arg(t);
        if (stat(f, &st) != 0) {
            fprintf(stderr, "find: %s: %s\n", f, strerror(errno));
            exit(1);
        }
        n->n = st.st_mtime;
        return n;
    }
    if (!strcmp(t, "-print") || !strcmp(t, "-print0")) {
        has_action = 1;
        return node(t[6] ? K_PRINT0 : K_PRINT);
    }
    if (!strcmp(t, "-prune")) {
        has_prune = 1;
        return node(K_PRUNE);
    }
    if (!strcmp(t, "-delete")) {
        has_action = 1;
        opt_depth = has_delete = 1;
        return node(K_DELETE);
    }
    if (!strcmp(t, "-exec")) {
        has_action = 1;
        n = node(K_EXEC);
        n->argv = toks + at;
        while (at < ntoks && strcmp(toks[at], ";")) {
            if (!strcmp(toks[at], "+") && at > 0 && !strcmp(toks[at - 1], "{}")) {
                n->kind = K_EXECPLUS;
                break;
            }
            at++;
            n->argc++;
        }
        if (at >= ntoks || !n->argc) {
            fprintf(stderr, "find: missing argument to `-exec'\n");
            exit(1);
        }
        at++;                   /* the ; or + */
        if (n->kind == K_EXECPLUS)
            n->argc--;          /* the {} before + is where the paths go: at the end */
        return n;
    }
    /* options: anywhere, always true */
    if (!strcmp(t, "-maxdepth") || !strcmp(t, "-mindepth")) {
        long v = tool_count(arg(t), "depth");
        if (t[2] == 'a')
            maxdepth = v;
        else
            mindepth = v;
        return node(K_TRUE);
    }
    if (!strcmp(t, "-depth")) {
        opt_depth = said_depth = 1;
        return node(K_TRUE);
    }
    if (!strcmp(t, "-xdev") || !strcmp(t, "-mount")) {
        opt_xdev = 1;
        return node(K_TRUE);
    }
    if (!strcmp(t, "-follow")) {
        opt_follow = 1;
        return node(K_TRUE);
    }
    if (!strcmp(t, "-noleaf"))
        return node(K_TRUE);
    fprintf(stderr, "find: unknown predicate `%s'\n", t);
    exit(1);
}

static struct node *parse_and(void)
{
    struct node *l = parse_primary();
    while (at < ntoks && strcmp(toks[at], "-o") && strcmp(toks[at], "-or") && strcmp(toks[at], ")")) {
        if (!strcmp(toks[at], "-a") || !strcmp(toks[at], "-and"))
            at++;
        struct node *n = node(K_AND);
        n->l = l;
        n->r = parse_primary();
        l = n;
    }
    return l;
}

static struct node *parse_or(void)
{
    struct node *l = parse_and();
    while (at < ntoks && (!strcmp(toks[at], "-o") || !strcmp(toks[at], "-or"))) {
        at++;
        struct node *n = node(K_OR);
        n->l = l;
        n->r = parse_and();
        l = n;
    }
    return l;
}

/* ---- running ------------------------------------------------------------- */

static int run(char **argv)
{
    char path[1024];
    if (tool_locate(argv[0], path, sizeof path)) {
        fprintf(stderr, "find: %s: command not found\n", argv[0]);
        return 127;
    }
    fflush(stdout);
    pid_t pid;
    int err = posix_spawn(&pid, path, NULL, NULL, argv, environ);
    if (err) {
        fprintf(stderr, "find: %s: %s\n", argv[0], strerror(err));
        return 126;
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return 126;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

static char *replace_braces(const char *s, const char *path)
{
    size_t n = 0, pl = strlen(path);
    for (const char *p = s; (p = strstr(p, "{}")) != NULL; p += 2)
        n++;
    char *out = tool_alloc(strlen(s) + n * pl + 1), *o = out;
    for (const char *p = s;;) {
        const char *hit = strstr(p, "{}");
        if (!hit) {
            strcpy(o, p);
            break;
        }
        memcpy(o, p, (size_t)(hit - p));
        o += hit - p;
        memcpy(o, path, pl);
        o += pl;
        p = hit + 2;
    }
    return out;
}

static void flush_batch(struct node *n)
{
    if (!n->nbatch)
        return;
    char **av = tool_alloc(sizeof *av * (size_t)(n->argc + n->nbatch + 1));
    for (int i = 0; i < n->argc; i++)
        av[i] = n->argv[i];
    for (int i = 0; i < n->nbatch; i++)
        av[n->argc + i] = n->batch[i];
    av[n->argc + n->nbatch] = NULL;
    if (run(av))
        status = 1;
    for (int i = 0; i < n->nbatch; i++)
        free(n->batch[i]);
    free(av);
    n->nbatch = 0;
    n->batch_bytes = 0;
}

static void flush_all(struct node *n)
{
    if (!n)
        return;
    if (n->kind == K_EXECPLUS)
        flush_batch(n);
    flush_all(n->l);
    flush_all(n->r);
}

static int pruned;

static int eval(struct node *n, const char *path, const char *name, const struct stat *st)
{
    switch (n->kind) {
    case K_AND: return eval(n->l, path, name, st) && eval(n->r, path, name, st);
    case K_OR: return eval(n->l, path, name, st) || eval(n->r, path, name, st);
    case K_NOT: return !eval(n->l, path, name, st);
    case K_TRUE: return 1;
    case K_FALSE: return 0;
    case K_NAME: return fnmatch(n->s, name, 0) == 0;
    case K_INAME: return fnmatch(n->s, name, FNM_CASEFOLD) == 0;
    case K_PATH: return fnmatch(n->s, path, 0) == 0;
    case K_IPATH: return fnmatch(n->s, path, FNM_CASEFOLD) == 0;
    case K_TYPE: {
        mode_t m = st->st_mode;
        switch (n->s[0]) {
        case 'f': return S_ISREG(m);
        case 'd': return S_ISDIR(m);
        case 'l': return S_ISLNK(m);
        case 'c': return S_ISCHR(m);
        case 'b': return S_ISBLK(m);
        case 'p': return S_ISFIFO(m);
        case 's': return S_ISSOCK(m);
        }
        return 0;
    }
    case K_SIZE: {
        /* rounded up to whole units, as find does */
        long long units = ((long long)st->st_size + n->unit - 1) / n->unit;
        return n->cmp > 0 ? units > n->n : n->cmp < 0 ? units < n->n : units == n->n;
    }
    case K_MTIME: {
        long long days = (long long)(now - st->st_mtime) / 86400;
        return n->cmp > 0 ? days > n->n : n->cmp < 0 ? days < n->n : days == n->n;
    }
    case K_NEWER: return st->st_mtime > n->n;
    case K_EMPTY:
        if (S_ISREG(st->st_mode))
            return st->st_size == 0;
        if (S_ISDIR(st->st_mode)) {
            DIR *d = opendir(path);
            if (!d)
                return 0;
            struct dirent *de;
            int empty = 1;
            while (empty && (de = readdir(d)) != NULL)
                if (strcmp(de->d_name, ".") && strcmp(de->d_name, ".."))
                    empty = 0;
            closedir(d);
            return empty;
        }
        return 0;
    case K_USER: return (long long)st->st_uid == n->n;
    case K_GROUP: return (long long)st->st_gid == n->n;
    case K_PERM: {
        long long m = st->st_mode & 07777;
        return n->cmp == '-' ? (m & n->n) == n->n : n->cmp == '/' ? (n->n ? (m & n->n) != 0 : 1) : m == n->n;
    }
    case K_PRINT: printf("%s\n", path); return 1;
    case K_PRINT0: fputs(path, stdout); putchar('\0'); return 1;
    case K_PRUNE: pruned = 1; return 1;
    case K_DELETE: {
        struct stat own;                /* with -follow st is the link's target's */
        int dir = S_ISDIR(st->st_mode) && !(lstat(path, &own) == 0 && !S_ISDIR(own.st_mode));
        if ((dir ? rmdir(path) : unlink(path)) != 0) {
            if (strcmp(path, ".")) {
                fprintf(stderr, "find: cannot delete %s: %s\n", path, strerror(errno));
                status = 1;
            }
            return 0;
        }
        return 1;
    }
    case K_EXEC: {
        char **av = tool_alloc(sizeof *av * (size_t)(n->argc + 1));
        for (int i = 0; i < n->argc; i++)
            av[i] = replace_braces(n->argv[i], path);
        av[n->argc] = NULL;
        int rc = run(av);
        for (int i = 0; i < n->argc; i++)
            free(av[i]);
        free(av);
        return rc == 0;
    }
    case K_EXECPLUS:
        if (n->nbatch >= arg_words(n->argc) ||
            n->batch_bytes + strlen(path) + 1 > arg_room(n->argv, n->argc))
            flush_batch(n);             /* as many as one command can take */
        n->batch = tool_grow(n->batch, sizeof *n->batch * (size_t)(n->nbatch + 1));
        n->batch[n->nbatch++] = strdup(path);
        n->batch_bytes += strlen(path) + 1;
        return 1;
    }
    return 0;
}

static struct node *expr;

/* The directories we are in, from the starting point down: with -follow a
   link may lead back to one of them. */
struct above {
    const struct above *up;
    dev_t dev;
    ino_t ino;
};

static void visit(const char *path, long depth, const struct above *up)
{
    struct stat st;
    if ((!opt_follow || stat(path, &st) != 0) && lstat(path, &st) != 0) {
        fprintf(stderr, "find: %s: %s\n", path, strerror(errno));
        status = 1;
        return;
    }
    const char *name = strrchr(path, '/');
    name = name && name[1] ? name + 1 : path;
    int act = depth >= mindepth;
    pruned = 0;
    if (act && !opt_depth)
        eval(expr, path, name, &st);
    int descend = S_ISDIR(st.st_mode) && !(pruned && !opt_depth) && (maxdepth < 0 || depth < maxdepth);
    struct above here = { up, st.st_dev, st.st_ino };
    if (descend && opt_xdev && up && st.st_dev != up->dev)
        descend = 0;                    /* another volume is mounted here */
    if (descend && opt_follow)
        for (const struct above *a = up; a; a = a->up)
            if (a->dev == st.st_dev && a->ino == st.st_ino) {
                fprintf(stderr, "find: %s: a link back to a directory above it: not followed\n", path);
                status = 1;
                descend = 0;
                break;
            }
    if (descend) {
        DIR *d = opendir(path);
        if (!d) {
            fprintf(stderr, "find: %s: %s\n", path, strerror(errno));
            status = 1;
        } else {
            /* names first, then the walk: the directory may change under -delete */
            char **names = NULL;
            size_t n = 0;
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                    continue;
                names = tool_grow(names, (n + 1) * sizeof *names);
                names[n++] = strdup(de->d_name);
            }
            closedir(d);
            for (size_t i = 0; i < n; i++) {
                size_t len = strlen(path) + strlen(names[i]) + 2;
                char *sub = tool_alloc(len);
                snprintf(sub, len, "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", names[i]);
                visit(sub, depth + 1, &here);
                free(sub);
                free(names[i]);
            }
            free(names);
        }
    }
    if (act && opt_depth) {
        pruned = 0;
        eval(expr, path, name, &st);
    }
}

int main(int argc, char **argv)
{
    tool_name = "find";
    now = time(NULL);
    int i = 1;
    /* the paths: everything before the first word that starts an expression */
    int first_path = i;
    while (i < argc && !(argv[i][0] == '-' && argv[i][1]) && strcmp(argv[i], "(") && strcmp(argv[i], "!"))
        i++;
    int npaths = i - first_path;
    toks = argv + i;
    ntoks = argc - i;
    at = 0;
    if (ntoks) {
        expr = parse_or();
        if (at < ntoks) {
            fprintf(stderr, "find: unexpected `%s'\n", toks[at]);
            return 1;
        }
    } else {
        expr = node(K_TRUE);
    }
    if (has_prune && has_delete && !said_depth) {
        fprintf(stderr, "find: -delete goes through a directory before the directory itself (-depth), and\n"
                        "      -prune does nothing then: what it should keep would be deleted. Write\n"
                        "      -depth too if that is what you want, or use ! -path instead.\n");
        return 1;
    }
    if (!has_action) {
        struct node *and = node(K_AND);
        and->l = expr;
        and->r = node(K_PRINT);
        expr = and;
    }
    if (npaths == 0)
        visit(".", 0, NULL);
    for (int k = first_path; k < first_path + npaths; k++)
        visit(argv[k], 0, NULL);
    flush_all(expr);
    return tool_end(status, 1);
}
