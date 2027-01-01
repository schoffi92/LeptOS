/*
 * which - where a command's program is.
 *
 *   which name...      the first match in $PATH (else a pack's command)
 *   which -a name...   every match
 *
 * Shell built-ins and functions are not programs: sh's "type" knows them.
 * Exit status: 0 all were found, 1 one was not.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int runnable(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0111);
}

int main(int argc, char **argv)
{
    int all = 0, c, status = 0;
    while ((c = getopt(argc, argv, "a")) != -1) {
        if (c != 'a') {
            fprintf(stderr, "usage: which [-a] name...\n");
            return 2;
        }
        all = 1;
    }
    if (optind >= argc) {
        fprintf(stderr, "usage: which [-a] name...\n");
        return 2;
    }
    for (int i = optind; i < argc; i++) {
        const char *name = argv[i];
        char out[1024];
        int found = 0;
        if (strchr(name, '/')) {
            if (runnable(name)) {
                puts(name);
                found = 1;
            }
        } else {
            const char *path = getenv("PATH");
            if (!path || !*path)
                path = "/bin";
            for (;;) {
                const char *colon = strchr(path, ':');
                size_t dl = colon ? (size_t)(colon - path) : strlen(path);
                snprintf(out, sizeof out, "%.*s/%s", (int)(dl ? dl : 1), dl ? path : ".", name);
                if (runnable(out)) {
                    puts(out);
                    found = 1;
                    if (!all)
                        break;
                }
                if (!colon)
                    break;
                path = colon + 1;
            }
            if (!found || all) {
                snprintf(out, sizeof out, "/apps/%s/bin/%s", name, name);
                if (runnable(out)) {
                    puts(out);
                    found = 1;
                }
            }
        }
        if (!found)
            status = 1;
    }
    return status;
}
