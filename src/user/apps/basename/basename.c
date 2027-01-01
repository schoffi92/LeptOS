/*
 * basename - the last part of a path.
 *
 *   basename path [suffix]     /usr/lib/x.so .so  ->  x
 *   basename -a path...        each of them
 *   basename -s suffix path... each, without the suffix
 */

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void one(const char *path, const char *suffix)
{
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", path);
    size_t n = strlen(buf);
    while (n > 1 && buf[n - 1] == '/')
        buf[--n] = '\0';            /* trailing slashes do not count */
    if (!strcmp(buf, "/")) {
        puts("/");
        return;
    }
    char *base = strrchr(buf, '/');
    base = base ? base + 1 : buf;
    size_t bl = strlen(base), sl = suffix ? strlen(suffix) : 0;
    if (sl && bl > sl && !strcmp(base + bl - sl, suffix))
        base[bl - sl] = '\0';
    puts(base);
}

int main(int argc, char **argv)
{
    int all = 0, c;
    const char *suffix = NULL;
    while ((c = getopt(argc, argv, "+as:")) != -1) {
        if (c == 'a') {
            all = 1;
        } else if (c == 's') {
            suffix = optarg;
            all = 1;
        } else {
            fprintf(stderr, "usage: basename path [suffix] | basename -a [-s suffix] path...\n");
            return 1;
        }
    }
    int n = argc - optind;
    if (n < 1 || (!all && n > 2)) {
        fprintf(stderr, "usage: basename path [suffix] | basename -a [-s suffix] path...\n");
        return 1;
    }
    if (!all) {
        one(argv[optind], n == 2 ? argv[optind + 1] : NULL);
        return 0;
    }
    for (int i = optind; i < argc; i++)
        one(argv[i], suffix);
    return 0;
}
