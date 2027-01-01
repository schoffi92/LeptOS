/*
 * cp - copy files, and with -r whole directory trees.
 *
 *   cp a b              copy a onto b
 *   cp a b c dir/       copy each into dir/
 *   cp -r src dst       copy a directory tree
 *   cp -f ...           a target that cannot be written is removed first
 *   cp -p ...           keep modes, modification times and, for root, owners
 *   cp -a ...           -r and -p
 *
 * With -r a symbolic link is copied as a link and a FIFO as a FIFO; without
 * it the file a link leads to is copied. A file is never copied onto
 * itself, nor a directory into itself. The work is done in treeops.h.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "treeops.h"

/* -r goes down one call per directory. */
const size_t posix_stack_size = 256 * 1024;

static int usage(void)
{
    fprintf(stderr, "usage: cp [-afpr] source ... dest\n");
    return 1;
}

int main(int argc, char **argv)
{
    tool_name = "cp";
    int c, flags = 0;
    while ((c = getopt(argc, argv, "rRpaf")) != -1) {
        switch (c) {
        case 'a': flags |= TREE_RECURSE | TREE_KEEP; break;
        case 'r': case 'R': flags |= TREE_RECURSE; break;
        case 'p': flags |= TREE_KEEP; break;
        case 'f': flags |= TREE_FORCE; break;
        default: return usage();
        }
    }
    if (argc - optind < 2)
        return usage();

    const char *dst = argv[argc - 1];
    struct stat st;
    int into = stat(dst, &st) == 0 && S_ISDIR(st.st_mode);
    if (argc - optind > 2 && !into) {
        fprintf(stderr, "cp: target '%s' is not a directory\n", dst);
        return 1;
    }

    int rc = 0;
    for (int i = optind; i < argc - 1; i++) {
        const char *src = argv[i];
        char *name = tree_strip(src);
        /* "cp -r . dir": what is in it, into dir */
        char *to = into && !tree_is_dots(name) && strcmp(name, "/") ? tree_join(dst, tree_base(name))
                                                                    : tree_strip(dst);
        struct stat from;
        int is_dir = stat(src, &from) == 0 && S_ISDIR(from.st_mode);
        if (!into && !is_dir && dst[strlen(dst) - 1] == '/') {
            fprintf(stderr, "cp: %s: no such directory\n", dst);
            rc = 1;
        } else if ((flags & TREE_RECURSE) && is_dir && tree_inside(src, to) &&
                   (src[strlen(src) - 1] == '/' || (lstat(src, &from) == 0 && S_ISDIR(from.st_mode)))) {
            fprintf(stderr, "cp: cannot copy the directory '%s' into itself, '%s'\n", src, to);
            rc = 1;
        } else {
            rc |= tree_copy(src, to, flags);
        }
        free(name);
        free(to);
    }
    return rc;
}
