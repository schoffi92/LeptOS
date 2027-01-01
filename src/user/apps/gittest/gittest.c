/*
 * gittest - boot checks of /bin/git, offline: it runs the real command
 * the way a person would and checks what it says.
 *
 * init, config, add, commit, status, diff, log, branch, switch, rm, show,
 * restore, and paths typed from a subdirectory. Each git runs with its
 * output going to a file (there are no pipes; posix_spawn opens the file
 * for it), which is then read back. Prints PASS/FAIL lines; SKIP if
 * there is no /bin/git.
 */
#include <fcntl.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

static int failures;
static char dir[64], out_path[96];
static char out[8192];                  /* the last command's output */

static void check(int ok, const char *what)
{
    printf("gittest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("gittest:   the output was: \"%s\"\n", out);
        failures++;
    }
}

/* Run git with these arguments (NULL-terminated) in `cwd`; its stdout and
   stderr end up in out[]. Returns the exit code. */
static int git(const char *cwd, ...)
{
    char *args[24] = { "git", "-C", (char *)cwd };
    int n = 3;
    va_list ap;
    va_start(ap, cwd);
    for (char *a; n < 23 && (a = va_arg(ap, char *));) args[n++] = a;
    va_end(ap);
    args[n] = NULL;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 1, out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    pid_t pid;
    int st = -1;
    if (posix_spawn(&pid, "/bin/git", &fa, NULL, args, environ) != 0 || waitpid(pid, &st, 0) < 0)
        st = -1;
    posix_spawn_file_actions_destroy(&fa);
    out[0] = 0;
    FILE *f = fopen(out_path, "r");
    if (f) {
        size_t len = fread(out, 1, sizeof out - 1, f);
        out[len] = 0;
        fclose(f);
    }
    while (strlen(out) && out[strlen(out) - 1] == '\n') out[strlen(out) - 1] = 0;
    return st >= 0 && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void put(const char *name, const char *text)
{
    char path[160];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

static int lines(const char *s)
{
    int n = *s ? 1 : 0;
    for (; *s; s++) n += *s == '\n';
    return n;
}

int main(void)
{
    if (access("/bin/git", X_OK) != 0) {
        printf("gittest: SKIP no /bin/git\n");
        return 0;
    }
    snprintf(dir, sizeof dir, "/tmp/gittest-%d", (int)getpid());
    snprintf(out_path, sizeof out_path, "/tmp/gittest-%d.out", (int)getpid());
    char sub[96];
    snprintf(sub, sizeof sub, "%s/sub", dir);

    check(git("/tmp", "init", "-q", dir, NULL) == 0, "init");
    git(dir, "config", "user.name", "Boot Test", NULL);
    git(dir, "config", "user.email", "boot@leptos.invalid", NULL);
    check(git(dir, "config", "user.name", NULL) == 0 && !strcmp(out, "Boot Test"), "config: set and get");

    put("a.txt", "one\ntwo\n");
    put("b.txt", "bee\n");
    git(dir, "status", "-s", NULL);
    check(!strcmp(out, "?? a.txt\n?? b.txt"), "status -s: two untracked files");
    check(git(dir, "add", ".", NULL) == 0, "add .");
    check(git(dir, "commit", "-q", "-m", "first", NULL) == 0, "commit (the root commit)");
    git(dir, "status", "-s", NULL);
    check(!out[0], "status -s: clean after the commit");

    /* git goes by size and time: an edit to the same size, at once after the
       commit; and one of a file whose time nobody knew (0, from a volume
       older than RatFS's times). */
    put("b.txt", "BEE\n");
    git(dir, "status", "-s", NULL);
    check(!strcmp(out, " M b.txt"), "status -s: an edit to the same size");
    put("b.txt", "bee\n");
    char b_path[160];
    snprintf(b_path, sizeof b_path, "%s/b.txt", dir);
    struct timeval none[2] = { { 0, 0 }, { 0, 0 } };
    check(utimes(b_path, none) == 0 && git(dir, "add", "b.txt", NULL) == 0, "a file without a time, in the index");
    git(dir, "status", "-s", NULL);
    check(!out[0], "status -s: unchanged");
    put("b.txt", "BEE\n");
    git(dir, "status", "-s", NULL);
    check(!strcmp(out, " M b.txt"), "status -s: it was edited to the same size");
    put("b.txt", "bee\n");

    put("a.txt", "one\nTWO\n");
    git(dir, "status", "-s", NULL);
    check(!strcmp(out, " M a.txt"), "status -s: a modified file");
    git(dir, "diff", NULL);
    check(strstr(out, "-two\n+TWO") != NULL, "diff: the changed line, as - and +");
    check(git(dir, "diff", "--exit-code", NULL) == 1, "diff --exit-code: 1 when there are changes");
    check(git(dir, "commit", "-q", "-a", "-m", "second", NULL) == 0, "commit -a");
    git(dir, "log", "--oneline", NULL);
    check(lines(out) == 2 && strstr(out, "second\n") && strstr(out, "first"), "log --oneline: newest first");

    /* Paths typed from a subdirectory are relative to it. */
    mkdir(sub, 0755);
    put("sub/c.txt", "sea\n");
    check(git(sub, "add", "c.txt", NULL) == 0, "add from a subdirectory");
    git(dir, "status", "-s", NULL);
    check(!strcmp(out, "A  sub/c.txt"), "status -s at the top: sub/c.txt staged");
    git(sub, "status", "-s", NULL);
    check(!strcmp(out, "A  c.txt"), "status -s in sub/: shown as c.txt");
    git(dir, "commit", "-q", "-m", "third", NULL);

    /* A branch: delete a file there; it is back on master. */
    check(git(dir, "switch", "-c", "topic", NULL) == 0, "switch -c topic");
    git(dir, "rm", "-q", "b.txt", NULL);
    git(dir, "commit", "-q", "-m", "no bee", NULL);
    char bpath[160];
    snprintf(bpath, sizeof bpath, "%s/b.txt", dir);
    check(access(bpath, F_OK) != 0, "rm + commit on topic: b.txt gone");
    git(dir, "switch", "master", NULL);
    check(access(bpath, F_OK) == 0, "switch master: b.txt back");
    git(dir, "branch", NULL);
    check(!strcmp(out, "* master\n  topic"), "branch: two, master current");
    check(git(dir, "branch", "-d", "topic", NULL) == 1, "branch -d refuses an unmerged branch");

    /* Undo: restore a changed file; show an old version. */
    put("a.txt", "scribbled\n");
    git(dir, "restore", "a.txt", NULL);
    git(dir, "status", "-s", NULL);
    check(!out[0], "restore: the change is gone");
    git(dir, "show", "HEAD~2:a.txt", NULL);
    check(!strcmp(out, "one\ntwo"), "show HEAD~2:a.txt: the first version");

    /* ---- Another repository: a bare one in /tmp stands in for a server
       (libgit2 pushes to and fetches from a directory directly). ---- */
    char bare[80], other[80];
    snprintf(bare, sizeof bare, "/tmp/gittest-%d.git", (int)getpid());
    snprintf(other, sizeof other, "/tmp/gittest-%d-b", (int)getpid());
    git("/tmp", "init", "-q", "--bare", bare, NULL);
    git(dir, "remote", "add", "origin", bare, NULL);
    git(dir, "remote", "-v", NULL);
    check(strstr(out, "origin\t") && strstr(out, "(push)"), "remote add, remote -v");
    check(git(dir, "push", "-u", "origin", "master", NULL) == 0 &&
          strstr(out, "[new branch]") && strstr(out, "set up to track 'origin/master'"),
          "push -u origin master: a new branch there, tracked here");
    check(git("/tmp", "clone", "-q", bare, other, NULL) == 0, "clone from a directory");
    git(other, "config", "user.name", "Other", NULL);
    git(other, "config", "user.email", "other@leptos.invalid", NULL);

    /* Fast-forward: the clone commits and pushes; pull here moves forward. */
    char opath[160];
    snprintf(opath, sizeof opath, "%s/d.txt", other);
    FILE *f = fopen(opath, "w");
    if (f) { fputs("from the other side\n", f); fclose(f); }
    git(other, "add", "d.txt", NULL);
    git(other, "commit", "-q", "-m", "other: d", NULL);
    check(git(other, "push", NULL) == 0 && strstr(out, ".."), "push: the upstream moves (old..new)");
    check(git(dir, "pull", NULL) == 0 && strstr(out, "Fast-forward"), "pull: Fast-forward");
    git(dir, "status", "-sb", NULL);
    check(strstr(out, "## master...origin/master") && !strstr(out, "ahead"), "status -sb: up to date with origin");

    /* Diverged: both commit (different files); push is refused, pull merges. */
    put("a.txt", "one\nTWO\nthree\n");
    git(dir, "commit", "-q", "-a", "-m", "here: three", NULL);
    f = fopen(opath, "a");
    if (f) { fputs("more\n", f); fclose(f); }
    git(other, "commit", "-q", "-a", "-m", "other: more", NULL);
    git(other, "push", "-q", NULL);
    check(git(dir, "push", NULL) == 1 && strstr(out, "rejected"), "push refuses a non-fast-forward");
    check(git(dir, "pull", NULL) == 0 && strstr(out, "Merge made by"), "pull: a merge commit");
    git(dir, "log", "-1", NULL);
    check(strstr(out, "Merge:") && strstr(out, "Merge branch 'master' of"), "log: the merge has two parents");
    check(git(dir, "push", "-q", NULL) == 0, "push after the merge");

    /* A conflict: both change the same line. */
    git(other, "pull", "-q", NULL);
    snprintf(opath, sizeof opath, "%s/a.txt", other);
    f = fopen(opath, "w");
    if (f) { fputs("one\nTWO\nTHREE (other)\n", f); fclose(f); }
    git(other, "commit", "-q", "-a", "-m", "other: THREE", NULL);
    git(other, "push", "-q", NULL);
    put("a.txt", "one\nTWO\nthree (here)\n");
    git(dir, "commit", "-q", "-a", "-m", "here: three", NULL);
    check(git(dir, "pull", NULL) == 1 && strstr(out, "CONFLICT (content): Merge conflict in a.txt"),
          "pull: a conflict is reported");
    git(dir, "status", "-s", NULL);
    check(!strcmp(out, "UU a.txt"), "status -s: UU a.txt");
    char apath[160], text[256] = "";
    snprintf(apath, sizeof apath, "%s/a.txt", dir);
    f = fopen(apath, "r");
    if (f) { text[fread(text, 1, sizeof text - 1, f)] = 0; fclose(f); }
    check(strstr(text, "<<<<<<<") && strstr(text, "THREE (other)") && strstr(text, ">>>>>>>"),
          "the file has conflict markers");
    put("a.txt", "one\nTWO\nthree, agreed\n");
    git(dir, "add", "a.txt", NULL);
    check(git(dir, "commit", "-q", "--no-edit", NULL) == 0, "commit --no-edit concludes the merge");
    git(dir, "log", "-1", NULL);
    check(strstr(out, "Merge:") != NULL, "the concluding commit has two parents");
    git(dir, "status", "-s", NULL);
    check(!out[0], "status: clean after the merge");
    check(git(dir, "push", "-q", NULL) == 0, "push the resolution");
    check(git(other, "fetch", NULL) == 0 && strstr(out, "From ") && strstr(out, "-> origin/master"),
          "fetch: shows the moved origin/master");

    unlink(out_path);
    return failures ? 1 : 0;
}
