/*
 * sudo.c - the client side of running a program as root, or as another
 * user, on a terminal.
 *
 * posix_sudo_run() asks the sudo service (rat/sudo.h) to run a command as
 * root, with the program sharing our pseudo-terminal so its input and
 * output are this terminal window. We own the pty but the program is the
 * service's child, so handing the terminal over takes three steps:
 *
 *   1. ask the service to start the program SUSPENDED, telling it which
 *      pty handle to wire to the program's stdin/stdout;
 *   2. grant that pty handle to the program's pid (pty_grant);
 *   3. ask the service to resume it (only the parent may resume).
 *
 * Then we wait for the program to finish before returning, so the shell
 * does not print its next prompt while the program is still using the
 * terminal. The program is not our child, so we cannot wait() for it: we
 * watch() it to learn when it ends, and ask the service, which reaps it, how
 * (SUDO_STATUS).
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#include "rat.h"
#include "pty_client.h"
#include "posix.h"
#include <rat/fs.h>
#include <rat/sudo.h>

/* The program a command names, as the absolute path the service wants (and
   shows on its prompt). A bare name is looked for where only root can put
   programs -- not in the caller's PATH, which could lead root anywhere --
   and then as a pack's own command; in /sbin, root's tools, only when no
   user was named (sudo -u). A path is taken from our folder.
   Returns -1, with errno, if there is no such program. */
static int find_command(const char *user, const char *name, char *out, size_t size)
{
    static const char *const dirs[] = { "/bin", "/sbin", "/usr/local/bin" };
    struct stat st;
    int n;
    if (strchr(name, '/')) {
        const char *cwd = posix_cwd();
        if (name[0] == '/')
            n = snprintf(out, size, "%s", name);
        else
            n = snprintf(out, size, "%s/%s", strcmp(cwd, "/") ? cwd : "", name);
        if (n >= (int)size) {
            errno = E2BIG;
            return -1;
        }
        return 0;                       /* the service says if it cannot run it */
    }
    for (size_t i = 0; *name && i < sizeof dirs / sizeof dirs[0]; i++) {
        if (user && !strcmp(dirs[i], "/sbin"))
            continue;
        n = snprintf(out, size, "%s/%s", dirs[i], name);
        if (n < (int)size && stat(out, &st) == 0 && S_ISREG(st.st_mode))
            return 0;
    }
    n = snprintf(out, size, "/apps/%s/bin/%s", name, name);
    if (*name && n < (int)size && stat(out, &st) == 0 && S_ISREG(st.st_mode))
        return 0;
    errno = ENOENT;
    return -1;
}

/* argv[] -> the request's argc and 0-terminated args, argv[0] as `program`.
   Returns the bytes used in args, or -1 if they do not fit. */
static long build_args(const char *user, const char *program, char *const argv[],
                       struct sudo_request *rq)
{
    size_t pos = 0;
    uint32_t argc = 0;
    for (int i = 0; argv[i]; i++) {
        const char *a = i ? argv[i] : program;
        size_t n = strlen(a) + 1;
        if (pos + n > SUDO_ARGS_MAX)
            return -1;
        memcpy(rq->args + pos, a, n);
        pos += n;
        argc++;
    }
    if (argc == 0)
        return -1;
    rq->argc = argc;
    /* Our folder goes along, so that the program's relative paths mean
       what they do here ("/" is where it starts anyway). */
    if (strcmp(posix_cwd(), "/") != 0) {
        size_t n = strlen(posix_cwd()) + 1;
        if (pos + n > SUDO_ARGS_MAX)
            return -1;
        memcpy(rq->args + pos, posix_cwd(), n);
        pos += n;
        rq->flags |= SUDO_IN_CWD;
    }
    if (user) {
        size_t n = strlen(user) + 1;
        if (pos + n > SUDO_ARGS_MAX)
            return -1;
        memcpy(rq->args + pos, user, n);
        pos += n;
        rq->op = SUDO_RUN_AS;
    }
    return (long)pos;
}

/* Block until process `pid` ends (watch must already be set). */
static void wait_until_ended(long pid)
{
    for (;;) {
        struct rat_message msg;
        if (sys_receive(&msg) < 0)
            return;
        if (msg.sender == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED) {
            uint64_t ended;
            memcpy(&ended, msg.data, sizeof(ended));
            if (ended == (uint64_t)pid)
                return;
        }
    }
}

/* How pid ended, from the service; -1: it does not know. We may have heard
   of the end before the service did, or stopped waiting for a signal. */
static int ask_status(uint64_t sudo, long pid)
{
    for (;;) {
        struct sudo_request rq;
        memset(&rq, 0, sizeof(rq) - SUDO_ARGS_MAX);
        rq.op = SUDO_STATUS;
        rq.pid = (uint64_t)pid;
        struct sudo_reply rp = { .result = SUDO_BAD_REQUEST };
        int64_t n = sys_call(sudo, &rq, sizeof(rq) - SUDO_ARGS_MAX, &rp, sizeof(rp));
        if (n == RAT_EINTR)
            continue;
        if (n != (int64_t)sizeof(rp))
            return -1;
        if (rp.result == SUDO_STARTED)
            return (int)rp.pid;
        if (rp.error != RAT_EAGAIN)
            return -1;
        sys_sleep(10);
    }
}

int posix_sudo_run(char *const argv[], long *pid_out)
{
    int status;
    return posix_sudo_run_as(NULL, argv, pid_out, &status);
}

int posix_sudo_run_as(const char *user, char *const argv[], long *pid_out, int *status)
{
    *status = -1;
    int handle = posix_pty_handle(0);
    if (handle < 0) {
        errno = ENOTTY;                 /* stdin is not a pseudo-terminal */
        return -1;
    }
    int64_t sudo = sys_lookup("sudo");
    if (sudo < 0) {
        errno = ENOENT;                 /* no sudo service */
        return -1;
    }

    char program[FS_PATH_MAX];
    if (!argv[0] || find_command(user, argv[0], program, sizeof program) < 0) {
        if (argv[0] && errno == ENOENT)
            return SUDO_NO_PROGRAM;     /* before anyone types a password for it */
        errno = E2BIG;
        return -1;
    }

    static struct sudo_request rq;      /* large: keep it off the stack */
    memset(&rq, 0, sizeof(rq));
    rq.op = SUDO_RUN;
    rq.flags = SUDO_ON_PTY;
    rq.pty = (uint32_t)handle;
    long used = build_args(user, program, argv, &rq);
    if (used < 0) {
        errno = E2BIG;
        return -1;
    }

    /* Step 1: the service authenticates (the trusted prompt) and starts the
       program suspended, with its stdin/stdout set to our pty handle. */
    struct sudo_reply rp;
    int64_t n = sys_call((uint64_t)sudo, &rq, sizeof(rq) - SUDO_ARGS_MAX + (size_t)used,
                         &rp, sizeof(rp));
    if (n != (int64_t)sizeof(rp))
        return posix_fail(n < 0 ? n : RAT_EIO);
    if (rp.result != SUDO_STARTED)
        return rp.result;               /* refused, cancelled, bad password */

    long pid = (long)rp.pid;
    if (pid_out)
        *pid_out = pid;

    /* Step 2: watch it (before it can run, so we cannot miss its exit), then
       hand it our terminal. */
    sys_watch((uint64_t)pid);
    int64_t granted = pty_grant((uint32_t)handle, (uint64_t)pid);

    /* Step 3: ask the service (the parent) to resume it. */
    struct sudo_request resume;
    memset(&resume, 0, sizeof(resume));
    resume.op = SUDO_RESUME;
    resume.pid = (uint64_t)pid;
    struct sudo_reply rp2 = { .result = SUDO_BAD_REQUEST };
    n = sys_call((uint64_t)sudo, &resume, sizeof(resume) - SUDO_ARGS_MAX, &rp2, sizeof(rp2));
    if (n != (int64_t)sizeof(rp2) || rp2.result != SUDO_STARTED || granted < 0)
        return rp2.result ? rp2.result : SUDO_BAD_REQUEST;

    wait_until_ended(pid);              /* hold the terminal until it is done */
    *status = ask_status((uint64_t)sudo, pid);
    return SUDO_STARTED;
}
