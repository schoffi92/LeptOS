/*
 * xz - expand .xz files, with XZ Embedded (a decoder: nothing here makes them).
 *
 *   xz -d [-cfk] file.xz...    each file.xz becomes file (the .xz goes)
 *   unxz [-cfk] file.xz...     the same
 *   xzcat file.xz...           expanded to standard output (= xz -dc)
 *   xz -t file.xz...           test: expand, keep nothing
 *
 * The options are gzip's; lib/unz/zcmd.c reads them.
 */

#include "unz/zcmd.h"

int main(int argc, char **argv)
{
    static const struct zcmd c = { "xz", UNZ_XZ, ".xz", { ".txz", 0 }, "unxz", "xzcat", 0 };
    return zcmd_main(&c, argc, argv);
}
