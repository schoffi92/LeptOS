/*
 * tee - copy standard input to standard output and to files.
 *
 *   tee [-a] [file...]
 *
 *   -a  add to the end of the files rather than replacing them
 *
 * A file that cannot be opened or written is reported, and the copying
 * goes on to the others (exit status 1).
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

static int write_all(int fd, const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0)
            return -1;
        s += w;
        n -= (size_t)w;
    }
    return 0;
}

int main(int argc, char **argv)
{
    tool_name = "tee";
    int append = 0, c;
    while ((c = getopt(argc, argv, "ai")) != -1) {
        if (c == 'a') {
            append = 1;
        } else if (c != 'i') {
            fprintf(stderr, "usage: tee [-a] [file...]\n");
            return 1;
        }
    }
    int n = argc - optind, status = 0;
    int *fds = tool_alloc(sizeof *fds * (size_t)(n + 1));
    fds[0] = STDOUT_FILENO;
    for (int i = 0; i < n; i++) {
        fds[i + 1] = open(argv[optind + i], O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0644);
        if (fds[i + 1] < 0) {
            fprintf(stderr, "tee: %s: %s\n", argv[optind + i], strerror(errno));
            status = 1;
        }
    }
    char buf[8192];
    ssize_t got;
    while ((got = read(STDIN_FILENO, buf, sizeof buf)) != 0) {
        if (got < 0) {
            if (errno == EINTR)
                continue;
            fprintf(stderr, "tee: read error: %s\n", strerror(errno));
            return 1;
        }
        for (int i = 0; i <= n; i++) {
            if (fds[i] < 0)
                continue;
            if (write_all(fds[i], buf, (size_t)got) < 0) {
                fprintf(stderr, "tee: %s: %s\n", i ? argv[optind + i - 1] : "standard output", strerror(errno));
                if (i)
                    close(fds[i]);
                fds[i] = -1;
                status = 1;
            }
        }
    }
    for (int i = 1; i <= n; i++)
        if (fds[i] >= 0 && close(fds[i]) != 0)
            status = 1;
    return status;
}
