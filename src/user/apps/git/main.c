/*
 * git - the version control system, on libgit2.
 *
 *   git <command> [options] [arguments]
 *
 * The commands are git's, with the options people use most; "git help"
 * lists them. Repositories are ordinary git repositories: a clone made
 * here works with git anywhere else, and the other way round.
 *
 * Remotes: https:// (certificates checked as curl does; GIT_SSL_NO_VERIFY=1
 * skips that), http://, git:// and local paths. No SSH. A server that asks
 * for a password gets one from ~/.git-credentials (git's "store" format,
 * one https://user:password@host per line) or, on a terminal, by asking.
 *
 * Exit codes as git's: 0 ok, 1 "no" (e.g. diff --exit-code found changes),
 * 128 a fatal error, 129 a usage error.
 */
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#include "git.h"

_Noreturn void die(const char *fmt, ...)
{
    va_list ap;
    progress_done();
    fputs("fatal: ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(128);
}

_Noreturn void die_git(const char *what)
{
    const git_error *e = git_error_last();
    die("%s: %s", what, e && e->message ? e->message : "unknown error");
}

int check(int e, const char *what)
{
    if (e < 0) die_git(what);
    return e;
}

git_repository *open_repo(void)
{
    git_repository *repo;
    if (git_repository_open_ext(&repo, ".", 0, NULL) < 0)
        die("not a git repository (or any of the parent directories): .git");
    return repo;
}

/* ---- progress ---- */

/* A terminal we can redraw on. isatty alone is not enough: the boot
   console says yes but is a log (no termios, as in lib/termline.c). */
static int is_terminal(int fd)
{
    struct termios t;
    return isatty(fd) && tcgetattr(fd, &t) == 0;
}

static int progress_tty = -1;   /* stderr is a terminal: redraw one line */
static int progress_open;       /* a line without its newline is on screen */
static int last_pct = -1, last_phase = -1;
static unsigned finished;       /* bit n: phase n printed its "done" line */

void progress_done(void)
{
    if (progress_open) fputc('\n', stderr);
    progress_open = 0;
    last_pct = last_phase = -1;
}

/* "<what>: 45% (450/1000)<extra>". On a terminal the same line is drawn
   again (\r) each time the percentage changes; elsewhere (a log) only the
   finished line is written. */
static void progress_line(int phase, const char *what, size_t done, size_t total, const char *extra)
{
    if (progress_tty < 0) progress_tty = is_terminal(STDERR_FILENO);
    int pct = total ? (int)(done * 100 / total) : 100;
    if (phase != last_phase) {
        progress_done();
        last_phase = phase;
    }
    if (done == total && (finished & (1u << phase))) return;   /* said once */
    if (pct == last_pct && done != total) return;
    last_pct = pct;
    if (done == total) finished |= 1u << phase;
    if (progress_tty) {
        fprintf(stderr, "\r%s: %3d%% (%zu/%zu)%s", what, pct, done, total, extra);
        progress_open = 1;
        if (done == total) {
            fputs(", done.\n", stderr);
            progress_open = 0;
        }
    } else if (done == total) {
        fprintf(stderr, "%s: 100%% (%zu/%zu)%s, done.\n", what, done, total, extra);
    }
    fflush(stderr);
}

static int quiet_net;

static int transfer_cb(const git_indexer_progress *p, void *payload)
{
    (void)payload;
    if (quiet_net) return 0;
    if (p->total_objects && p->received_objects <= p->total_objects) {
        char extra[48];
        double b = (double)p->received_bytes;
        if (b >= 1048576) snprintf(extra, sizeof extra, ", %.2f MiB", b / 1048576);
        else snprintf(extra, sizeof extra, ", %.2f KiB", b / 1024);
        progress_line(1, "Receiving objects", p->received_objects, p->total_objects, extra);
    }
    if (p->total_deltas && p->received_objects == p->total_objects)
        progress_line(2, "Resolving deltas", p->indexed_deltas, p->total_deltas, "");
    return 0;
}

/* The server's own messages ("remote: Counting objects: 100% (5/5),
   done."). A line ending in \r is a progress line the next one draws
   over: on a terminal it is shown that way, elsewhere (a log) it is left
   out and only the finished lines are written. */
static int sideband_cb(const char *str, int len, void *payload)
{
    (void)payload;
    static char line[512];
    static size_t n;
    if (quiet_net) return 0;
    if (progress_tty < 0) progress_tty = is_terminal(STDERR_FILENO);
    for (int i = 0; i < len; i++) {
        char c = str[i];
        if (c != '\n' && c != '\r') {
            if (n < sizeof line - 1) line[n++] = c;
            continue;
        }
        line[n] = 0;
        if (c == '\n' || progress_tty) {
            if (!progress_open || c == '\n') progress_done();
            fprintf(stderr, "%sremote: %s%s", progress_tty ? "\r" : "", line, c == '\n' ? "\n" : "");
            progress_open = c == '\r';
        }
        n = 0;
    }
    fflush(stderr);
    return 0;
}

static int push_transfer_cb(unsigned int current, unsigned int total, size_t bytes, void *payload)
{
    (void)bytes;
    (void)payload;
    if (!quiet_net && total) progress_line(3, "Writing objects", current, total, "");
    return 0;
}

/* ---- credentials ---- */

/* A line from the terminal; echo off for passwords. */
static int ask(const char *prompt, char *out, size_t cap, int secret)
{
    if (!is_terminal(STDIN_FILENO)) return -1;
    progress_done();
    if (secret) {                       /* libc's getpass: echo off */
        char *p = getpass(prompt);
        if (!p) return -1;
        snprintf(out, cap, "%s", p);
        memset(p, 0, strlen(p));
        return 0;
    }
    fputs(prompt, stderr);
    fflush(stderr);
    char *r = fgets(out, (int)cap, stdin);
    if (!r) return -1;
    out[strcspn(out, "\r\n")] = 0;
    return 0;
}

/* %XX in a URL part. */
static void url_decode(char *s)
{
    char *o = s;
    for (; *s; s++) {
        unsigned v;
        if (*s == '%' && sscanf(s + 1, "%2x", &v) == 1) {
            *o++ = (char)v;
            s += 2;
        } else {
            *o++ = *s;
        }
    }
    *o = 0;
}

/* "https://host/..." -> its host, for matching ~/.git-credentials. */
static void url_host(const char *url, char *host, size_t cap)
{
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    const char *at = strchr(p, '@'), *slash = strchr(p, '/');
    if (at && (!slash || at < slash)) p = at + 1;
    size_t n = strcspn(p, "/");
    if (n >= cap) n = cap - 1;
    memcpy(host, p, n);
    host[n] = 0;
}

/* git's "store" credential helper's file: lines of
   https://user:password@host. */
static int stored_credentials(const char *url, char *user, size_t ucap, char *pass, size_t pcap)
{
    const char *home = getenv("HOME");
    if (!home) return -1;
    char path[512], line[1024], want[256];
    snprintf(path, sizeof path, "%s/.git-credentials", home);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    url_host(url, want, sizeof want);
    int found = -1;
    while (found < 0 && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = 0;
        char *p = strstr(line, "://");
        char *at = p ? strrchr(p, '@') : NULL;
        if (!at) continue;
        char host[256];
        url_host(line, host, sizeof host);
        if (strcmp(host, want)) continue;
        *at = 0;
        char *colon = strchr(p + 3, ':');
        if (!colon) continue;
        *colon = 0;
        snprintf(user, ucap, "%s", p + 3);
        snprintf(pass, pcap, "%s", colon + 1);
        url_decode(user);
        url_decode(pass);
        found = 0;
    }
    fclose(f);
    return found;
}

static int cred_attempts;

static int credentials_cb(git_credential **out, const char *url, const char *user_from_url,
                          unsigned int allowed, void *payload)
{
    (void)payload;
    if (!(allowed & GIT_CREDENTIAL_USERPASS_PLAINTEXT)) {
        git_error_set(GIT_ERROR_NET, "the server wants a kind of login we do not have");
        return -1;
    }
    char user[256] = "", pass[256] = "", prompt[640];
    /* First the stored password; if the server turned that down, ask. */
    if (cred_attempts++ == 0 && stored_credentials(url, user, sizeof user, pass, sizeof pass) == 0)
        return git_credential_userpass_plaintext_new(out, user, pass);
    if (cred_attempts > 3) {
        git_error_set(GIT_ERROR_NET, "authentication failed for '%s'", url);
        return -1;
    }
    char host[256];
    url_host(url, host, sizeof host);
    if (user_from_url && *user_from_url) {
        snprintf(user, sizeof user, "%s", user_from_url);
    } else {
        snprintf(prompt, sizeof prompt, "Username for 'https://%s': ", host);
        if (ask(prompt, user, sizeof user, 0) < 0) goto no_terminal;
    }
    snprintf(prompt, sizeof prompt, "Password for 'https://%s@%s': ", user, host);
    if (ask(prompt, pass, sizeof pass, 1) < 0) goto no_terminal;
    int e = git_credential_userpass_plaintext_new(out, user, pass);
    memset(pass, 0, sizeof pass);
    return e;
no_terminal:
    git_error_set(GIT_ERROR_NET, "'%s' needs a user name and password, and there is no "
                  "terminal to ask on (put them in ~/.git-credentials)", url);
    return -1;
}

void remote_callbacks(git_remote_callbacks *cb, int quiet)
{
    git_remote_init_callbacks(cb, GIT_REMOTE_CALLBACKS_VERSION);
    quiet_net = quiet;
    finished = 0;
    cb->transfer_progress = transfer_cb;
    cb->sideband_progress = sideband_cb;
    cb->push_transfer_progress = push_transfer_cb;
    cb->credentials = credentials_cb;
}

/* ---- commands ---- */

static int cmd_version(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    int maj, min, rev;
    git_libgit2_version(&maj, &min, &rev);
    printf("git version 2.0 (LeptOS, libgit2 %d.%d.%d)\n", maj, min, rev);
    return 0;
}

static int cmd_help(int argc, char **argv);

static const struct {
    const char *name;
    git_cmd fn;
    const char *what;
} commands[] = {
    { "init", cmd_init, "Create an empty repository" },
    { "clone", cmd_clone, "Copy a repository into a new directory" },
    { "config", cmd_config, "Get and set options (user.name, user.email, ...)" },
    { "status", cmd_status, "Show what changed: staged, not staged, untracked" },
    { "add", cmd_add, "Stage files for the next commit" },
    { "rm", cmd_rm, "Remove files from the working tree and the index" },
    { "commit", cmd_commit, "Record the staged changes" },
    { "restore", cmd_restore, "Put files back (from the index or a commit)" },
    { "reset", cmd_reset, "Move HEAD; unstage files" },
    { "log", cmd_log, "Show the history" },
    { "show", cmd_show, "Show a commit, tag or file" },
    { "diff", cmd_diff, "Show changes between commits, the index and files" },
    { "branch", cmd_branch, "List, create, delete or rename branches" },
    { "checkout", cmd_checkout, "Switch branches, or put back files" },
    { "switch", cmd_switch, "Switch branches" },
    { "tag", cmd_tag, "List, create or delete tags" },
    { "remote", cmd_remote, "List, add or remove remotes (other repositories)" },
    { "fetch", cmd_fetch, "Download a remote's new commits (moves origin/*)" },
    { "merge", cmd_merge, "Join another branch into this one" },
    { "pull", cmd_pull, "Fetch and merge the branch's upstream" },
    { "push", cmd_push, "Send your commits to a remote" },
    { "verify-commit", cmd_verify_commit, "Check the signature of commits (SSH keys)" },
    { "verify-tag", cmd_verify_tag, "Check the signature of tags (SSH keys)" },
    { "version", cmd_version, "Show the version" },
    { "help", cmd_help, "This list" },
};

static int cmd_help(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("usage: git <command> [<args>]\n\nCommands:\n");
    for (size_t i = 0; i < sizeof commands / sizeof commands[0]; i++)
        printf("   %-10s %s\n", commands[i].name, commands[i].what);
    printf("\n'git <command> -h' shows a command's options.\n");
    return 0;
}

int main(int argc, char **argv)
{
    /* stderr in whole lines (it is unbuffered: each piece of a message
       would be a write of its own). */
    static char errbuf[1024];
    setvbuf(stderr, errbuf, _IOLBF, sizeof errbuf);

    /* git -C dir: run as if started there. */
    int i = 1;
    while (i + 1 < argc && !strcmp(argv[i], "-C")) {
        if (chdir(argv[i + 1]) < 0) die("cannot change to '%s': %s", argv[i + 1], strerror(errno));
        i += 2;
    }
    if (i >= argc) {
        cmd_help(0, NULL);
        return 1;
    }
    if (!strcmp(argv[i], "--version")) return cmd_version(0, NULL);
    if (!strcmp(argv[i], "--help")) return cmd_help(0, NULL);

    for (size_t c = 0; c < sizeof commands / sizeof commands[0]; c++) {
        if (strcmp(argv[i], commands[c].name)) continue;
        git_libgit2_init();
        if (git_tls_register() < 0) die_git("TLS setup");
        /* Pack files are read in windows (NO_MMAP: into malloc'd memory).
           libgit2's 64-bit defaults are 1 GiB windows and 8 GiB in all;
           here 1 MiB and 64 MiB. */
        git_libgit2_opts(GIT_OPT_SET_MWINDOW_SIZE, (size_t)1 << 20);
        git_libgit2_opts(GIT_OPT_SET_MWINDOW_MAPPED_LIMIT, (size_t)64 << 20);
        /* We have 32 file descriptors; keep pack files well below that. */
        git_libgit2_opts(GIT_OPT_SET_MWINDOW_FILE_LIMIT, (unsigned)16);
        int r = commands[c].fn(argc - i, argv + i);
        progress_done();
        git_libgit2_shutdown();
        return r;
    }
    fprintf(stderr, "git: '%s' is not a git command. See 'git help'.\n", argv[i]);
    return 1;
}
