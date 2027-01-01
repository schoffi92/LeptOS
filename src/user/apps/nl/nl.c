/*
 * nl - number lines.
 *
 *   nl [-b a|t|n] [-n ln|rn|rz] [-w N] [-s sep] [-v N] [-i N] [file...]
 *
 *   -b  which lines get a number: a all, t those with text (the default), n none
 *   -n  how it is written: ln left, rn right (the default), rz right with zeros
 *   -w  its width (6)        -s  what follows it (a tab)
 *   -v  the first number (1) -i  the step (1)
 *
 * Several files are numbered as one.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

int main(int argc, char **argv)
{
    tool_name = "nl";
    char style = 't';
    const char *format = "rn", *sep = "\t";
    long width = 6, start = 1, step = 1;
    int c;
    while ((c = getopt(argc, argv, "b:n:w:s:v:i:")) != -1) {
        switch (c) {
        case 'b':
            if (strcmp(optarg, "a") && strcmp(optarg, "t") && strcmp(optarg, "n")) {
                fprintf(stderr, "nl: -b %s: a, t or n\n", optarg);
                return 1;
            }
            style = optarg[0];
            break;
        case 'n':
            if (strcmp(optarg, "ln") && strcmp(optarg, "rn") && strcmp(optarg, "rz")) {
                fprintf(stderr, "nl: -n %s: ln, rn or rz\n", optarg);
                return 1;
            }
            format = optarg;
            break;
        case 'w': width = tool_count(optarg, "width"); break;
        case 's': sep = optarg; break;
        case 'v': start = strtol(optarg, NULL, 10); break;
        case 'i': step = strtol(optarg, NULL, 10); break;
        default:
            fprintf(stderr, "usage: nl [-b a|t|n] [-n ln|rn|rz] [-w N] [-s sep] [-v N] [-i N] [file...]\n");
            return 1;
        }
    }
    if (width < 1)
        width = 1;
    static char *dash[] = { "-" };
    char **files = optind < argc ? argv + optind : dash;
    int nfiles = optind < argc ? argc - optind : 1, status = 0;
    long n = start;
    char *line = NULL;
    size_t cap = 0;
    for (int f = 0; f < nfiles; f++) {
        FILE *in = tool_open(files[f]);
        if (!in) {
            status = 1;
            continue;
        }
        ssize_t r;
        while ((r = tool_getline(&line, &cap, in)) >= 0) {
            size_t len = (size_t)r;
            if (len && line[len - 1] == '\n')
                len--;
            int number = style == 'a' || (style == 't' && len > 0);
            if (number) {
                if (!strcmp(format, "ln"))
                    printf("%-*ld%s", (int)width, n, sep);
                else if (!strcmp(format, "rz"))
                    printf("%0*ld%s", (int)width, n, sep);
                else
                    printf("%*ld%s", (int)width, n, sep);
                n += step;
            } else {
                printf("%*s", (int)(width + (long)strlen(sep)), "");
            }
            fwrite(line, 1, len, stdout);
            putchar('\n');
        }
        tool_close(in);
    }
    free(line);
    return tool_end(status, 1);
}
