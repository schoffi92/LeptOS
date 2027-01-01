/*
 * tail - the last lines (or bytes) of files.
 *
 *   tail [-n N | -c N | -N] [-f] [-qv] [file...]
 *
 *   -n N  the last N lines (10)    -n +N  from line N on
 *   -c N  the last N bytes         -c +N  from byte N on
 *   -f    then wait, and print what is added to the (last) file as it
 *         comes; Ctrl-C ends it
 *   -q / -v  never / always a "==> name <==" line before each file
 */

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tool.h"

static long n = 10;
static int bytes, from_start;
static int write_failed;

static void out(const char *s, size_t len)
{
    while (len) {
        ssize_t w = write(STDOUT_FILENO, s, len);
        if (w < 0 && errno == EINTR)
            continue;
        if (w <= 0) {
            if (!write_failed)
                fprintf(stderr, "tail: write error: %s\n", strerror(errno));
            write_failed = 1;
            return;
        }
        s += w;
        len -= (size_t)w;
    }
}

static int tail_fd(int fd)
{
    char *data = NULL;
    size_t len = 0, cap = 0;
    char buf[8192];
    ssize_t got;
    while ((got = read(fd, buf, sizeof buf)) > 0) {
        if (len + (size_t)got > cap) {
            cap = (len + (size_t)got) * 2;
            data = tool_grow(data, cap);
        }
        memcpy(data + len, buf, (size_t)got);
        len += (size_t)got;
    }
    if (got < 0) {
        free(data);
        return -1;
    }
    size_t start;
    if (bytes) {
        if (from_start)
            start = n > 1 ? ((size_t)(n - 1) < len ? (size_t)(n - 1) : len) : 0;
        else
            start = (size_t)n < len ? len - (size_t)n : 0;
    } else if (from_start) {
        start = 0;
        for (long l = 1; l < n && start < len; start++)
            if (data[start] == '\n')
                l++;
    } else {
        start = len;
        if (start && data[start - 1] == '\n')
            start--;            /* the last line's own end */
        for (long l = 0; start > 0; start--) {
            if (data[start - 1] == '\n' && ++l == n)
                break;
        }
        if (n == 0)
            start = len;
    }
    if (len)
        out(data + start, len - start);
    free(data);
    return 0;
}

int main(int argc, char **argv)
{
    tool_name = "tail";
    int follow = 0, verbose = 0, quiet = 0;
    int i = 1;
    for (; i < argc && (argv[i][0] == '-' || argv[i][0] == '+') && argv[i][1]; i++) {
        char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        if ((a[1] >= '0' && a[1] <= '9')) {     /* -5, +5 */
            n = tool_count(a + 1, "number of lines");
            from_start = a[0] == '+';
            continue;
        }
        if (a[0] == '+')
            break;
        for (char *o = a + 1; *o; o++) {
            if (*o == 'f' || *o == 'F') {
                follow = 1;
            } else if (*o == 'q') {
                quiet = 1, verbose = 0;
            } else if (*o == 'v') {
                verbose = 1, quiet = 0;
            } else if (*o == 'n' || *o == 'c') {
                const char *v = o[1] ? o + 1 : (i + 1 < argc ? argv[++i] : NULL);
                if (!v) {
                    fprintf(stderr, "tail: option -%c needs a number\n", *o);
                    return 2;
                }
                bytes = *o == 'c';
                from_start = *v == '+';
                n = tool_count(v + (*v == '+' || *v == '-'), bytes ? "number of bytes" : "number of lines");
                break;
            } else {
                fprintf(stderr, "usage: tail [-n N | -c N | -N] [-f] [-qv] [file...]\n");
                return 2;
            }
        }
    }
    int nfiles = argc - i, status = 0;
    if (!nfiles) {
        if (tail_fd(STDIN_FILENO) < 0) {
            fprintf(stderr, "tail: standard input: %s\n", strerror(errno));
            return 1;
        }
        return write_failed;
    }
    int last_fd = -1, shown = 0;
    for (int k = i; k < argc; k++) {
        int fd = strcmp(argv[k], "-") ? open(argv[k], O_RDONLY) : STDIN_FILENO;
        if (fd < 0) {
            fprintf(stderr, "tail: %s: %s\n", argv[k], strerror(errno));
            status = 1;
            continue;
        }
        if (verbose || (nfiles > 1 && !quiet)) {
            char head[600];
            int hl = snprintf(head, sizeof head, "%s==> %s <==\n", shown++ ? "\n" : "", argv[k]);
            out(head, (size_t)hl < sizeof head ? (size_t)hl : sizeof head - 1);
        }
        if (tail_fd(fd) < 0) {
            fprintf(stderr, "tail: %s: %s\n", argv[k], strerror(errno));
            status = 1;
        }
        if (k == argc - 1 && follow && fd != STDIN_FILENO)
            last_fd = fd;
        else if (fd != STDIN_FILENO)
            close(fd);
    }
    if (last_fd < 0 || write_failed)
        return status | write_failed;
    /* -f: what is added from now on. A file that got shorter (rewritten)
       is read again from its start. */
    off_t at = lseek(last_fd, 0, SEEK_CUR);
    for (;;) {
        char buf[4096];
        ssize_t got = read(last_fd, buf, sizeof buf);
        if (got > 0) {
            out(buf, (size_t)got);
            if (write_failed)
                return 1;
            at += got;
            continue;
        }
        struct stat st;
        if (fstat(last_fd, &st) == 0 && st.st_size < at) {
            at = lseek(last_fd, 0, SEEK_SET);
            continue;
        }
        usleep(250000);
    }
}
