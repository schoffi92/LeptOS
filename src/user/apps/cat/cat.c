/*
 * cat - copy files (or standard input) to standard output.
 *
 *   cat             copy stdin until end of input (Ctrl-D in the terminal)
 *   cat a b c       copy each file in turn; "-" means stdin
 *
 * The exit code is 1 if any file could not be read, 0 otherwise.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

/* Copy everything from one open descriptor to stdout. */
static int cat_fd(int fd, const char *name)
{
    char buf[4096];
    ssize_t n;

    if (tool_is_output(fd)) {
        fprintf(stderr, "cat: %s: the input is the output\n", name);
        return 1;
    }
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        ssize_t off = 0;
        while (off < n) {
            ssize_t w = write(STDOUT_FILENO, buf + off, (size_t)(n - off));
            if (w < 0 && errno == EINTR)
                continue;
            if (w <= 0) {
                fprintf(stderr, "cat: write error: %s\n", strerror(errno));
                return 1;
            }
            off += w;
        }
    }
    if (n < 0) {
        fprintf(stderr, "cat: %s: %s\n", name, strerror(errno));
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    int c, rc = 0;
    while ((c = getopt(argc, argv, "u")) != -1)     /* -u: not buffered, as always here */
        if (c != 'u') {
            fprintf(stderr, "usage: cat [-u] [file...]\n");
            return 2;
        }
    if (optind >= argc)
        return cat_fd(STDIN_FILENO, "stdin");

    for (int i = optind; i < argc; i++) {
        if (strcmp(argv[i], "-") == 0) {
            if (cat_fd(STDIN_FILENO, "stdin"))
                rc = 1;
            continue;
        }
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            fprintf(stderr, "cat: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
            continue;
        }
        if (cat_fd(fd, argv[i]))
            rc = 1;
        close(fd);
    }
    return rc;
}
