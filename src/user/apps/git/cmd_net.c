/*
 * Other repositories: git remote, fetch, merge, pull, push.
 *
 * A remote is a name ("origin") for another repository's URL. fetch copies
 * its new commits here and moves the remote-tracking branches
 * (origin/main) -- your own branches stay where they are. merge joins
 * another line of history into the current branch; pull is fetch + merge
 * of the branch's upstream; push sends your commits and moves the
 * remote's branch.
 *
 * A remote can be a URL (https://...) or a directory on this machine
 * (/tmp/project.git), which libgit2 reads and writes directly.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "git.h"

/* ---- remote ---- */

/* git remote [-v]
   git remote add <name> <url> | remove <name> | rename <old> <new>
   git remote get-url <name> | set-url <name> <url> */
int cmd_remote(int argc, char **argv)
{
    git_repository *repo = open_repo();
    int verbose = argc > 1 && (!strcmp(argv[1], "-v") || !strcmp(argv[1], "--verbose"));
    const char *sub = argc > 1 && !verbose ? argv[1] : NULL;
    git_remote *r;
    if (!sub) {
        git_strarray names;
        check(git_remote_list(&names, repo), "remote");
        for (size_t i = 0; i < names.count; i++) {
            if (!verbose) {
                printf("%s\n", names.strings[i]);
                continue;
            }
            if (git_remote_lookup(&r, repo, names.strings[i]) < 0) continue;
            const char *push = git_remote_pushurl(r) ? git_remote_pushurl(r) : git_remote_url(r);
            printf("%s\t%s (fetch)\n%s\t%s (push)\n", names.strings[i], git_remote_url(r), names.strings[i],
                   push);
            git_remote_free(r);
        }
        git_strarray_dispose(&names);
    } else if (!strcmp(sub, "add") && argc == 4) {
        if (git_remote_lookup(&r, repo, argv[2]) == 0) die("remote %s already exists.", argv[2]);
        check(git_remote_create(&r, repo, argv[2], argv[3]), "remote add");
        git_remote_free(r);
    } else if ((!strcmp(sub, "remove") || !strcmp(sub, "rm")) && argc == 3) {
        if (git_remote_lookup(&r, repo, argv[2]) < 0) die("No such remote: '%s'", argv[2]);
        git_remote_free(r);
        check(git_remote_delete(repo, argv[2]), "remote remove");
    } else if (!strcmp(sub, "rename") && argc == 4) {
        git_strarray problems = { 0 };
        if (git_remote_lookup(&r, repo, argv[2]) < 0) die("No such remote: '%s'", argv[2]);
        git_remote_free(r);
        check(git_remote_rename(&problems, repo, argv[2], argv[3]), "remote rename");
        for (size_t i = 0; i < problems.count; i++)
            fprintf(stderr, "warning: not updating the refspec '%s'\n", problems.strings[i]);
        git_strarray_dispose(&problems);
    } else if (!strcmp(sub, "get-url") && argc == 3) {
        if (git_remote_lookup(&r, repo, argv[2]) < 0) die("No such remote '%s'", argv[2]);
        printf("%s\n", git_remote_url(r));
        git_remote_free(r);
    } else if (!strcmp(sub, "set-url") && argc == 4) {
        if (git_remote_lookup(&r, repo, argv[2]) < 0) die("No such remote '%s'", argv[2]);
        git_remote_free(r);
        check(git_remote_set_url(repo, argv[2], argv[3]), "remote set-url");
    } else {
        fprintf(stderr, "usage: git remote [-v]\n   or: git remote add <name> <url>\n"
                        "   or: git remote remove <name>\n   or: git remote rename <old> <new>\n"
                        "   or: git remote get-url <name>\n   or: git remote set-url <name> <url>\n");
        return 129;
    }
    git_repository_free(repo);
    return 0;
}

/* The current branch's local name ("main"), or NULL if HEAD is detached
   or unborn. Caller frees. */
static char *current_branch(git_repository *repo)
{
    git_reference *head;
    if (git_repository_head(&head, repo) < 0 || git_repository_head_detached(repo)) return NULL;
    char *name = strdup(git_reference_shorthand(head));
    git_reference_free(head);
    return name;
}

/* The remote to use when none is named: the current branch's upstream's
   remote, else "origin". Caller frees. */
static char *default_remote(git_repository *repo)
{
    git_reference *head;
    git_buf b = { 0 };
    char *name = NULL;
    if (git_repository_head(&head, repo) == 0) {
        if (git_branch_upstream_remote(&b, repo, git_reference_name(head)) == 0) name = strdup(b.ptr);
        git_buf_dispose(&b);
        git_reference_free(head);
    }
    return name ? name : strdup("origin");
}

static git_remote *lookup_remote(git_repository *repo, const char *name)
{
    git_remote *r;
    if (git_remote_lookup(&r, repo, name) == 0) return r;
    /* A URL or a path that is not a configured remote: use it as it is. */
    if (strchr(name, '/') || strchr(name, ':')) {
        check(git_remote_create_anonymous(&r, repo, name), name);
        return r;
    }
    die("'%s' does not appear to be a git repository\nfatal: Could not read from remote repository.", name);
}

/* ---- fetch ---- */

/* fetch reports each ref it moved, as git does:
     From https://example.com/repo
      * [new branch]      topic      -> origin/topic
        1a2b3c4..5d6e7f8  main       -> origin/main
      + 1a2b3c4...9a8b7c6 wip        -> origin/wip  (forced update) */
struct fetch_report {
    git_repository *repo;
    const char *url;
    int quiet, said_from;
};

static const char *strip_ref(const char *name)
{
    if (!strncmp(name, "refs/heads/", 11)) return name + 11;
    if (!strncmp(name, "refs/tags/", 10)) return name + 10;
    if (!strncmp(name, "refs/remotes/", 13)) return name + 13;
    return name;
}

static int update_refs_cb(const char *refname, const git_oid *a, const git_oid *b, git_refspec *spec, void *data)
{
    struct fetch_report *fr = data;
    if (fr->quiet || !strcmp(refname, "FETCH_HEAD")) return 0;
    progress_done();
    if (!fr->said_from++) fprintf(stderr, "From %s\n", fr->url);
    /* The name on the remote side: run the refspec backwards. */
    char src[300] = "";
    git_buf rb = { 0 };
    if (spec && git_refspec_rtransform(&rb, spec, refname) == 0) snprintf(src, sizeof src, "%s", strip_ref(rb.ptr));
    else snprintf(src, sizeof src, "%s", strip_ref(refname));
    git_buf_dispose(&rb);
    const char *dst = strip_ref(refname);
    int tag = !strncmp(refname, "refs/tags/", 10);
    if (git_oid_is_zero(b)) {
        fprintf(stderr, " - [deleted]         %-10s -> %s\n", "(none)", dst);
    } else if (git_oid_is_zero(a)) {
        fprintf(stderr, " * [new %s]%s      %-10s -> %s\n", tag ? "tag" : "branch", tag ? "   " : "", src, dst);
    } else {
        char range[40];
        int ff = git_graph_descendant_of(fr->repo, b, a) == 1;
        snprintf(range, sizeof range, "%s%s%s", short_id(a), ff ? ".." : "...", short_id(b));
        fprintf(stderr, " %c %-17s %-10s -> %s%s\n", ff ? ' ' : '+', range, src, dst, ff ? "" : "  (forced update)");
    }
    return 0;
}

static void do_fetch(git_repository *repo, const char *name, int n, char **refspecs, int quiet, int prune, int depth)
{
    git_remote *r = lookup_remote(repo, name);
    git_fetch_options o;
    git_fetch_options_init(&o, GIT_FETCH_OPTIONS_VERSION);
    remote_callbacks(&o.callbacks, quiet);
    struct fetch_report fr = { repo, git_remote_url(r), quiet, 0 };
    o.callbacks.update_refs = update_refs_cb;
    o.callbacks.payload = &fr;
    if (prune) o.prune = GIT_FETCH_PRUNE;
    o.depth = depth;
    git_strarray specs = { refspecs, (size_t)n };
    if (git_remote_fetch(r, n ? &specs : NULL, &o, NULL) < 0) {
        progress_done();
        die_git("fetch");
    }
    progress_done();
    git_remote_free(r);
}

/* git fetch [-q] [--all] [-p] [--depth N] [<remote> [<refspec>...]] */
int cmd_fetch(int argc, char **argv)
{
    int quiet = 0, all = 0, prune = 0, depth = 0, first = argc;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "--all")) all = 1;
        else if (!strcmp(a, "-p") || !strcmp(a, "--prune")) prune = 1;
        else if (!strcmp(a, "--depth") && i + 1 < argc) depth = atoi(argv[++i]);
        else if (!strncmp(a, "--depth=", 8)) depth = atoi(a + 8);
        else if (a[0] == '-') {
            fprintf(stderr, "usage: git fetch [-q] [--all] [-p] [--depth <n>] [<remote> [<refspec>...]]\n");
            return 129;
        } else { first = i; break; }
    }
    git_repository *repo = open_repo();
    if (all) {
        git_strarray names;
        check(git_remote_list(&names, repo), "remote");
        for (size_t i = 0; i < names.count; i++) {
            if (!quiet) fprintf(stderr, "Fetching %s\n", names.strings[i]);
            do_fetch(repo, names.strings[i], 0, NULL, quiet, prune, depth);
        }
        git_strarray_dispose(&names);
    } else if (first < argc) {
        do_fetch(repo, argv[first], argc - first - 1, argv + first + 1, quiet, prune, depth);
    } else {
        char *name = default_remote(repo);
        do_fetch(repo, name, 0, NULL, quiet, prune, depth);
        free(name);
    }
    git_repository_free(repo);
    return 0;
}

/* ---- merge ---- */

static void print_stat(git_repository *repo, const git_oid *from, const git_oid *to)
{
    git_commit *a, *b;
    git_tree *ta = NULL, *tb = NULL;
    if (git_commit_lookup(&a, repo, from) < 0) return;
    if (git_commit_lookup(&b, repo, to) < 0) {
        git_commit_free(a);
        return;
    }
    git_commit_tree(&ta, a);
    git_commit_tree(&tb, b);
    git_diff *diff;
    if (git_diff_tree_to_tree(&diff, repo, ta, tb, NULL) == 0) {
        git_diff_find_similar(diff, NULL);
        git_diff_stats *s;
        git_buf buf = { 0 };
        if (git_diff_get_stats(&s, diff) == 0) {
            if (git_diff_stats_to_buf(&buf, s, GIT_DIFF_STATS_FULL, 80) == 0) fwrite(buf.ptr, 1, buf.size, stdout);
            git_diff_stats_free(s);
        }
        git_buf_dispose(&buf);
        for (size_t i = 0; i < git_diff_num_deltas(diff); i++) {
            const git_diff_delta *d = git_diff_get_delta(diff, i);
            if (d->status == GIT_DELTA_ADDED) printf(" create mode %06o %s\n", d->new_file.mode, d->new_file.path);
            else if (d->status == GIT_DELTA_DELETED)
                printf(" delete mode %06o %s\n", d->old_file.mode, d->old_file.path);
        }
        git_diff_free(diff);
    }
    git_tree_free(ta);
    git_tree_free(tb);
    git_commit_free(a);
    git_commit_free(b);
}

/* Shared by checkout-style moves: list the files local changes would lose. */
static char blocked[2048];
static int nblocked;

static int blocked_cb(git_checkout_notify_t why, const char *path, const git_diff_file *baseline,
                      const git_diff_file *target, const git_diff_file *workdir, void *payload)
{
    (void)why, (void)baseline, (void)target, (void)workdir, (void)payload;
    size_t l = strlen(blocked);
    snprintf(blocked + l, sizeof blocked - l, "\t%s\n", path);
    nblocked++;
    return 0;
}

static void safe_checkout_opts(git_checkout_options *o)
{
    git_checkout_options_init(o, GIT_CHECKOUT_OPTIONS_VERSION);
    o->checkout_strategy = GIT_CHECKOUT_SAFE;
    o->notify_flags = GIT_CHECKOUT_NOTIFY_CONFLICT;
    o->notify_cb = blocked_cb;
}

static _Noreturn void die_blocked(const char *verb)
{
    if (nblocked)
        fprintf(stderr, "error: Your local changes to the following files would be overwritten by %s:\n%s"
                        "Please commit your changes or stash them before you %s.\nAborting\n",
                verb, blocked, verb);
    else
        die_git(verb);
    exit(1);
}

enum { FF_ALLOW, FF_ONLY, FF_NEVER };

/* Merge `theirs` into the current branch. what: how the merge commit's
   message names it ("branch 'topic'", "branch 'main' of https://..."). */
static int do_merge(git_repository *repo, git_annotated_commit *theirs, const char *what, int ff_mode,
                    const char *message)
{
    const git_annotated_commit *heads[] = { theirs };
    git_merge_analysis_t an;
    git_merge_preference_t pref;
    check(git_merge_analysis(&an, &pref, repo, heads, 1), "merge");
    const git_oid *their_id = git_annotated_commit_id(theirs);

    if (an & GIT_MERGE_ANALYSIS_UP_TO_DATE) {
        printf("Already up to date.\n");
        return 0;
    }
    if (an & GIT_MERGE_ANALYSIS_UNBORN) {       /* no commits yet: just take theirs */
        git_reference *head, *made;
        git_commit *c;
        check(git_reference_lookup(&head, repo, "HEAD"), "HEAD");
        check(git_commit_lookup(&c, repo, their_id), "merge");
        git_checkout_options o;
        safe_checkout_opts(&o);
        if (git_checkout_tree(repo, (git_object *)c, &o) < 0) die_blocked("merge");
        check(git_reference_create(&made, repo, git_reference_symbolic_target(head), their_id, 0, "merge"),
              "merge");
        git_reference_free(made);
        git_reference_free(head);
        git_commit_free(c);
        return 0;
    }
    if ((an & GIT_MERGE_ANALYSIS_FASTFORWARD) && ff_mode != FF_NEVER) {
        /* Our branch is behind: no merge commit, the branch just moves
           forward to theirs. */
        git_reference *head, *moved;
        git_commit *c;
        check(git_repository_head(&head, repo), "HEAD");
        git_oid old = *git_reference_target(head);
        check(git_commit_lookup(&c, repo, their_id), "merge");
        git_checkout_options o;
        safe_checkout_opts(&o);
        if (git_checkout_tree(repo, (git_object *)c, &o) < 0) die_blocked("merge");
        check(git_reference_set_target(&moved, head, their_id, "merge: Fast-forward"), "merge");
        printf("Updating %s..%s\nFast-forward\n", short_id(&old), short_id(their_id));
        print_stat(repo, &old, their_id);
        git_reference_free(moved);
        git_reference_free(head);
        git_commit_free(c);
        return 0;
    }
    if (ff_mode == FF_ONLY) {
        fprintf(stderr, "hint: Diverging branches can't be fast-forwarded, you need to either:\n"
                        "hint:   git merge --no-ff\nhint: or:\nhint:   git rebase\n"
                        "fatal: Not possible to fast-forward, aborting.\n");
        return 128;
    }

    /* A real merge: libgit2 writes the merged files into the index and
       the working tree, conflicts marked, and records MERGE_HEAD. */
    git_merge_options mo;
    git_merge_options_init(&mo, GIT_MERGE_OPTIONS_VERSION);
    git_checkout_options co;
    safe_checkout_opts(&co);
    co.checkout_strategy |= GIT_CHECKOUT_ALLOW_CONFLICTS;
    if (git_merge(repo, heads, 1, &mo, &co) < 0) die_blocked("merge");

    char msg[600];
    if (message) snprintf(msg, sizeof msg, "%s\n", message);
    else snprintf(msg, sizeof msg, "Merge %s\n", what);
    /* git commit (and MERGE_MSG) take the message from here if the merge
       stops for conflicts. */
    char path[1024];
    snprintf(path, sizeof path, "%sMERGE_MSG", git_repository_path(repo));
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(msg, f);
        fclose(f);
    }

    git_index *index;
    check(git_repository_index(&index, repo), "index");
    if (git_index_has_conflicts(index)) {
        git_index_conflict_iterator *it;
        const git_index_entry *anc, *ours, *th;
        check(git_index_conflict_iterator_new(&it, index), "merge");
        while (git_index_conflict_next(&anc, &ours, &th, it) == 0) {
            const char *p = ours ? ours->path : th->path;
            if (ours && th) printf("Auto-merging %s\nCONFLICT (%s): Merge conflict in %s\n", p,
                                   anc ? "content" : "add/add", p);
            else printf("CONFLICT (modify/delete): %s deleted in %s and modified in %s.\n", p,
                        ours ? "theirs" : "HEAD", ours ? "HEAD" : "theirs");
        }
        git_index_conflict_iterator_free(it);
        git_index_free(index);
        printf("Automatic merge failed; fix conflicts and then commit the result.\n");
        return 1;
    }

    /* No conflicts: commit at once, with both parents. */
    git_oid tree_id, id;
    git_tree *tree;
    git_signature *sig;
    check(git_index_write_tree(&tree_id, index), "merge");
    check(git_tree_lookup(&tree, repo, &tree_id), "merge");
    if (git_signature_default(&sig, repo) < 0)
        die("Committer identity unknown: set user.name and user.email (git config)");
    git_commit *ours_c = head_commit(repo), *theirs_c;
    check(git_commit_lookup(&theirs_c, repo, their_id), "merge");
    const git_commit *parents[] = { ours_c, theirs_c };
    git_oid old = *git_commit_id(ours_c);
    if (sign_wanted(repo, -1, "commit.gpgsign"))     /* signed, as git does with commit.gpgsign */
        signed_commit(&id, repo, NULL, sig, sig, msg, tree, 2, parents, " (merge)");
    else
        check(git_commit_create(&id, repo, "HEAD", sig, sig, NULL, msg, tree, 2, parents), "merge commit");
    check(git_repository_state_cleanup(repo), "merge");
    printf("Merge made by the 'ort' strategy.\n");
    print_stat(repo, &old, &id);
    git_signature_free(sig);
    git_tree_free(tree);
    git_commit_free(ours_c);
    git_commit_free(theirs_c);
    git_index_free(index);
    return 0;
}

/* git merge [--ff | --no-ff | --ff-only] [-m <msg>] <commit>   or   git merge --abort */
int cmd_merge(int argc, char **argv)
{
    int ff = FF_ALLOW, abort_it = 0;
    const char *message = NULL, *target = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--ff")) ff = FF_ALLOW;
        else if (!strcmp(a, "--no-ff")) ff = FF_NEVER;
        else if (!strcmp(a, "--ff-only")) ff = FF_ONLY;
        else if (!strcmp(a, "--abort")) abort_it = 1;
        else if (!strcmp(a, "-m") && i + 1 < argc) message = argv[++i];
        else if (a[0] == '-' || target) {
            fprintf(stderr, "usage: git merge [--ff | --no-ff | --ff-only] [-m <msg>] <commit>\n"
                            "   or: git merge --abort\n");
            return 129;
        } else target = a;
    }
    git_repository *repo = open_repo();
    if (abort_it) {
        if (git_repository_state(repo) != GIT_REPOSITORY_STATE_MERGE)
            die("There is no merge to abort (MERGE_HEAD missing).");
        git_commit *head = head_commit(repo);
        check(git_reset(repo, (git_object *)head, GIT_RESET_HARD, NULL), "merge --abort");
        check(git_repository_state_cleanup(repo), "merge --abort");
        git_commit_free(head);
        git_repository_free(repo);
        return 0;
    }
    if (!target) die("No remote for the current branch.");
    if (git_repository_state(repo) == GIT_REPOSITORY_STATE_MERGE)
        die("You have not concluded your merge (MERGE_HEAD exists).\n"
            "Please, commit your changes before you merge.");
    git_annotated_commit *theirs;
    git_reference *ref;
    char what[400];
    /* A branch name gives a better message ("branch 'topic'") and lets
       libgit2 record it. */
    if (git_branch_lookup(&ref, repo, target, GIT_BRANCH_LOCAL) == 0) {
        check(git_annotated_commit_from_ref(&theirs, repo, ref), target);
        snprintf(what, sizeof what, "branch '%s'", target);
        git_reference_free(ref);
    } else if (git_branch_lookup(&ref, repo, target, GIT_BRANCH_REMOTE) == 0) {
        check(git_annotated_commit_from_ref(&theirs, repo, ref), target);
        snprintf(what, sizeof what, "remote-tracking branch '%s'", target);
        git_reference_free(ref);
    } else {
        if (git_annotated_commit_from_revspec(&theirs, repo, target) < 0)
            die("%s - not something we can merge", target);
        snprintf(what, sizeof what, "commit '%s'", target);
    }
    int rc = do_merge(repo, theirs, what, ff, message);
    git_annotated_commit_free(theirs);
    git_repository_free(repo);
    return rc;
}

/* ---- pull ---- */

/* git pull [-q] [--ff-only | --no-ff] [<remote> [<branch>]]: fetch, then
   merge the branch's upstream (or <remote>/<branch>). */
int cmd_pull(int argc, char **argv)
{
    int quiet = 0, ff = FF_ALLOW;
    const char *args[2];
    int nargs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "--ff-only")) ff = FF_ONLY;
        else if (!strcmp(a, "--no-ff")) ff = FF_NEVER;
        else if (!strcmp(a, "--ff") || !strcmp(a, "--no-rebase")) ff = FF_ALLOW;
        else if (a[0] == '-' || nargs == 2) {
            fprintf(stderr, "usage: git pull [-q] [--ff-only | --no-ff] [<remote> [<branch>]]\n");
            return 129;
        } else args[nargs++] = a;
    }
    git_repository *repo = open_repo();
    if (git_repository_state(repo) == GIT_REPOSITORY_STATE_MERGE)
        die("You have not concluded your merge (MERGE_HEAD exists).");
    char *branch = current_branch(repo);
    char *remote_name = nargs ? strdup(args[0]) : default_remote(repo);
    char merge_ref[400];                /* the remote-tracking branch to merge */
    char their_branch[300];
    if (nargs == 2) {
        snprintf(their_branch, sizeof their_branch, "%s", args[1]);
    } else {
        /* The upstream: branch.<name>.merge, e.g. refs/heads/main. */
        git_buf up = { 0 };
        char full[300];
        if (!branch) die("You are not currently on a branch.");
        snprintf(full, sizeof full, "refs/heads/%s", branch);
        if (git_branch_upstream_merge(&up, repo, full) < 0) {
            fprintf(stderr, "There is no tracking information for the current branch.\nPlease specify which "
                            "branch you want to merge with:\n\n    git pull <remote> <branch>\n\nIf you wish to "
                            "set tracking information for this branch you can do so with:\n\n"
                            "    git branch --set-upstream-to=%s/<branch> %s\n\n", remote_name, branch);
            return 1;
        }
        snprintf(their_branch, sizeof their_branch, "%s", strip_ref(up.ptr));
        git_buf_dispose(&up);
    }
    do_fetch(repo, remote_name, 0, NULL, quiet, 0, 0);
    snprintf(merge_ref, sizeof merge_ref, "refs/remotes/%s/%s", remote_name, their_branch);
    git_reference *ref;
    if (git_reference_lookup(&ref, repo, merge_ref) < 0)
        die("couldn't find remote ref %s", their_branch);
    git_annotated_commit *theirs;
    check(git_annotated_commit_from_ref(&theirs, repo, ref), merge_ref);
    git_remote *r = lookup_remote(repo, remote_name);
    char what[600];
    snprintf(what, sizeof what, "branch '%s' of %s", their_branch, git_remote_url(r));
    int rc = do_merge(repo, theirs, what, ff, NULL);
    git_remote_free(r);
    git_annotated_commit_free(theirs);
    git_reference_free(ref);
    free(branch);
    free(remote_name);
    git_repository_free(repo);
    return rc;
}

/* ---- push ---- */

/* What push did, filled by two callbacks: push_negotiation (the old and
   new id of each ref, before sending) and push_update_reference (the
   server's answer for each). */
struct push_report {
    git_repository *repo;
    git_push_update upd[16];
    char src[16][200], dst[16][200];
    int n, rejected, said_to;
    const char *url;
    int quiet;
};

static int negotiation_cb(const git_push_update **updates, size_t len, void *payload)
{
    struct push_report *pr = payload;
    for (size_t i = 0; i < len && pr->n < 16; i++, pr->n++) {
        pr->upd[pr->n] = *updates[i];
        snprintf(pr->src[pr->n], sizeof pr->src[0], "%s", updates[i]->src_refname);
        snprintf(pr->dst[pr->n], sizeof pr->dst[0], "%s", updates[i]->dst_refname);
    }
    return 0;
}

static int update_reference_cb(const char *refname, const char *status, void *data)
{
    struct push_report *pr = data;
    progress_done();
    if (!pr->said_to++ && !pr->quiet) fprintf(stderr, "To %s\n", pr->url);
    for (int i = 0; i < pr->n; i++) {
        if (strcmp(pr->dst[i], refname)) continue;
        const git_push_update *u = &pr->upd[i];
        const char *src = *pr->src[i] ? strip_ref(pr->src[i]) : "(delete)";
        const char *dst = strip_ref(refname);
        if (status) {
            pr->rejected = 1;
            fprintf(stderr, " ! [rejected]        %s -> %s (%s)\n", src, dst, status);
        } else if (pr->quiet) {
        } else if (git_oid_is_zero(&u->dst)) {
            fprintf(stderr, " - [deleted]         %s\n", dst);
        } else if (git_oid_is_zero(&u->src)) {
            fprintf(stderr, " * [new %s]      %s -> %s\n", strncmp(refname, "refs/tags/", 10) ? "branch" : "tag",
                    src, dst);
        } else {
            char range[40];
            int ff = git_graph_descendant_of(pr->repo, &u->dst, &u->src) == 1;
            snprintf(range, sizeof range, "%s%s%s", short_id(&u->src), ff ? ".." : "...", short_id(&u->dst));
            fprintf(stderr, " %c %-17s %s -> %s%s\n", ff ? ' ' : '+', range, src, dst, ff ? "" : " (forced update)");
        }
        return 0;
    }
    if (status) {
        pr->rejected = 1;
        fprintf(stderr, " ! [rejected]        %s (%s)\n", strip_ref(refname), status);
    }
    return 0;
}

/* git push [-q] [-u] [-f] [--tags] [-d] [<remote> [<refspec>...]] */
int cmd_push(int argc, char **argv)
{
    int quiet = 0, set_upstream = 0, force = 0, tags = 0, del = 0;
    const char *args[17];
    int nargs = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "-u") || !strcmp(a, "--set-upstream")) set_upstream = 1;
        else if (!strcmp(a, "-f") || !strcmp(a, "--force")) force = 1;
        else if (!strcmp(a, "--tags")) tags = 1;
        else if (!strcmp(a, "-d") || !strcmp(a, "--delete")) del = 1;
        else if (a[0] == '-' || nargs == 17) {
            fprintf(stderr, "usage: git push [-q] [-u] [-f] [--tags] [-d] [<remote> [<refspec>...]]\n");
            return 129;
        } else args[nargs++] = a;
    }
    git_repository *repo = open_repo();
    char *branch = current_branch(repo);
    char *remote_name = nargs ? strdup(args[0]) : default_remote(repo);
    git_remote *r = lookup_remote(repo, remote_name);

    /* Refspecs: "src:dst" from the command line (a bare name means the
       same name there), or the current branch to its upstream. */
    char *specs[18];
    int nspecs = 0;
    char buf[18][448];
    for (int i = 1; i < nargs; i++) {
        const char *s = args[i], *colon = strchr(s, ':');
        char src[200], dst[200];
        if (colon) {
            snprintf(src, sizeof src, "%.*s", (int)(colon - s), s);
            snprintf(dst, sizeof dst, "%s", colon + 1);
        } else {
            snprintf(src, sizeof src, "%s", s);
            snprintf(dst, sizeof dst, "%s", s);
        }
        int is_tag = !strncmp(src, "refs/tags/", 10);
        if (!is_tag && *src && strncmp(src, "refs/", 5)) {
            char full[220];
            git_reference *t;
            snprintf(full, sizeof full, "refs/tags/%s", src);
            is_tag = git_reference_lookup(&t, repo, full) == 0;
            if (is_tag) git_reference_free(t);
        }
        const char *kind = is_tag ? "refs/tags/" : "refs/heads/";
        if (del) snprintf(buf[nspecs], sizeof buf[0], ":%s%s", strncmp(src, "refs/", 5) ? kind : "", src);
        else snprintf(buf[nspecs], sizeof buf[0], "%s%s%s:%s%s", force ? "+" : "",
                      strncmp(src, "refs/", 5) ? kind : "", src, strncmp(dst, "refs/", 5) ? kind : "", dst);
        specs[nspecs] = buf[nspecs];
        nspecs++;
    }
    char upstream_branch[300] = "";
    if (nspecs == 0 && !tags) {
        if (!branch) die("You are not currently on a branch.");
        git_buf up = { 0 };
        char full[300];
        snprintf(full, sizeof full, "refs/heads/%s", branch);
        if (git_branch_upstream_merge(&up, repo, full) == 0) {
            snprintf(upstream_branch, sizeof upstream_branch, "%s", strip_ref(up.ptr));
            git_buf_dispose(&up);
        } else if (!set_upstream) {
            fprintf(stderr, "fatal: The current branch %s has no upstream branch.\nTo push the current branch "
                            "and set the remote as upstream, use\n\n    git push --set-upstream %s %s\n\n",
                    branch, remote_name, branch);
            return 128;
        } else {
            snprintf(upstream_branch, sizeof upstream_branch, "%s", branch);
        }
        snprintf(buf[0], sizeof buf[0], "%srefs/heads/%s:refs/heads/%s", force ? "+" : "", branch,
                 upstream_branch);
        specs[nspecs++] = buf[0];
    }
    if (tags) {
        snprintf(buf[nspecs], sizeof buf[0], "%srefs/tags/*:refs/tags/*", force ? "+" : "");
        specs[nspecs] = buf[nspecs];
        nspecs++;
    }

    git_push_options o;
    git_push_options_init(&o, GIT_PUSH_OPTIONS_VERSION);
    remote_callbacks(&o.callbacks, quiet);
    struct push_report pr = { .repo = repo, .url = git_remote_url(r), .quiet = quiet };
    o.callbacks.push_negotiation = negotiation_cb;
    o.callbacks.push_update_reference = update_reference_cb;
    o.callbacks.payload = &pr;
    git_strarray sa = { specs, (size_t)nspecs };
    if (git_remote_push(r, &sa, &o) < 0) {
        progress_done();
        const git_error *e = git_error_last();
        if (e && (strstr(e->message, "fast-forward") || strstr(e->message, "not present locally"))) {
            fprintf(stderr, "To %s\n ! [rejected]        %s (non-fast-forward)\nerror: failed to push some refs "
                            "to '%s'\nhint: Updates were rejected because the tip of your current branch is "
                            "behind\nhint: its remote counterpart. Integrate the remote changes (e.g.\nhint: "
                            "'git pull ...') before pushing again.\n",
                    pr.url, branch ? branch : "", pr.url);
            return 1;
        }
        die_git("push");
    }
    progress_done();
    if (!pr.n && !quiet) fprintf(stderr, "Everything up-to-date\n");
    if (pr.rejected) {
        fprintf(stderr, "error: failed to push some refs to '%s'\n", pr.url);
        return 1;
    }
    /* -u: remember where this branch goes (branch.<name>.remote/merge). */
    if (set_upstream && branch && git_remote_name(r)) {
        git_reference *local;
        char up[400];
        const char *dst = *upstream_branch ? upstream_branch : branch;
        if (nspecs && !*upstream_branch) {      /* "push -u origin main:other" */
            const char *colon = strchr(specs[0], ':');
            if (colon) dst = strip_ref(colon + 1);
        }
        snprintf(up, sizeof up, "%s/%s", git_remote_name(r), dst);
        if (git_branch_lookup(&local, repo, branch, GIT_BRANCH_LOCAL) == 0) {
            if (git_branch_set_upstream(local, up) == 0 && !quiet)
                printf("branch '%s' set up to track '%s'.\n", branch, up);
            git_reference_free(local);
        }
    }
    git_remote_free(r);
    free(branch);
    free(remote_name);
    git_repository_free(repo);
    return 0;
}
