/*
 * mkdir - make directories.
 *
 *   mkdir a b c      make each (error if a parent is missing)
 *   mkdir -p x/y/z   make missing parents too, and do not complain if it
 *                    already exists
 *   mkdir -m 700 d   with this mode, whatever the umask (644, u=rwx,go=)
 *
 * New directories are mode 0755, as adjusted by the process umask.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "modestr.h"

#define MODE 0755

static int want = -1;           /* -m */

static int give_mode(const char *path)
{
    if (want < 0 || chmod(path, (mode_t)want) == 0)
        return 0;
    fprintf(stderr, "mkdir: %s: %s\n", path, strerror(errno));
    return 1;
}

static int make_one(const char *path)
{
    if (mkdir(path, want < 0 ? MODE : 0700) == 0)
        return give_mode(path);
    fprintf(stderr, "mkdir: %s: %s\n", path, strerror(errno));
    return 1;
}

/* For -p: made, or there already as a directory. A directory that exists
   can still give EACCES rather than EEXIST (/tmp, made by someone who
   cannot write to /), so it is looked at rather than trusting errno. */
static int made_or_there(const char *path)
{
    struct stat st;
    if (mkdir(path, MODE) == 0)
        return 1;
    int e = errno;
    if (stat(path, &st) == 0 && S_ISDIR(st.st_mode))
        return 1;
    errno = e;
    return 0;
}

/* -p: make each parent in turn, tolerating ones that already exist. */
static int make_parents(char *path)
{
    for (char *s = path + 1; *s; s++) {
        if (*s != '/')
            continue;
        *s = '\0';
        if (!made_or_there(path)) {
            fprintf(stderr, "mkdir: %s: %s\n", path, strerror(errno));
            *s = '/';
            return 1;
        }
        *s = '/';
    }
    struct stat st;
    int was_there = stat(path, &st) == 0;
    if (!made_or_there(path)) {
        fprintf(stderr, "mkdir: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return was_there ? 0 : give_mode(path);
}

int main(int argc, char **argv)
{
    int parents = 0, rc = 0, c;

    while ((c = getopt(argc, argv, "pm:")) != -1) {
        if (c == 'p') {
            parents = 1;
        } else if (c == 'm') {
            char *end;
            long v = strtol(optarg, &end, 8);
            want = !*end && end != optarg && v >= 0 && v <= 07777 ? (int)v
                 : optarg[0] >= '0' && optarg[0] <= '9' ? -1 : mode_apply(optarg, 0777, 1);
            if (want < 0) {
                fprintf(stderr, "mkdir: %s: not a mode\n", optarg);
                return 1;
            }
        } else {
            optind = argc;
            break;
        }
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: mkdir [-p] [-m mode] dir ...\n");
        return 1;
    }
    for (int i = optind; i < argc; i++) {
        if (parents ? make_parents(argv[i]) : make_one(argv[i]))
            rc = 1;
    }
    return rc;
}
