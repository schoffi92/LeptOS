/*
 * rmdir - remove empty directories.
 *
 * A directory that still holds entries is left alone with an error; use
 * "rm -r" to remove a directory and its contents.
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--")) {       /* the end of the options */
        argv++;
        argc--;
    }
    if (argc < 2) {
        fprintf(stderr, "usage: rmdir dir ...\n");
        return 1;
    }

    int rc = 0;
    for (int i = 1; i < argc; i++) {
        if (rmdir(argv[i]) != 0) {
            fprintf(stderr, "rmdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}
