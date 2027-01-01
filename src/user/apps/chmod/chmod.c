/*
 * chmod - change files' permission bits.
 *
 *   chmod 644 file...         an octal mode, as in rw-r--r--
 *   chmod 1777 /tmp           the leading digit: 4 setuid, 2 setgid, 1 sticky
 *   chmod +x script           symbolic: [ugoa]*[+-=][rwxXst]* (or u g o:
 *   chmod u+rw,go-w file      copy those bits), clauses joined by commas
 *   chmod -R go-w dir         the directory and everything under it
 *
 * In a symbolic mode, who is u (the owner), g (the group), o (others), a
 * (all); none is all, less the bits the umask masks. X is x only for a
 * directory, or a file that some x is set on already. Links are not
 * followed under -R. The server allows a change only to your own files
 * (or to any, as root). As GNU's chmod, a directory's setuid and setgid
 * bits stay unless the mode names them (s, or an octal mode of 5 digits).
 */

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "modestr.h"

static const char *spec;        /* the mode as written */
static int octal = -1;          /* or its octal value */
static int recursive;
static int status;

static void change(const char *path, int top)
{
    struct stat st;
    if ((top ? stat(path, &st) : lstat(path, &st)) != 0) {
        fprintf(stderr, "chmod: %s: %s\n", path, strerror(errno));
        status = 1;
        return;
    }
    if (S_ISLNK(st.st_mode))
        return;                         /* under -R: a link's mode means nothing */
    int mode = octal >= 0 ? octal : mode_apply(spec, (int)st.st_mode, S_ISDIR(st.st_mode));
    if (octal >= 0 && S_ISDIR(st.st_mode) && strlen(spec) < 5)
        mode |= (int)st.st_mode & 06000;   /* as GNU's: only 5 digits clear a directory's s bits */
    if (chmod(path, (mode_t)mode) != 0) {
        fprintf(stderr, "chmod: %s: %s\n", path, strerror(errno));
        status = 1;
    }
    if (!recursive || !S_ISDIR(st.st_mode))
        return;
    DIR *d = opendir(path);
    if (!d) {
        fprintf(stderr, "chmod: %s: %s\n", path, strerror(errno));
        status = 1;
        return;
    }
    /* the names first: the directory is not read while it changes */
    char **names = NULL;
    size_t n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 32;
            names = realloc(names, cap * sizeof *names);
            if (!names) {
                fprintf(stderr, "chmod: out of memory\n");
                exit(1);
            }
        }
        size_t len = strlen(path) + strlen(e->d_name) + 2;
        names[n] = malloc(len);
        if (!names[n]) {
            fprintf(stderr, "chmod: out of memory\n");
            exit(1);
        }
        snprintf(names[n], len, "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", e->d_name);
        n++;
    }
    closedir(d);
    for (size_t i = 0; i < n; i++) {
        change(names[i], 0);
        free(names[i]);
    }
    free(names);
}

int main(int argc, char **argv)
{
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-R")) {
        recursive = 1;
        i++;
    }
    if (i < argc && !strcmp(argv[i], "--"))
        i++;
    if (argc - i < 2) {
        fprintf(stderr, "usage: chmod [-R] MODE file...   (MODE: 644, u+x, go-w, a=rX, ...)\n");
        return 2;
    }
    spec = argv[i++];
    char *end;
    long v = strtol(spec, &end, 8);
    if (spec[0] >= '0' && spec[0] <= '7') {
        if (*end || v > 07777) {
            fprintf(stderr, "chmod: %s: not a mode\n", spec);
            return 2;
        }
        octal = (int)v;
    } else if (mode_apply(spec, 0, 0) < 0) {
        fprintf(stderr, "chmod: %s: not a mode\n", spec);
        return 2;
    }
    for (; i < argc; i++)
        change(argv[i], 1);
    return status;
}
