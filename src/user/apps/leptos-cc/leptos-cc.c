/*
 * leptos-cc - compile and link a C program on LeptOS (also /bin/cc).
 *
 *   leptos-cc -o hello hello.c                 a program
 *   leptos-cc -O2 -Wall -o paint main.c draw.c -lgfx
 *   leptos-cc -c util.c                        an object file only
 *   leptos-cc -shared -o lib/lua/vec.so vec.c  a shared object: a Lua C module
 *   leptos-cc -shared -o lib/libgreet.so greet.c   a library of a pack's own
 *   leptos-cc -o bin/hello main.c lib/libgreet.so  a program that needs it
 *
 * The devkit's leptos-cc (src/devkit/bin/leptos-cc.in) takes the same
 * options on another machine, with gcc and ld; here TinyCC (/bin/tcc) does
 * the work, and a makefile written for one runs with the other. What this
 * program adds to tcc:
 *
 *  - Every LeptOS library is linked "as needed": the program records those
 *    it uses, without -l. TinyCC knows no --as-needed, so the symbols of
 *    the objects, archives and libraries are read here (lib/objfile.h).
 *  - -lm, -lpthread, -ldl, -lrt and -lSDL2main are nothing: libc.so has
 *    them. SDL 2's headers are searched too ("SDL.h" as well as
 *    <SDL2/SDL.h>).
 *  - A pack's own library linked to gets the program RUNPATH
 *    $ORIGIN/../lib, a library $ORIGIN, unless -Wl,-rpath gives another;
 *    a shared object is called by its file's name (soname). ld.so follows
 *    it only inside an installed pack (docs/shared_libraries.md): elsewhere
 *    such a program says that it cannot open the library.
 *  - gcc's and ld's options TinyCC does not know: -MT, -MQ, -iquote,
 *    -Wl,--gc-sections and so on are done here, or left out where they
 *    only ask for smaller or faster code.
 *  - A long list of files or options ("@list") reaches tcc as a file too:
 *    a LeptOS command line holds 64 words, and 4096 bytes together with
 *    the environment.
 *
 * -Werror is left out too: TinyCC warns of other things than the gcc a
 * makefile was written with. -S and -m32 cannot be done, and say so.
 *
 * Environment: TCC (default /bin/tcc), TMPDIR (default /tmp).
 */

#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "argfile.h"
#include "objfile.h"
#include "tool.h"

/* The libraries, each before the ones it needs: SHLIB_LINK_ORDER of
   mk/libversions.mk (app.mk). */
#ifndef LINK_ORDER
#error LINK_ORDER is given by app.mk
#endif
#ifndef SYS_LIB                         /* (other places in the host's tests) */
#define SYS_LIB "/lib"
#define SYS_LIB2 "/usr/lib"
#define LIBTCC1 "/usr/lib/tcc/libtcc1.a"
#define SDL_INCLUDE "/usr/include/SDL2"
#endif
#define LOCAL_LIB "/usr/local/lib"      /* what "devkit install --system" put there */
#define LOCAL_INCLUDE "/usr/local/include"

extern char **environ;

struct list {
    char **v;
    int n;
};

static void add(struct list *l, const char *s)
{
    argfile_add(&l->v, &l->n, (char *)s);
}

static void add_all(struct list *l, const struct list *m)
{
    for (int i = 0; i < m->n; i++)
        add(l, m->v[i]);
}

static char *join(const char *a, const char *b, const char *c)
{
    size_t n = strlen(a) + strlen(b) + strlen(c) + 1;
    char *s = tool_alloc(n);
    snprintf(s, n, "%s%s%s", a, b, c);
    return s;
}

static void fail(const char *what, const char *why)
{
    fprintf(stderr, "leptos-cc: %s%s%s\n", what, why ? ": " : "", why ? why : "");
    exit(1);
}

static void note(const char *what)
{
    fprintf(stderr, "leptos-cc: note: %s\n", what);
}

static int starts(const char *s, const char *with)
{
    return !strncmp(s, with, strlen(with));
}

static int ends(const char *s, const char *with)
{
    size_t a = strlen(s), b = strlen(with);
    return a > b && !strcmp(s + a - b, with);
}

static const char *base(const char *path)
{
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

/* "dir/util.c" -> "util" */
static char *stem(const char *path)
{
    char *s = strdup(base(path)), *dot = strrchr(s, '.');
    if (dot && dot != s)
        *dot = 0;
    return s;
}

/* ---- temporary files, gone at the end also when stopped ---- */

static char *tmp_dir;
static struct list tmp_files;
static volatile sig_atomic_t stopped;

static void clean(void)
{
    for (int i = 0; i < tmp_files.n; i++)
        unlink(tmp_files.v[i]);
    if (tmp_dir)
        rmdir(tmp_dir);
}

static void on_signal(int sig)
{
    stopped = sig;                      /* tcc ends by it as well: run() sees */
}

static const char *tmp_file(const char *name, const char *ext)
{
    static int count;
    char num[16];
    if (!tmp_dir) {
        const char *t = getenv("TMPDIR");
        char *d = join(t && *t ? t : "/tmp", "/leptos-cc-XXXXXX", "");
        if (!mkdtemp(d))
            fail(d, strerror(errno));
        tmp_dir = d;
        atexit(clean);
        signal(SIGINT, on_signal);
        signal(SIGTERM, on_signal);
        signal(SIGHUP, on_signal);
    }
    snprintf(num, sizeof num, "/%d-", ++count);
    char *s = join(tmp_dir, num, join(name, ext, ""));
    add(&tmp_files, s);
    return s;
}

static int show;                        /* -v: the commands run */

/* tcc's own "@file", each word quoted as its dynarray_split() reads it. */
static struct list in_a_file(const struct list *args)
{
    struct list l = { 0 };
    const char *name = tmp_file("args", "");
    FILE *f = fopen(name, "w");
    if (!f)
        fail(name, strerror(errno));
    for (int i = 1; i < args->n; i++) {
        putc('"', f);
        for (const char *s = args->v[i]; *s; s++) {
            if (*s == '"' || *s == '\\')
                putc('\\', f);
            putc(*s, f);
        }
        fputs("\"\n", f);
    }
    int bad = ferror(f);
    if (fclose(f) || bad)
        fail(name, "cannot be written");
    add(&l, args->v[0]);
    add(&l, join("@", name, ""));
    return l;
}

static void run(const struct list *args)
{
    size_t bytes = 0;
    struct list shorter;
    pid_t pid;
    int st;
    if (show) {
        for (int i = 0; i < args->n; i++)
            fprintf(stderr, " %s", args->v[i]);
        fputc('\n', stderr);
    }
    for (int i = 0; i < args->n; i++)
        bytes += strlen(args->v[i]) + 1;
    if (bytes > 1500 || args->n > 50) {
        shorter = in_a_file(args);
        args = &shorter;
    }
    fflush(NULL);
    int e = posix_spawn(&pid, args->v[0], NULL, NULL, args->v, environ);
    if (e)
        fail(args->v[0], strerror(e));
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            fail("waitpid", strerror(errno));
    if (stopped) {
        clean();
        signal(stopped, SIG_DFL);
        raise(stopped);
    }
    if (WIFSIGNALED(st)) {
        fprintf(stderr, "leptos-cc: %s ended by signal %d\n", args->v[0], WTERMSIG(st));
        exit(1);
    }
    if (WEXITSTATUS(st))
        exit(WEXITSTATUS(st));
}

/* ---- the symbols: which libraries are needed ---- */

enum state { S_NONE, S_WEAK, S_WANTED, S_DEFINED };

struct symbol {
    char *name;
    enum state state;
};
static struct symbol *table;            /* open addressing, a power of two */
static size_t table_size, table_used;

static struct symbol *lookup(const char *name, int make)
{
    if (make && table_used * 2 >= table_size) {
        struct symbol *old = table;
        size_t n = table_size;
        table_size = n ? n * 2 : 4096;
        table = tool_alloc(table_size * sizeof *table);
        memset(table, 0, table_size * sizeof *table);
        table_used = 0;
        for (size_t i = 0; i < n; i++)
            if (old[i].name) {
                struct symbol *s = lookup(old[i].name, 1);
                free(s->name);
                *s = old[i];
            }
        free(old);
    }
    if (!table_size)
        return NULL;
    uint32_t h = 2166136261u;
    for (const char *p = name; *p; p++)
        h = (h ^ (uint8_t)*p) * 16777619u;
    size_t i = h & (table_size - 1);
    while (table[i].name) {
        if (!strcmp(table[i].name, name))
            return &table[i];
        i = (i + 1) & (table_size - 1);
    }
    if (!make)
        return NULL;
    table[i].name = strdup(name);
    if (!table[i].name)
        fail("out of memory", NULL);
    table[i].state = S_NONE;
    table_used++;
    return &table[i];
}

/* An object file's symbols, or an own library's (ctx: what it asks for is
   its own affair, it names its libraries itself). */
static void take(void *ctx, const char *name, enum obj_kind kind)
{
    if (ctx && kind != OBJ_DEFINED)
        return;
    enum state want = kind == OBJ_DEFINED ? S_DEFINED : kind == OBJ_UNDEFINED ? S_WANTED : S_WEAK;
    struct symbol *s = lookup(name, 1);
    if (want > s->state)
        s->state = want;
}

static void is_wanted(void *ctx, const char *name, enum obj_kind kind)
{
    struct symbol *s = kind == OBJ_DEFINED ? lookup(name, 0) : NULL;
    if (s && s->state == S_WANTED)
        *(int *)ctx = 1;
}

/* A system library has it: found. */
static void resolve(void *ctx, const char *name, enum obj_kind kind)
{
    struct symbol *s = kind == OBJ_DEFINED ? lookup(name, 0) : NULL;
    if (s && s->state == S_WANTED) {
        s->state = S_DEFINED;
        *(int *)ctx = 1;
    }
}

struct file {
    uint8_t *d;
    size_t n;
};

static struct file read_file(const char *path)
{
    struct file f = { 0 };
    struct stat st;
    FILE *h = fopen(path, "rb");
    if (!h || fstat(fileno(h), &st) != 0)
        fail(path, strerror(errno));
    f.d = tool_alloc((size_t)st.st_size);
    f.n = fread(f.d, 1, (size_t)st.st_size, h);
    fclose(h);
    return f;
}

struct archive {
    struct ar_member *m;
    char *taken;
    int n;
};
static struct archive *archives;
static int narchives;

static void take_archive(const char *path, struct file f, int whole)
{
    struct ar_reader r;
    struct archive a = { 0 };
    struct ar_member m;
    int k;
    if (!ar_begin(&r, f.d, f.n))
        return;                         /* tcc will say what it is */
    while ((k = ar_next(&r, &m)) > 0) {
        a.m = tool_grow(a.m, (size_t)(a.n + 1) * sizeof *a.m);
        a.m[a.n++] = m;
    }
    if (k < 0)
        fail(path, "a damaged archive");
    a.taken = tool_alloc((size_t)a.n);
    memset(a.taken, whole, (size_t)a.n);
    for (int i = 0; whole && i < a.n; i++)
        obj_symbols(a.m[i].data, a.m[i].size, 0, take, NULL);
    archives = tool_grow(archives, (size_t)(narchives + 1) * sizeof *archives);
    archives[narchives++] = a;
}

/* The members of archives the program pulls in, until no more do. */
static void pull_members(void)
{
    int more;
    do {
        more = 0;
        for (int i = 0; i < narchives; i++)
            for (int k = 0; k < archives[i].n; k++) {
                struct ar_member *m = &archives[i].m[k];
                int need = 0;
                if (archives[i].taken[k])
                    continue;
                obj_symbols(m->data, m->size, 0, is_wanted, &need);
                if (!need)
                    continue;
                obj_symbols(m->data, m->size, 0, take, NULL);
                archives[i].taken[k] = 1;
                more = 1;
            }
    } while (more);
}

/* ---- the command line ---- */

enum { IN_SOURCE, IN_OBJECT, IN_LIB, IN_FLAG };     /* IN_FLAG: --whole-archive */
struct input {
    int kind;
    const char *s;                      /* a path, a library's name, a flag */
    const char *object;                 /* what a source was compiled to */
};
static struct input *inputs;
static int ninputs;

static struct list cflags, lib_dirs, ldflags, rpaths, dep_targets;
static const char *soname, *dep_file, *std_flag, *language;
static int deps, just_deps;             /* -MD/-MMD, -M/-MM given */

static void input(int kind, const char *s)
{
    inputs = tool_grow(inputs, (size_t)(ninputs + 1) * sizeof *inputs);
    inputs[ninputs++] = (struct input){ kind, s, NULL };
}

static int is_system_lib(const char *name)
{
    char *order = strdup(LINK_ORDER);
    int found = 0;
    for (char *w = strtok(order, " "); w && !found; w = strtok(NULL, " "))
        found = !strcmp(w, name);
    free(order);
    return found;
}

static void library(const char *name)
{
    static const char *const in_libc[] = { "m", "pthread", "dl", "rt", "SDL2main", "c" };
    for (size_t i = 0; i < sizeof in_libc / sizeof in_libc[0]; i++)
        if (!strcmp(name, in_libc[i]))
            return;
    input(IN_LIB, name);
}

/* gcc's escapes for -MQ: what make would read as something else. */
static char *make_quoted(const char *s)
{
    char *q = tool_alloc(strlen(s) * 2 + 1), *p = q;
    for (; *s; s++) {
        if (*s == '$')
            *p++ = '$';
        else if (*s == ' ' || *s == '\t' || *s == '#')
            *p++ = '\\';
        *p++ = *s;
    }
    *p = 0;
    return q;
}

/* ld's options (-Wl,a,b -Xlinker c), all in one list. */
static void linker_options(const struct list *l)
{
    /* About the file's layout, or warnings: nothing TinyCC could do. */
    static const char *const ignored[] = {
        "as-needed", "no-as-needed", "gc-sections", "no-gc-sections", "print-gc-sections", "no-undefined",
        "strip-all", "strip-debug", "sort-common", "enable-new-dtags", "disable-new-dtags", "relax", "no-relax",
        "fatal-warnings", "no-fatal-warnings", "allow-shlib-undefined", "no-allow-shlib-undefined",
        "eh-frame-hdr", "no-copy-dt-needed-entries", "copy-dt-needed-entries", "allow-multiple-definition",
        "s", "S", "x", "X", "pie", "no-pie", "O0", "O1", "O2", "O3", NULL,
    };
    static int group = -1;              /* where --start-group was: an earlier call */
    for (int i = 0; i < l->n; i++) {
        const char *a = l->v[i], *o = a + 1, *eq, *v = NULL;
        if (a[0] != '-') {
            input(IN_OBJECT, a);
            continue;
        }
        if (*o == '-')
            o++;
        eq = strchr(o, '=');
        size_t n = eq ? (size_t)(eq - o) : strlen(o);
        int skip = 0;
        for (int k = 0; ignored[k] && !skip; k++)
            skip = !strcmp(o, ignored[k]);
        if (skip || starts(o, "hash-style") || starts(o, "build-id") || starts(o, "warn-") ||
            starts(o, "no-warn-") || starts(o, "compress-debug") || starts(o, "sort-section"))
            continue;
#define IS(name) (n == sizeof(name) - 1 && !memcmp(o, name, n))
        if (IS("start-group") || IS("(")) {
            group = ninputs;
            continue;
        }
        if (IS("end-group") || IS(")")) {
            /* Libraries that need each other: named twice, TinyCC looks
               through each once, in order. */
            int end = ninputs;
            for (int k = group; group >= 0 && k < end; k++)
                if (inputs[k].kind != IN_SOURCE && !ends(inputs[k].s, ".o"))
                    input(inputs[k].kind, inputs[k].s);
            group = -1;
            continue;
        }
        if (IS("whole-archive") || IS("no-whole-archive")) {
            input(IN_FLAG, IS("whole-archive") ? "-Wl,-whole-archive" : "-Wl,-no-whole-archive");
            continue;
        }
        if (IS("export-dynamic") || IS("E")) {
            add(&ldflags, "-rdynamic");
            continue;
        }
        if (*o == 'L' && o[1] && o[-1] == '-' && a[1] != '-') {
            add(&lib_dirs, o + 1);
            continue;
        }
        if (*o == 'l' && o[1] && a[1] != '-') {
            library(o + 1);
            continue;
        }
        if (*o == 'z' && o[1] && a[1] != '-')       /* -znow */
            continue;
        /* the ones with a value: -rpath=X, or -rpath X */
        int known = IS("rpath") || IS("R") || IS("soname") || IS("h") || IS("z") || IS("Map") || IS("rpath-link") ||
                    IS("version-script") || IS("dynamic-list");
        if (known && !(v = eq ? eq + 1 : i + 1 < l->n ? l->v[++i] : NULL))
            fail(a, "a value is missing");
        if (IS("rpath") || IS("R"))
            add(&rpaths, v);
        else if (IS("soname") || IS("h"))
            soname = v;
        else if (IS("version-script"))
            note("--version-script left out: every global symbol is exported");
        else if (!known)
            add(&ldflags, join("-Wl,", a, ""));     /* TinyCC's own, or it says no */
#undef IS
    }
}

/* ---- compiling ---- */

/* The dependency file tcc wrote names its output as the target; -MT (and
   a link, which names the program) wants another. */
static void write_deps(const char *from, const char *old, const char *to)
{
    struct file f = read_file(from);
    size_t n = strlen(old);
    FILE *o = !strcmp(to, "-") ? stdout : fopen(to, "wb");
    if (!o)
        fail(to, strerror(errno));
    if (f.n > n && !memcmp(f.d, old, n) && f.d[n] == ':') {
        for (int i = 0; i < dep_targets.n; i++)
            fprintf(o, "%s%s", i ? " " : "", dep_targets.v[i]);
    } else {
        n = 0;
    }
    fwrite(f.d + n, 1, f.n - n, o);
    if (o == stdout ? fflush(o) != 0 : fclose(o) != 0)
        fail(to, strerror(errno));
}

static void begin(struct list *a)
{
    const char *tcc = getenv("TCC");
    memset(a, 0, sizeof *a);
    add(a, tcc && *tcc ? tcc : "/bin/tcc");
}

/* One source to one output. mode is -c, -E or NULL (-M alone). */
static void compile(const char *src, const char *mode, const char *out)
{
    struct list a;
    const char *deps_to = NULL, *deps_tmp = NULL;
    begin(&a);
    add(&a, std_flag ? std_flag : "-std=gnu11");
    add_all(&a, &cflags);
    add(&a, "-D_POSIX_TIMERS=200809L");
    add(&a, "-D_POSIX_MONOTONIC_CLOCK=200809L");
    add(&a, "-isystem");
    add(&a, SDL_INCLUDE);
    add(&a, "-isystem");
    add(&a, LOCAL_INCLUDE);
    if (mode)
        add(&a, mode);
    if (deps) {
        deps_to = dep_file ? dep_file : just_deps ? "-" : NULL;
        if (!deps_to) {                 /* x.o: x.d */
            char *s = strdup(out), *dot = strrchr(s, '.'), *slash = strrchr(s, '/');
            if (dot && (!slash || dot > slash))
                *dot = 0;
            deps_to = join(s, ".d", "");
        }
        if (dep_targets.n)
            deps_tmp = tmp_file("deps", ".d");
        add(&a, "-MF");
        add(&a, deps_tmp ? deps_tmp : deps_to);
    }
    if (just_deps)                      /* no file comes out: out names the target */
        add(&a, "-c");
    if (out) {
        add(&a, "-o");
        add(&a, out);
    }
    if (language) {
        add(&a, "-x");
        add(&a, language);
    }
    add(&a, src);
    run(&a);
    if (deps_tmp)
        write_deps(deps_tmp, out, deps_to);
}

/* ---- linking ---- */

/* -lname: lib<name>.so or .a in the -L folders, then the system's. */
static const char *find_library(const char *name)
{
    static const char *const sys[] = { LOCAL_LIB, SYS_LIB2, SYS_LIB };
    static const char *const ext[] = { ".so", ".a" };
    struct stat st;
    for (int i = 0; i < lib_dirs.n + 3; i++)
        for (int k = 0; k < 2; k++) {
            char *p = join(i < lib_dirs.n ? lib_dirs.v[i] : sys[i - lib_dirs.n], "/lib", join(name, ext[k], ""));
            if (stat(p, &st) == 0)
                return p;
            free(p);
        }
    fprintf(stderr, "leptos-cc: cannot find -l%s\n", name);
    exit(1);
}

static void link_all(const char *out, int shared, int nostdlib)
{
    struct list a;
    int own = 0, whole = 0;
    begin(&a);
    if (shared)
        add(&a, "-shared");
    add(&a, "-o");
    add(&a, out);
    add_all(&a, &ldflags);

    for (int i = 0; i < ninputs; i++) {
        struct input *in = &inputs[i];
        const char *path = in->kind == IN_SOURCE ? in->object : in->kind == IN_LIB ? find_library(in->s) : in->s;
        if (in->kind == IN_FLAG) {
            whole = !strcmp(path, "-Wl,-whole-archive") ? 1 : !strcmp(path, "-Wl,-no-whole-archive") ? 0 : whole;
            add(&a, path);
            continue;
        }
        struct file f = read_file(path);
        int type = obj_type(f.d, f.n);
        if (type == 1) {
            obj_symbols(f.d, f.n, 0, take, NULL);
        } else if (type == 3) {
            obj_symbols(f.d, f.n, 1, take, "");
            own |= in->kind != IN_LIB || !is_system_lib(in->s);
        } else {
            take_archive(path, f, whole);
        }
        add(&a, path);
    }
    if (!nostdlib) {
        if (whole)
            add(&a, "-Wl,-no-whole-archive");
        /* TinyCC's helpers come before a library that has some too. */
        struct stat st;
        if (stat(LIBTCC1, &st) == 0)
            take_archive(LIBTCC1, read_file(LIBTCC1), 0);
    }
    pull_members();

    char *order = strdup(LINK_ORDER);
    for (char *w = strtok(order, " "); w && !nostdlib; w = strtok(NULL, " ")) {
        char *path = join(SYS_LIB "/lib", w, ".so");
        struct stat st;
        int need = 0;
        if (!strcmp(w, "c") || stat(path, &st) != 0)
            continue;                   /* tcc adds -lc, last */
        struct file f = read_file(path);
        obj_symbols(f.d, f.n, 1, resolve, &need);
        free(f.d);
        if (need)
            add(&a, path);
    }
    if (nostdlib)
        add(&a, "-nostdlib");

    if (own && !rpaths.n)
        add(&rpaths, shared ? "$ORIGIN" : "$ORIGIN/../lib");
    if (rpaths.n) {
        add(&a, "-Wl,-enable-new-dtags");
        for (int i = 0; i < rpaths.n; i++)
            add(&a, join("-Wl,-rpath=", rpaths.v[i], ""));
    }
    if (shared) {
        add(&a, "-soname");
        add(&a, soname ? soname : base(out));
    }
    run(&a);
}

/* ---- */

static void usage(void)
{
    fprintf(stderr, "usage: leptos-cc [gcc options] [-c] [-o out] file.c... [-lname...]\n");
    exit(2);
}

/* The value of an option: the rest of the word, else the next one. */
static const char *value(int argc, char **argv, int *i, size_t len)
{
    if (argv[*i][len])
        return argv[*i] + len;
    if (*i + 1 >= argc)
        fail(argv[*i], "a value is missing");
    return argv[++*i];
}

int main(int argc, char **argv)
{
    static const char *const ignored[] = {
        "-pthread", "-pipe", "-ansi", "-pedantic", "-pedantic-errors", "-s", "-pie", "-no-pie", "-static-libgcc",
        "-Werror", "-Winvalid-pch", "-m64", "-Qunused-arguments", "-Bsymbolic", NULL,
    };
    const char *out = NULL, *mode = NULL;
    int shared = 0, relocatable = 0, nostdlib = 0, sources = 0;
    struct list ld = { 0 };
    tool_name = "leptos-cc";
    argfile_expand(&argc, &argv);

    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        int skip = 0;
        for (int k = 0; ignored[k] && !skip; k++)
            skip = !strcmp(a, ignored[k]);
        /* ld's options read in place: files among them keep their order */
        if (ld.n && !starts(a, "-Wl,") && strcmp(a, "-Xlinker")) {
            linker_options(&ld);
            ld.n = 0;
        }
        if (skip || starts(a, "-Werror=")) {
            continue;
        } else if (a[0] != '-' || !a[1]) {
            if (!a[1] || ends(a, ".c") || ends(a, ".S") || ends(a, ".s") || ends(a, ".i") || language) {
                input(IN_SOURCE, a);
                sources++;
            } else if (ends(a, ".o") || ends(a, ".a") || ends(a, ".obj") || ends(a, ".so") || strstr(base(a), ".so.")) {
                input(IN_OBJECT, a);
            } else {
                fprintf(stderr, "leptos-cc: what is '%s'? (a .c, .S, .o, .a or .so file, or an option)\n", a);
                return 2;
            }
        } else if (starts(a, "-Wl,")) {
            char *s = strdup(a + 4);
            for (char *w = s, *c; w; w = c) {
                if ((c = strchr(w, ',')))
                    *c++ = 0;
                add(&ld, w);
            }
        } else if (!strcmp(a, "-Xlinker")) {
            add(&ld, value(argc, argv, &i, 8));
        } else if (!strcmp(a, "-c")) {
            if (!mode)
                mode = "-c";
        } else if (!strcmp(a, "-E")) {
            mode = "-E";
        } else if (!strcmp(a, "-S")) {
            fail("-S", "TinyCC makes object files, no assembly");
        } else if (!strcmp(a, "-m32") || !strcmp(a, "-mx32")) {
            fail(a, "LeptOS's programs are 64-bit");
        } else if (!strcmp(a, "-static")) {
            note("-static left out: LeptOS's own libraries are always the shared ones");
        } else if (!strcmp(a, "-shared")) {
            shared = 1;
        } else if (!strcmp(a, "-soname")) {
            soname = value(argc, argv, &i, 7);
        } else if (!strcmp(a, "-r")) {
            relocatable = 1;
        } else if (!strcmp(a, "-rdynamic")) {
            add(&ldflags, a);
        } else if (!strcmp(a, "-nostdlib")) {
            nostdlib = 1;
        } else if (!strcmp(a, "-M") || !strcmp(a, "-MM")) {
            deps = just_deps = 1;
            add(&cflags, a);
        } else if (!strcmp(a, "-MD") || !strcmp(a, "-MMD")) {
            deps = 1;
            add(&cflags, a);
        } else if (!strcmp(a, "-MP")) {
            add(&cflags, a);
        } else if (starts(a, "-MF")) {
            dep_file = value(argc, argv, &i, 3);
        } else if (starts(a, "-MT")) {
            add(&dep_targets, value(argc, argv, &i, 3));
        } else if (starts(a, "-MQ")) {
            add(&dep_targets, make_quoted(value(argc, argv, &i, 3)));
        } else if (starts(a, "-iquote")) {
            add(&cflags, join("-I", value(argc, argv, &i, 7), ""));
        } else if (starts(a, "-idirafter") || starts(a, "-isystem")) {
            add(&cflags, "-isystem");
            add(&cflags, value(argc, argv, &i, a[2] == 'd' ? 10 : 8));
        } else if (starts(a, "-include") || starts(a, "-imacros")) {
            add(&cflags, "-include");
            add(&cflags, value(argc, argv, &i, 8));
        } else if (starts(a, "-std=")) {
            /* TinyCC knows C99 and C11; C17 is C11 with its mistakes mended. */
            const char *s = a + 5;
            std_flag = strstr(s, "99") || strstr(s, "89") || strstr(s, "90") ? "-std=c99" : "-std=c11";
        } else if (!strcmp(a, "-v")) {
            show = 1;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
            usage();
        } else if (!strcmp(a, "-dumpmachine")) {
            puts("x86_64-leptos");
            return 0;
        } else if (!strcmp(a, "-print-libgcc-file-name")) {
            puts(LIBTCC1);
            return 0;
        } else if (!strcmp(a, "--version") || !strcmp(a, "-dumpversion") || !strcmp(a, "-dumpfullversion")) {
            struct list v;
            begin(&v);
            add(&v, a[1] == '-' ? "-v" : "-dumpversion");
            run(&v);
            return 0;
        } else if (a[1] == 'o') {
            out = value(argc, argv, &i, 2);
        } else if (a[1] == 'x') {
            language = value(argc, argv, &i, 2);
            if (!strcmp(language, "none"))
                language = NULL;
            else if (strcmp(language, "c") && strcmp(language, "assembler-with-cpp") && strcmp(language, "assembler"))
                fail(language, "TinyCC compiles C and assembly only");
        } else if (a[1] == 'l') {
            library(value(argc, argv, &i, 2));
        } else if (a[1] == 'L') {
            add(&lib_dirs, value(argc, argv, &i, 2));
        } else if (a[1] == 'I' || a[1] == 'D' || a[1] == 'U') {
            char c[3] = { '-', a[1], 0 };
            add(&cflags, join(c, value(argc, argv, &i, 2), ""));
        } else {
            add(&cflags, a);            /* -O2, -g, -Wall, -fPIC: TinyCC takes them */
        }
    }
    if (ld.n)
        linker_options(&ld);
    if (!ninputs)
        usage();
    if (just_deps)
        mode = NULL;

    if (mode || just_deps) {
        if (!sources)
            fail("no source file to compile", NULL);
        if (out && !just_deps && sources > 1)
            fail("-c -o takes one source file", NULL);
        for (int i = 0; i < ninputs; i++) {
            if (inputs[i].kind != IN_SOURCE)
                continue;
            const char *o = join(stem(inputs[i].s), ".o", "");
            if (just_deps && out && !dep_file)
                dep_file = out;         /* gcc -M -o file */
            compile(inputs[i].s, mode, just_deps ? o : out ? out : !strcmp(mode, "-c") ? o : NULL);
        }
        return 0;
    }

    if (!out)
        out = "a.out";
    for (int i = 0; i < ninputs; i++) {
        if (inputs[i].kind != IN_SOURCE)
            continue;
        char *name = stem(inputs[i].s);
        inputs[i].object = tmp_file(name, ".o");
        if (deps) {                     /* gcc's names: prog-main.d, the program the target */
            const char *slash = strrchr(out, '/');
            char *dir = slash ? strdup(out) : NULL;
            if (dir)
                dir[slash - out + 1] = 0;
            if (!dep_targets.n)
                add(&dep_targets, out);
            const char *given = dep_file;
            if (!given)
                dep_file = join(dir ? dir : "", join(stem(out), "-", name), ".d");
            compile(inputs[i].s, "-c", inputs[i].object);
            dep_file = given;
        } else {
            compile(inputs[i].s, "-c", inputs[i].object);
        }
    }
    if (relocatable) {
        struct list a;
        begin(&a);
        add(&a, "-r");
        add(&a, "-o");
        add(&a, out);
        for (int i = 0; i < ninputs; i++)
            if (inputs[i].kind != IN_LIB)
                add(&a, inputs[i].object ? inputs[i].object : inputs[i].s);
        run(&a);
        return 0;
    }
    link_all(out, shared, nostdlib);
    return 0;
}
