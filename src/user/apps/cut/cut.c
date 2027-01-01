/*
 * cut - parts of each line.
 *
 *   cut -f list [-d c] [-s] [file...]    fields, separated by c (a tab)
 *   cut -c list [file...]                characters (UTF-8)
 *   cut -b list [file...]                bytes
 *
 *   list: N, N-M, N- and -M, joined with commas (1-3,5,7-)
 *   -s  with -f: lines without the separator are left out (else printed whole)
 *   --output-delimiter=s   between the fields shown (else the separator)
 *
 * The parts come out in the order of the line, each once.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

struct range {
    long lo, hi;            /* from 1; hi -1: to the end */
};

static struct range *ranges;
static int nranges;

static void parse_list(const char *list)
{
    const char *p = list;
    while (*p) {
        struct range r = { 1, -1 };
        char *end;
        if (*p == '-') {
            r.hi = strtol(p + 1, &end, 10);
            if (end == p + 1)
                goto bad;
            p = end;
        } else {
            r.lo = strtol(p, &end, 10);
            if (end == p || r.lo < 1)
                goto bad;
            p = end;
            if (*p == '-') {
                p++;
                if (*p >= '0' && *p <= '9') {
                    r.hi = strtol(p, &end, 10);
                    p = end;
                }
            } else {
                r.hi = r.lo;
            }
        }
        if (r.hi != -1 && r.hi < r.lo)
            goto bad;
        ranges = tool_grow(ranges, (size_t)(nranges + 1) * sizeof *ranges);
        ranges[nranges++] = r;
        if (*p == ',')
            p++;
        else if (*p)
            goto bad;
    }
    if (nranges)
        return;
bad:
    fprintf(stderr, "cut: %s: invalid list\n", list);
    exit(1);
}

static int wanted(long i)
{
    for (int k = 0; k < nranges; k++)
        if (i >= ranges[k].lo && (ranges[k].hi == -1 || i <= ranges[k].hi))
            return 1;
    return 0;
}

int main(int argc, char **argv)
{
    tool_name = "cut";
    int mode = 0, only_delimited = 0;
    char delim = '\t';
    const char *outdelim = NULL;
    /* --output-delimiter is taken out first: getopt here has no long options */
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "--output-delimiter=", 19)) {
            outdelim = argv[i] + 19;
            for (int k = i; k < argc - 1; k++)
                argv[k] = argv[k + 1];
            argc--;
            i--;
        } else if (!strcmp(argv[i], "--")) {
            break;
        }
    }
    int c;
    while ((c = getopt(argc, argv, "f:c:b:d:sn")) != -1) {
        switch (c) {
        case 'f': case 'c': case 'b':
            if (mode) {
                fprintf(stderr, "cut: only one of -f, -c, -b\n");
                return 1;
            }
            mode = c;
            parse_list(optarg);
            break;
        case 'd':
            if (strlen(optarg) != 1) {
                fprintf(stderr, "cut: the delimiter must be one character\n");
                return 1;
            }
            delim = optarg[0];
            break;
        case 's': only_delimited = 1; break;
        case 'n': break;
        default:
            mode = 0;
            goto usage;
        }
    }
    if (!mode) {
    usage:
        fprintf(stderr, "usage: cut -f list [-d c] [-s] | -c list | -b list [file...]\n");
        return 1;
    }
    char dstr[2] = { delim, 0 };
    if (!outdelim)
        outdelim = mode == 'f' ? dstr : "";

    int status = 0;
    static char *dash[] = { "-" };
    char **files = optind < argc ? argv + optind : dash;
    int nfiles = optind < argc ? argc - optind : 1;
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
            if (mode == 'f') {
                if (!memchr(line, delim, len)) {
                    if (!only_delimited) {
                        fwrite(line, 1, len, stdout);
                        putchar('\n');
                    }
                    continue;
                }
                long field = 1;
                int first = 1;
                size_t start = 0;
                for (size_t i = 0; i <= len; i++) {
                    if (i < len && line[i] != delim)
                        continue;
                    if (wanted(field)) {
                        if (!first)
                            fputs(outdelim, stdout);
                        fwrite(line + start, 1, i - start, stdout);
                        first = 0;
                    }
                    field++;
                    start = i + 1;
                }
            } else {
                long n = 0;
                int last_wanted = 0, any = 0;
                for (size_t i = 0; i < len; i++) {
                    /* -c: a character's continuation bytes go with it */
                    if (mode == 'b' || ((unsigned char)line[i] & 0xC0) != 0x80) {
                        n++;
                        int w = wanted(n);
                        if (w && any && !last_wanted && *outdelim)
                            fputs(outdelim, stdout);
                        last_wanted = w;
                        any |= w;
                    }
                    if (last_wanted)
                        putchar(line[i]);
                }
            }
            putchar('\n');
        }
        tool_close(in);
    }
    free(line);
    fflush(stdout);
    return tool_end(status, 1);
}
