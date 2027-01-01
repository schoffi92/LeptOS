/*
 * Making repositories: git init, git clone.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "git.h"

/* git init [-q] [--bare] [-b branch] [directory] */
int cmd_init(int argc, char **argv)
{
    const char *dir = ".", *branch = NULL;
    int quiet = 0, bare = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet")) quiet = 1;
        else if (!strcmp(argv[i], "--bare")) bare = 1;
        else if ((!strcmp(argv[i], "-b") || !strcmp(argv[i], "--initial-branch")) && i + 1 < argc)
            branch = argv[++i];
        else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: git init [-q] [--bare] [-b <branch>] [<directory>]\n");
            return 129;
        } else dir = argv[i];
    }
    git_repository_init_options o;
    git_repository_init_options_init(&o, GIT_REPOSITORY_INIT_OPTIONS_VERSION);
    o.flags = GIT_REPOSITORY_INIT_MKPATH | (bare ? GIT_REPOSITORY_INIT_BARE : 0);
    o.initial_head = branch;    /* NULL: init.defaultBranch, else "master" */
    git_repository *repo;
    /* Already a repository there? git says "Reinitialized" and changes
       nothing that exists; so does libgit2. */
    git_repository *old = NULL;
    int existed = git_repository_open_ext(&old, dir, GIT_REPOSITORY_OPEN_NO_SEARCH, NULL) == 0;
    git_repository_free(old);
    check(git_repository_init_ext(&repo, dir, &o), "init");
    if (!quiet)
        printf("%s %sGit repository in %s\n", existed ? "Reinitialized existing" : "Initialized empty",
               bare ? "bare " : "", git_repository_path(repo));
    git_repository_free(repo);
    return 0;
}

static int checkout_progress_quiet;

static void checkout_cb(const char *path, size_t done, size_t total, void *payload)
{
    (void)path;
    (void)payload;
    static int last = -1;
    if (checkout_progress_quiet || !total) return;
    int pct = (int)(done * 100 / total);
    if (pct == last && done != total) return;
    last = pct;
    if (done == total) {
        progress_done();
        fprintf(stderr, "Updating files: 100%% (%zu/%zu), done.\n", done, total);
    }
}

/* The directory a clone goes to: the URL's last part, without ".git"
   (https://github.com/libgit2/libgit2.git -> libgit2). */
static char *clone_dir(const char *url)
{
    size_t n = strlen(url);
    while (n && (url[n - 1] == '/')) n--;
    if (n >= 4 && !strncmp(url + n - 4, ".git", 4)) n -= 4;
    while (n && url[n - 1] == '/') n--;
    size_t s = n;
    while (s && url[s - 1] != '/' && url[s - 1] != ':') s--;
    if (s == n) return NULL;
    char *d = malloc(n - s + 1);
    memcpy(d, url + s, n - s);
    d[n - s] = 0;
    return d;
}

/* --single-branch: the remote "origin" fetches one branch, not all. With
   -b that is the branch named; without, the server's default (its HEAD),
   which takes asking it first: a short connection that only lists refs. */
struct single_branch {
    const char *branch;         /* -b, or NULL */
    int quiet;
};

static int single_branch_remote(git_remote **out, git_repository *repo, const char *name,
                                const char *url, void *payload)
{
    struct single_branch *sb = payload;
    const char *branch = sb->branch;
    git_buf head = { 0 };
    if (!branch) {
        git_remote *probe;
        git_remote_callbacks cb;
        remote_callbacks(&cb, sb->quiet);   /* (it may ask for a password) */
        if (git_remote_create_detached(&probe, url) < 0 ||
            git_remote_connect(probe, GIT_DIRECTION_FETCH, &cb, NULL, NULL) < 0 ||
            git_remote_default_branch(&head, probe) < 0)
            return -1;
        git_remote_free(probe);
        branch = head.ptr;
        if (!strncmp(branch, "refs/heads/", 11)) branch += 11;
    }
    char spec[512];
    snprintf(spec, sizeof spec, "+refs/heads/%s:refs/remotes/%s/%s", branch, name, branch);
    int e = git_remote_create_with_fetchspec(out, repo, name, url, spec);
    git_buf_dispose(&head);
    return e;
}

/* git clone [-q] [-b branch] [--depth N] [--single-branch] [--bare] <url> [directory] */
int cmd_clone(int argc, char **argv)
{
    const char *url = NULL, *dir = NULL, *branch = NULL;
    int quiet = 0, bare = 0, depth = 0, single = -1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "--bare")) bare = 1;
        else if ((!strcmp(a, "-b") || !strcmp(a, "--branch")) && i + 1 < argc) branch = argv[++i];
        else if (!strcmp(a, "--depth") && i + 1 < argc) depth = atoi(argv[++i]);
        else if (!strncmp(a, "--depth=", 8)) depth = atoi(a + 8);
        else if (!strcmp(a, "--single-branch")) single = 1;
        else if (!strcmp(a, "--no-single-branch")) single = 0;
        else if (a[0] == '-') url = NULL, i = argc;     /* unknown: usage */
        else if (!url) url = a;
        else if (!dir) dir = a;
    }
    if (!url) {
        fprintf(stderr, "usage: git clone [-q] [-b <branch>] [--depth <n>] [--[no-]single-branch] "
                        "[--bare] <url> [<directory>]\n");
        return 129;
    }
    char *made = NULL;
    if (!dir) {
        dir = made = clone_dir(url);
        if (!dir) die("cannot tell a directory name from '%s'; give one", url);
        if (bare) {
            char *b = malloc(strlen(made) + 5);
            sprintf(b, "%s.git", made);
            free(made);
            dir = made = b;
        }
    }
    if (!quiet) fprintf(stderr, "Cloning into %s'%s'...\n", bare ? "bare repository " : "", dir);

    git_clone_options o;
    git_clone_options_init(&o, GIT_CLONE_OPTIONS_VERSION);
    remote_callbacks(&o.fetch_opts.callbacks, quiet);
    o.fetch_opts.depth = depth;
    o.bare = bare;
    o.checkout_branch = branch;
    if (single < 0) single = depth > 0;     /* as git: --depth implies it */
    struct single_branch sb = { branch, quiet };
    if (single) {
        o.remote_cb = single_branch_remote;
        o.remote_cb_payload = &sb;
    }
    checkout_progress_quiet = quiet;
    o.checkout_opts.progress_cb = checkout_cb;
    git_repository *repo;
    if (git_clone(&repo, url, dir, &o) < 0) die_git("clone");
    progress_done();
    git_repository_free(repo);
    free(made);
    return 0;
}

/* ---- config ---- */

static int list_cb(const git_config_entry *e, void *payload)
{
    (void)payload;
    printf("%s=%s\n", e->name, e->value ? e->value : "");
    return 0;
}

/* The file --global writes: ~/.gitconfig (made if missing). */
static git_config *global_config(void)
{
    git_buf path = { 0 };
    char made[1024];
    if (git_config_find_global(&path) < 0) {
        const char *home = getenv("HOME");
        if (!home) die("$HOME is not set");
        snprintf(made, sizeof made, "%s/.gitconfig", home);
    } else {
        snprintf(made, sizeof made, "%s", path.ptr);
    }
    git_buf_dispose(&path);
    git_config *cfg;
    check(git_config_open_ondisk(&cfg, made), made);
    return cfg;
}

/* git config [--global | --local] <name> [<value>]
   git config [--global | --local] --get <name> | --unset <name> | -l */
int cmd_config(int argc, char **argv)
{
    int global = 0, local = 0, list = 0, unset = 0;
    const char *args[2];
    int nargs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--global")) global = 1;
        else if (!strcmp(a, "--local")) local = 1;
        else if (!strcmp(a, "-l") || !strcmp(a, "--list")) list = 1;
        else if (!strcmp(a, "--get")) continue;
        else if (!strcmp(a, "--unset")) unset = 1;
        else if (a[0] == '-' || nargs == 2) {
            fprintf(stderr, "usage: git config [--global | --local] <name> [<value>]\n"
                            "   or: git config [--global | --local] (--get | --unset) <name>\n"
                            "   or: git config [--global | --local] -l\n");
            return 129;
        } else args[nargs++] = a;
    }
    git_repository *repo = NULL;
    git_config *cfg = NULL;
    if (global) {
        cfg = global_config();
    } else {
        int in_repo = git_repository_open_ext(&repo, ".", 0, NULL) == 0;
        if (local && !in_repo) die("--local can only be used inside a git repository");
        if (in_repo) {
            git_config *all;
            check(git_repository_config(&all, repo), "config");
            /* Reads see every level; writes go to the repository's own. */
            if (local || nargs == 2 || unset) {
                check(git_config_open_level(&cfg, all, GIT_CONFIG_LEVEL_LOCAL), "config");
                git_config_free(all);
            } else {
                cfg = all;
            }
        } else if (nargs == 2 || unset) {
            die("not in a git directory (use --global for ~/.gitconfig)");
        } else {
            check(git_config_open_default(&cfg), "config");
        }
    }
    int rc = 0;
    if (list) {
        check(git_config_foreach(cfg, list_cb, NULL), "config");
    } else if (unset && nargs == 1) {
        if (git_config_delete_entry(cfg, args[0]) < 0) rc = 5;     /* git: 5 = not set */
    } else if (nargs == 2) {
        check(git_config_set_string(cfg, args[0], args[1]), args[0]);
    } else if (nargs == 1) {
        git_buf v = { 0 };
        if (git_config_get_string_buf(&v, cfg, args[0]) == 0) printf("%s\n", v.ptr);
        else rc = 1;                    /* git: 1 = not found */
        git_buf_dispose(&v);
    } else {
        fprintf(stderr, "usage: git config [--global | --local] <name> [<value>]\n");
        rc = 129;
    }
    git_config_free(cfg);
    git_repository_free(repo);
    return rc;
}
