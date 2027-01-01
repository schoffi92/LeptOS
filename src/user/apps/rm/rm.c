/*
 * rm - remove files, and with -r whole directory trees.
 *
 *   rm a b c        remove files
 *   rm -r dir       remove a directory and everything under it
 *   rm -f ...       never complain about something that is not there
 *   rm -- -name     a name that begins with a -
 *
 * What cannot be removed is said (with -f too) and passed over; the rest
 * still goes. ".", ".." and "/" are refused. A link is removed, never what
 * it leads to.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "treeops.h"

/* -r goes down one call per directory. */
const size_t posix_stack_size = 256 * 1024;

int main(int argc, char **argv)
{
    tool_name = "rm";
    int force = 0, recurse = 0, targets = 0, names_only = 0, rc = 0;

    /* the options first, wherever they are (rm dir -r) */
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (names_only || a[0] != '-' || !a[1]) {
            argv[targets++] = argv[i];
            continue;
        }
        if (!strcmp(a, "--")) {
            names_only = 1;
            continue;
        }
        for (const char *c = a + 1; *c; c++) {
            if (*c == 'r' || *c == 'R')
                recurse = 1;
            else if (*c == 'f')
                force = 1;
            else {
                fprintf(stderr, "rm: unknown option -%c\n", *c);
                return 1;
            }
        }
    }
    if (!targets) {
        if (force)
            return 0;
        fprintf(stderr, "usage: rm [-r] [-f] file ...\n");
        return 1;
    }

    for (int i = 0; i < targets; i++) {
        char *path = tree_strip(argv[i]);
        char real[PATH_MAX];
        struct stat st;
        if (!*path || lstat(path, &st) != 0) {
            int err = *path ? errno : ENOENT;
            if (err != ENOENT)
                rc = tree_say(argv[i], strerror(err));
            else if (!force)
                rc = tree_say(argv[i], "not found");
        } else if (tree_is_dots(path)) {
            rc = tree_say(argv[i], "'.' and '..' are not removed");
        } else if (S_ISDIR(st.st_mode) && !recurse) {
            rc = tree_say(argv[i], "is a directory (use -r)");
        } else if (S_ISDIR(st.st_mode) && realpath(path, real) && !strcmp(real, "/")) {
            rc = tree_say(argv[i], "the root directory is not removed");
        } else {
            rc |= tree_remove(path, force);
        }
        free(path);
    }
    return rc;
}
