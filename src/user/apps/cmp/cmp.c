/*
 * cmp - compare two files byte by byte.
 *
 *   cmp a b       where they first differ: "a b differ: char N, line L"
 *   cmp -s a b    nothing printed: the status says it
 *   cmp -l a b    every difference: position and both bytes, in octal
 *
 * "-" is standard input. Exit status: 0 the same, 1 different, 2 trouble.
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

int main(int argc, char **argv)
{
    tool_name = "cmp";
    int silent = 0, all = 0, c;
    while ((c = getopt(argc, argv, "sl")) != -1) {
        if (c == 's')
            silent = 1;
        else if (c == 'l')
            all = 1;
        else
            goto usage;
    }
    if (argc - optind != 2) {
    usage:
        fprintf(stderr, "usage: cmp [-l | -s] file1 file2\n");
        return 2;
    }
    const char *na = argv[optind], *nb = argv[optind + 1];
    FILE *a = silent ? tool_open_quiet(na) : tool_open(na);
    FILE *b = silent ? tool_open_quiet(nb) : tool_open(nb);
    if (!a || !b)
        return 2;
    long long byte = 1, line = 1;
    int differ = 0;
    for (;; byte++) {
        int x = getc(a), y = getc(b);
        if (x == EOF || y == EOF) {
            if (ferror(a) || ferror(b)) {
                fprintf(stderr, "cmp: %s: could not be read to its end\n", ferror(a) ? na : nb);
                return 2;
            }
            if (x != y) {
                if (!silent)
                    fprintf(stderr, "cmp: EOF on %s after byte %lld\n", x == EOF ? na : nb, byte - 1);
                return tool_end(1, 2);
            }
            break;
        }
        if (x != y) {
            differ = 1;
            if (silent)
                return 1;
            if (!all) {
                printf("%s %s differ: char %lld, line %lld\n", na, nb, byte, line);   /* POSIX's words */
                return tool_end(1, 2);
            }
            printf("%lld %o %o\n", byte, x, y);
        }
        if (x == '\n')
            line++;
    }
    return tool_end(differ, 2);
}
