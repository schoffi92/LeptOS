/*
 * mkstemp(), mkdtemp() and their relatives: a file or folder of a name
 * nobody else has, from a template ending in XXXXXX.
 *
 * In place of newlib's, whose mkdtemp only says ENOSYS in a build like
 * ours (no HAVE_MKDIR), and whose names are the process id: these are
 * random, so another user cannot have taken them beforehand.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum what { A_FILE, A_FOLDER, A_NAME };

/* A file's descriptor (0 for the others), or -1. */
static int make(char *path, int suffix, enum what what, int flags)
{
    static const char set[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    size_t n = strlen(path);
    if (suffix < 0 || n < (size_t)suffix + 6 || strncmp(path + n - (size_t)suffix - 6, "XXXXXX", 6)) {
        errno = EINVAL;
        return -1;
    }
    char *x = path + n - (size_t)suffix - 6;
    for (int tries = 0; tries < 1000; tries++) {
        uint8_t r[6];
        struct stat st;
        int fd;
        if (getentropy(r, sizeof r) != 0)
            break;
        for (int i = 0; i < 6; i++)
            x[i] = set[r[i] % 62];
        switch (what) {
        case A_FILE:
            if ((fd = open(path, (flags & ~O_ACCMODE) | O_RDWR | O_CREAT | O_EXCL, 0600)) >= 0)
                return fd;
            break;
        case A_FOLDER:
            if (mkdir(path, 0700) == 0)
                return 0;
            break;
        case A_NAME:
            if (stat(path, &st) != 0 && errno == ENOENT)
                return 0;
            errno = EEXIST;
            break;
        }
        if (errno != EEXIST)
            break;
    }
    memcpy(x, "XXXXXX", 6);         /* the template again, for another try */
    return -1;
}

int mkstemp(char *path)
{
    return make(path, 0, A_FILE, 0);
}

int mkstemps(char *path, int suffix)
{
    return make(path, suffix, A_FILE, 0);
}

int mkostemp(char *path, int flags)
{
    return make(path, 0, A_FILE, flags);
}

int mkostemps(char *path, int suffix, int flags)
{
    return make(path, suffix, A_FILE, flags);
}

char *mkdtemp(char *path)
{
    return make(path, 0, A_FOLDER, 0) == 0 ? path : NULL;
}

/* Only a name: somebody else may take it before it is used. */
char *mktemp(char *path)
{
    if (make(path, 0, A_NAME, 0) != 0)
        *path = 0;
    return path;
}
