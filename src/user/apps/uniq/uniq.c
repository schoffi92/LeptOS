/*
 * uniq - one line of each run of equal lines.
 *
 *   uniq [-cdui] [-f N] [-s N] [input [output]]
 *
 *   -c  each line with how many times it came     -i  case does not matter
 *   -d  only lines that came more than once       -u  only lines that came once
 *   -f N  the first N fields (blanks, then non-blanks) do not count
 *   -s N  then the first N characters do not count
 *
 * Only neighbours are compared: sort first to count all of them.
 */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "tool.h"

static int opt_c, opt_d, opt_u, opt_i;
static long skip_fields, skip_chars;

/* The part of a line that is compared. */
static const char *part(const char *s, size_t len, size_t *plen)
{
    size_t i = 0;
    for (long f = 0; f < skip_fields && i < len; f++) {
        while (i < len && (s[i] == ' ' || s[i] == '\t'))
            i++;
        while (i < len && s[i] != ' ' && s[i] != '\t')
            i++;
    }
    i = i + (size_t)skip_chars < len ? i + (size_t)skip_chars : len;
    *plen = len - i;
    return s + i;
}

static int same(const char *a, size_t al, const char *b, size_t bl)
{
    size_t pa, pb;
    const char *x = part(a, al, &pa), *y = part(b, bl, &pb);
    if (pa != pb)
        return 0;
    return opt_i ? strncasecmp(x, y, pa) == 0 : memcmp(x, y, pa) == 0;
}

static void emit(FILE *out, const char *s, size_t len, long count)
{
    if ((opt_d && count < 2) || (opt_u && count > 1))
        return;
    if (opt_c)
        fprintf(out, "%7ld ", count);
    fwrite(s, 1, len, out);
    fputc('\n', out);
}

int main(int argc, char **argv)
{
    tool_name = "uniq";
    int c;
    while ((c = getopt(argc, argv, "cduif:s:")) != -1) {
        switch (c) {
        case 'c': opt_c = 1; break;
        case 'd': opt_d = 1; break;
        case 'u': opt_u = 1; break;
        case 'i': opt_i = 1; break;
        case 'f': skip_fields = tool_count(optarg, "number of fields"); break;
        case 's': skip_chars = tool_count(optarg, "number of characters"); break;
        default:
            fprintf(stderr, "usage: uniq [-cdui] [-f N] [-s N] [input [output]]\n");
            return 2;
        }
    }
    FILE *in = optind < argc ? tool_open(argv[optind]) : stdin;
    if (!in)
        return 2;
    FILE *out = stdout;
    if (optind + 1 < argc && !(out = fopen(argv[optind + 1], "w"))) {
        fprintf(stderr, "uniq: %s: %s\n", argv[optind + 1], strerror(errno));
        return 2;
    }
    char *line = NULL, *prev = NULL;
    size_t cap = 0, plen = 0;
    ssize_t r;
    long count = 0;
    while ((r = tool_getline(&line, &cap, in)) >= 0) {
        size_t len = (size_t)r;
        if (len && line[len - 1] == '\n')
            len--;
        if (count && same(prev, plen, line, len)) {
            count++;
            continue;
        }
        if (count)
            emit(out, prev, plen, count);
        free(prev);
        prev = tool_alloc(len + 1);
        memcpy(prev, line, len);
        plen = len;
        count = 1;
    }
    if (count)
        emit(out, prev, plen, count);
    free(prev);
    free(line);
    tool_close(in);
    if (out != stdout) {
        int bad = ferror(out);
        if (fclose(out) != 0 || bad) {
            fprintf(stderr, "uniq: %s: write error\n", argv[optind + 1]);
            return 2;
        }
    }
    return tool_end(0, 2);
}
