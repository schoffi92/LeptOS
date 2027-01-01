/*
 * opendir, readdir, rewinddir, closedir on top of the filesystem server's
 * FS_LIST: a DIR holds a handle to the directory (opened for reading, so
 * the server has checked the r bit) and where to go on.
 * "." and ".." are not listed (RatFS does not list them either).
 */

#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "rat.h"
#include "fs.h"
#include "posix.h"

_Static_assert(RAT_DIRENT_NAME_MAX == FS_NAME_MAX, "name sizes must agree");

struct __rat_dir {
    uint32_t dir;               /* handle of the directory */
    uint64_t next;              /* the entry index to look at next */
    struct dirent entry;        /* what readdir returns */
};

DIR *opendir(const char *path)
{
    char abs[FS_PATH_MAX];
    if (posix_path(path, abs) < 0)
        return NULL;
    struct fs_stat st;
    int64_t dir = fs_open(abs, FS_READ_ACCESS, 0, &st);
    if (dir < 0) {
        posix_fail(dir);
        return NULL;
    }
    DIR *d = st.type == FS_TYPE_DIR ? calloc(1, sizeof(*d)) : NULL;
    if (!d) {
        fs_close((uint32_t)dir);
        errno = st.type == FS_TYPE_DIR ? ENOMEM : ENOTDIR;
        return NULL;
    }
    d->dir = (uint32_t)dir;
    return d;
}

struct dirent *readdir(DIR *d)
{
    char name[FS_NAME_MAX];
    struct fs_stat st;
    int64_t i = fs_list(d->dir, d->next, name, &st);
    if (i < 0) {
        if (i != RAT_ENOENT)
            posix_fail(i);              /* the end is not an error */
        return NULL;
    }
    d->next = (uint64_t)i + 1;
    d->entry.d_ino = st.inode;
    d->entry.d_type = st.type == FS_TYPE_DIR ? DT_DIR : DT_REG;
    memcpy(d->entry.d_name, name, FS_NAME_MAX);
    return &d->entry;
}

void rewinddir(DIR *d)
{
    d->next = 0;
}

int closedir(DIR *d)
{
    fs_close(d->dir);
    free(d);
    return 0;
}

/* scandir: every entry of path that filter keeps (all, without one), in a
   malloc'd array of malloc'd copies, sorted by compar if given. The
   caller frees each entry and the array. Returns how many, or -1. */
int scandir(const char *path, struct dirent ***out,
            int (*filter)(const struct dirent *),
            int (*compar)(const struct dirent **, const struct dirent **))
{
    DIR *d = opendir(path);
    if (!d)
        return -1;
    struct dirent **list = NULL;
    size_t n = 0, cap = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (filter && !filter(e))
            continue;
        if (n == cap) {
            cap = cap ? cap * 2 : 16;
            struct dirent **grown = realloc(list, cap * sizeof *list);
            if (!grown) goto nomem;
            list = grown;
        }
        if (!(list[n] = malloc(sizeof *e))) goto nomem;
        memcpy(list[n++], e, sizeof *e);
    }
    closedir(d);
    if (compar && n > 1)
        qsort(list, n, sizeof *list, (int (*)(const void *, const void *))compar);
    *out = list;
    return (int)n;
nomem:
    while (n) free(list[--n]);
    free(list);
    closedir(d);
    errno = ENOMEM;
    return -1;
}

int alphasort(const struct dirent **a, const struct dirent **b)
{
    return strcmp((*a)->d_name, (*b)->d_name);
}
