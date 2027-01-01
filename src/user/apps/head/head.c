/*
 * head - the first lines (or bytes) of files.
 *
 *   head [-n N | -c N | -N] [-qv] [file...]
 *
 *   -n N  the first N lines (10)   -n -N  all but the last N lines
 *   -c N  the first N bytes        -c -N  all but the last N bytes
 *   -q / -v  never / always a "==> name <==" line before each file
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

static int head(FILE *f, long n, int bytes, int all_but)
{
    if (!all_but) {
        if (bytes) {
            char buf[4096];
            while (n > 0) {
                size_t want = n < (long)sizeof buf ? (size_t)n : sizeof buf;
                size_t got = fread(buf, 1, want, f);
                if (!got)
                    break;
                fwrite(buf, 1, got, stdout);
                n -= (long)got;
            }
            return 0;
        }
        int c;
        while (n > 0 && (c = getc(f)) != EOF) {
            putchar(c);
            if (c == '\n')
                n--;
        }
        return 0;
    }
    /* all but the last n: everything is read, then the end left off */
    char *data = NULL;
    size_t len = 0, cap = 0;
    char buf[4096];
    size_t got;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) {
        if (len + got > cap) {
            cap = (len + got) * 2;
            data = tool_grow(data, cap);
        }
        memcpy(data + len, buf, got);
        len += got;
    }
    size_t keep = len;
    if (bytes) {
        keep = (size_t)n < len ? len - (size_t)n : 0;
    } else {
        /* back over n line ends (a last line without '\n' counts too) */
        size_t i = len;
        if (i && data[i - 1] == '\n')
            i--;
        long lines = 0;
        while (lines < n) {
            while (i > 0 && data[i - 1] != '\n')
                i--;
            lines++;
            if (i == 0)
                break;
            if (lines < n)
                i--;
        }
        keep = n == 0 ? len : lines < n ? 0 : i;
    }
    fwrite(data, 1, keep, stdout);
    free(data);
    return 0;
}

int main(int argc, char **argv)
{
    tool_name = "head";
    long n = 10;
    int bytes = 0, all_but = 0, verbose = 0, quiet = 0;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            break;
        }
        if (a[1] >= '0' && a[1] <= '9') {       /* the old form: -5 */
            n = tool_count(a + 1, "number of lines");
            bytes = 0;
            continue;
        }
        for (char *o = a + 1; *o; o++) {
            if (*o == 'q') {
                quiet = 1, verbose = 0;
            } else if (*o == 'v') {
                verbose = 1, quiet = 0;
            } else if (*o == 'n' || *o == 'c') {
                const char *v = o[1] ? o + 1 : (i + 1 < argc ? argv[++i] : NULL);
                if (!v) {
                    fprintf(stderr, "head: option -%c needs a number\n", *o);
                    return 2;
                }
                bytes = *o == 'c';
                all_but = *v == '-';
                n = tool_count(v + (*v == '-' || *v == '+'), bytes ? "number of bytes" : "number of lines");
                break;
            } else {
                fprintf(stderr, "usage: head [-n N | -c N | -N] [-qv] [file...]\n");
                return 2;
            }
        }
    }
    int nfiles = argc - i, status = 0;
    if (!nfiles) {
        head(stdin, n, bytes, all_but);
        tool_close(stdin);
        return tool_end(0, 1);
    }
    int shown = 0;
    for (; i < argc; i++) {
        FILE *f = tool_open(argv[i]);
        if (!f) {
            status = 1;
            continue;
        }
        if (verbose || (nfiles > 1 && !quiet))
            printf("%s==> %s <==\n", shown++ ? "\n" : "", strcmp(argv[i], "-") ? argv[i] : "standard input");
        head(f, n, bytes, all_but);
        tool_close(f);
    }
    fflush(stdout);
    return tool_end(status, 1);
}
