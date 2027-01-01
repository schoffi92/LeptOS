/*
 * treeops.h - copying and removing files and whole trees, for cp, mv and
 * rm. Header only, with the plain POSIX calls.
 *
 * Messages go out under tool_name; every function returns 0, or 1 when
 * something went wrong (the rest is still done).
 */

#ifndef TREEOPS_H
#define TREEOPS_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "tool.h"

#ifndef PATH_MAX
#define PATH_MAX 1024
#endif

#define TREE_RECURSE 1          /* directories too; links and FIFOs made again, not read */
#define TREE_KEEP    2          /* the mode, times and (root) the owner */
#define TREE_FORCE   4          /* a target that cannot be opened is removed first */
#define TREE_QUIET   8          /* TREE_KEEP: no word if it cannot be (a FAT volume) */

static inline int tree_say(const char *path, const char *why)
{
    fprintf(stderr, "%s: %s: %s\n", tool_name, path, why);
    return 1;
}

static inline char *tree_join(const char *dir, const char *name)
{
    size_t n = strlen(dir) + strlen(name) + 2;
    char *p = tool_alloc(n);
    snprintf(p, n, "%s%s%s", dir, *dir && dir[strlen(dir) - 1] == '/' ? "" : "/", name);
    return p;
}

/* path without the slashes at its end ("/" stays); malloc'd. */
static inline char *tree_strip(const char *path)
{
    char *p = strdup(path);
    if (!p) {
        fprintf(stderr, "%s: out of memory\n", tool_name);
        exit(1);
    }
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/')
        p[--n] = '\0';
    return p;
}

/* The last part of a path tree_strip gave. */
static inline const char *tree_base(const char *path)
{
    const char *b = strrchr(path, '/');
    return b && b[1] ? b + 1 : path;
}

static inline int tree_is_dots(const char *path)
{
    const char *b = tree_base(path);
    return !strcmp(b, ".") || !strcmp(b, "..");
}

/* Do two names, both there, mean one file? */
static inline int tree_same(const char *a, const struct stat *sa, const char *b, const struct stat *sb)
{
    if (sa->st_ino && sb->st_ino)
        return sa->st_dev == sb->st_dev && sa->st_ino == sb->st_ino;
    char ra[PATH_MAX], rb[PATH_MAX];    /* a file system without numbers */
    return realpath(a, ra) && realpath(b, rb) && !strcmp(ra, rb);
}

/* Is dst (there or not yet) the directory src, or somewhere in it? */
static inline int tree_inside(const char *src, const char *dst)
{
    char s[PATH_MAX], d[PATH_MAX];
    if (!realpath(src, s))
        return 0;
    if (!realpath(dst, d)) {
        char *up = tree_strip(dst);
        char *slash = strrchr(up, '/');
        if (slash)
            slash[slash == up] = '\0';
        int ok = realpath(slash ? up : ".", d) != NULL;
        free(up);
        if (!ok)
            return 0;
    }
    size_t n = strlen(s);
    return !strcmp(s, "/") || (!strncmp(s, d, n) && (d[n] == '/' || !d[n]));
}

/* The names in a directory (without . and ..); *n of them, or NULL and
   errno. The directory may change while they are gone through. */
static inline char **tree_names(const char *dir, size_t *n)
{
    *n = 0;
    DIR *d = opendir(dir);
    if (!d)
        return NULL;
    char **v = tool_alloc(sizeof *v);
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        v = tool_grow(v, (*n + 1) * sizeof *v);
        v[(*n)++] = strdup(e->d_name);
    }
    closedir(d);
    return v;
}

/* Remove path and all in it. What cannot be removed is said and passed
   over; quiet: a path that is not there is all right. */
static inline int tree_remove(const char *path, int quiet)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return quiet && errno == ENOENT ? 0 : tree_say(path, strerror(errno));
    if (!S_ISDIR(st.st_mode)) {
        if (unlink(path) == 0 || (quiet && errno == ENOENT))
            return 0;
        fprintf(stderr, "%s: %s: cannot remove: %s\n", tool_name, path, strerror(errno));
        return 1;
    }
    size_t n;
    int bad = 0;
    char **v = tree_names(path, &n);
    if (v) {
        for (size_t i = 0; i < n; i++) {
            char *sub = tree_join(path, v[i]);
            bad |= tree_remove(sub, quiet);
            free(sub);
            free(v[i]);
        }
        free(v);
    }
    if (bad)
        return 1;                       /* it is not empty: said already */
    if (rmdir(path) == 0 || (quiet && errno == ENOENT))
        return 0;
    fprintf(stderr, "%s: %s: cannot remove: %s\n", tool_name, path, strerror(errno));
    return 1;
}

/* Give dst what src has. The owner may stay ours: only root gives files
   away, and then it comes before the mode, which it may take setuid off. */
static inline int tree_keep(const char *dst, const struct stat *st, int flags)
{
    struct timespec ts[2] = { { .tv_sec = st->st_atime }, { .tv_sec = st->st_mtime } };
    int owned = chown(dst, st->st_uid, st->st_gid) == 0;
    int bad = chmod(dst, st->st_mode & (owned ? 07777 : 0777)) != 0;
    bad |= utimensat(AT_FDCWD, dst, ts, 0) != 0;
    if (!bad || (flags & TREE_QUIET))
        return 0;
    fprintf(stderr, "%s: %s: cannot keep its mode and time: %s\n", tool_name, dst, strerror(errno));
    return 1;
}

static inline int tree_copy_file(const char *src, const char *dst, int flags)
{
    int in = open(src, O_RDONLY);
    if (in < 0)
        return tree_say(src, strerror(errno));
    struct stat st, to;
    if (fstat(in, &st) != 0) {
        close(in);
        return tree_say(src, strerror(errno));
    }
    if (stat(dst, &to) == 0) {
        const char *why = S_ISDIR(to.st_mode) ? "a directory is there, not replaced by a file"
                        : tree_same(src, &st, dst, &to) ? "is the same file as the source" : NULL;
        if (why) {
            close(in);
            return tree_say(dst, why);
        }
    }
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (out < 0 && (flags & TREE_FORCE) && unlink(dst) == 0)
        out = open(dst, O_WRONLY | O_CREAT | O_TRUNC, st.st_mode & 0777);
    if (out < 0) {
        int err = errno;
        close(in);
        return tree_say(dst, strerror(err));
    }
    static char buf[32768];
    ssize_t n;
    int bad = 0;
    while (!bad && (n = read(in, buf, sizeof buf)) != 0) {
        if (n < 0) {
            if (errno == EINTR)
                continue;
            bad = tree_say(src, strerror(errno));
            break;
        }
        for (ssize_t off = 0; off < n && !bad;) {
            ssize_t w = write(out, buf + off, (size_t)(n - off));
            if (w > 0)
                off += w;
            else if (w == 0 || errno != EINTR)
                bad = tree_say(dst, w == 0 ? "write error" : strerror(errno));
        }
    }
    close(in);
    if (close(out) != 0 && !bad)
        bad = tree_say(dst, strerror(errno));
    if (!bad && (flags & TREE_KEEP))
        bad = tree_keep(dst, &st, flags);
    return bad;
}

static inline int tree_copy(const char *src, const char *dst, int flags);

static inline int tree_copy_dir(const char *src, const char *dst, const struct stat *st, int flags)
{
    struct stat to;
    int made = mkdir(dst, (st->st_mode & 0777) | 0700) == 0;
    if (!made && !(errno == EEXIST && stat(dst, &to) == 0 && S_ISDIR(to.st_mode)))
        return tree_say(dst, strerror(errno));
    size_t n;
    int bad = 0;
    char **v = tree_names(src, &n);
    if (!v)
        bad = tree_say(src, strerror(errno));
    for (size_t i = 0; i < n; i++) {
        char *s = tree_join(src, v[i]), *d = tree_join(dst, v[i]);
        bad |= tree_copy(s, d, flags);
        free(s);
        free(d);
        free(v[i]);
    }
    free(v);
    /* last: filling it changed its time, and needed its w */
    if (flags & TREE_KEEP) {
        bad |= tree_keep(dst, st, flags);
    } else if (made && (st->st_mode & 0700) != 0700) {
        mode_t mask = umask(0);
        umask(mask);
        chmod(dst, st->st_mode & 0777 & ~mask);
    }
    return bad;
}

/* Copy src to the name dst (never into it). The caller has made sure
   that dst is not inside src. */
static inline int tree_copy(const char *src, const char *dst, int flags)
{
    struct stat st, to;
    int all = flags & TREE_RECURSE;
    /* "link/" is the directory it leads to */
    int follow = !all || src[strlen(src) - 1] == '/';
    if ((follow ? stat(src, &st) : lstat(src, &st)) != 0)
        return tree_say(src, strerror(errno));
    if (S_ISDIR(st.st_mode))
        return all ? tree_copy_dir(src, dst, &st, flags) : tree_say(src, "is a directory (use -r)");
    if (!all || S_ISREG(st.st_mode))
        return tree_copy_file(src, dst, flags);
    if (!S_ISLNK(st.st_mode) && !S_ISFIFO(st.st_mode))
        return tree_say(src, "a device or socket: not copied");
    char target[PATH_MAX];
    if (S_ISLNK(st.st_mode)) {
        ssize_t len = readlink(src, target, sizeof target - 1);
        if (len < 0)
            return tree_say(src, strerror(errno));
        target[len] = '\0';
    }
    if (lstat(dst, &to) == 0) {
        if (tree_same(src, &st, dst, &to))
            return tree_say(dst, "is the same file as the source");
        if (S_ISDIR(to.st_mode))
            return tree_say(dst, "a directory is there, not replaced by a link or FIFO");
        unlink(dst);
    }
    if ((S_ISLNK(st.st_mode) ? symlink(target, dst) : mkfifo(dst, st.st_mode & 0777)) != 0)
        return tree_say(dst, strerror(errno));
    return S_ISFIFO(st.st_mode) && (flags & TREE_KEEP) ? tree_keep(dst, &st, flags) : 0;
}

#endif
