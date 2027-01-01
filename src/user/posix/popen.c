/*
 * popen, pclose and system: a command line run by /bin/sh -c.
 *
 * newlib declares them but builds them on fork(), which LeptOS does not
 * have; here they are posix_spawn and a pipe, the way the shell's own
 * $(...) works. Our definitions replace newlib's (tools/shlib-archives.sh
 * drops its system.o from libc.so; a static link takes ours first).
 *
 * popen(cmd, "r") reads the command's standard output, popen(cmd, "w")
 * writes its standard input; "e" may follow (close-on-exec, which ours
 * always are). The other end of the pipe and every earlier popen stream
 * are close-on-exec, so the child holds only its own end: when it exits
 * the reader sees end of file, and closing a "w" stream ends its input.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "posix.h"

#define SH_PATH "/bin/sh"

/* The open streams and their children, for pclose. */
struct popen_entry {
    FILE *f;
    pid_t pid;
    struct popen_entry *next;
};

static struct popen_entry *streams;
struct posix_lock posix_streams_lock;

extern char **environ;

/* sh -c cmd, with the file actions given; 0 or an errno. */
static int spawn_sh(const char *cmd, posix_spawn_file_actions_t *fa, pid_t *pid)
{
    char *argv[] = { "sh", "-c", (char *)cmd, NULL };
    return posix_spawn(pid, SH_PATH, fa, NULL, argv, environ);
}

/* Wait for pid, through any EINTR; its status, or -1. */
static int wait_for(pid_t pid)
{
    int st;
    for (;;) {
        pid_t r = waitpid(pid, &st, 0);
        if (r == pid)
            return st;
        if (r < 0 && errno != EINTR)
            return -1;
    }
}

FILE *popen(const char *cmd, const char *mode)
{
    if (!cmd || !mode || (mode[0] != 'r' && mode[0] != 'w') ||
        (mode[1] && strcmp(mode + 1, "e") != 0)) {
        errno = EINVAL;
        return NULL;
    }
    int reading = mode[0] == 'r';
    struct popen_entry *e = malloc(sizeof *e);
    if (!e) {
        errno = ENOMEM;
        return NULL;
    }
    int pf[2];
    if (pipe(pf) < 0) {
        free(e);
        return NULL;
    }
    /* ours: the end we keep; theirs: the child's stdin or stdout */
    int ours = reading ? pf[0] : pf[1], theirs = reading ? pf[1] : pf[0];
    fcntl(ours, F_SETFD, FD_CLOEXEC);
    fcntl(theirs, F_SETFD, FD_CLOEXEC);     /* the child gets it by dup2 */

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, theirs, reading ? 1 : 0);
    pid_t pid;
    int err = spawn_sh(cmd, &fa, &pid);
    posix_spawn_file_actions_destroy(&fa);
    close(theirs);
    if (err) {
        close(ours);
        free(e);
        errno = err;
        return NULL;
    }

    FILE *f = fdopen(ours, reading ? "r" : "w");
    if (!f) {
        int saved = errno;
        close(ours);                        /* the child sees EOF or EPIPE */
        wait_for(pid);
        free(e);
        errno = saved;
        return NULL;
    }
    e->f = f;
    e->pid = pid;
    posix_lock(&posix_streams_lock);
    e->next = streams;
    streams = e;
    posix_unlock(&posix_streams_lock);
    return f;
}

int pclose(FILE *f)
{
    posix_lock(&posix_streams_lock);
    struct popen_entry **p = &streams;
    while (*p && (*p)->f != f)
        p = &(*p)->next;
    struct popen_entry *e = *p;
    if (e)
        *p = e->next;
    posix_unlock(&posix_streams_lock);
    if (!e) {
        errno = ECHILD;                     /* not one of popen's */
        return -1;
    }
    int saved = errno;
    fclose(f);                              /* the child's stdin ends, or its stdout is no longer read */
    int st = wait_for(e->pid);
    free(e);
    if (st != -1)
        errno = saved;                      /* untouched: Lua takes errno for a failed pclose */
    return st;
}

/* system(NULL) says whether there is a shell; system(cmd) runs it and
   gives its wait status, or that of an exit with 127 if no shell ran. */
int system(const char *cmd)
{
    if (!cmd)
        return access(SH_PATH, X_OK) == 0;
    int saved = errno;
    pid_t pid;
#ifndef RAT_SIM
    /* As POSIX has it: while the command runs, Ctrl+C and Ctrl+\ are for
       it, not for us (ignored here, at their defaults in the child unless
       we ignored them already), and SIGCHLD waits until we have its
       status. */
    struct sigaction ign, old_int, old_quit;
    sigset_t chld, old_mask, def;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigaction(SIGINT, &ign, &old_int);
    sigaction(SIGQUIT, &ign, &old_quit);
    sigemptyset(&chld);
    sigaddset(&chld, SIGCHLD);
    sigprocmask(SIG_BLOCK, &chld, &old_mask);
    sigemptyset(&def);
    if (old_int.sa_handler != SIG_IGN)
        sigaddset(&def, SIGINT);
    if (old_quit.sa_handler != SIG_IGN)
        sigaddset(&def, SIGQUIT);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setsigdefault(&attr, &def);
    posix_spawnattr_setsigmask(&attr, &old_mask);
    char *argv[] = { "sh", "-c", (char *)cmd, NULL };
    int err = posix_spawn(&pid, SH_PATH, NULL, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    int st = err ? 127 << 8 : wait_for(pid);
    sigaction(SIGINT, &old_int, NULL);
    sigaction(SIGQUIT, &old_quit, NULL);
    sigprocmask(SIG_SETMASK, &old_mask, NULL);
    if (err)
        errno = err;
    else if (st != -1)
        errno = saved;
    return st;
#else
    int err = spawn_sh(cmd, NULL, &pid);
    if (err) {
        errno = err;
        return 127 << 8;
    }
    int st = wait_for(pid);
    if (st != -1)
        errno = saved;
    return st;
#endif
}
