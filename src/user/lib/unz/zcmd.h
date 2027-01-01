/* zcmd.h - the command line bzip2 and xz share: gzip's. */

#ifndef ZCMD_H
#define ZCMD_H

#include "unz.h"

struct zcmd {
    const char *name;           /* the command: "bzip2" */
    enum unz_kind kind;
    const char *suffix;         /* ".bz2" */
    const char *tar_suffix[2];  /* ".tbz2", ".tbz": these become .tar */
    const char *un, *cat;       /* the names that mean -d and -dc */
    int can_compress;
};

int zcmd_main(const struct zcmd *c, int argc, char **argv);

#endif
