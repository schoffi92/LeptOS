/*
 * git - LeptOS's git command, on libgit2. Shared between its files.
 *
 * Real git is a C program plus shell and Perl scripts that fork other git
 * programs; LeptOS has no fork, no pipes and no Perl. libgit2 is git's
 * data model and network protocol as a library: this program turns the
 * usual commands into calls to it, one file per group of commands.
 */
#ifndef LEPTOS_GIT_H
#define LEPTOS_GIT_H

#include <stdio.h>
#include <git2.h>
#include <git2/sys/errors.h>     /* git_error_set: our errors in libgit2's slot */

/* Report libgit2's last error ("git: <what>: <its message>") and exit
   with 128, as git does for fatal errors. */
_Noreturn void die_git(const char *what);
_Noreturn void die(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* die_git unless e >= 0; returns e. */
int check(int e, const char *what);

/* The repository around the working directory (searched upwards, as git
   does), or exit with git's "not a git repository". */
git_repository *open_repo(void);

/* Network progress on stderr, as git prints it ("Receiving objects:  45%
   (450/1000), 1.2 MiB"), and the questions a server may ask (user name,
   password). Fills a git_remote_callbacks. */
void remote_callbacks(git_remote_callbacks *cb, int quiet);
/* Ends the progress line, if one was printed. */
void progress_done(void);

/* stream.c: libgit2's TLS goes through lib/tls.c. GIT_SSL_NO_VERIFY=1 in
   the environment skips the certificate check, as it does for git. */
int git_tls_register(void);

/* util.c */
int use_color(void);                    /* stdout is a terminal (and no NO_COLOR) */
const char *col(const char *ansi);      /* the escape sequence, or "" without colour */
const char *short_id(const git_oid *oid);   /* 7 hex digits; 4 rotating buffers */
git_object *rev_object(git_repository *repo, const char *spec);    /* or die */
git_commit *rev_commit(git_repository *repo, const char *spec);    /* or die */
git_commit *head_commit(git_repository *repo);  /* NULL before the first commit */
const char *repo_prefix(git_repository *repo);  /* "sub/dir/" from the top, or "" */
char *repo_path(git_repository *repo, const char *arg);    /* typed path -> from the top */
void pathspec(git_repository *repo, int n, char **args, git_strarray *out);
void pathspec_free(git_strarray *ps);
const char *show_path(git_repository *repo, const char *path);     /* from the top -> as typed */

/* sign.c: signed commits and tags (SSH keys, gpg.format=ssh).
   sign_wanted: flag (-S / --no-gpg-sign: 1 / 0; -1 not given) or config
   (commit.gpgsign, tag.gpgsign). signed_commit: as git_commit_create
   onto HEAD, signed with key (NULL: user.signingkey); kind is the reflog's
   "", " (initial)", " (amend)" or " (merge)". */
int sign_wanted(git_repository *repo, int flag, const char *config);
void signed_commit(git_oid *id, git_repository *repo, const char *key, const git_signature *author,
                   const git_signature *committer, const char *message, const git_tree *tree, size_t n,
                   const git_commit **parents, const char *kind);
void signed_tag(git_oid *id, git_repository *repo, const char *key, const char *name, const git_object *target,
                const git_signature *tagger, const char *message, int force);
/* Prints git's "Good "git" signature for ..." lines to out. -1 not
   signed, 0 good, 1 bad. */
int verify_commit_signature(git_repository *repo, const git_oid *id, FILE *out);

/* A command: argv[0] is its name. Returns the exit code. */
typedef int (*git_cmd)(int argc, char **argv);

int cmd_init(int argc, char **argv);    /* cmd_repo.c */
int cmd_clone(int argc, char **argv);
int cmd_config(int argc, char **argv);
int cmd_status(int argc, char **argv);  /* cmd_work.c */
int cmd_add(int argc, char **argv);
int cmd_rm(int argc, char **argv);
int cmd_commit(int argc, char **argv);
int cmd_restore(int argc, char **argv);
int cmd_reset(int argc, char **argv);
int cmd_log(int argc, char **argv);     /* cmd_hist.c */
int cmd_show(int argc, char **argv);
int cmd_diff(int argc, char **argv);
int cmd_branch(int argc, char **argv);  /* cmd_branch.c */
int cmd_checkout(int argc, char **argv);
int cmd_switch(int argc, char **argv);
int cmd_tag(int argc, char **argv);
int cmd_remote(int argc, char **argv);  /* cmd_net.c */
int cmd_fetch(int argc, char **argv);
int cmd_merge(int argc, char **argv);
int cmd_pull(int argc, char **argv);
int cmd_push(int argc, char **argv);
int cmd_verify_commit(int argc, char **argv);  /* sign.c */
int cmd_verify_tag(int argc, char **argv);

#endif
