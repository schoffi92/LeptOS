/*
 * edit - the terminal text editor, from a shell.
 *
 * The editor itself is written in Lua and shipped as the edit.lapp pack
 * (type lua-app, mounted at /apps/edit). From the desktop, applaunch opens it
 * in a Terminal window of its own; this command instead runs it in the
 * terminal we were given:
 *
 *   edit [file]  ==  lua --pack /apps/edit /apps/edit/share/edit/edit.lua [file]
 *
 * "--pack" makes /bin/lua check the Lua version and modules the pack's
 * manifest asks for, as it does for applaunch. The child inherits our
 * standard descriptors, so the editor gets the same terminal; we wait for it.
 *
 * Keeping the editor in Lua means it is read and changed as a plain text
 * file; the one real program here is the interpreter, which already exists.
 */

#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define PACK   "/apps/edit"
#define SCRIPT PACK "/share/edit/edit.lua"

extern char **environ;

int main(int argc, char **argv)
{
    struct stat st;
    if (stat(SCRIPT, &st) != 0) {
        fprintf(stderr, "edit: the editor pack is not installed (%s)\n", PACK);
        return 1;
    }

    char *args[64];
    int n = 0;
    args[n++] = "lua";
    args[n++] = "--pack";
    args[n++] = PACK;
    args[n++] = SCRIPT;
    for (int i = 1; i < argc && n < 62; i++)
        args[n++] = argv[i];
    args[n] = NULL;

    pid_t pid;
    int err = posix_spawnp(&pid, "lua", NULL, NULL, args, environ);
    if (err != 0) {
        fprintf(stderr, "edit: cannot start lua: %s\n", strerror(err));
        return 1;
    }

    int status;
    if (waitpid(pid, &status, 0) < 0) {
        perror("edit: waitpid");
        return 1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}
