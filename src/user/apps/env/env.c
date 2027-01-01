/*
 * env - run a command with a changed environment, or show the environment.
 *
 *   env                          the environment, one NAME=value a line
 *   env NAME=value... cmd args   cmd, with those set
 *   env -i [NAME=value...] cmd   cmd with only those
 *   env -u NAME cmd              cmd without NAME
 *
 * Exit status: the command's; 126 it cannot run, 127 it is not found.
 */

#include <errno.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "tool.h"

extern char **environ;

int main(int argc, char **argv)
{
    tool_name = "env";
    int c;
    while ((c = getopt(argc, argv, "+iu:")) != -1) {
        if (c == 'i') {
            static char *empty[] = { NULL };
            environ = empty;
        } else if (c == 'u') {
            unsetenv(optarg);
        } else {
            fprintf(stderr, "usage: env [-i] [-u NAME] [NAME=value...] [command [arg...]]\n");
            return 125;
        }
    }
    int i = optind;
    if (i < argc && !strcmp(argv[i], "-")) {        /* the old form of -i */
        static char *empty[] = { NULL };
        environ = empty;
        i++;
    }
    for (; i < argc && strchr(argv[i], '='); i++) {
        char *eq = strchr(argv[i], '=');
        *eq = '\0';
        setenv(argv[i], eq + 1, 1);
        *eq = '=';
    }
    if (i >= argc) {
        for (char **e = environ; e && *e; e++)
            puts(*e);
        return 0;
    }
    char path[1024];
    if (tool_locate(argv[i], path, sizeof path)) {
        fprintf(stderr, "env: %s: command not found\n", argv[i]);
        return 127;
    }
    fflush(stdout);
    pid_t pid;
    int err = posix_spawn(&pid, path, NULL, NULL, argv + i, environ);
    if (err) {
        fprintf(stderr, "env: %s: %s\n", argv[i], strerror(err));
        return err == ENOENT ? 127 : 126;
    }
    int st;
    while (waitpid(pid, &st, 0) < 0)
        if (errno != EINTR)
            return 126;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}
