/*
 * fileops.c - copying, moving and deleting for Files (fileops.h).
 */
#include <limits.h>
#include <stdlib.h>
#include <string.h>

#include "fileops.h"
#include "fs.h"
#include "libintl.h"
#include "rat.h"
#include <rat/mount.h>

#define _(s) gettext(s)

static uint8_t buf[FS_DATA_MAX];            /* one piece of a file being copied */

const char *fileops_base(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

int64_t fileops_join(const char *dir, const char *name, char *out, size_t sz)
{
    size_t d = strlen(dir), n = strlen(name);
    if (d == 1 && dir[0] == '/')
        d = 0;
    if (d + 1 + n + 1 > sz)
        return RAT_ENAMETOOLONG;
    memmove(out, dir, d);
    out[d] = '/';
    memcpy(out + d + 1, name, n + 1);
    return 0;
}

int64_t fileops_free_name(const char *dir, const char *name, int is_dir, char *out, size_t sz)
{
    const char *ext = is_dir ? NULL : strrchr(name, '.');
    if (!ext || ext == name)                /* none, or a hidden file's dot */
        ext = name + strlen(name);
    for (int k = 0; k < 1000; k++) {
        char cand[FS_NAME_MAX + 16];
        if (k == 0)
            rat_snprintf(cand, sizeof cand, "%s", name);
        else if (k == 1)
            rat_snprintf(cand, sizeof cand, "%.*s-copy%s", (int)(ext - name), name, ext);
        else
            rat_snprintf(cand, sizeof cand, "%.*s-copy%d%s", (int)(ext - name), name, k, ext);
        if (strlen(cand) >= FS_NAME_MAX)
            return RAT_ENAMETOOLONG;
        int64_t r = fileops_join(dir, cand, out, sz);
        if (r < 0)
            return r;
        struct fs_stat st;
        r = fs_lstat(out, &st);
        if (r == RAT_ENOENT)
            return 0;
        if (r < 0)
            return r;
    }
    return RAT_EEXIST;
}

static int64_t copy_file(const char *src, const char *dst, uint32_t mode)
{
    int64_t in = fs_open(src, FS_READ_ACCESS, 0, NULL);
    if (in < 0)
        return in;
    int64_t out = fs_open(dst, FS_CREATE | FS_WRITE_ACCESS, mode & 0777, NULL);
    if (out < 0) {
        fs_close((uint32_t)in);
        return out;
    }
    int64_t err = fs_truncate((uint32_t)out);   /* a namesake must not keep a tail */
    uint64_t off = 0;
    while (err >= 0) {
        int64_t n = fs_read((uint32_t)in, off, buf, sizeof buf);
        if (n <= 0) {
            err = n;
            break;
        }
        int64_t w = fs_write((uint32_t)out, off, buf, (size_t)n);
        if (w != n)
            err = w < 0 ? w : RAT_ENOSPC;
        off += (uint64_t)n;
    }
    fs_close((uint32_t)in);
    int64_t closed = fs_close((uint32_t)out);
    if (err >= 0 && closed < 0)
        err = closed;
    if (err < 0)
        fs_delete(dst);                     /* half a file looks like a whole one */
    return err < 0 ? err : 0;
}

/* A link is made again, with the same target. A volume without links (FAT)
   gets the file it leads to instead. */
static int64_t copy_link(const char *src, const char *dst)
{
    char to[FS_PATH_MAX];
    int64_t n = fs_readlink(src, to, sizeof to - 1);
    if (n < 0)
        return n;
    to[n] = '\0';
    int64_t err = fs_symlink(to, dst);
    struct fs_stat st;
    if (err == RAT_EPERM && fs_stat(src, &st) == 0 && st.type == FS_TYPE_FILE)
        return copy_file(src, dst, st.mode);
    return err < 0 ? err : 0;
}

/* Is a volume mounted on this folder, or somewhere in it? */
static int holds_mount(const char *p)
{
    struct mount_entry m[MOUNT_MAX];
    struct fs_stat st;
    char real[PATH_MAX];
    if (fs_lstat(p, &st) < 0 || st.type != FS_TYPE_DIR || !realpath(p, real))
        return 0;
    size_t n = strlen(real);
    int64_t k = fs_mount_list(m, MOUNT_MAX);
    for (int64_t i = 0; i < k && i < MOUNT_MAX; i++)
        if (n == 1 || (!strncmp(m[i].at, real, n) && (m[i].at[n] == '\0' || m[i].at[n] == '/')))
            return 1;
    return 0;
}

int64_t fileops_copy(const char *src, const char *dst)
{
    struct fs_stat st;
    int64_t err = fs_lstat(src, &st);
    if (err < 0)
        return err;
    if (st.type == FS_TYPE_SYMLINK)
        return copy_link(src, dst);
    if (st.type == FS_TYPE_FIFO)
        return RAT_EINVAL;                  /* reading it would wait for a writer */
    if (st.type != FS_TYPE_DIR)
        return copy_file(src, dst, st.mode);
    err = fs_mkdir(dst, (st.mode & 0777) | 0700);
    if (err < 0 && err != RAT_EEXIST)
        return err;
    int64_t h = fs_open(src, FS_READ_ACCESS, 0, NULL);
    if (h < 0)
        return h;
    err = 0;
    for (uint64_t idx = 0;;) {
        char nm[FS_NAME_MAX], s2[FS_PATH_MAX], d2[FS_PATH_MAX];
        struct fs_stat cs;
        int64_t r = fs_list((uint32_t)h, idx, nm, &cs);
        if (r < 0) {
            if (r != RAT_ENOENT && err == 0)    /* not simply the end */
                err = r;
            break;
        }
        int64_t e = fileops_join(src, nm, s2, sizeof s2);
        if (e == 0)
            e = fileops_join(dst, nm, d2, sizeof d2);
        if (e == 0)
            e = fileops_copy(s2, d2);
        if (e < 0 && err == 0)
            err = e;
        idx = (uint64_t)r + 1;
    }
    fs_close((uint32_t)h);
    return err;
}

/* Listing restarts from the first entry after each deletion, so no server
   has to keep entry numbers stable while names go away. */
int64_t fileops_remove(const char *p)
{
    struct fs_stat st;
    int64_t err = fs_lstat(p, &st);
    if (err < 0)
        return err;
    if (st.type == FS_TYPE_DIR) {
        for (;;) {
            int64_t h = fs_open(p, FS_READ_ACCESS, 0, NULL);
            if (h < 0)
                return h;
            char nm[FS_NAME_MAX], child[FS_PATH_MAX];
            int64_t r = fs_list((uint32_t)h, 0, nm, NULL);
            fs_close((uint32_t)h);
            if (r < 0)
                break;                      /* empty */
            if ((err = fileops_join(p, nm, child, sizeof child)) < 0 ||
                (err = fileops_remove(child)) < 0)
                return err;
        }
    }
    return fs_delete(p);
}

int64_t fileops_move(const char *src, const char *dst)
{
    if (holds_mount(src))
        return RAT_EBUSY;
    int64_t r = fs_rename(src, dst);
    if (r != RAT_EXDEV)
        return r;
    r = fileops_copy(src, dst);
    if (r < 0) {
        fileops_remove(dst);                /* ours: dst was free */
        return r;
    }
    return fileops_remove(src);
}

int fileops_inside(const char *dir, const char *src)
{
    char d[PATH_MAX], s[PATH_MAX];          /* the real ones: past symbolic links */
    if (!realpath(dir, d) || !realpath(src, s))
        return 0;
    size_t n = strlen(s);
    return !strncmp(d, s, n) && (d[n] == '/' || d[n] == '\0' || n == 1);
}

const char *fileops_error(int64_t err)
{
    switch (err) {
    case RAT_ENOENT:       return _("it is no longer there");
    case RAT_EACCES:
    case RAT_EPERM:        return _("you may not do that");
    case RAT_ENOSPC:       return _("the disk is full");
    case RAT_EROFS:        return _("the disk cannot be written to");
    case RAT_ENAMETOOLONG: return _("the name would be too long");
    case RAT_ELOOP:        return _("a folder cannot go into itself");
    case RAT_EBUSY:        return _("it is in use");
    }
    return _("the disk reported an error");
}
