/*
 * mv - move or rename files and directories.
 *
 *   mv old new          rename old to new (replacing new if it is a file or
 *                       an empty directory)
 *   mv a b c dir/       move each into dir/
 *   mv -f ...           the same (it never asks)
 *
 * On one volume a move is a rename on the server: atomic, and it never
 * copies the bytes. To another volume the tree is copied (modes, times,
 * links and, for root, owners with it) under a temporary name beside the
 * target, renamed there, and only then is the old one removed: if the copy
 * fails, nothing has changed.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "treeops.h"

/* A copy goes down one call per directory. */
const size_t posix_stack_size = 256 * 1024;

static int move_across(const char *src, const char *dst)
{
    char name[32];
    snprintf(name, sizeof name, ".mv%d", (int)getpid());
    const char *slash = strrchr(dst, '/');
    size_t dir = slash ? (size_t)(slash - dst) + 1 : 0;
    char *tmp = tool_alloc(dir + sizeof name);
    memcpy(tmp, dst, dir);
    strcpy(tmp + dir, name);
    int bad = tree_copy(src, tmp, TREE_RECURSE | TREE_KEEP | TREE_QUIET);
    if (!bad && rename(tmp, dst) != 0)
        bad = tree_say(dst, strerror(errno));
    if (bad) {
        tree_remove(tmp, 1);
        fprintf(stderr, "mv: %s: not moved\n", src);
    } else {
        bad = tree_remove(src, 0);
    }
    free(tmp);
    return bad;
}

static int move(const char *arg, const char *dst, int into)
{
    char *src = tree_strip(arg);
    char *to = into ? tree_join(dst, tree_base(src)) : tree_strip(dst);
    struct stat from, there;
    int rc = 0;
    if (lstat(src, &from) != 0)
        rc = tree_say(arg, strerror(errno));
    else if (tree_is_dots(src))
        rc = tree_say(arg, "cannot be moved");
    else if (!into && dst[strlen(dst) - 1] == '/' && !S_ISDIR(from.st_mode))
        rc = tree_say(dst, "no such directory");
    else if (lstat(to, &there) == 0 && tree_same(src, &from, to, &there))
        rc = tree_say(to, "is the same file as the source");
    else if (S_ISDIR(from.st_mode) && tree_inside(src, to))
        rc = tree_say(arg, "cannot be moved into itself");
    else if (rename(src, to) != 0)
        rc = errno == EXDEV ? move_across(src, to) : tree_say(arg, strerror(errno));
    free(src);
    free(to);
    return rc;
}

int main(int argc, char **argv)
{
    tool_name = "mv";
    int c, bad = 0;
    while ((c = getopt(argc, argv, "f")) != -1)
        bad |= c != 'f';
    if (bad || argc - optind < 2) {
        fprintf(stderr, "usage: mv [-f] source ... dest\n");
        return 1;
    }

    const char *dst = argv[argc - 1];
    struct stat st;
    int into = stat(dst, &st) == 0 && S_ISDIR(st.st_mode);
    if (argc - optind > 2 && !into) {
        fprintf(stderr, "mv: target '%s' is not a directory\n", dst);
        return 1;
    }

    int rc = 0;
    for (int i = optind; i < argc - 1; i++)
        rc |= move(argv[i], dst, into);
    return rc;
}
