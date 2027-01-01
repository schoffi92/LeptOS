/*
 * du - how much space files and directories take.
 *
 *   du [path...]   each directory under each path (and the path), in KiB
 *   -s  only the total of each path      -a  files too, not only directories
 *   -h  sizes as 1.5M, ...               -c  a grand total at the end
 *   -d N  only directories N levels down (or less)
 *
 * The space is the blocks a file holds where the filesystem says (ext2),
 * else its size rounded up to KiB. A file reached twice (hard links)
 * counts once. Symbolic links are not followed.
 */

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tool.h"

static int opt_s, opt_a, opt_h, opt_c;
static long max_depth = -1;
static int status;

struct seen {
    dev_t dev;
    ino_t ino;
};
static struct seen *seen;
static size_t nseen;

static int already(const struct stat *st)
{
    if (st->st_nlink < 2 || S_ISDIR(st->st_mode))
        return 0;
    for (size_t i = 0; i < nseen; i++)
        if (seen[i].dev == st->st_dev && seen[i].ino == st->st_ino)
            return 1;
    seen = tool_grow(seen, (nseen + 1) * sizeof *seen);
    seen[nseen].dev = st->st_dev;
    seen[nseen++].ino = st->st_ino;
    return 0;
}

static unsigned long long kib(const struct stat *st)
{
    if (st->st_blocks)
        return ((unsigned long long)st->st_blocks * 512 + 1023) / 1024;
    return ((unsigned long long)st->st_size + 1023) / 1024;
}

static void show(unsigned long long k, const char *path)
{
    if (!opt_h) {
        printf("%llu\t%s\n", k, path);
        return;
    }
    const char *u = "KMGTP";
    double d = (double)k;
    int i = 0;
    while (d >= 1024 && i < 4) {
        d /= 1024;
        i++;
    }
    printf(d < 10 && i ? "%.1f%c\t%s\n" : "%.0f%c\t%s\n", d, u[i], path);
}

static unsigned long long walk(const char *path, long depth)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        fprintf(stderr, "du: %s: %s\n", path, strerror(errno));
        status = 1;
        return 0;
    }
    if (already(&st))
        return 0;
    unsigned long long total = kib(&st);
    if (!S_ISDIR(st.st_mode)) {
        if ((opt_a && !opt_s && (max_depth < 0 || depth <= max_depth)) || depth == 0)
            show(total, path);
        return total;
    }
    DIR *d = opendir(path);
    if (!d) {
        fprintf(stderr, "du: %s: %s\n", path, strerror(errno));
        status = 1;
    } else {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, ".."))
                continue;
            size_t n = strlen(path) + strlen(de->d_name) + 2;
            char *sub = tool_alloc(n);
            snprintf(sub, n, "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", de->d_name);
            total += walk(sub, depth + 1);
            free(sub);
        }
        closedir(d);
    }
    if ((!opt_s && (max_depth < 0 || depth <= max_depth)) || depth == 0)
        show(total, path);
    return total;
}

int main(int argc, char **argv)
{
    tool_name = "du";
    int c;
    while ((c = getopt(argc, argv, "sahckd:")) != -1) {
        switch (c) {
        case 's': opt_s = 1; break;
        case 'a': opt_a = 1; break;
        case 'h': opt_h = 1; break;
        case 'c': opt_c = 1; break;
        case 'k': break;
        case 'd': max_depth = tool_count(optarg, "depth"); break;
        default:
            fprintf(stderr, "usage: du [-sahc] [-d N] [path...]\n");
            return 1;
        }
    }
    unsigned long long grand = 0;
    if (optind == argc)
        grand = walk(".", 0);
    for (int i = optind; i < argc; i++)
        grand += walk(argv[i], 0);
    if (opt_c)
        show(grand, "total");
    return status;
}
