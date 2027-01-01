/*
 * sh: variables (see sh.h).
 *
 * The shell keeps its own table rather than using setenv: a variable is
 * only passed to programs once it is exported, and "X=1 prog" gives prog
 * an X without the shell keeping it. The table starts as a copy of the
 * environment the shell got, all of it exported.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sh.h"

struct var {
    char *name;
    char *value;
    int exported;
};

static struct var *vars;
static int nvars, cap;

int var_name_len(const char *s)
{
    if (!(isalpha((unsigned char)s[0]) || s[0] == '_'))
        return 0;
    int n = 1;
    while (isalnum((unsigned char)s[n]) || s[n] == '_')
        n++;
    return n;
}

static struct var *find(const char *name, size_t nlen)
{
    for (int i = 0; i < nvars; i++)
        if (strlen(vars[i].name) == nlen && !memcmp(vars[i].name, name, nlen))
            return &vars[i];
    return NULL;
}

const char *var_get(const char *name)
{
    struct var *v = find(name, strlen(name));
    return v ? v->value : NULL;
}

void var_setn(const char *name, size_t nlen, const char *value)
{
    struct var *v = find(name, nlen);
    if (!v) {
        if (nvars == cap) {
            cap = cap ? cap * 2 : 32;
            vars = xrealloc(vars, (size_t)cap * sizeof *vars);
        }
        v = &vars[nvars++];
        v->name = xstrndup(name, nlen);
        v->value = NULL;
        v->exported = 0;
    }
    char *copy = xstrdup(value);        /* value may be v->value itself */
    free(v->value);
    v->value = copy;
}

void var_set(const char *name, const char *value)
{
    var_setn(name, strlen(name), value);
}

void var_export(const char *name)
{
    struct var *v = find(name, strlen(name));
    if (!v) {
        var_set(name, "");
        v = find(name, strlen(name));
    }
    v->exported = 1;
}

int var_exported(const char *name)
{
    struct var *v = find(name, strlen(name));
    return v && v->exported;
}

void var_unset(const char *name)
{
    struct var *v = find(name, strlen(name));
    if (!v)
        return;
    free(v->name);
    free(v->value);
    *v = vars[--nvars];
}

void var_import(char **env)
{
    for (; env && *env; env++) {
        const char *eq = strchr(*env, '=');
        if (!eq || eq == *env)
            continue;
        var_setn(*env, (size_t)(eq - *env), eq + 1);
        find(*env, (size_t)(eq - *env))->exported = 1;
    }
}

char **var_environ(char **extra, int nextra)
{
    char **env = xmalloc(((size_t)nvars + (size_t)nextra + 1) * sizeof *env);
    int n = 0;
    for (int i = 0; i < nvars; i++) {
        if (!vars[i].exported)
            continue;
        /* left out if an extra NAME=... replaces it */
        size_t nl = strlen(vars[i].name);
        int replaced = 0;
        for (int k = 0; k < nextra && !replaced; k++)
            replaced = !strncmp(extra[k], vars[i].name, nl) && extra[k][nl] == '=';
        if (replaced)
            continue;
        struct sbuf b = { 0 };
        sb_adds(&b, vars[i].name);
        sb_addc(&b, '=');
        sb_adds(&b, vars[i].value);
        env[n++] = sb_take(&b);
    }
    for (int k = 0; k < nextra; k++)
        env[n++] = xstrdup(extra[k]);
    env[n] = NULL;
    return env;
}

void var_free_env(char **env)
{
    for (char **e = env; *e; e++)
        free(*e);
    free(env);
}

static int by_name(const void *a, const void *b)
{
    return strcmp(((const struct var *)a)->name, ((const struct var *)b)->name);
}

/* set (all, as NAME='value') or export -p (the exported ones), sorted;
   either way the output can be read back as shell input. */
void var_print(int exported_only)
{
    qsort(vars, (size_t)nvars, sizeof *vars, by_name);
    for (int i = 0; i < nvars; i++) {
        if (exported_only && !vars[i].exported)
            continue;
        struct sbuf b = { 0 };
        if (exported_only)
            sb_adds(&b, "export ");
        sb_adds(&b, vars[i].name);
        sb_addc(&b, '=');
        sh_quote(&b, vars[i].value);
        printf("%s\n", sb_str(&b));
        sb_free(&b);
    }
}

/* ---- functions ---------------------------------------------------------- */

struct func {
    char *name;
    char *text;                         /* the body: a compound command */
};

static struct func *funcs;
static int nfuncs, fcap;

static struct func *find_func(const char *name)
{
    for (int i = 0; i < nfuncs; i++)
        if (!strcmp(funcs[i].name, name))
            return &funcs[i];
    return NULL;
}

void func_set(const char *name, const char *text)
{
    struct func *f = find_func(name);
    if (!f) {
        if (nfuncs == fcap) {
            fcap = fcap ? fcap * 2 : 16;
            funcs = xrealloc(funcs, (size_t)fcap * sizeof *funcs);
        }
        f = &funcs[nfuncs++];
        f->name = xstrdup(name);
        f->text = NULL;
    }
    free(f->text);
    f->text = xstrdup(text);
}

const char *func_get(const char *name)
{
    struct func *f = find_func(name);
    return f ? f->text : NULL;
}

void func_unset(const char *name)
{
    struct func *f = find_func(name);
    if (!f)
        return;
    free(f->name);
    free(f->text);
    *f = funcs[--nfuncs];
}

/* ---- local ----------------------------------------------------------------- */

void var_save(const char *name, struct saved_var *sv)
{
    struct var *v = find(name, strlen(name));
    sv->name = xstrdup(name);
    sv->value = v ? xstrdup(v->value) : NULL;
    sv->exported = v ? v->exported : 0;
}

void var_restore(struct saved_var *sv)
{
    if (sv->value) {
        var_set(sv->name, sv->value);
        find(sv->name, strlen(sv->name))->exported = sv->exported;
    } else {
        var_unset(sv->name);
    }
    free(sv->name);
    free(sv->value);
}

/* What variables were before a function made them local: put back, newest
   first, when that call ends. */
static struct saved_var *saved;
static int nsaved, scap;
static int frame_start;                 /* where the running call's entries begin */

int var_frame(void)
{
    int old = frame_start;
    frame_start = nsaved;
    return old;
}

void var_local(const char *name)
{
    for (int i = frame_start; i < nsaved; i++)
        if (!strcmp(saved[i].name, name))
            return;                     /* local twice in one call */
    if (nsaved == scap) {
        scap = scap ? scap * 2 : 16;
        saved = xrealloc(saved, (size_t)scap * sizeof *saved);
    }
    var_save(name, &saved[nsaved++]);
}

void var_unwind(int old_frame)
{
    while (nsaved > frame_start)
        var_restore(&saved[--nsaved]);
    frame_start = old_frame;
}

void var_state(struct sbuf *b)
{
    for (int i = 0; i < nfuncs; i++) {
        sb_adds(b, funcs[i].name);
        sb_adds(b, "() ");
        sb_adds(b, funcs[i].text);
        sb_addc(b, '\n');
    }
    for (int i = 0; i < nvars; i++) {
        if (vars[i].exported)
            continue;                   /* those come in the environment */
        sb_adds(b, vars[i].name);
        sb_addc(b, '=');
        sh_quote(b, vars[i].value);
        sb_addc(b, '\n');
    }
    int e = sh.errexit && !sh.cond;     /* "( ... ) || ...": -e does not count in there */
    sb_printf(b, ".state %d %d %d %d -%s%s%s%s\n", sh.status, (int)sh.pid, (int)sh.last_bg,
              sh.funcs > 0, sh.noglob ? "f" : "", sh.xtrace ? "x" : "", sh.nounset ? "u" : "",
              e ? "e" : "");
}
