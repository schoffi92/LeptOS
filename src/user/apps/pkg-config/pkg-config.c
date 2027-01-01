/*
 * pkg-config - the compiler flags of an installed library, from its .pc
 * file, as configure scripts and makefiles ask for them.
 *
 *   pkg-config --cflags --libs sdl2 zlib     flags to compile and link with
 *   pkg-config --exists 'libpng >= 1.6'      is it here (the exit status)
 *   pkg-config --modversion zlib             its version
 *   pkg-config --variable=includedir ogg     a variable of the .pc file
 *   pkg-config --list-all
 *
 * The .pc files: $PKG_CONFIG_PATH's folders, then $PKG_CONFIG_LIBDIR's or,
 * without it, /usr/local/lib/pkgconfig, /usr/lib/pkgconfig and /usr/share/pkgconfig. What the .pc
 * files Require is followed. -I/usr/include, -L/lib and -L/usr/lib are left
 * out, the compiler searches them anyway (PKG_CONFIG_ALLOW_SYSTEM_CFLAGS
 * and _LIBS keep them). The options and the order of the flags are
 * freedesktop.org's pkg-config 0.29's, compared on the build machine.
 */

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

#ifndef PC_DIRS
#define PC_DIRS "/usr/local/lib/pkgconfig:/usr/lib/pkgconfig:/usr/share/pkgconfig"
#endif

struct list {
    char **v;
    int n;
};

struct var {
    struct var *next;
    char *name, *value;
};

struct need {                       /* "zlib >= 1.2" */
    char *name, *version;
    char op[3];
};

struct pkg {
    struct pkg *next;
    char *key;                      /* the .pc file's name */
    char *name, *description, *version;
    struct var *vars;
    struct need *needs;             /* Requires, then Requires.private */
    int nneeds, npublic;
    struct list cflags, libs, libs_private;
    int seen;
};

static struct pkg *packages;
static struct var *defines;         /* --define-variable */
static int print_errors, is_static;

static void add(struct list *l, char *s)
{
    l->v = tool_grow(l->v, (size_t)(l->n + 1) * sizeof *l->v);
    l->v[l->n++] = s;
}

static char *copy(const char *s, size_t n)
{
    char *p = tool_alloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static const char *get(const struct var *v, const char *name, size_t n)
{
    for (; v; v = v->next)
        if (strlen(v->name) == n && !memcmp(v->name, name, n))
            return v->value;
    return NULL;
}

static void set(struct var **v, const char *name, const char *value)
{
    struct var *x = tool_alloc(sizeof *x);
    x->name = strdup(name);
    x->value = strdup(value);
    x->next = *v;
    *v = x;
}

/* s with its ${variables} put in; "$$" is a dollar sign. */
static char *expand(const struct pkg *p, const char *s)
{
    char *out = NULL;
    size_t n = 0;
    while (*s) {
        const char *piece = s, *end;
        size_t l = 1;
        if (s[0] == '$' && s[1] == '$') {
            s += 2;
        } else if (s[0] == '$' && s[1] == '{' && (end = strchr(s, '}'))) {
            size_t vl = (size_t)(end - s - 2);
            piece = get(defines, s + 2, vl);
            if (!piece)
                piece = get(p->vars, s + 2, vl);
            if (!piece) {
                fprintf(stderr, "Variable '%.*s' not defined in '%s.pc'\n", (int)vl, s + 2, p->key);
                exit(1);
            }
            l = strlen(piece);
            s = end + 1;
        } else {
            s++;
        }
        out = tool_grow(out, n + l + 1);
        memcpy(out + n, piece, l);
        n += l;
    }
    out = tool_grow(out, n + 1);
    out[n] = 0;
    return out;
}

/* A flags line's words, quotes and backslashes as in the shell. */
static void split(struct list *l, const char *s)
{
    while (*s) {
        while (isspace((unsigned char)*s))
            s++;
        if (!*s)
            break;
        char *w = tool_alloc(strlen(s) + 1);
        size_t n = 0;
        int quote = 0;
        for (; *s && (quote || !isspace((unsigned char)*s)); s++) {
            if (*s == quote)
                quote = 0;
            else if (!quote && (*s == '"' || *s == '\''))
                quote = *s;
            else if (*s == '\\' && s[1] && quote != '\'')
                w[n++] = *++s;
            else
                w[n++] = *s;
        }
        w[n] = 0;
        add(l, w);
    }
}

/* "zlib >= 1.2, libpng" */
static void parse_needs(struct need **v, int *n, const char *s)
{
    for (;;) {
        s += strspn(s, " \t,");
        if (!*s)
            return;
        size_t l = strcspn(s, " \t,<>=!");
        if (!l) {
            fprintf(stderr, "pkg-config: '%s': a package's name expected\n", s);
            exit(1);
        }
        struct need x = { .name = copy(s, l) };
        s += l;
        const char *t = s + strspn(s, " \t");
        size_t ol = strspn(t, "<>=!");
        if (ol) {
            if (ol > 2 || (ol == 1 && *t == '!') || (ol == 2 && t[1] != '=') || !strncmp(t, "==", 2)) {
                fprintf(stderr, "Unknown version comparison operator '%.*s' after package name '%s'\n",
                        (int)ol, t, x.name);
                exit(1);
            }
            memcpy(x.op, t, ol);
            t += ol;
            t += strspn(t, " \t");
            l = strcspn(t, " \t,");
            if (!l) {
                fprintf(stderr, "Comparison operator but no version after package name '%s'\n", x.name);
                exit(1);
            }
            x.version = copy(t, l);
            s = t + l;
        }
        *v = tool_grow(*v, (size_t)(*n + 1) * sizeof **v);
        (*v)[(*n)++] = x;
    }
}

/* RPM's comparison: runs of digits as numbers, runs of letters as words. */
static int compare(const char *a, const char *b)
{
    while (*a || *b) {
        while (*a && !isalnum((unsigned char)*a))
            a++;
        while (*b && !isalnum((unsigned char)*b))
            b++;
        if (!*a || !*b)
            break;
        int digits = isdigit((unsigned char)*a) != 0;
        size_t la = 0, lb = 0;
        while (digits ? isdigit((unsigned char)a[la]) : isalpha((unsigned char)a[la]))
            la++;
        while (digits ? isdigit((unsigned char)b[lb]) : isalpha((unsigned char)b[lb]))
            lb++;
        if (!lb)
            return digits ? 1 : -1;
        const char *na = a + la, *nb = b + lb;
        if (digits) {
            while (la && *a == '0')
                a++, la--;
            while (lb && *b == '0')
                b++, lb--;
            if (la != lb)
                return la > lb ? 1 : -1;
        }
        int c = strncmp(a, b, la < lb ? la : lb);
        if (c || la != lb)
            return c ? (c > 0 ? 1 : -1) : la > lb ? 1 : -1;
        a = na;
        b = nb;
    }
    return *a ? 1 : *b ? -1 : 0;
}

static int satisfies(const char *have, const char *op, const char *want)
{
    if (!*op)
        return 1;
    int c = compare(have, want);
    if (op[0] == '=')
        return c == 0;
    if (op[0] == '!')
        return c != 0;
    return (op[1] == '=' && c == 0) || (op[0] == '<' ? c < 0 : c > 0);
}

static struct pkg *parse(FILE *f, const char *dir, const char *key)
{
    struct pkg *p = tool_alloc(sizeof *p);
    memset(p, 0, sizeof *p);
    p->key = strdup(key);
    set(&p->vars, "pcfiledir", dir);
    char *line = NULL, *full = NULL, *req = NULL, *priv = NULL;
    size_t cap = 0, fl = 0;
    ssize_t n;
    while ((n = tool_getline(&line, &cap, f)) >= 0) {
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = 0;
        full = tool_grow(full, fl + (size_t)n + 1);     /* a \ at the end: goes on */
        memcpy(full + fl, line, (size_t)n + 1);
        fl += (size_t)n;
        if (fl && full[fl - 1] == '\\') {
            fl--;
            continue;
        }
        fl = 0;
        char *s = full, *hash = strchr(s, '#');
        if (hash && (hash == s || hash[-1] != '\\'))
            *hash = 0;
        s += strspn(s, " \t");
        size_t l = strlen(s);
        while (l && isspace((unsigned char)s[l - 1]))
            s[--l] = 0;
        size_t w = strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.");
        char *t = s + w + strspn(s + w, " \t");
        if (!w || (*t != ':' && *t != '='))
            continue;
        int is_var = *t++ == '=';
        t += strspn(t, " \t");
        s[w] = 0;
        char *value = expand(p, t);
        if (is_var)
            set(&p->vars, s, value);
        else if (!strcmp(s, "Name"))
            p->name = value;
        else if (!strcmp(s, "Description"))
            p->description = value;
        else if (!strcmp(s, "Version"))
            p->version = value;
        else if (!strcmp(s, "Requires"))
            req = value;
        else if (!strcmp(s, "Requires.private"))
            priv = value;
        else if (!strcmp(s, "Cflags") || !strcmp(s, "CFlags"))
            split(&p->cflags, value);
        else if (!strcmp(s, "Libs"))
            split(&p->libs, value);
        else if (!strcmp(s, "Libs.private"))
            split(&p->libs_private, value);
    }
    free(line);
    free(full);
    if (req)
        parse_needs(&p->needs, &p->nneeds, req);
    p->npublic = p->nneeds;
    if (priv)
        parse_needs(&p->needs, &p->nneeds, priv);
    return p;
}

/* Every folder of .pc files, in order. */
static struct list folders(void)
{
    static struct list l;
    if (l.n)
        return l;
    const char *lib = getenv("PKG_CONFIG_LIBDIR"), *path = getenv("PKG_CONFIG_PATH");
    const char *from[] = { path ? path : "", lib ? lib : PC_DIRS };
    for (int i = 0; i < 2; i++)
        for (const char *s = from[i]; *s;) {
            size_t n = strcspn(s, ":");
            if (n)
                add(&l, copy(s, n));
            s += n + (s[n] == ':');
        }
    return l;
}

static struct pkg *find(const char *key)
{
    for (struct pkg *p = packages; p; p = p->next)
        if (!strcmp(p->key, key))
            return p;
    struct pkg *p = NULL;
    size_t kl = strlen(key);
    if (kl > 3 && !strcmp(key + kl - 3, ".pc")) {       /* a .pc file by its path */
        FILE *f = fopen(key, "r");
        const char *slash = strrchr(key, '/');
        if (f) {
            char *dir = slash ? copy(key, (size_t)(slash - key)) : strdup(".");
            const char *b = slash ? slash + 1 : key;
            char *name = copy(b, strlen(b) - 3);
            p = parse(f, dir, name);
            p->key = strdup(key);
            fclose(f);
        }
    }
    struct list d = folders();
    for (int i = 0; !p && i < d.n; i++) {
        size_t l = strlen(d.v[i]) + kl + 5;
        char *path = tool_alloc(l);
        snprintf(path, l, "%s/%s.pc", d.v[i], key);
        FILE *f = fopen(path, "r");
        if (f) {
            p = parse(f, d.v[i], key);
            fclose(f);
        }
        free(path);
    }
    if (!p)
        return NULL;
    if (!p->name || !p->version || !p->description) {
        if (print_errors)
            fprintf(stderr, "Package '%s' has no %s: field\n", key,
                    !p->name ? "Name" : !p->version ? "Version" : "Description");
        exit(1);
    }
    p->next = packages;
    packages = p;
    return p;
}

/* The package and all it Requires, each once: order holds each before
   the ones it needs. private_too follows Requires.private as well (its
   cflags always count, its libraries with --static). */
struct walk {
    struct pkg **v;
    int n;
};

static void visit(struct walk *w, struct pkg *p, int private_too)
{
    if (p->seen)
        return;
    p->seen = 1;
    /* backwards, as the list is filled from its end: the private ones
       come out first */
    for (int i = p->npublic - 1; i >= 0; i--)
        visit(w, find(p->needs[i].name), private_too);
    for (int i = p->nneeds - 1; private_too && i >= p->npublic; i--)
        visit(w, find(p->needs[i].name), private_too);
    w->v = tool_grow(w->v, (size_t)(w->n + 1) * sizeof(struct pkg *));
    w->v[w->n++] = p;
}

static struct walk walk(struct pkg **top, int n, int private_too)
{
    struct walk w = { 0 };
    for (struct pkg *p = packages; p; p = p->next)
        p->seen = 0;
    for (int i = n - 1; i >= 0; i--)
        visit(&w, top[i], private_too);
    for (int i = 0; i < w.n / 2; i++) {
        struct pkg *t = w.v[i];
        w.v[i] = w.v[w.n - 1 - i];
        w.v[w.n - 1 - i] = t;
    }
    return w;
}

/* Is all it needs here, in the versions it wants? */
static int check(struct pkg *p)
{
    if (p->seen)
        return 1;
    p->seen = 1;
    for (int i = 0; i < p->nneeds; i++) {
        struct need *x = &p->needs[i];
        struct pkg *q = find(x->name);
        if (!q) {
            if (print_errors)
                fprintf(stderr, "Package '%s', required by '%s', not found\n", x->name, p->key);
            return 0;
        }
        if (!satisfies(q->version, x->op, x->version)) {
            if (print_errors)
                fprintf(stderr, "Package '%s' requires '%s %s %s' but version of %s is %s\n", p->key, x->name,
                        x->op, x->version, x->name, q->version);
            return 0;
        }
        if (!check(q))
            return 0;
    }
    return 1;
}

/* ---- the flags ---- */

enum { F_I = 1, F_COTHER = 2, F_LPATH = 4, F_LOTHER = 8, F_LNAME = 16 };

static int kind_of(const char *s, int libs)
{
    if (!libs)
        return !strncmp(s, "-I", 2) ? F_I : F_COTHER;
    return !strncmp(s, "-L", 2) ? F_LPATH : !strncmp(s, "-l", 2) ? F_LNAME : F_LOTHER;
}

static int is_system(const char *s, int kind)
{
    if (kind == F_I)
        return !getenv("PKG_CONFIG_ALLOW_SYSTEM_CFLAGS") && !strcmp(s, "-I/usr/include");
    if (kind == F_LPATH)
        return !getenv("PKG_CONFIG_ALLOW_SYSTEM_LIBS") && (!strcmp(s, "-L/usr/lib") || !strcmp(s, "-L/lib"));
    return 0;
}

/* Words that take the next one with them: kept as a pair. */
static int takes_next(const char *s)
{
    return !strcmp(s, "-framework") || !strcmp(s, "-isystem") || !strcmp(s, "-idirafter") ||
           !strcmp(s, "-Xlinker") || !strcmp(s, "-include");
}

static void collect(struct list *out, const struct list *in, int libs, int want)
{
    for (int i = 0; i < in->n; i++) {
        char *s = in->v[i];
        int k = kind_of(s, libs);
        char *next = NULL;
        if (((k & (F_I | F_LPATH | F_LNAME)) && !s[2] && i + 1 < in->n)) {      /* "-I dir" */
            next = in->v[++i];
            char *t = tool_alloc(strlen(next) + 3);
            sprintf(t, "%s%s", s, next);
            s = t;
            next = NULL;
        } else if (takes_next(s) && i + 1 < in->n) {
            next = in->v[++i];
        }
        if (!(k & want) || is_system(s, k))
            continue;
        if (next) {
            char *t = tool_alloc(strlen(s) + strlen(next) + 2);
            sprintf(t, "%s\001%s", s, next);                /* one entry until printed */
            s = t;
        }
        add(out, s);
    }
}

/* The flags of these kinds from every package, in order; the same one
   twice in a row is printed once. */
static void print_flags(struct walk w, int libs, int kind, int *first)
{
    struct list l = { 0 };
    for (int i = 0; i < w.n; i++) {
        collect(&l, libs ? &w.v[i]->libs : &w.v[i]->cflags, libs, kind);
        if (libs && is_static)
            collect(&l, &w.v[i]->libs_private, libs, kind);
    }
    for (int i = 0; i < l.n; i++) {
        if (i && !strcmp(l.v[i], l.v[i - 1]))
            continue;
        if (!*first)
            putchar(' ');
        *first = 0;
        for (const char *s = l.v[i]; *s; s++) {
            if (*s == 1) {
                putchar(' ');
                continue;
            }
            if (!isalnum((unsigned char)*s) && (unsigned char)*s < 128 && !strchr("-_./=+:,@%^~$()", *s))
                putchar('\\');
            putchar(*s);
        }
    }
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int list_all(void)
{
    struct list d = folders(), keys = { 0 };
    for (int i = 0; i < d.n; i++) {
        DIR *dir = opendir(d.v[i]);
        struct dirent *e;
        while (dir && (e = readdir(dir))) {
            size_t l = strlen(e->d_name);
            if (l > 3 && !strcmp(e->d_name + l - 3, ".pc"))
                add(&keys, copy(e->d_name, l - 3));
        }
        if (dir)
            closedir(dir);
    }
    if (keys.n)
        qsort(keys.v, (size_t)keys.n, sizeof *keys.v, by_name);
    for (int i = 0; i < keys.n; i++) {
        if (i && !strcmp(keys.v[i], keys.v[i - 1]))
            continue;
        struct pkg *p = find(keys.v[i]);
        if (p)
            printf("%-30s %s - %s\n", p->key, p->name, p->description);
    }
    return 0;
}

static void usage(int status)
{
    fprintf(status ? stderr : stdout,
            "usage: pkg-config [--cflags] [--libs] [--static] package...\n"
            "       pkg-config --exists|--modversion|--variable=NAME package...\n"
            "       pkg-config --atleast-version=V|--exact-version=V|--max-version=V package...\n"
            "       pkg-config --print-requires|--print-variables package... | --list-all\n"
            "a package may name the version it must have: 'zlib >= 1.2'\n");
    exit(status);
}

/* --name=value, or --name value: the value, else NULL. */
static const char *value_of(const char *name, int argc, char **argv, int *i)
{
    size_t l = strlen(name);
    if (strncmp(argv[*i], name, l) || (argv[*i][l] && argv[*i][l] != '='))
        return NULL;
    if (argv[*i][l])
        return argv[*i] + l + 1;
    if (*i + 1 >= argc)
        usage(1);
    return argv[++*i];
}

int main(int argc, char **argv)
{
    int want = 0, exists = 0, modversion = 0, requires = 0, variables = 0, i;
    int errors_on = 0, silence = 0, to_stdout = 0;
    const char *variable = NULL, *op = NULL, *op_version = NULL, *v;
    struct list names = { 0 };
    tool_name = "pkg-config";

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (a[0] != '-') {
            add(&names, argv[i]);
        } else if (!strcmp(a, "--cflags")) {
            want |= F_I | F_COTHER;
        } else if (!strcmp(a, "--cflags-only-I")) {
            want |= F_I;
        } else if (!strcmp(a, "--cflags-only-other")) {
            want |= F_COTHER;
        } else if (!strcmp(a, "--libs")) {
            want |= F_LPATH | F_LOTHER | F_LNAME;
        } else if (!strcmp(a, "--libs-only-l")) {
            want |= F_LNAME;
        } else if (!strcmp(a, "--libs-only-L")) {
            want |= F_LPATH;
        } else if (!strcmp(a, "--libs-only-other")) {
            want |= F_LOTHER;
        } else if (!strcmp(a, "--exists")) {
            exists = 1;
        } else if (!strcmp(a, "--modversion")) {
            modversion = 1;
        } else if (!strcmp(a, "--print-requires")) {
            requires = 1;
        } else if (!strcmp(a, "--print-variables")) {
            variables = 1;
        } else if (!strcmp(a, "--static")) {
            is_static = 1;
        } else if (!strcmp(a, "--print-errors")) {
            errors_on = 1;
        } else if (!strcmp(a, "--silence-errors")) {
            silence = 1;
        } else if (!strcmp(a, "--errors-to-stdout")) {
            to_stdout = 1;
        } else if (!strcmp(a, "--short-errors") || !strcmp(a, "--shared") || !strcmp(a, "--keep-system-cflags") ||
                   !strcmp(a, "--keep-system-libs")) {
            if (!strncmp(a, "--keep", 6))
                setenv(a[14] == 'c' ? "PKG_CONFIG_ALLOW_SYSTEM_CFLAGS" : "PKG_CONFIG_ALLOW_SYSTEM_LIBS", "1", 1);
        } else if (!strcmp(a, "--version")) {
            puts("0.29.2");         /* the one whose options these are */
            return 0;
        } else if (!strcmp(a, "--list-all")) {
            return list_all();
        } else if (!strcmp(a, "--help")) {
            usage(0);
        } else if ((v = value_of("--atleast-pkgconfig-version", argc, argv, &i))) {
            return compare("0.29.2", v) < 0;
        } else if ((v = value_of("--variable", argc, argv, &i))) {
            variable = v;
        } else if ((v = value_of("--define-variable", argc, argv, &i))) {
            const char *eq = strchr(v, '=');
            if (!eq)
                usage(1);
            set(&defines, copy(v, (size_t)(eq - v)), eq + 1);
        } else if ((v = value_of("--atleast-version", argc, argv, &i))) {
            op = ">=", op_version = v, exists = 1;
        } else if ((v = value_of("--exact-version", argc, argv, &i))) {
            op = "=", op_version = v, exists = 1;
        } else if ((v = value_of("--max-version", argc, argv, &i))) {
            op = "<=", op_version = v, exists = 1;
        } else {
            fprintf(stderr, "Unknown option %s\n", a);
            return 1;
        }
    }
    if (to_stdout)
        dup2(1, 2);
    /* --exists and the version questions answer by the status alone. */
    print_errors = !silence && (errors_on || !exists);

    /* The packages may come as one word or several: "zlib >= 1.2". */
    char *all = strdup("");
    for (i = 0; i < names.n; i++) {
        size_t l = strlen(all);
        all = tool_grow(all, l + strlen(names.v[i]) + 2);
        sprintf(all + l, "%s ", names.v[i]);
    }
    struct need *needs = NULL;
    int n = 0;
    parse_needs(&needs, &n, all);
    if (!n) {
        fprintf(stderr, "Must specify package names on the command line\n");
        return 1;
    }

    struct pkg **top = tool_alloc((size_t)n * sizeof *top);
    int bad = 0;
    for (i = 0; i < n; i++) {
        top[i] = find(needs[i].name);
        if (!top[i]) {
            if (print_errors)
                fprintf(stderr, "Package %s was not found in the pkg-config search path.\n"
                                "Perhaps you should add the directory containing `%s.pc'\n"
                                "to the PKG_CONFIG_PATH environment variable\n"
                                "No package '%s' found\n", needs[i].name, needs[i].name, needs[i].name);
            bad = 1;
        } else if (!satisfies(top[i]->version, needs[i].op, needs[i].version)) {
            if (print_errors)
                fprintf(stderr, "Requested '%s %s %s' but version of %s is %s\n", needs[i].name, needs[i].op,
                        needs[i].version, top[i]->name, top[i]->version);
            bad = 1;
        }
    }
    if (bad)
        return 1;
    for (i = 0; i < n; i++)
        if (!check(top[i]))
            return 1;
    if (op)
        for (i = 0; i < n; i++)
            if (!satisfies(top[i]->version, op, op_version))
                return 1;

    if (modversion)
        for (i = 0; i < n; i++)
            puts(top[i]->version);
    if (requires)
        for (i = 0; i < n; i++)
            for (int k = 0; k < top[i]->npublic; k++) {
                struct need *x = &top[i]->needs[k];
                printf(*x->op ? "%s %s %s\n" : "%s\n", x->name, x->op, x->version);
            }
    if (variables)
        for (i = 0; i < n; i++)
            for (struct var *x = top[i]->vars; x; x = x->next)
                puts(x->name);
    if (variable) {
        for (i = 0; i < n; i++) {
            v = get(defines, variable, strlen(variable));
            if (!v)
                v = get(top[i]->vars, variable, strlen(variable));
            printf("%s%s", i ? " " : "", v ? v : "");
        }
        putchar('\n');
    }
    if (want) {
        int first = 1;
        static const int order[] = { F_COTHER, F_I, F_LPATH, F_LOTHER | F_LNAME };
        struct walk c = walk(top, n, 1), l = walk(top, n, is_static);
        for (i = 0; i < 4; i++)
            if (want & order[i])
                print_flags(order[i] >= F_LPATH ? l : c, order[i] >= F_LPATH, want & order[i], &first);
        putchar('\n');
    }
    return fflush(stdout) != 0;
}
