/*
 * Reading history: git log, show, diff.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "git.h"

/* ---- decorations: which refs point at a commit ("HEAD -> master,
   origin/master, tag: v1.0") ---- */

struct decor {
    git_oid id;
    char text[160];
};
static struct decor *decors;
static size_t ndecor;

static void decor_add(const git_oid *id, const char *name)
{
    for (size_t i = 0; i < ndecor; i++) {
        if (!git_oid_equal(&decors[i].id, id)) continue;
        size_t l = strlen(decors[i].text);
        snprintf(decors[i].text + l, sizeof decors[i].text - l, ", %s", name);
        return;
    }
    decors = realloc(decors, (ndecor + 1) * sizeof *decors);
    decors[ndecor].id = *id;
    snprintf(decors[ndecor].text, sizeof decors[ndecor].text, "%s", name);
    ndecor++;
}

static void decor_load(git_repository *repo)
{
    git_reference *head = NULL;
    const char *head_branch = NULL;
    if (git_repository_head(&head, repo) == 0) {
        char t[160];
        if (git_repository_head_detached(repo)) {
            decor_add(git_reference_target(head), "HEAD");
        } else {
            head_branch = git_reference_name(head);
            snprintf(t, sizeof t, "HEAD -> %s", git_reference_shorthand(head));
            decor_add(git_reference_target(head), t);
        }
    }
    git_reference_iterator *it;
    git_reference *ref;
    if (git_reference_iterator_new(&it, repo) < 0) return;
    while (git_reference_next(&ref, it) == 0) {
        const char *name = git_reference_name(ref);
        /* The branch HEAD is on is already shown ("HEAD -> it"); symbolic
           refs (origin/HEAD) only repeat another. */
        if ((head_branch && !strcmp(name, head_branch)) || git_reference_type(ref) != GIT_REFERENCE_DIRECT) {
            git_reference_free(ref);
            continue;
        }
        git_object *target;
        if (git_reference_peel(&target, ref, GIT_OBJECT_COMMIT) == 0) {
            char t[160];
            snprintf(t, sizeof t, "%s%s", git_reference_is_tag(ref) ? "tag: " : "", git_reference_shorthand(ref));
            decor_add(git_object_id(target), t);
            git_object_free(target);
        }
        git_reference_free(ref);
    }
    git_reference_iterator_free(it);
    git_reference_free(head);
}

static const char *decor_of(const git_oid *id)
{
    for (size_t i = 0; i < ndecor; i++)
        if (git_oid_equal(&decors[i].id, id)) return decors[i].text;
    return NULL;
}

/* git's default date: "Sat Dec 12 04:39:00 2026 +0100", in the author's
   own time zone. */
static void format_date(char *out, size_t cap, const git_time *t)
{
    time_t local = (time_t)(t->time + (git_time_t)t->offset * 60);
    struct tm tm;
    gmtime_r(&local, &tm);
    char d[64];
    strftime(d, sizeof d, "%a %b %e %H:%M:%S %Y", &tm);
    int off = t->offset < 0 ? -t->offset : t->offset;
    snprintf(out, cap, "%s %c%02d%02d", d, t->offset < 0 ? '-' : '+', off / 60, off % 60);
}

/* --show-signature: git prints the check between "commit" and "Author". */
static int show_signature;

static void print_header(const git_commit *c, int oneline)
{
    const git_oid *id = git_commit_id(c);
    const char *d = decor_of(id);
    if (oneline) {
        printf("%s%s%s", col("\033[33m"), short_id(id), col("\033[0m"));
        if (d) printf(" %s(%s)%s", col("\033[33m"), d, col("\033[0m"));
        printf(" %s\n", git_commit_summary((git_commit *)c));
        return;
    }
    char hex[GIT_OID_HEXSZ + 1], date[96];
    git_oid_tostr(hex, sizeof hex, id);
    printf("%scommit %s%s", col("\033[33m"), hex, col("\033[0m"));
    if (d) printf(" %s(%s%s%s)%s", col("\033[33m"), col("\033[1;36m"), d, col("\033[33m"), col("\033[0m"));
    putchar('\n');
    if (git_commit_parentcount(c) > 1) {
        printf("Merge:");
        for (unsigned i = 0; i < git_commit_parentcount(c); i++)
            printf(" %s", short_id(git_commit_parent_id(c, i)));
        putchar('\n');
    }
    if (show_signature) {
        fflush(stdout);
        verify_commit_signature(git_commit_owner(c), id, stdout);
    }
    const git_signature *a = git_commit_author(c);
    format_date(date, sizeof date, &a->when);
    printf("Author: %s <%s>\nDate:   %s\n\n", a->name, a->email, date);
    /* The message, each line indented by four spaces. */
    const char *m = git_commit_message(c);
    while (*m) {
        const char *nl = strchr(m, '\n');
        int n = nl ? (int)(nl - m) : (int)strlen(m);
        printf("    %.*s\n", n, m);
        m += n + (nl != NULL);
    }
}

/* ---- patches ---- */

static int print_line(const git_diff_delta *d, const git_diff_hunk *h, const git_diff_line *l, void *payload)
{
    (void)d;
    (void)h;
    (void)payload;
    const char *c = "";
    switch (l->origin) {
    case GIT_DIFF_LINE_ADDITION: c = col("\033[32m"); break;
    case GIT_DIFF_LINE_DELETION: c = col("\033[31m"); break;
    case GIT_DIFF_LINE_FILE_HDR: c = col("\033[1m"); break;
    case GIT_DIFF_LINE_HUNK_HDR: c = col("\033[36m"); break;
    }
    fputs(c, stdout);
    if (l->origin == GIT_DIFF_LINE_ADDITION || l->origin == GIT_DIFF_LINE_DELETION ||
        l->origin == GIT_DIFF_LINE_CONTEXT)
        putchar(l->origin);
    fwrite(l->content, 1, l->content_len, stdout);
    if (*c) fputs(col("\033[0m"), stdout);
    return 0;
}

static void print_diff(git_diff *diff, int stat, int name_only)
{
    if (stat) {
        git_diff_stats *s;
        git_buf b = { 0 };
        if (git_diff_get_stats(&s, diff) == 0 && git_diff_stats_to_buf(&b, s, GIT_DIFF_STATS_FULL, 80) == 0)
            fwrite(b.ptr, 1, b.size, stdout);
        git_buf_dispose(&b);
        git_diff_stats_free(s);
        return;
    }
    if (name_only) {
        for (size_t i = 0; i < git_diff_num_deltas(diff); i++)
            printf("%s\n", git_diff_get_delta(diff, i)->new_file.path);
        return;
    }
    git_diff_print(diff, GIT_DIFF_FORMAT_PATCH, print_line, NULL);
}

/* The commit's changes against its first parent (or everything, for the
   first commit). */
static git_diff *commit_diff(git_repository *repo, git_commit *c, const git_diff_options *o)
{
    git_tree *tree, *ptree = NULL;
    git_commit *parent = NULL;
    git_commit_tree(&tree, c);
    if (git_commit_parentcount(c) && git_commit_parent(&parent, c, 0) == 0) git_commit_tree(&ptree, parent);
    git_diff *diff;
    check(git_diff_tree_to_tree(&diff, repo, ptree, tree, o), "diff");
    git_diff_find_similar(diff, NULL);
    git_tree_free(tree);
    git_tree_free(ptree);
    git_commit_free(parent);
    return diff;
}

/* ---- log ---- */

/* git log [--oneline] [--all] [-n N | -N] [-p] [--stat] [<revision>] [[--] <path>...] */
int cmd_log(int argc, char **argv)
{
    int oneline = 0, patch = 0, stat = 0, all = 0, first_path = argc;
    long max = -1;
    const char *rev = NULL;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) { first_path = i + 1; break; }
        if (!strcmp(a, "--oneline")) oneline = 1;
        else if (!strcmp(a, "--all")) all = 1;
        else if (!strcmp(a, "-p") || !strcmp(a, "--patch")) patch = 1;
        else if (!strcmp(a, "--stat")) stat = 1;
        else if (!strcmp(a, "--show-signature")) show_signature = 1;
        else if (!strcmp(a, "-n") && i + 1 < argc) max = atol(argv[++i]);
        else if (!strncmp(a, "--max-count=", 12)) max = atol(a + 12);
        else if (a[0] == '-' && a[1] >= '0' && a[1] <= '9') max = atol(a + 1);
        else if (a[0] == '-') {
            fprintf(stderr, "usage: git log [--oneline] [--all] [-n <n>] [-p] [--stat] [--show-signature] [<revision>] "
                            "[[--] <path>...]\n");
            return 129;
        } else if (!rev) rev = a;
        else { first_path = i; break; }
    }
    git_repository *repo = open_repo();
    git_revwalk *walk;
    check(git_revwalk_new(&walk, repo), "log");
    /* Newest first, but never a parent before its child: commits made in
       the same second (as in a script) would otherwise come out mixed. */
    git_revwalk_sorting(walk, GIT_SORT_TOPOLOGICAL | GIT_SORT_TIME);
    if (all) {
        check(git_revwalk_push_glob(walk, "*"), "log --all");     /* every ref */
        git_revwalk_push_head(walk);
    } else if (rev && strstr(rev, "..")) {
        check(git_revwalk_push_range(walk, rev), rev);
    } else if (rev) {
        git_commit *c = rev_commit(repo, rev);
        check(git_revwalk_push(walk, git_commit_id(c)), "log");
        git_commit_free(c);
    } else if (git_revwalk_push_head(walk) < 0) {
        git_reference *h;
        const char *b = "master";
        if (git_reference_lookup(&h, repo, "HEAD") == 0 && git_reference_symbolic_target(h))
            b = git_reference_symbolic_target(h) + 11;
        die("your current branch '%s' does not have any commits yet", b);
    }
    git_strarray ps = { 0 };
    git_pathspec *spec = NULL;
    if (first_path < argc) {
        pathspec(repo, argc - first_path, argv + first_path, &ps);
        check(git_pathspec_new(&spec, &ps), "pathspec");
    }
    decor_load(repo);
    git_diff_options o;
    git_diff_options_init(&o, GIT_DIFF_OPTIONS_VERSION);
    if (ps.count) o.pathspec = ps;
    git_oid id;
    long shown = 0;
    while ((max < 0 || shown < max) && git_revwalk_next(&id, walk) == 0) {
        git_commit *c;
        if (git_commit_lookup(&c, repo, &id) < 0) continue;
        if (spec) {                     /* only commits that touch the paths */
            git_diff *d = commit_diff(repo, c, &o);
            size_t n = git_diff_num_deltas(d);
            git_diff_free(d);
            if (!n) {
                git_commit_free(c);
                continue;
            }
        }
        if (shown++ && !oneline) putchar('\n');
        print_header(c, oneline);
        if (patch || stat) {
            git_diff *d = commit_diff(repo, c, &o);
            if (!oneline) putchar('\n');
            print_diff(d, stat && !patch, 0);
            git_diff_free(d);
        }
        git_commit_free(c);
    }
    git_pathspec_free(spec);
    git_revwalk_free(walk);
    git_repository_free(repo);
    return 0;
}

/* ---- show ---- */

/* git show [--stat] [<object>]: a commit with its patch, a tag, or a file
   ("HEAD:README.md"). */
int cmd_show(int argc, char **argv)
{
    const char *what = "HEAD";
    int stat = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--stat")) stat = 1;
        else if (!strcmp(argv[i], "--show-signature")) show_signature = 1;
        else if (argv[i][0] == '-') {
            fprintf(stderr, "usage: git show [--stat] [--show-signature] [<object>]\n");
            return 129;
        } else what = argv[i];
    }
    git_repository *repo = open_repo();
    git_object *obj = rev_object(repo, what);
    decor_load(repo);
    if (git_object_type(obj) == GIT_OBJECT_TAG) {
        git_tag *t = (git_tag *)obj;
        const git_signature *s = git_tag_tagger(t);
        char date[96] = "";
        if (s) format_date(date, sizeof date, &s->when);
        printf("tag %s\nTagger: %s <%s>\nDate:   %s\n\n%s\n", git_tag_name(t), s ? s->name : "?",
               s ? s->email : "?", date, git_tag_message(t) ? git_tag_message(t) : "");
        git_object *peeled;
        check(git_tag_peel(&peeled, t), "tag");
        git_object_free(obj);
        obj = peeled;
    }
    switch (git_object_type(obj)) {
    case GIT_OBJECT_COMMIT: {
        git_commit *c = (git_commit *)obj;
        print_header(c, 0);
        git_diff_options o;
        git_diff_options_init(&o, GIT_DIFF_OPTIONS_VERSION);
        git_diff *d = commit_diff(repo, c, &o);
        putchar('\n');
        print_diff(d, stat, 0);
        git_diff_free(d);
        break;
    }
    case GIT_OBJECT_BLOB:
        fwrite(git_blob_rawcontent((git_blob *)obj), 1, (size_t)git_blob_rawsize((git_blob *)obj), stdout);
        break;
    case GIT_OBJECT_TREE: {
        git_tree *t = (git_tree *)obj;
        printf("tree %s\n\n", what);
        for (size_t i = 0; i < git_tree_entrycount(t); i++) {
            const git_tree_entry *e = git_tree_entry_byindex(t, i);
            printf("%s%s\n", git_tree_entry_name(e), git_tree_entry_type(e) == GIT_OBJECT_TREE ? "/" : "");
        }
        break;
    }
    default:
        break;
    }
    git_object_free(obj);
    git_repository_free(repo);
    return 0;
}

/* ---- diff ---- */

/* git diff [--cached | --staged] [--stat] [--name-only] [--exit-code | --quiet]
            [<commit> [<commit>]] [[--] <path>...] */
int cmd_diff(int argc, char **argv)
{
    int cached = 0, stat = 0, name_only = 0, exit_code = 0, quiet = 0, first_path = argc;
    const char *revs[2] = { NULL, NULL };
    int nrev = 0;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) { first_path = i + 1; break; }
        if (!strcmp(a, "--cached") || !strcmp(a, "--staged")) cached = 1;
        else if (!strcmp(a, "--stat")) stat = 1;
        else if (!strcmp(a, "--name-only")) name_only = 1;
        else if (!strcmp(a, "--exit-code")) exit_code = 1;
        else if (!strcmp(a, "--quiet")) quiet = exit_code = 1;
        else if (a[0] == '-') {
            fprintf(stderr, "usage: git diff [--cached] [--stat] [--name-only] [--exit-code] [<commit> "
                            "[<commit>]] [[--] <path>...]\n");
            return 129;
        } else if (nrev < 2) revs[nrev++] = a;
        else { first_path = i; break; }
    }
    git_repository *repo = open_repo();
    /* "git diff a..b" = "git diff a b" */
    char range[2][256];
    if (nrev == 1 && strstr(revs[0], "..")) {
        const char *dots = strstr(revs[0], "..");
        snprintf(range[0], sizeof range[0], "%.*s", (int)(dots - revs[0]), revs[0]);
        snprintf(range[1], sizeof range[1], "%s", dots + 2);
        revs[0] = range[0][0] ? range[0] : "HEAD";
        revs[1] = range[1][0] ? range[1] : "HEAD";
        nrev = 2;
    }
    /* A lone argument that is no revision is a path ("git diff file"). */
    git_object *probe = NULL;
    for (int r = nrev - 1; r >= 0; r--) {
        if (git_revparse_single(&probe, repo, revs[r]) == 0) {
            git_object_free(probe);
            continue;
        }
        if (first_path == argc) {
            first_path = argc - (nrev - r);
            nrev = r;
        }
    }
    git_diff_options o;
    git_diff_options_init(&o, GIT_DIFF_OPTIONS_VERSION);
    git_strarray ps = { 0 };
    if (first_path < argc) {
        pathspec(repo, argc - first_path, argv + first_path, &ps);
        o.pathspec = ps;
    }
    git_diff *diff;
    git_tree *a = NULL, *b = NULL;
    git_commit *c;
    if (nrev == 2) {                    /* two commits */
        c = rev_commit(repo, revs[0]);
        git_commit_tree(&a, c);
        git_commit_free(c);
        c = rev_commit(repo, revs[1]);
        git_commit_tree(&b, c);
        git_commit_free(c);
        check(git_diff_tree_to_tree(&diff, repo, a, b, &o), "diff");
    } else if (nrev == 1 || cached) {   /* a commit (HEAD) against the index or the working tree */
        c = nrev ? rev_commit(repo, revs[0]) : head_commit(repo);
        if (c) git_commit_tree(&a, c);
        git_commit_free(c);
        if (cached) check(git_diff_tree_to_index(&diff, repo, a, NULL, &o), "diff");
        else check(git_diff_tree_to_workdir_with_index(&diff, repo, a, &o), "diff");
    } else {                            /* index against the working tree */
        check(git_diff_index_to_workdir(&diff, repo, NULL, &o), "diff");
    }
    if (nrev == 2 || cached) git_diff_find_similar(diff, NULL);
    size_t n = git_diff_num_deltas(diff);
    if (!quiet) print_diff(diff, stat, name_only);
    git_diff_free(diff);
    git_tree_free(a);
    git_tree_free(b);
    git_repository_free(repo);
    return exit_code && n ? 1 : 0;
}
