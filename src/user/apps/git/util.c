/*
 * Things several commands need: colour, short ids, revisions, and paths.
 *
 * Paths: you type them relative to where you are ("git add foo.c" in
 * src/), and git shows them that way; libgit2 wants them relative to the
 * top of the working tree ("src/foo.c"). repo_path converts one way,
 * show_path the other.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "git.h"

int use_color(void)
{
    static int c = -1;
    if (c < 0) {
        struct termios t;
        const char *nc = getenv("NO_COLOR");
        c = isatty(STDOUT_FILENO) && tcgetattr(STDOUT_FILENO, &t) == 0 && !(nc && *nc);
    }
    return c;
}

const char *col(const char *ansi)
{
    return use_color() ? ansi : "";
}

const char *short_id(const git_oid *oid)
{
    static char buf[4][GIT_OID_HEXSZ + 1];
    static int next;
    char *b = buf[next++ & 3];
    git_oid_tostr(b, 8, oid);           /* 7 hex digits, as git */
    return b;
}

git_object *rev_object(git_repository *repo, const char *spec)
{
    git_object *obj;
    if (git_revparse_single(&obj, repo, spec) < 0)
        die("ambiguous argument '%s': unknown revision or path not in the working tree.", spec);
    return obj;
}

git_commit *rev_commit(git_repository *repo, const char *spec)
{
    git_object *obj = rev_object(repo, spec), *c;
    if (git_object_peel(&c, obj, GIT_OBJECT_COMMIT) < 0)
        die("'%s' is not a commit", spec);
    git_object_free(obj);
    return (git_commit *)c;
}

git_commit *head_commit(git_repository *repo)
{
    git_object *obj;
    if (git_revparse_single(&obj, repo, "HEAD^{commit}") < 0) return NULL;   /* unborn */
    return (git_commit *)obj;
}

/* Where we are inside the working tree: "src/lib/" or "" at the top. */
const char *repo_prefix(git_repository *repo)
{
    static char prefix[1024];
    static int done;
    if (done) return prefix;
    done = 1;
    const char *wd = git_repository_workdir(repo);
    char cwd[1024], real[1024];
    if (!wd || !getcwd(cwd, sizeof cwd) || !realpath(cwd, real)) return prefix;
    size_t n = strlen(wd);              /* wd ends in '/' */
    strcat(real, "/");
    if (!strncmp(real, wd, n)) snprintf(prefix, sizeof prefix, "%s", real + n);
    return prefix;
}

/* "a/b/../c/./d" -> "a/c/d"; NULL if it climbs out of the top. */
static char *normalize(char *p)
{
    char *parts[256];
    int n = 0;
    for (char *s = strtok(p, "/"); s; s = strtok(NULL, "/")) {
        if (!strcmp(s, ".")) continue;
        if (!strcmp(s, "..")) {
            if (!n) return NULL;
            n--;
            continue;
        }
        if (n < 256) parts[n++] = s;
    }
    static char out[1024];
    out[0] = 0;
    for (int i = 0; i < n; i++) {
        if (i) strcat(out, "/");
        strncat(out, parts[i], sizeof out - strlen(out) - 1);
    }
    return out;
}

char *repo_path(git_repository *repo, const char *arg)
{
    char joined[2048];
    const char *wd = git_repository_workdir(repo);
    if (arg[0] == '/') {                /* an absolute path must be inside */
        size_t n = strlen(wd);
        if (strncmp(arg, wd, n) && strncmp(arg, wd, n - 1))
            die("%s: '%s' is outside repository at '%s'", arg, arg, wd);
        snprintf(joined, sizeof joined, "%s", arg + (strlen(arg) >= n ? n : n - 1));
    } else {
        snprintf(joined, sizeof joined, "%s%s", repo_prefix(repo), arg);
    }
    char *r = normalize(joined);
    if (!r) die("%s: '%s' is outside repository at '%s'", arg, arg, wd);
    return strdup(r);
}

void pathspec(git_repository *repo, int n, char **args, git_strarray *out)
{
    out->count = 0;
    out->strings = calloc((size_t)n + 1, sizeof(char *));
    for (int i = 0; i < n; i++) {
        char *p = repo_path(repo, args[i]);
        if (!*p) {                      /* the top itself: everything */
            free(p);
            p = strdup("*");
        }
        out->strings[out->count++] = p;
    }
}

void pathspec_free(git_strarray *ps)
{
    for (size_t i = 0; i < ps->count; i++) free(ps->strings[i]);
    free(ps->strings);
}

/* A repository path as seen from the working directory ("../x" from a
   subdirectory). One of four static buffers. */
const char *show_path(git_repository *repo, const char *path)
{
    static char buf[4][1024];
    static int next;
    char *b = buf[next++ & 3];
    const char *prefix = repo_prefix(repo);
    /* Skip what the path shares with the prefix, whole directories only. */
    size_t common = 0;
    for (size_t i = 0; prefix[i] && prefix[i] == path[i]; i++)
        if (prefix[i] == '/') common = i + 1;
    b[0] = 0;
    for (const char *p = prefix + common; *p; p++)
        if (*p == '/') strncat(b, "../", 1023 - strlen(b));
    strncat(b, path + common, 1023 - strlen(b));
    return b;
}
