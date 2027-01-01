/*
 * useradd - a new account (root).
 *
 *   useradd [-a] [-p | --stdin] NAME [FULL NAME...]
 *
 * NAME gets the next free uid from 1000, the group users, and a home
 * /home/NAME of its own. -a makes them an administrator (the group wheel:
 * sudo). -p sets the password at once: typed twice on a terminal, else one
 * line of input; --stdin takes it from one line of input always (the Users
 * window types it on a terminal of its own). Without either the account is
 * locked until root sets one (passwd NAME). lib/users.h. Ends with
 * "useradd: done".
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include "users.h"

#define TOOL "useradd"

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

int main(int argc, char **argv)
{
    int admin = 0, with_pw = 0, once = 0, i = 1;
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (!strcmp(argv[i], "-a")) admin = 1;
        else if (!strcmp(argv[i], "-p")) with_pw = 1;
        else if (!strcmp(argv[i], "--stdin")) with_pw = once = 1;
        else i = argc + 1;
    }
    if (i >= argc) {
        fprintf(stderr, "usage: useradd [-a] [-p | --stdin] NAME [FULL NAME...]\n");
        return 2;
    }
    const char *name = argv[i++];
    char full[USERS_FULL_MAX * 2] = "";
    for (size_t o = 0; i < argc; i++)
        o += (size_t)snprintf(full + o, o < sizeof full ? sizeof full - o : 0, "%s%s", o ? " " : "", argv[i]);
    if (geteuid() != 0) {
        fprintf(stderr, "useradd: only root may add accounts (sudo useradd ...)\n");
        return 1;
    }
    if (!users_name_ok(name)) {
        fprintf(stderr, "useradd: %s: a name is 1 to %d of a-z, 0-9, _ and -, starting with a letter\n",
                name, USERS_NAME_MAX - 1);
        return 1;
    }
    if (!users_full_ok(full)) {
        fprintf(stderr, "useradd: the full name is too long, or has a ':'\n");
        return 1;
    }
    char pw[128];
    if (with_pw && new_password(pw, sizeof pw, once) < 0)
        return 1;
    int64_t r = users_add(name, full, admin, with_pw ? pw : NULL);
    memset(pw, 0, sizeof pw);
    if (r < 0) {
        fprintf(stderr, "useradd: %s: %s\n", name, users_error(r));
        return 1;
    }
    struct users_entry u;
    users_get(name, &u);
    printf("useradd: %s (uid %u)%s, home %s%s\nuseradd: done\n", name, u.uid,
           admin ? ", an administrator" : "", u.home, with_pw ? "" : "; locked until passwd sets a password");
    return 0;
}
