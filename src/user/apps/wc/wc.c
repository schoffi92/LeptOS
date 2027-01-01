/*
 * wc - count lines, words and bytes.
 *
 *   wc [-lwcm] [file...]
 *
 *   -l lines   -w words (runs of non-blanks)   -c bytes   -m characters (UTF-8)
 *
 * Without options: lines, words and bytes. With more than one file a
 * "total" line follows.
 */

#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "tool.h"

struct counts {
    long lines, words, bytes, chars;
};

static int opt_l, opt_w, opt_c, opt_m;
static int width = 1;

static int count(FILE *f, struct counts *n)
{
    char buf[8192];
    size_t got;
    int in_word = 0;
    while ((got = fread(buf, 1, sizeof buf, f)) > 0) {
        n->bytes += (long)got;
        for (size_t i = 0; i < got; i++) {
            unsigned char c = (unsigned char)buf[i];
            if (c == '\n')
                n->lines++;
            if ((c & 0xC0) != 0x80)
                n->chars++;
            if (isspace(c)) {
                in_word = 0;
            } else if (!in_word) {
                in_word = 1;
                n->words++;
            }
        }
    }
    return ferror(f) ? -1 : 0;
}

static void show(const struct counts *n, const char *name)
{
    const char *sep = "";
    if (opt_l)
        printf("%s%*ld", sep, width, n->lines), sep = " ";
    if (opt_w)
        printf("%s%*ld", sep, width, n->words), sep = " ";
    if (opt_m)
        printf("%s%*ld", sep, width, n->chars), sep = " ";
    if (opt_c)
        printf("%s%*ld", sep, width, n->bytes);
    if (name)
        printf(" %s", name);
    putchar('\n');
}

int main(int argc, char **argv)
{
    tool_name = "wc";
    int c;
    while ((c = getopt(argc, argv, "lwcm")) != -1) {
        switch (c) {
        case 'l': opt_l = 1; break;
        case 'w': opt_w = 1; break;
        case 'c': opt_c = 1; break;
        case 'm': opt_m = 1; break;
        default:
            fprintf(stderr, "usage: wc [-lwcm] [file...]\n");
            return 2;
        }
    }
    if (!opt_l && !opt_w && !opt_c && !opt_m)
        opt_l = opt_w = opt_c = 1;
    int columns = opt_l + opt_w + opt_c + opt_m;
    int nfiles = argc - optind;

    /* counted first, shown after: the widest number sets the columns */
    struct counts *all = tool_alloc(sizeof *all * (size_t)(nfiles ? nfiles : 1));
    struct counts total = { 0 };
    int status = 0;
    memset(all, 0, sizeof *all * (size_t)(nfiles ? nfiles : 1));
    char *failed = tool_alloc((size_t)(nfiles ? nfiles : 1));
    memset(failed, 0, (size_t)(nfiles ? nfiles : 1));
    for (int i = 0; i < (nfiles ? nfiles : 1); i++) {
        FILE *f = nfiles ? tool_open(argv[optind + i]) : stdin;
        if (!f || count(f, &all[i]) < 0) {
            failed[i] = 1;
            status = 1;
            if (f)
                tool_close(f);
            continue;
        }
        tool_close(f);
        total.lines += all[i].lines;
        total.words += all[i].words;
        total.bytes += all[i].bytes;
        total.chars += all[i].chars;
    }
    if (columns > 1 || nfiles > 1) {
        long big = total.bytes > total.lines ? total.bytes : total.lines;
        if (total.words > big)
            big = total.words;
        for (long v = big; v >= 10; v /= 10)
            width++;
        if (!nfiles && width < 7)
            width = 7;              /* standard input: the size is not known ahead */
    }
    for (int i = 0; i < (nfiles ? nfiles : 1); i++)
        if (!failed[i])
            show(&all[i], nfiles ? argv[optind + i] : NULL);
    if (nfiles > 1)
        show(&total, "total");
    return tool_end(status, 1);
}
