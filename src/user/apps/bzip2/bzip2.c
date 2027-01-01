/*
 * bzip2 - compress or expand files (.bz2), with libbz2.
 *
 *   bzip2 [-cdfkt1-9] [file...]   each file becomes file.bz2 (the original goes)
 *   bunzip2 [-cfk] file.bz2...    each file.bz2 becomes file  (= bzip2 -d)
 *   bzcat file.bz2...             expanded to standard output (= bzip2 -dc)
 *
 * The options are gzip's; lib/unz/zcmd.c reads them.
 */

#include "unz/zcmd.h"

int main(int argc, char **argv)
{
    static const struct zcmd c = { "bzip2", UNZ_BZIP2, ".bz2", { ".tbz2", ".tbz" }, "bunzip2", "bzcat", 1 };
    return zcmd_main(&c, argc, argv);
}
