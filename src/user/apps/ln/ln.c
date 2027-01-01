/*
 * ln - make a symbolic link.
 *
 *   ln -s target linkname
 *   ln -sf ...              a file or link of that name is replaced
 *
 * Only symbolic links are supported (RatFS has no hard links). `target` is
 * stored exactly as given, so a relative target is resolved, when the link is
 * used, against the directory the link sits in.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    int c, sym = 0, force = 0, bad = 0;
    while ((c = getopt(argc, argv, "sf")) != -1) {
        sym |= c == 's';
        force |= c == 'f';
        bad |= c == '?';
    }
    argv += optind - 2;                 /* the names: argv[2] and argv[3] */
    if (bad || !sym || argc - optind != 2) {
        fprintf(stderr, "usage: ln -s [-f] target linkname\n");
        return 1;
    }
    struct stat st;
    if (force && lstat(argv[3], &st) == 0 && !S_ISDIR(st.st_mode))
        unlink(argv[3]);
    if (symlink(argv[2], argv[3]) != 0) {
        fprintf(stderr, "ln: %s: %s\n", argv[3], strerror(errno));
        return 1;
    }
    return 0;
}
