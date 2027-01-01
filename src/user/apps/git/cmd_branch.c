/*
 * Branches and tags: git branch, checkout, switch, tag.
 *
 * A branch is only a name for a commit (a file in .git/refs/heads/ holding
 * its id) that moves forward when you commit on it; HEAD names the branch
 * you are on. A tag is a name that does not move.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "git.h"

/* ---- branch ---- */

static void list_branches(git_repository *repo, git_branch_t which, int verbose)
{
    git_branch_iterator *it;
    git_reference *ref;
    git_branch_t type;
    check(git_branch_iterator_new(&it, repo, which), "branch");
    while (git_branch_next(&ref, &type, it) == 0) {
        const char *name;
        git_branch_name(&name, ref);
        if (git_reference_type(ref) == GIT_REFERENCE_SYMBOLIC) {    /* origin/HEAD -> origin/main */
            printf("  %sremotes/%s%s -> %s\n", col("\033[31m"), name, col("\033[0m"),
                   git_reference_symbolic_target(ref) + strlen("refs/remotes/"));
            git_reference_free(ref);
            continue;
        }
        int head = git_branch_is_head(ref) == 1;
        const char *c = head ? col("\033[32m") : type == GIT_BRANCH_REMOTE ? col("\033[31m") : "";
        printf("%c %s%s%s%s", head ? '*' : ' ', c, type == GIT_BRANCH_REMOTE && which == GIT_BRANCH_ALL ? "remotes/" : "",
               name, *c ? col("\033[0m") : "");
        if (verbose) {
            git_commit *commit;
            if (git_commit_lookup(&commit, repo, git_reference_target(ref)) == 0) {
                printf(" %s %s", short_id(git_commit_id(commit)), git_commit_summary(commit));
                git_commit_free(commit);
            }
        }
        putchar('\n');
        git_reference_free(ref);
    }
    git_branch_iterator_free(it);
}

/* git branch [-a | -r] [-v]          list
   git branch <name> [<start>]        create
   git branch -d | -D <name>...       delete (-D: even if not merged)
   git branch -m [<old>] <new>        rename */
int cmd_branch(int argc, char **argv)
{
    int del = 0, force_del = 0, move = 0, verbose = 0, set_up = 0;
    git_branch_t which = GIT_BRANCH_LOCAL;
    const char *args[3];
    int nargs = 0;
    const char *upstream = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-d") || !strcmp(a, "--delete")) del = 1;
        else if (!strcmp(a, "-D")) del = force_del = 1;
        else if (!strcmp(a, "-m") || !strcmp(a, "--move")) move = 1;
        else if (!strcmp(a, "-a") || !strcmp(a, "--all")) which = GIT_BRANCH_ALL;
        else if (!strcmp(a, "-r") || !strcmp(a, "--remotes")) which = GIT_BRANCH_REMOTE;
        else if (!strcmp(a, "-v") || !strcmp(a, "-vv") || !strcmp(a, "--verbose")) verbose = 1;
        else if (!strcmp(a, "-u") && i + 1 < argc) { set_up = 1; upstream = argv[++i]; }
        else if (!strncmp(a, "--set-upstream-to=", 18)) { set_up = 1; upstream = a + 18; }
        else if (a[0] == '-' || nargs == 3) {
            fprintf(stderr, "usage: git branch [-a | -r] [-v]\n   or: git branch <name> [<start>]\n"
                            "   or: git branch (-d | -D) <name>...\n   or: git branch -m [<old>] <new>\n"
                            "   or: git branch -u <upstream> [<name>]\n");
            return 129;
        } else args[nargs++] = a;
    }
    git_repository *repo = open_repo();
    int rc = 0;
    if (set_up) {
        git_reference *ref;
        if (nargs) check(git_branch_lookup(&ref, repo, args[0], GIT_BRANCH_LOCAL), args[0]);
        else check(git_repository_head(&ref, repo), "HEAD");
        check(git_branch_set_upstream(ref, upstream), "set upstream");
        printf("branch '%s' set up to track '%s'.\n", git_reference_shorthand(ref), upstream);
        git_reference_free(ref);
    } else if (del) {
        if (!nargs) die("branch name required");
        git_commit *head = head_commit(repo);
        for (int i = 0; i < nargs; i++) {
            git_reference *ref;
            if (git_branch_lookup(&ref, repo, args[i], GIT_BRANCH_LOCAL) < 0) {
                fprintf(stderr, "error: branch '%s' not found\n", args[i]);
                rc = 1;
                continue;
            }
            if (git_branch_is_head(ref) == 1) {
                fprintf(stderr, "error: cannot delete branch '%s' used by worktree at '%s'\n", args[i],
                        git_repository_workdir(repo));
                rc = 1;
                continue;
            }
            const git_oid *tip = git_reference_target(ref);
            if (!force_del && head && !git_oid_equal(tip, git_commit_id(head)) &&
                git_graph_descendant_of(repo, git_commit_id(head), tip) != 1) {
                fprintf(stderr, "error: the branch '%s' is not fully merged.\nIf you are sure you want to "
                                "delete it, run 'git branch -D %s'.\n", args[i], args[i]);
                rc = 1;
                continue;
            }
            char id[8];
            git_oid_tostr(id, sizeof id, tip);
            check(git_branch_delete(ref), "delete");
            printf("Deleted branch %s (was %s).\n", args[i], id);
            git_reference_free(ref);
        }
        git_commit_free(head);
    } else if (move) {
        if (!nargs) die("branch name required");
        git_reference *ref, *moved;
        if (nargs == 1) check(git_repository_head(&ref, repo), "HEAD");
        else if (git_branch_lookup(&ref, repo, args[0], GIT_BRANCH_LOCAL) < 0)
            die("no branch named '%s'", args[0]);
        check(git_branch_move(&moved, ref, args[nargs - 1], 0), "rename");
        git_reference_free(ref);
        git_reference_free(moved);
    } else if (nargs) {
        git_commit *start = nargs > 1 ? rev_commit(repo, args[1]) : head_commit(repo);
        if (!start) die("not a valid object name: 'HEAD' (no commits yet)");
        git_reference *ref;
        if (git_branch_create(&ref, repo, args[0], start, 0) < 0) {
            if (git_error_last() && git_error_last()->klass == GIT_ERROR_REFERENCE &&
                git_branch_lookup(&ref, repo, args[0], GIT_BRANCH_LOCAL) == 0)
                die("a branch named '%s' already exists", args[0]);
            die_git("branch");
        }
        git_reference_free(ref);
        git_commit_free(start);
    } else {
        list_branches(repo, which, verbose);
    }
    git_repository_free(repo);
    return rc;
}

/* ---- checkout, switch ---- */

/* Collected by the checkout callback: files whose local changes the
   switch would overwrite. */
static char conflicts[2048];
static int nconflicts;

static int notify_cb(git_checkout_notify_t why, const char *path, const git_diff_file *baseline,
                     const git_diff_file *target, const git_diff_file *workdir, void *payload)
{
    (void)why;
    (void)baseline;
    (void)target;
    (void)workdir;
    (void)payload;
    size_t l = strlen(conflicts);
    snprintf(conflicts + l, sizeof conflicts - l, "\t%s\n", path);
    nconflicts++;
    return 0;
}

static void checkout_commit(git_repository *repo, git_commit *c, const char *verb)
{
    git_checkout_options o;
    git_checkout_options_init(&o, GIT_CHECKOUT_OPTIONS_VERSION);
    o.checkout_strategy = GIT_CHECKOUT_SAFE;
    o.notify_flags = GIT_CHECKOUT_NOTIFY_CONFLICT;
    o.notify_cb = notify_cb;
    if (git_checkout_tree(repo, (git_object *)c, &o) < 0) {
        if (nconflicts) {
            fprintf(stderr, "error: Your local changes to the following files would be overwritten by %s:\n%s"
                            "Please commit your changes or stash them before you switch branches.\nAborting\n",
                    verb, conflicts);
            exit(1);
        }
        die_git(verb);
    }
}

/* Switch to a branch, or (detach) to a commit. create: a new branch from
   start (or HEAD). A name only on a remote ("origin/topic") becomes a new
   local branch that tracks it, as git does. */
static int switch_to(git_repository *repo, const char *name, int create, const char *start, int detach,
                     const char *verb)
{
    git_reference *ref = NULL;
    git_commit *c;
    if (create) {
        c = start ? rev_commit(repo, start) : head_commit(repo);
        if (!c) die("you are on a branch yet to be born");
        if (git_branch_create(&ref, repo, name, c, 0) < 0) die("a branch named '%s' already exists", name);
        checkout_commit(repo, c, verb);
        check(git_repository_set_head(repo, git_reference_name(ref)), "HEAD");
        /* "-b topic origin/topic": track it. */
        git_reference *remote;
        if (start && git_branch_lookup(&remote, repo, start, GIT_BRANCH_REMOTE) == 0) {
            git_branch_set_upstream(ref, start);
            printf("branch '%s' set up to track '%s'.\n", name, start);
            git_reference_free(remote);
        }
        fprintf(stderr, "Switched to a new branch '%s'\n", name);
    } else if (!detach && git_branch_lookup(&ref, repo, name, GIT_BRANCH_LOCAL) == 0) {
        if (git_branch_is_head(ref) == 1) {
            fprintf(stderr, "Already on '%s'\n", name);
            return 0;
        }
        check(git_commit_lookup(&c, repo, git_reference_target(ref)), name);
        checkout_commit(repo, c, verb);
        check(git_repository_set_head(repo, git_reference_name(ref)), "HEAD");
        fprintf(stderr, "Switched to branch '%s'\n", name);
    } else {
        /* origin/<name> exists: a tracking branch. */
        git_branch_iterator *it;
        git_reference *r, *found = NULL;
        git_branch_t type;
        if (!detach && git_branch_iterator_new(&it, repo, GIT_BRANCH_REMOTE) == 0) {
            while (!found && git_branch_next(&r, &type, it) == 0) {
                const char *rn;
                git_branch_name(&rn, r);
                const char *slash = strchr(rn, '/');
                if (slash && !strcmp(slash + 1, name)) found = r;
                else git_reference_free(r);
            }
            git_branch_iterator_free(it);
        }
        if (found) {
            const char *rn;
            git_branch_name(&rn, found);
            check(git_commit_lookup(&c, repo, git_reference_target(found)), rn);
            check(git_branch_create(&ref, repo, name, c, 0), "branch");
            checkout_commit(repo, c, verb);
            check(git_repository_set_head(repo, git_reference_name(ref)), "HEAD");
            git_branch_set_upstream(ref, rn);
            printf("branch '%s' set up to track '%s'.\n", name, rn);
            fprintf(stderr, "Switched to a new branch '%s'\n", name);
            git_reference_free(found);
        } else {
            git_object *obj;
            if (git_revparse_single(&obj, repo, name) < 0) return -1;
            git_object *peeled;
            if (git_object_peel(&peeled, obj, GIT_OBJECT_COMMIT) < 0) die("'%s' is not a commit", name);
            git_object_free(obj);
            c = (git_commit *)peeled;
            checkout_commit(repo, c, verb);
            check(git_repository_set_head_detached(repo, git_commit_id(c)), "HEAD");
            fprintf(stderr, "Note: switching to '%s'.\n\nYou are in 'detached HEAD' state. Commits made here "
                            "belong to no branch;\nto keep them, create one: git switch -c <new-branch-name>\n\n"
                            "HEAD is now at %s %s\n", name, short_id(git_commit_id(c)), git_commit_summary(c));
        }
    }
    git_reference_free(ref);
    git_commit_free(c);
    return 0;
}

/* git checkout <branch> | -b <new> [<start>] | <commit> | [<commit>] -- <path>... */
int cmd_checkout(int argc, char **argv)
{
    const char *create = NULL, *target = NULL;
    int first_path = argc, quiet = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) { first_path = i + 1; break; }
        if ((!strcmp(a, "-b") || !strcmp(a, "-B")) && i + 1 < argc) create = argv[++i];
        else if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (a[0] == '-') {
            fprintf(stderr, "usage: git checkout <branch>\n   or: git checkout -b <new-branch> [<start>]\n"
                            "   or: git checkout [<commit>] -- <path>...\n");
            return 129;
        } else if (!target) target = a;
        else { first_path = i; break; }
    }
    (void)quiet;
    git_repository *repo = open_repo();
    /* Paths: put back the index's (or the commit's) version. */
    int paths = first_path < argc;
    if (!paths && target && !create) {      /* "git checkout file" */
        git_object *probe;
        git_reference *r;
        if (git_revparse_single(&probe, repo, target) == 0) git_object_free(probe);
        else if (git_branch_lookup(&r, repo, target, GIT_BRANCH_REMOTE) == 0) git_reference_free(r);
        else if (switch_to(repo, target, 0, NULL, 0, "checkout") < 0) {
            argv[0] = (char *)target;
            first_path = 0;
            argc = 1;
            target = NULL;
            paths = 1;
        } else {
            git_repository_free(repo);
            return 0;
        }
    }
    if (paths) {
        git_strarray ps;
        pathspec(repo, argc - first_path, argv + first_path, &ps);
        git_checkout_options o;
        git_checkout_options_init(&o, GIT_CHECKOUT_OPTIONS_VERSION);
        o.checkout_strategy = GIT_CHECKOUT_FORCE;
        o.paths = ps;
        if (target) {
            git_commit *c = rev_commit(repo, target);
            check(git_checkout_tree(repo, (git_object *)c, &o), "checkout");
            git_commit_free(c);
        } else {
            check(git_checkout_index(repo, NULL, &o), "checkout");
        }
        pathspec_free(&ps);
    } else if (create) {
        switch_to(repo, create, 1, target, 0, "checkout");
    } else if (target) {
        if (switch_to(repo, target, 0, NULL, 0, "checkout") < 0)
            die("pathspec '%s' did not match any file(s) known to git", target);
    } else {
        fprintf(stderr, "usage: git checkout <branch>\n");
        return 129;
    }
    git_repository_free(repo);
    return 0;
}

/* git switch <branch> | -c <new> [<start>] | --detach <commit> */
int cmd_switch(int argc, char **argv)
{
    const char *create = NULL, *target = NULL;
    int detach = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if ((!strcmp(a, "-c") || !strcmp(a, "-C") || !strcmp(a, "--create")) && i + 1 < argc) create = argv[++i];
        else if (!strcmp(a, "-d") || !strcmp(a, "--detach")) detach = 1;
        else if (a[0] == '-' || target) {
            fprintf(stderr, "usage: git switch <branch>\n   or: git switch -c <new-branch> [<start>]\n"
                            "   or: git switch --detach <commit>\n");
            return 129;
        } else target = a;
    }
    if (!create && !target) {
        fprintf(stderr, "fatal: missing branch or commit argument\n");
        return 128;
    }
    git_repository *repo = open_repo();
    if (create) switch_to(repo, create, 1, target, 0, "switch");
    else if (switch_to(repo, target, 0, NULL, detach, "switch") < 0)
        die("invalid reference: %s", target);
    git_repository_free(repo);
    return 0;
}

/* ---- tag ---- */

/* git tag [-l]                          list
   git tag <name> [<commit>]             a lightweight tag
   git tag -a <name> -m <msg> [<commit>] an annotated tag (who, when, why)
   git tag -s <name> -m <msg> [<commit>] a signed one (-u <key>: not user.signingkey)
   git tag -d <name>...                  delete */
int cmd_tag(int argc, char **argv)
{
    int del = 0, annotate = 0, sign = -1;
    const char *message = NULL, *args[2], *sign_key = NULL;
    int nargs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-d") || !strcmp(a, "--delete")) del = 1;
        else if (!strcmp(a, "-a") || !strcmp(a, "--annotate")) annotate = 1;
        else if (!strcmp(a, "-l") || !strcmp(a, "--list")) continue;
        else if (!strcmp(a, "-m") && i + 1 < argc) { message = argv[++i]; annotate = 1; }
        else if (!strcmp(a, "-s") || !strcmp(a, "--sign")) { sign = 1; annotate = 1; }
        else if (!strcmp(a, "-u") && i + 1 < argc) { sign = 1; annotate = 1; sign_key = argv[++i]; }
        else if (!strncmp(a, "--local-user=", 13)) { sign = 1; annotate = 1; sign_key = a + 13; }
        else if (!strcmp(a, "--no-sign")) sign = 0;
        else if (a[0] == '-' || nargs == 2) {
            fprintf(stderr, "usage: git tag [-l]\n   or: git tag [-a | -s | -u <key>] [-m <msg>] <name> [<commit>]\n"
                            "   or: git tag -d <name>...\n");
            return 129;
        } else args[nargs++] = a;
    }
    git_repository *repo = open_repo();
    if (del) {
        for (int i = 0; i < nargs; i++) {
            git_reference *r;
            char full[300];
            snprintf(full, sizeof full, "refs/tags/%s", args[i]);
            if (git_reference_lookup(&r, repo, full) < 0) {
                fprintf(stderr, "error: tag '%s' not found.\n", args[i]);
                continue;
            }
            char id[8];
            git_oid_tostr(id, sizeof id, git_reference_target(r));
            check(git_tag_delete(repo, args[i]), "tag -d");
            printf("Deleted tag '%s' (was %s)\n", args[i], id);
            git_reference_free(r);
        }
    } else if (nargs) {
        git_object *target = rev_object(repo, nargs > 1 ? args[1] : "HEAD");
        git_oid id;
        int e;
        if (annotate) {
            if (!message) die("an annotated tag needs a message: -m <msg>");
            git_signature *sig;
            /* The tagger is the committer (GIT_COMMITTER_DATE too), as with git. */
            if (git_signature_default_from_env(NULL, &sig, repo) < 0) die("who are you? set user.name and user.email");
            git_buf clean = { 0 };
            git_message_prettify(&clean, message, 0, '#');
            if (sign_wanted(repo, sign, "tag.gpgsign")) {
                signed_tag(&id, repo, sign_key, args[0], target, sig, clean.ptr, 0);
                e = 0;
            } else {
                e = git_tag_create(&id, repo, args[0], target, sig, clean.ptr, 0);
            }
            git_buf_dispose(&clean);
            git_signature_free(sig);
        } else {
            e = git_tag_create_lightweight(&id, repo, args[0], target, 0);
        }
        if (e == GIT_EEXISTS) die("tag '%s' already exists", args[0]);
        check(e, "tag");
        git_object_free(target);
    } else {
        git_strarray names;
        check(git_tag_list(&names, repo), "tag");
        for (size_t i = 0; i < names.count; i++) printf("%s\n", names.strings[i]);
        git_strarray_dispose(&names);
    }
    git_repository_free(repo);
    return 0;
}
