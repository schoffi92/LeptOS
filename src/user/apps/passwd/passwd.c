/*
 * passwd - change a password.
 *
 *   passwd               your own: the new one twice here, then your
 *                        current one on the trusted prompt (any user)
 *   passwd NAME          root: NAME's new password, twice
 *   passwd --stdin NAME  root: NAME's new password, one line of input
 *                        (the Users window types it there, unseen)
 *   passwd -l NAME       root: lock NAME's account (no password logs in)
 *
 * Your own password goes through the sudo service (SUDO_PASSWD,
 * <rat/sudo.h>): only root may write /etc/shadow, and the service asks for
 * the current password on the display server's trusted prompt, where no
 * program can read it. Root writes the file itself (lib/users.h).
 * A change ends with "passwd: done".
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <rat/sudo.h>
#include "rat.h"
#include "users.h"

#define TOOL "passwd"

/* A line from standard input without its line break: with echo off on a
   terminal (after `prompt`); just the line with `once` (--stdin: a script,
   or the Users window, which types it on a terminal of its own). */
static int read_secret(const char *prompt, char *buf, size_t cap, int once)
{
    int tty = isatty(0) && !once;
    struct termios saved, quiet;
    if (tty) {
        fprintf(stderr, "%s", prompt);
        fflush(stderr);
        tcgetattr(0, &saved);
        quiet = saved;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(0, TCSANOW, &quiet);
    }
    int ok = fgets(buf, (int)cap, stdin) != NULL;
    if (tty) {
        tcsetattr(0, TCSANOW, &saved);
        fprintf(stderr, "\n");
    }
    if (!ok)
        return -1;
    buf[strcspn(buf, "\r\n")] = '\0';
    return 0;
}

/* A new password: typed twice on a terminal; one line of input with once
   (--stdin) or when the input is not a terminal. */
static int new_password(char *buf, size_t cap, int once)
{
    char again[128];
    if (read_secret("New password: ", buf, cap, once) < 0)
        return -1;
    if (!users_password_ok(buf)) {
        fprintf(stderr, "%s: a password is 1 to %d characters\n", TOOL, USERS_PASSWORD_MAX);
        return -1;
    }
    if (once || !isatty(0))
        return 0;
    if (read_secret("The same again: ", again, sizeof again, 0) < 0 || strcmp(buf, again)) {
        fprintf(stderr, "%s: the two were not the same\n", TOOL);
        memset(again, 0, sizeof again);
        return -1;
    }
    memset(again, 0, sizeof again);
    return 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: passwd [[--stdin | -l] NAME]\n");
    exit(2);
}

/* Our own, through the sudo service. */
static int own(void)
{
    static struct sudo_request rq;
    char pw[128];
    if (new_password(pw, sizeof pw, 0) < 0)
        return 1;
    int64_t sudo = sys_lookup("sudo");
    if (sudo < 0) {
        fprintf(stderr, "passwd: the sudo service is not running\n");
        return 1;
    }
    rq.op = SUDO_PASSWD;
    rq.argc = 1;
    size_t n = strlen(pw) + 1;
    memcpy(rq.args, pw, n);
    memset(pw, 0, sizeof pw);
    struct sudo_reply rp = { .result = -1 };
    int64_t r = sys_call((uint64_t)sudo, &rq, sizeof rq - SUDO_ARGS_MAX + n, &rp, sizeof rp);
    memset(rq.args, 0, n);
    if (r < 0 || rp.result != SUDO_STARTED) {
        fprintf(stderr, "passwd: %s\n",
                rp.result == SUDO_WRONG_PASSWORD ? "wrong password: not changed"
                : rp.result == SUDO_CANCELLED ? "cancelled"
                : rp.result == SUDO_NOT_ALLOWED ? "this account has no password to change (root sets it)"
                : rp.result == SUDO_NO_PROMPT ? "no trusted prompt (is the desktop running?)"
                : "could not change it");
        return 1;
    }
    printf("passwd: done\n");
    return 0;
}

int main(int argc, char **argv)
{
    int from_stdin = 0, lock = 0, i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "--stdin")) from_stdin = 1;
        else if (!strcmp(argv[i], "-l")) lock = 1;
        else usage();
    }
    if (argc - i > 1 || ((from_stdin || lock) && argc - i != 1) || (from_stdin && lock))
        usage();
    if (geteuid() != 0) {
        char *me = getenv("USER");
        if (argc - i == 1 && !(me && !strcmp(me, argv[i]) && !from_stdin && !lock)) {
            fprintf(stderr, "passwd: only root may set another's password (sudo passwd NAME)\n");
            return 1;
        }
        return own();
    }
    const char *name = argc - i == 1 ? argv[i] : "root";
    struct users_entry u;
    if (users_get(name, &u) < 0) {
        fprintf(stderr, "passwd: %s: no such user\n", name);
        return 1;
    }
    char pw[128];
    if (!lock && new_password(pw, sizeof pw, from_stdin) < 0)
        return 1;
    int64_t r = users_set_password(name, lock ? NULL : pw);
    memset(pw, 0, sizeof pw);
    if (r < 0) {
        fprintf(stderr, "passwd: %s: %s\n", name, users_error(r));
        return 1;
    }
    printf("passwd: %s %s\npasswd: done\n", name, lock ? "is locked" : "has a new password");
    return 0;
}
