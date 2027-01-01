/*
 * dirname - a path without its last part.
 *
 *   dirname /usr/lib/x.so   ->  /usr/lib
 *   dirname x.so            ->  .
 *   dirname a/b c/d         ->  a, then c (each)
 */

#include <stdio.h>
#include <string.h>

static void one(const char *path)
{
    char buf[4096];
    snprintf(buf, sizeof buf, "%s", path);
    size_t n = strlen(buf);
    while (n > 1 && buf[n - 1] == '/')
        buf[--n] = '\0';
    char *slash = strrchr(buf, '/');
    if (!slash) {
        puts(".");
        return;
    }
    while (slash > buf && slash[-1] == '/')
        slash--;
    if (slash == buf)
        slash++;                    /* "/x": the root */
    *slash = '\0';
    puts(buf);
}

int main(int argc, char **argv)
{
    int i = 1;
    if (i < argc && !strcmp(argv[i], "--"))
        i++;
    if (i >= argc) {
        fprintf(stderr, "usage: dirname path...\n");
        return 1;
    }
    for (; i < argc; i++)
        one(argv[i]);
    return 0;
}
