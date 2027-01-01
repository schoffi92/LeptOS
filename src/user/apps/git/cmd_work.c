/*
 * The working tree, the index and commits: git status, add, rm, commit,
 * restore, reset.
 *
 * git keeps three versions of each file: the last commit (HEAD), the index
 * (what the next commit will contain: "staged") and the working tree (the
 * file on disk). status compares them; add copies working tree -> index;
 * commit makes the index the new HEAD; restore and reset copy backwards.
 */
#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "git.h"

extern char **environ;

/* ---- status ---- */

/* "On branch master" / "HEAD detached at 1a2b3c4"; NULL if unborn. Also
   the branch's upstream line, if it has one. */
static void branch_header(git_repository *repo, int short_form)
{
    git_reference *head = NULL;
    int e = git_repository_head(&head, repo);
    if (e == GIT_EUNBORNBRANCH || e == GIT_ENOTFOUND) {
        git_reference *sym;
        const char *name = "master";
        if (git_reference_lookup(&sym, repo, "HEAD") == 0 && git_reference_symbolic_target(sym))
            name = git_reference_symbolic_target(sym) + strlen("refs/heads/");
        if (short_form) printf("## No commits yet on %s\n", name);
        else printf("On branch %s\n\nNo commits yet\n", name);
        return;
    }
    check(e, "HEAD");
    if (git_repository_head_detached(repo)) {
        if (short_form) printf("## HEAD (no branch)\n");
        else printf("%sHEAD detached at %s%s\n", col("\033[31m"), short_id(git_reference_target(head)),
                    col("\033[0m"));
        git_reference_free(head);
        return;
    }
    const char *name = git_reference_shorthand(head);
    git_reference *up = NULL;
    if (git_branch_upstream(&up, head) < 0) {
        printf(short_form ? "## %s\n" : "On branch %s\n", name);
        git_reference_free(head);
        return;
    }
    size_t ahead = 0, behind = 0;
    git_graph_ahead_behind(&ahead, &behind, repo, git_reference_target(head), git_reference_target(up));
    const char *upname = git_reference_shorthand(up);
    if (short_form) {
        printf("## %s...%s", name, upname);
        if (ahead && behind) printf(" [ahead %zu, behind %zu]", ahead, behind);
        else if (ahead) printf(" [ahead %zu]", ahead);
        else if (behind) printf(" [behind %zu]", behind);
        putchar('\n');
    } else {
        printf("On branch %s\n", name);
        if (ahead && behind)
            printf("Your branch and '%s' have diverged,\nand have %zu and %zu different commits each, "
                   "respectively.\n", upname, ahead, behind);
        else if (ahead)
            printf("Your branch is ahead of '%s' by %zu commit%s.\n  (use \"git push\" to publish your "
                   "local commits)\n", upname, ahead, ahead == 1 ? "" : "s");
        else if (behind)
            printf("Your branch is behind '%s' by %zu commit%s, and can be fast-forwarded.\n  (use "
                   "\"git pull\" to update your local branch)\n", upname, behind, behind == 1 ? "" : "s");
        else
            printf("Your branch is up to date with '%s'.\n", upname);
    }
    git_reference_free(up);
    git_reference_free(head);
}

static const char *index_word(unsigned s)
{
    if (s & GIT_STATUS_INDEX_NEW) return "new file:   ";
    if (s & GIT_STATUS_INDEX_DELETED) return "deleted:    ";
    if (s & GIT_STATUS_INDEX_RENAMED) return "renamed:    ";
    if (s & GIT_STATUS_INDEX_TYPECHANGE) return "typechange: ";
    return "modified:   ";
}

static const char *wt_word(unsigned s)
{
    if (s & GIT_STATUS_WT_DELETED) return "deleted:    ";
    if (s & GIT_STATUS_WT_TYPECHANGE) return "typechange: ";
    return "modified:   ";
}

static char short_code(unsigned s, int index)
{
    if (index) {
        if (s & GIT_STATUS_INDEX_NEW) return 'A';
        if (s & GIT_STATUS_INDEX_MODIFIED) return 'M';
        if (s & GIT_STATUS_INDEX_DELETED) return 'D';
        if (s & GIT_STATUS_INDEX_RENAMED) return 'R';
        if (s & GIT_STATUS_INDEX_TYPECHANGE) return 'T';
    } else {
        if (s & GIT_STATUS_WT_MODIFIED) return 'M';
        if (s & GIT_STATUS_WT_DELETED) return 'D';
        if (s & GIT_STATUS_WT_TYPECHANGE) return 'T';
        if (s & GIT_STATUS_WT_RENAMED) return 'R';
    }
    return ' ';
}

static git_status_list *status_list(git_repository *repo, int untracked)
{
    git_status_options o;
    git_status_options_init(&o, GIT_STATUS_OPTIONS_VERSION);
    o.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
    o.flags = GIT_STATUS_OPT_RENAMES_HEAD_TO_INDEX | GIT_STATUS_OPT_SORT_CASE_SENSITIVELY |
              (untracked ? GIT_STATUS_OPT_INCLUDE_UNTRACKED : 0);
    git_status_list *list;
    check(git_status_list_new(&list, repo, &o), "status");
    return list;
}

/* git status [-s] [-b] [-u no] */
int cmd_status(int argc, char **argv)
{
    int short_form = 0, show_branch = 0, untracked = 1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-s") || !strcmp(argv[i], "--short")) short_form = 1;
        else if (!strcmp(argv[i], "-b") || !strcmp(argv[i], "--branch")) show_branch = 1;
        else if (!strcmp(argv[i], "-sb") || !strcmp(argv[i], "-bs")) short_form = show_branch = 1;
        else if (!strcmp(argv[i], "-uno") || !strcmp(argv[i], "--untracked-files=no")) untracked = 0;
        else {
            fprintf(stderr, "usage: git status [-s] [-b] [-uno]\n");
            return 129;
        }
    }
    git_repository *repo = open_repo();
    if (git_repository_is_bare(repo)) die("this operation must be run in a work tree");
    git_status_list *list = status_list(repo, untracked);
    size_t n = git_status_list_entrycount(list);

    if (short_form) {
        if (show_branch) branch_header(repo, 1);
        for (size_t i = 0; i < n; i++) {
            const git_status_entry *e = git_status_byindex(list, i);
            unsigned s = e->status;
            if (s & GIT_STATUS_IGNORED) continue;
            const git_diff_delta *d = e->head_to_index ? e->head_to_index : e->index_to_workdir;
            if (s & GIT_STATUS_WT_NEW) {
                printf("%s??%s %s\n", col("\033[31m"), col("\033[0m"), show_path(repo, d->new_file.path));
                continue;
            }
            char x = short_code(s, 1), y = short_code(s, 0);
            if (s & GIT_STATUS_CONFLICTED) x = y = 'U';
            printf("%s%c%s%s%c%s ", col("\033[32m"), x, col("\033[0m"), col("\033[31m"), y, col("\033[0m"));
            if (s & GIT_STATUS_INDEX_RENAMED)
                printf("%s -> ", show_path(repo, e->head_to_index->old_file.path));
            printf("%s\n", show_path(repo, d->new_file.path));
        }
        git_status_list_free(list);
        git_repository_free(repo);
        return 0;
    }

    branch_header(repo, 0);
    int staged = 0, changed = 0, untracked_n = 0, conflicts = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned s = git_status_byindex(list, i)->status;
        staged += !!(s & (GIT_STATUS_INDEX_NEW | GIT_STATUS_INDEX_MODIFIED | GIT_STATUS_INDEX_DELETED |
                          GIT_STATUS_INDEX_RENAMED | GIT_STATUS_INDEX_TYPECHANGE));
        changed += !!(s & (GIT_STATUS_WT_MODIFIED | GIT_STATUS_WT_DELETED | GIT_STATUS_WT_TYPECHANGE));
        untracked_n += !!(s & GIT_STATUS_WT_NEW);
        conflicts += !!(s & GIT_STATUS_CONFLICTED);
    }
    if (conflicts) {
        printf("\nUnmerged paths:\n  (use \"git add <file>...\" to mark resolution)\n");
        for (size_t i = 0; i < n; i++) {
            const git_status_entry *e = git_status_byindex(list, i);
            if (!(e->status & GIT_STATUS_CONFLICTED)) continue;
            const git_diff_delta *d = e->index_to_workdir ? e->index_to_workdir : e->head_to_index;
            printf("\t%sboth modified:   %s%s\n", col("\033[31m"), d ? show_path(repo, d->new_file.path) : "?",
                   col("\033[0m"));
        }
    }
    if (staged) {
        printf("\nChanges to be committed:\n  (use \"git restore --staged <file>...\" to unstage)\n");
        for (size_t i = 0; i < n; i++) {
            const git_status_entry *e = git_status_byindex(list, i);
            if (!e->head_to_index || (e->status & GIT_STATUS_CONFLICTED)) continue;
            printf("\t%s%s", col("\033[32m"), index_word(e->status));
            if (e->status & GIT_STATUS_INDEX_RENAMED)
                printf("%s -> ", show_path(repo, e->head_to_index->old_file.path));
            printf("%s%s\n", show_path(repo, e->head_to_index->new_file.path), col("\033[0m"));
        }
    }
    if (changed) {
        printf("\nChanges not staged for commit:\n  (use \"git add <file>...\" to update what will be "
               "committed)\n  (use \"git restore <file>...\" to discard changes in working directory)\n");
        for (size_t i = 0; i < n; i++) {
            const git_status_entry *e = git_status_byindex(list, i);
            if (!(e->status & (GIT_STATUS_WT_MODIFIED | GIT_STATUS_WT_DELETED | GIT_STATUS_WT_TYPECHANGE)) ||
                (e->status & GIT_STATUS_CONFLICTED))
                continue;
            printf("\t%s%s%s%s\n", col("\033[31m"), wt_word(e->status),
                   show_path(repo, e->index_to_workdir->new_file.path), col("\033[0m"));
        }
    }
    if (untracked_n) {
        printf("\nUntracked files:\n  (use \"git add <file>...\" to include in what will be committed)\n");
        for (size_t i = 0; i < n; i++) {
            const git_status_entry *e = git_status_byindex(list, i);
            if (e->status & GIT_STATUS_WT_NEW)
                printf("\t%s%s%s\n", col("\033[31m"), show_path(repo, e->index_to_workdir->new_file.path),
                       col("\033[0m"));
        }
    }
    if (!staged && !conflicts) {
        if (changed) printf("\nno changes added to commit (use \"git add\" and/or \"git commit -a\")\n");
        else if (untracked_n)
            printf("\nnothing added to commit but untracked files present (use \"git add\" to track)\n");
        else printf("nothing to commit, working tree clean\n");
    }
    git_status_list_free(list);
    git_repository_free(repo);
    return 0;
}

/* ---- add, rm ---- */

static int add_verbose;

static int add_cb(const char *path, const char *matched, void *payload)
{
    (void)matched;
    git_repository *repo = payload;
    if (add_verbose) printf("add '%s'\n", show_path(repo, path));
    return 0;
}

/* git add [-A | -u] [-v] [-f] [--] <pathspec>... */
int cmd_add(int argc, char **argv)
{
    int all = 0, update = 0, force = 0, first = argc;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) { first = i + 1; break; }
        if (!strcmp(argv[i], "-A") || !strcmp(argv[i], "--all")) all = 1;
        else if (!strcmp(argv[i], "-u") || !strcmp(argv[i], "--update")) update = 1;
        else if (!strcmp(argv[i], "-v") || !strcmp(argv[i], "--verbose")) add_verbose = 1;
        else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--force")) force = 1;
        else if (argv[i][0] == '-' && argv[i][1]) {
            fprintf(stderr, "usage: git add [-A | -u] [-v] [-f] [--] <pathspec>...\n");
            return 129;
        } else { first = i; break; }
    }
    git_repository *repo = open_repo();
    if (first >= argc && !all && !update) {
        fprintf(stderr, "Nothing specified, nothing added.\nhint: Maybe you wanted to say 'git add .'?\n");
        return 0;
    }
    git_strarray ps;
    pathspec(repo, argc - first, argv + first, &ps);
    if (!ps.count && (all || update)) {     /* -A / -u alone: the whole tree */
        ps.strings[0] = strdup("*");
        ps.count = 1;
    }
    git_index *index;
    check(git_repository_index(&index, repo), "index");
    /* A path that matches nothing (not on disk, not in the index as a
       file or a directory) is an error, as in git. */
    for (size_t i = 0; i < ps.count; i++) {
        const char *p = ps.strings[i];
        if (strchr(p, '*')) continue;
        char full[2048], dir[2048];
        size_t pos;
        snprintf(full, sizeof full, "%s%s", git_repository_workdir(repo), p);
        snprintf(dir, sizeof dir, "%s/", p);
        if (access(full, F_OK) != 0 && !git_index_get_bypath(index, p, 0) &&
            git_index_find_prefix(&pos, index, dir) < 0)
            die("pathspec '%s' did not match any files", argv[first + (int)i]);
    }
    if (!update)
        check(git_index_add_all(index, &ps, force ? GIT_INDEX_ADD_FORCE : GIT_INDEX_ADD_DEFAULT, add_cb, repo),
              "add");
    /* Files that changed or went away (add_all only adds what exists). */
    check(git_index_update_all(index, &ps, add_verbose ? add_cb : NULL, repo), "add");
    check(git_index_write(index), "writing the index");
    git_index_free(index);
    pathspec_free(&ps);
    git_repository_free(repo);
    return 0;
}

struct rm_state {
    git_repository *repo;
    git_strarray *ps;
    int cached, recursive, quiet;
};

static int rm_cb(const char *path, const char *matched, void *payload)
{
    struct rm_state *st = payload;
    if (matched && strcmp(path, matched) && !st->recursive)
        die("not removing '%s' recursively without -r", show_path(st->repo, matched));
    if (!st->quiet) printf("rm '%s'\n", show_path(st->repo, path));
    if (!st->cached) {
        char full[2048];
        snprintf(full, sizeof full, "%s%s", git_repository_workdir(st->repo), path);
        if (unlink(full) < 0 && errno != ENOENT) die("cannot remove '%s': %s", path, strerror(errno));
        /* An emptied directory goes too, as with git. */
        char *slash;
        while ((slash = strrchr(full, '/')) && slash > full + strlen(git_repository_workdir(st->repo)) - 1) {
            *slash = 0;
            if (rmdir(full) < 0) break;
        }
    }
    return 0;                           /* remove it from the index */
}

/* git rm [--cached] [-r] [-q] [--] <path>... */
int cmd_rm(int argc, char **argv)
{
    struct rm_state st = { 0 };
    int first = argc;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) { first = i + 1; break; }
        if (!strcmp(argv[i], "--cached")) st.cached = 1;
        else if (!strcmp(argv[i], "-r")) st.recursive = 1;
        else if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet")) st.quiet = 1;
        else if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "--force")) continue;
        else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: git rm [--cached] [-r] [-q] [--] <path>...\n");
            return 129;
        } else { first = i; break; }
    }
    if (first >= argc) {
        fprintf(stderr, "usage: git rm [--cached] [-r] [-q] [--] <path>...\n");
        return 129;
    }
    st.repo = open_repo();
    git_strarray ps;
    pathspec(st.repo, argc - first, argv + first, &ps);
    st.ps = &ps;
    git_index *index;
    check(git_repository_index(&index, st.repo), "index");
    size_t before = git_index_entrycount(index);
    check(git_index_remove_all(index, &ps, rm_cb, &st), "rm");
    if (git_index_entrycount(index) == before)
        die("pathspec '%s' did not match any files", argv[first]);
    check(git_index_write(index), "writing the index");
    git_index_free(index);
    pathspec_free(&ps);
    git_repository_free(st.repo);
    return 0;
}

/* ---- commit ---- */

/* The author and committer: user.name and user.email from the
   configuration, now; as with git, GIT_AUTHOR_NAME, GIT_AUTHOR_EMAIL,
   GIT_AUTHOR_DATE and their GIT_COMMITTER_ forms override them. */
static git_signature *me(git_repository *repo, git_signature **author)
{
    git_signature *sig;
    if (git_signature_default_from_env(author, &sig, repo) < 0) {
        fprintf(stderr, "Author identity unknown\n\n*** Please tell me who you are.\n\nRun\n\n"
                        "  git config --global user.email \"you@example.com\"\n"
                        "  git config --global user.name \"Your Name\"\n\n"
                        "to set your account's default identity.\n");
        exit(128);
    }
    return sig;
}

/* No -m: write a template to .git/COMMIT_EDITMSG and open an editor on it
   ($GIT_EDITOR, $EDITOR or /bin/edit), as git does. */
static char *edit_message(git_repository *repo, const char *initial)
{
    char path[1024];
    snprintf(path, sizeof path, "%sCOMMIT_EDITMSG", git_repository_path(repo));
    FILE *f = fopen(path, "w");
    if (!f) die("cannot write %s: %s", path, strerror(errno));
    fprintf(f, "%s\n# Please enter the commit message for your changes. Lines starting\n"
               "# with '#' will be ignored, and an empty message aborts the commit.\n",
            initial ? initial : "");
    fclose(f);
    const char *editor = getenv("GIT_EDITOR");
    if (!editor || !*editor) editor = getenv("EDITOR");
    if (!editor || !*editor) editor = "/bin/edit";
    char *args[] = { (char *)editor, path, NULL };
    pid_t pid;
    int st;
    if (posix_spawnp(&pid, editor, NULL, NULL, args, environ) != 0)
        die("cannot run the editor '%s' (or give the message with -m)", editor);
    if (waitpid(pid, &st, 0) < 0 || !WIFEXITED(st) || WEXITSTATUS(st) != 0)
        die("there was a problem with the editor '%s'", editor);
    f = fopen(path, "r");
    if (!f) die("cannot read %s", path);
    size_t cap = 4096, len = 0;
    char *msg = malloc(cap);
    int c;
    while ((c = fgetc(f)) != EOF) {
        if (len + 1 >= cap) msg = realloc(msg, cap *= 2);
        msg[len++] = (char)c;
    }
    msg[len] = 0;
    fclose(f);
    return msg;
}

static void commit_summary(git_repository *repo, git_commit *c, git_tree *old_tree)
{
    git_reference *head;
    const char *branch = "HEAD";
    if (git_repository_head(&head, repo) == 0 && !git_repository_head_detached(repo))
        branch = git_reference_shorthand(head);
    printf("[%s%s %s] %s\n", branch, git_commit_parentcount(c) ? "" : " (root-commit)",
           short_id(git_commit_id(c)), git_commit_summary(c));
    git_tree *tree;
    git_commit_tree(&tree, c);
    git_diff_options o;
    git_diff_options_init(&o, GIT_DIFF_OPTIONS_VERSION);
    git_diff *diff;
    if (git_diff_tree_to_tree(&diff, repo, old_tree, tree, &o) == 0) {
        git_diff_find_similar(diff, NULL);
        git_diff_stats *stats;
        if (git_diff_get_stats(&stats, diff) == 0) {
            size_t files = git_diff_stats_files_changed(stats), ins = git_diff_stats_insertions(stats),
                   del = git_diff_stats_deletions(stats);
            printf(" %zu file%s changed", files, files == 1 ? "" : "s");
            if (ins || !del) printf(", %zu insertion%s(+)", ins, ins == 1 ? "" : "s");
            if (del) printf(", %zu deletion%s(-)", del, del == 1 ? "" : "s");
            putchar('\n');
            git_diff_stats_free(stats);
        }
        for (size_t i = 0; i < git_diff_num_deltas(diff); i++) {
            const git_diff_delta *d = git_diff_get_delta(diff, i);
            if (d->status == GIT_DELTA_ADDED)
                printf(" create mode %06o %s\n", d->new_file.mode, d->new_file.path);
            else if (d->status == GIT_DELTA_DELETED)
                printf(" delete mode %06o %s\n", d->old_file.mode, d->old_file.path);
            else if (d->status == GIT_DELTA_RENAMED)
                printf(" rename %s => %s (%d%%)\n", d->old_file.path, d->new_file.path, d->similarity);
        }
        git_diff_free(diff);
    }
    git_tree_free(tree);
}

/* A merge that stopped for conflicts left MERGE_HEAD: the commit that
   finishes it has those commits as further parents. */
static int merge_head_cb(const git_oid *id, void *payload)
{
    git_oid *heads = payload;
    for (int i = 0; i < 8; i++)
        if (git_oid_is_zero(&heads[i])) {
            heads[i] = *id;
            break;
        }
    return 0;
}

/* git commit [-a] [-q] [--amend] [--allow-empty] [--no-edit] [-S[<key>] | --no-gpg-sign]
              (-m <msg>... | -F <file>) */
int cmd_commit(int argc, char **argv)
{
    int all = 0, quiet = 0, amend = 0, allow_empty = 0, no_edit = 0, sign = -1;
    const char *sign_key = NULL;
    char *message = NULL;
    size_t mlen = 0;
    const char *file = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if ((!strcmp(a, "-m") || !strcmp(a, "--message")) && i + 1 < argc) {
            /* Several -m: paragraphs, as git joins them. */
            const char *m = argv[++i];
            message = realloc(message, mlen + strlen(m) + 3);
            if (mlen) { strcpy(message + mlen, "\n\n"); mlen += 2; }
            strcpy(message + mlen, m);
            mlen += strlen(m);
        } else if (!strncmp(a, "-m", 2) && a[2]) {
            message = strdup(a + 2);
            mlen = strlen(message);
        } else if ((!strcmp(a, "-F") || !strcmp(a, "--file")) && i + 1 < argc) file = argv[++i];
        else if (!strcmp(a, "-a") || !strcmp(a, "--all")) all = 1;
        else if (!strcmp(a, "-am") && i + 1 < argc) { all = 1; message = strdup(argv[++i]); mlen = strlen(message); }
        else if (!strcmp(a, "-q") || !strcmp(a, "--quiet")) quiet = 1;
        else if (!strcmp(a, "--amend")) amend = 1;
        else if (!strcmp(a, "--allow-empty")) allow_empty = 1;
        else if (!strcmp(a, "--no-edit")) no_edit = 1;
        else if (!strcmp(a, "-S") || !strcmp(a, "--gpg-sign")) sign = 1;
        else if (!strncmp(a, "-S", 2)) { sign = 1; sign_key = a + 2; }
        else if (!strncmp(a, "--gpg-sign=", 11)) { sign = 1; sign_key = a + 11; }
        else if (!strcmp(a, "--no-gpg-sign")) sign = 0;
        else {
            fprintf(stderr, "usage: git commit [-a] [-q] [--amend] [--allow-empty] [--no-edit] "
                            "[-S[<key>] | --no-gpg-sign] (-m <msg> | -F <file>)\n");
            return 129;
        }
    }
    git_repository *repo = open_repo();
    git_signature *author, *sig = me(repo, &author);
    git_index *index;
    check(git_repository_index(&index, repo), "index");
    if (git_index_has_conflicts(index))
        die("Committing is not possible because you have unmerged files.");
    if (all) {
        check(git_index_update_all(index, NULL, NULL, NULL), "commit -a");
        check(git_index_write(index), "writing the index");
    }
    git_oid tree_id;
    check(git_index_write_tree(&tree_id, index), "writing the tree");
    git_tree *tree;
    check(git_tree_lookup(&tree, repo, &tree_id), "tree");

    git_commit *parent = head_commit(repo);
    if (amend && !parent) die("You have nothing to amend.");
    git_oid merge_heads[8] = { 0 };
    int merging = git_repository_state(repo) == GIT_REPOSITORY_STATE_MERGE;
    if (merging && amend) die("You are in the middle of a merge -- cannot amend.");
    if (merging) git_repository_mergehead_foreach(repo, merge_head_cb, merge_heads);
    git_tree *old_tree = NULL;
    git_commit *base = parent;          /* what the summary compares with */
    if (amend && git_commit_parentcount(parent)) git_commit_parent(&base, parent, 0);
    else if (amend) base = NULL;
    if (base) git_commit_tree(&old_tree, base);
    if (!amend && !allow_empty && !merging && parent && git_oid_equal(git_tree_id(old_tree), &tree_id)) {
        printf("nothing to commit, working tree clean\n");
        return 1;
    }
    if (!amend && !allow_empty && !parent && git_index_entrycount(index) == 0) {
        printf("nothing to commit (create/copy files and use \"git add\" to track)\n");
        return 1;
    }

    if (file) {
        FILE *f = strcmp(file, "-") ? fopen(file, "r") : stdin;
        if (!f) die("could not read log file '%s': %s", file, strerror(errno));
        size_t cap = 4096;
        message = malloc(cap);
        mlen = 0;
        int c;
        while ((c = fgetc(f)) != EOF) {
            if (mlen + 1 >= cap) message = realloc(message, cap *= 2);
            message[mlen++] = (char)c;
        }
        message[mlen] = 0;
        if (f != stdin) fclose(f);
    }
    /* The default message: the amended commit's, or the merge's
       ("Merge branch 'topic'"); --no-edit takes it as it is. */
    git_buf merge_msg = { 0 };
    const char *initial = amend ? git_commit_message(parent) : NULL;
    if (merging && git_repository_message(&merge_msg, repo) == 0) initial = merge_msg.ptr;
    if (!message && no_edit && initial) message = strdup(initial);
    if (!message) message = edit_message(repo, initial);
    git_buf_dispose(&merge_msg);
    git_buf clean = { 0 };
    check(git_message_prettify(&clean, message, 1, '#'), "message");
    if (!clean.size) {
        fprintf(stderr, "Aborting commit due to empty commit message.\n");
        return 1;
    }

    git_oid id;
    sign = sign_wanted(repo, sign, "commit.gpgsign");
    if (amend && sign) {
        /* As git_commit_amend: the old author and parents, a new committer. */
        const git_commit *parents[9];
        size_t np = git_commit_parentcount(parent);
        if (np > 9) np = 9;
        for (size_t i = 0; i < np; i++)
            check(git_commit_parent((git_commit **)&parents[i], parent, (unsigned)i), "commit --amend");
        signed_commit(&id, repo, sign_key, git_commit_author(parent), sig, clean.ptr, tree, np, parents,
                      " (amend)");
    } else if (amend) {
        check(git_commit_amend(&id, parent, "HEAD", NULL, sig, NULL, clean.ptr, tree), "commit --amend");
    } else if (sign) {
        const git_commit *parents[9] = { parent };
        size_t np = parent ? 1 : 0;
        for (int i = 0; i < 8 && !git_oid_is_zero(&merge_heads[i]); i++)
            check(git_commit_lookup((git_commit **)&parents[np++], repo, &merge_heads[i]), "MERGE_HEAD");
        signed_commit(&id, repo, sign_key, author, sig, clean.ptr, tree, np, parents,
                      merging ? " (merge)" : parent ? "" : " (initial)");
        if (merging) check(git_repository_state_cleanup(repo), "commit");   /* the merge is done */
    } else {
        const git_commit *parents[9] = { parent };
        size_t np = parent ? 1 : 0;
        for (int i = 0; i < 8 && !git_oid_is_zero(&merge_heads[i]); i++)
            check(git_commit_lookup((git_commit **)&parents[np++], repo, &merge_heads[i]), "MERGE_HEAD");
        check(git_commit_create(&id, repo, "HEAD", author, sig, NULL, clean.ptr, tree, np, parents), "commit");
        if (merging) check(git_repository_state_cleanup(repo), "commit");   /* the merge is done */
    }
    git_commit *c;
    check(git_commit_lookup(&c, repo, &id), "commit");
    if (!quiet) commit_summary(repo, c, old_tree);
    git_commit_free(c);
    git_buf_dispose(&clean);
    git_repository_free(repo);
    return 0;
}

/* ---- restore, reset ---- */

/* git restore [--staged] [--worktree] [--source=<rev>] [--] <path>... */
int cmd_restore(int argc, char **argv)
{
    int staged = 0, worktree = 0, first = argc;
    const char *source = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) { first = i + 1; break; }
        if (!strcmp(argv[i], "--staged") || !strcmp(argv[i], "-S")) staged = 1;
        else if (!strcmp(argv[i], "--worktree") || !strcmp(argv[i], "-W")) worktree = 1;
        else if (!strncmp(argv[i], "--source=", 9)) source = argv[i] + 9;
        else if ((!strcmp(argv[i], "-s") || !strcmp(argv[i], "--source")) && i + 1 < argc) source = argv[++i];
        else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: git restore [--staged] [--worktree] [--source=<rev>] [--] <path>...\n");
            return 129;
        } else { first = i; break; }
    }
    if (first >= argc) die("you must specify path(s) to restore");
    if (!staged) worktree = 1;
    git_repository *repo = open_repo();
    git_strarray ps;
    pathspec(repo, argc - first, argv + first, &ps);
    if (staged) {
        /* index <- HEAD (or the source) for these paths */
        git_object *src = source ? rev_object(repo, source) : (git_object *)head_commit(repo);
        check(git_reset_default(repo, src, &ps), "restore --staged");
        git_object_free(src);
    }
    if (worktree) {
        /* working tree <- index (or the source) */
        git_checkout_options o;
        git_checkout_options_init(&o, GIT_CHECKOUT_OPTIONS_VERSION);
        o.checkout_strategy = GIT_CHECKOUT_FORCE;
        o.paths = ps;
        if (source && !staged) {
            git_commit *c = rev_commit(repo, source);
            check(git_checkout_tree(repo, (git_object *)c, &o), "restore");
            git_commit_free(c);
        } else {
            check(git_checkout_index(repo, NULL, &o), "restore");
        }
    }
    pathspec_free(&ps);
    git_repository_free(repo);
    return 0;
}

/* git reset [--soft | --mixed | --hard] [<commit>]   or   git reset [<commit>] -- <path>... */
int cmd_reset(int argc, char **argv)
{
    git_reset_t mode = GIT_RESET_MIXED;
    const char *target = NULL;
    int first = argc, quiet = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) { first = i + 1; break; }
        if (!strcmp(argv[i], "--soft")) mode = GIT_RESET_SOFT;
        else if (!strcmp(argv[i], "--mixed")) mode = GIT_RESET_MIXED;
        else if (!strcmp(argv[i], "--hard")) mode = GIT_RESET_HARD;
        else if (!strcmp(argv[i], "-q") || !strcmp(argv[i], "--quiet")) quiet = 1;
        else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: git reset [--soft | --mixed | --hard] [<commit>]\n"
                            "   or: git reset [<commit>] -- <path>...\n");
            return 129;
        } else if (!target) target = argv[i];
        else { first = i; break; }
    }
    git_repository *repo = open_repo();
    /* "git reset file": a path, not a commit, if no such revision. */
    git_object *probe = NULL;
    if (target && first == argc && git_revparse_single(&probe, repo, target) < 0) {
        first = 0;
        argv[0] = (char *)target;
        target = NULL;
        argc = 1;
    }
    git_object_free(probe);
    if (first < argc) {                 /* unstage paths: index <- commit */
        git_strarray ps;
        pathspec(repo, argc - first, argv + first, &ps);
        git_object *src = target ? (git_object *)rev_commit(repo, target) : (git_object *)head_commit(repo);
        check(git_reset_default(repo, src, &ps), "reset");
        git_object_free(src);
        pathspec_free(&ps);
        git_repository_free(repo);
        return 0;
    }
    git_commit *c = rev_commit(repo, target ? target : "HEAD");
    git_checkout_options o;
    git_checkout_options_init(&o, GIT_CHECKOUT_OPTIONS_VERSION);
    check(git_reset(repo, (git_object *)c, mode, &o), "reset");
    if (!quiet && mode == GIT_RESET_HARD)
        printf("HEAD is now at %s %s\n", short_id(git_commit_id(c)), git_commit_summary(c));
    if (!quiet && mode == GIT_RESET_MIXED) {
        git_status_list *list = status_list(repo, 0);
        int shown = 0;
        for (size_t i = 0; i < git_status_list_entrycount(list); i++) {
            const git_status_entry *e = git_status_byindex(list, i);
            if (!e->index_to_workdir) continue;
            if (!shown++) printf("Unstaged changes after reset:\n");
            printf("%c\t%s\n", short_code(e->status, 0), show_path(repo, e->index_to_workdir->new_file.path));
        }
        git_status_list_free(list);
    }
    git_commit_free(c);
    git_repository_free(repo);
    return 0;
}
