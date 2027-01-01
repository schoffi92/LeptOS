/*
 * sudo - run a command as root, or as another user, from the terminal.
 *
 *   sudo id
 *   sudo /bin/logview
 *   sudo -s                a root shell
 *   sudo -u daisy id       as daisy
 *   sudo -u daisy -s       a shell as daisy
 *
 * It hands the work to the sudo service (the same one the "Run as root"
 * window uses): the service asks for your password on the display server's
 * trusted prompt - never in this terminal, where a program could read your
 * keystrokes - and, if you are in the group "wheel" and the password is
 * right, runs the program sharing this terminal. We wait for it to finish
 * before returning to the shell, with its exit code, or 128 + the signal
 * that ended it, as the shell has it.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <rat/sudo.h>
#include "posix.h"

int main(int argc, char **argv)
{
    const char *user = NULL;
    int shell = 0, bad = 0, c;
    while ((c = getopt(argc, argv, "+su:")) != -1) {    /* +: the command's own options are its own */
        if (c == 's')
            shell = 1;
        else if (c == 'u')
            user = optarg;
        else
            bad = 1;
    }
    char *sh[] = { "/bin/sh", NULL };
    char **command = shell ? sh : argv + optind;
    if (bad || (shell ? optind < argc : optind == argc)) {
        fprintf(stderr, "usage: sudo [-u user] command [arguments...]\n"
                        "       sudo [-u user] -s        a shell\n");
        return 2;
    }

    long pid = -1;
    int status = -1;
    int result = posix_sudo_run_as(user, command, &pid, &status);

    switch (result) {
    case SUDO_STARTED:
        if (status < 0) {
            fprintf(stderr, "sudo: %s ran, but how it ended is not known\n", command[0]);
            return 1;
        }
        return WIFSIGNALED(status) ? 128 + WTERMSIG(status) : WEXITSTATUS(status);
    case SUDO_NO_USER:
        fprintf(stderr, "sudo: there is no user %s\n", user);
        return 1;
    case SUDO_NOT_ALLOWED:
        fprintf(stderr, "sudo: you may not run programs as another user (not in group wheel)\n");
        return 1;
    case SUDO_WRONG_PASSWORD:
        fprintf(stderr, "sudo: wrong password\n");
        return 1;
    case SUDO_CANCELLED:
        fprintf(stderr, "sudo: cancelled\n");
        return 1;
    case SUDO_NO_PROGRAM:
        fprintf(stderr, "sudo: %s: there is no such program, or it cannot be run\n", command[0]);
        return 127;
    case SUDO_NO_PROMPT:
        fprintf(stderr, "sudo: no trusted password prompt available\n");
        return 1;
    case -1:
        fprintf(stderr, "sudo: %s\n",
                errno == ENOTTY ? "not a terminal" : strerror(errno));
        return 1;
    default:
        fprintf(stderr, "sudo: could not run the command (%d)\n", result);
        return 1;
    }
}
