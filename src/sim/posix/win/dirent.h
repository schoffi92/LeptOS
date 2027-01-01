/*
 * <dirent.h>: LeptOS's (src/user/posix/include/sys/dirent.h and
 * posix/dirent.c), not MinGW's, which reads the PC's folders.
 */
#ifndef LX_WIN_DIRENT_H
#define LX_WIN_DIRENT_H

#include <sys/types.h>

#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8

#define RAT_DIRENT_NAME_MAX 256

struct dirent {
    ino_t d_ino;
    unsigned char d_type;
    char d_name[RAT_DIRENT_NAME_MAX];
};

typedef struct __rat_dir DIR;

DIR *opendir(const char *path);
struct dirent *readdir(DIR *d);
void rewinddir(DIR *d);
int closedir(DIR *d);
int scandir(const char *path, struct dirent ***list,
            int (*filter)(const struct dirent *),
            int (*compare)(const struct dirent **, const struct dirent **));
int alphasort(const struct dirent **a, const struct dirent **b);

#endif
