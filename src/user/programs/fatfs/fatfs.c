/*
 * fatfs - the FAT filesystem server: FAT12, FAT16, FAT32 and exFAT.
 *
 *   fatfs <device> <name> [uid [gid]]     e.g. fatfs usb0p1 fat-usb0p1 1000 100
 *   fatfs <device> <name> session         files belong to whoever is at the
 *                                         screen (lib/session.h), asked anew
 *                                         for each request: a stick plugged
 *                                         in before login becomes theirs
 *
 * Serves the FAT volume on block device <device> under the registered name
 * <name>, with the file protocol of every LeptOS filesystem (rat/fs.h), and
 * mounts itself at /mnt/<label>, or /mnt/<device> for a volume without one
 * (lib/automount.c). The FAT code is ChaN's FatFs (third_party/fatfs,
 * unmodified); src/user/lib/fatfs/ is its configuration and its disk layer.
 *
 * What FAT does not have, and what the server makes of it:
 *
 *   Owners and permissions. Everything belongs to the uid and gid given
 *   on the command line (root if none: H3's automount gives the user at
 *   the screen): files rw-r--r--, directories rwxr-xr-x. Only the owner and
 *   root change anything. FAT's read-only attribute is the owner's w bit:
 *   chmod sets and clears it; other bits are not kept. chown answers
 *   RAT_EPERM unless it changes nothing.
 *   Links. No symbolic or hard links (RAT_EPERM).
 *   Times. A modification time, local time to 2 seconds (FatFs keeps no
 *   access time); the system's zone converts (diskio.c). ctime reads as
 *   the modification time.
 *   Inode numbers. Made from the path: stable while the name is.
 *   Names. Case does not count ("readme.TXT" is "README.txt"), and some
 *   characters are not allowed (\ : * ? " < > | and control characters):
 *   RAT_EINVAL. The server refuses \, : and control characters itself:
 *   FatFs would take them for a separator, a drive or the path's end.
 *   Read-only files. FAT's read-only attribute keeps a file from being
 *   written, also by root (RAT_EACCES); deleting one is the directory's
 *   business, as on Unix, so the attribute is cleared first.
 *
 * Open files. FatFs works on FIL objects that remember where a file's
 * directory entry is; two FILs on one file would not see each other's
 * changes, so every handle to a file shares one node with one FIL, found
 * by the file's canonical path (each component as the directory spells
 * it). A file deleted while open goes stale (RAT_ENOENT); one renamed is
 * opened again under its new name.
 *
 * Writing. Every request is on the disk before it is answered: a write is
 * followed by f_sync, and FatFs writes directories and the FAT as it
 * changes them. There is no journal and no checker yet: a volume a crash
 * left in the middle of a change can hold lost clusters (Windows' chkdsk,
 * Linux's fsck.fat find them). A rename over an existing file is two
 * steps on FAT (delete, then rename), not one: a crash between them loses
 * the old file. FAT32 files end at 4 GiB - 1 (RAT_ENOSPC past it).
 *
 * A write-protected stick: its first refused write tells the disk layer,
 * which then reports the medium protected (FR_WRITE_PROTECTED: RAT_EROFS)
 * and files open for reading only.
 *
 * Like the other servers: one request at a time, static buffers, handles
 * per process, the device claimed while it runs, FS_SHUTDOWN for disks.
 * When the device's process ends (a stick pulled out), the server takes
 * its mount away and ends too: what was written is on the stick already.
 */

#include "rat.h"
#include "automount.h"
#include "ff.h"
#include "fatfs_io.h"
#include "session.h"
#include <rat/window.h>
#include <rat/block.h>
#include <rat/fs.h>
#include <rat/mount.h>

int64_t fs_umount(const char *at);          /* lib/fs.c */

static FATFS volume;
static char served_device[RAT_NAME_MAX];
static char mount_at[MOUNT_POINT_MAX];
static int stopping;
static uint32_t owner_uid, owner_gid;
static int owner_session;                   /* "session": the user at the screen */
static uint64_t caller_pid;
static uint32_t caller_uid;

#define MAY_R 4
#define MAY_W 2

static int64_t fr_error(FRESULT r)
{
    switch (r) {
    case FR_OK:                 return 0;
    case FR_NO_FILE:
    case FR_NO_PATH:            return RAT_ENOENT;
    case FR_INVALID_NAME:
    case FR_INVALID_PARAMETER:  return RAT_EINVAL;
    case FR_DENIED:             return RAT_EACCES;
    case FR_EXIST:              return RAT_EEXIST;
    case FR_INVALID_OBJECT:     return RAT_EBADF;
    case FR_WRITE_PROTECTED:    return RAT_EROFS;
    case FR_LOCKED:             return RAT_EBUSY;
    case FR_TOO_MANY_OPEN_FILES: return RAT_EFULL;
    case FR_NOT_ENOUGH_CORE:    return RAT_ENOSPC;
    default:                    return RAT_EIO;
    }
}

/* FatFs's FR_DENIED, when making a name: no free directory entry (the
   fixed root directory of FAT12/16 holds 512, fewer with long names) or
   no free cluster. Permissions are checked before. */
static int64_t fr_making(FRESULT r)
{
    return r == FR_DENIED ? RAT_ENOSPC : fr_error(r);
}

/* ------------------------------------------------------------------------ */
/* Paths                                                                    */
/* ------------------------------------------------------------------------ */

/* "a/./b/../c" -> "/a/c"; RAT_EINVAL if it climbs above the root, is
   too long, or holds a character no FAT name can that FatFs reads as
   something else: ':' (a drive), '\\' (a separator), a control character
   (the end of the path: "/dir\x01x" would be "/dir"). */
static int64_t normalize(const char *in, char *out)
{
    for (const uint8_t *c = (const uint8_t *)in; *c; c++)
        if (*c == ':' || *c == '\\' || *c < 0x20 || *c == 0x7F)
            return RAT_EINVAL;
    size_t n = 0;
    out[n++] = '/';
    const char *p = in;
    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        const char *s = p;
        while (*p && *p != '/')
            p++;
        size_t len = (size_t)(p - s);
        if (len == 1 && s[0] == '.')
            continue;
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (n == 1)
                return RAT_EINVAL;
            n--;                            /* the '/' before the last component */
            while (n > 1 && out[n - 1] != '/')
                n--;
            if (n > 1)
                n--;
            out[n] = '\0';
            if (n == 0)
                out[n++] = '/';
            continue;
        }
        if (n > 1)
            out[n++] = '/';
        if (n + len >= FS_PATH_MAX)
            return RAT_EINVAL;
        memcpy(out + n, s, len);
        n += len;
    }
    if (n == 0)
        out[n++] = '/';
    out[n] = '\0';
    return 0;
}

static int is_root(const char *p)
{
    return p[0] == '/' && p[1] == '\0';
}

/* The canonical form of a normalized path that exists: each name as its
   directory spells it. With `parent_only`, the last name stays as given
   (it may not exist yet). 0, or a negative RAT_E* code. */
static int64_t canonical(const char *in, char *out, int parent_only, FILINFO *last)
{
    static FILINFO fi;
    size_t n = 1;
    out[0] = '/';
    out[1] = '\0';
    const char *p = in + 1;
    while (*p) {
        const char *s = p;
        while (*p && *p != '/')
            p++;
        size_t len = (size_t)(p - s);
        int final = !*p;
        if (*p)
            p++;
        if (n > 1)
            out[n++] = '/';
        if (n + len >= FS_PATH_MAX)
            return RAT_EINVAL;
        memcpy(out + n, s, len);
        out[n + len] = '\0';
        if (final && parent_only) {
            n += len;
            break;
        }
        FRESULT r = f_stat(out, &fi);
        if (r != FR_OK)
            return fr_error(r);
        if (!final && !(fi.fattrib & AM_DIR))
            return RAT_ENOTDIR;
        size_t fl = strlen(fi.fname);
        if (n + fl >= FS_PATH_MAX)
            return RAT_EINVAL;
        memcpy(out + n, fi.fname, fl + 1);
        n += fl;
        if (final && last)
            *last = fi;
    }
    return 0;
}

static uint32_t path_inode(const char *p)
{
    if (is_root(p))
        return 1;
    uint32_t h = 2166136261u;               /* FNV-1a */
    for (; *p; p++) {
        uint8_t c = (uint8_t)*p;
        if (c >= 'a' && c <= 'z')
            c = (uint8_t)(c - 32);
        h = (h ^ c) * 16777619u;
    }
    return h < 2 ? h + 2 : h;
}

/* ------------------------------------------------------------------------ */
/* Permissions                                                              */
/* ------------------------------------------------------------------------ */

/* Reading is everyone's (r-x for others); changing is the owner's. */
static int allowed(int want, int read_only_attr)
{
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    if ((want & MAY_W) && (caller_uid != owner_uid || read_only_attr))
        return 0;
    return 1;
}

static int may_change(void)
{
    return caller_uid == RAT_ROOT_UID || caller_uid == owner_uid;
}

/* ------------------------------------------------------------------------ */
/* Nodes (open files and directories) and handles                          */
/* ------------------------------------------------------------------------ */

#define MAX_NODES   128
#define MAX_HANDLES FS_HANDLES

struct node {
    int used, refs;
    int dir;
    int stale;                  /* deleted while open */
    int writable;               /* the FIL was opened for writing */
    char path[FS_PATH_MAX];     /* canonical */
    FIL fil;
    DIR dobj;
    uint64_t listed;            /* a directory: the index of the next entry */
};

struct handle {
    int used;
    uint64_t pid;
    uint32_t uid;               /* whose: the user who opened or granted it */
    uint32_t number;
    int node;
    int rights;
};

static struct node nodes[MAX_NODES];
static struct handle handles[MAX_HANDLES];

static int node_find(const char *path)
{
    for (int i = 0; i < MAX_NODES; i++)
        if (nodes[i].used && !nodes[i].dir && !nodes[i].stale && !strcmp(nodes[i].path, path))
            return i;
    return -1;
}

static int node_new(void)
{
    for (int i = 0; i < MAX_NODES; i++)
        if (!nodes[i].used) {
            memset(&nodes[i], 0, sizeof nodes[i]);
            nodes[i].used = 1;
            return i;
        }
    return -1;
}

static void node_release(int i)
{
    struct node *n = &nodes[i];
    if (--n->refs > 0)
        return;
    if (!n->stale) {
        if (n->dir)
            f_closedir(&n->dobj);
        else
            f_close(&n->fil);
    }
    n->used = 0;
}

/* A node made for a request that then failed: no handle points at it. */
static void node_unused(int i)
{
    if (!nodes[i].refs) {
        nodes[i].refs = 1;
        node_release(i);
    }
}

static int handles_held_by_others(uint64_t pid)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid != pid)
            return 1;
    return 0;
}

static struct handle *handle_find(uint64_t pid, uint32_t number)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid && handles[i].number == number)
            return &handles[i];
    return NULL;
}

static int64_t handle_new(uint64_t pid, uint32_t number, int node, int rights)
{
    int count = 0, used = 0, users = 0;
    struct handle *slot = NULL;
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (handles[i].used) {
            used++;
            count += handles[i].pid == pid;
            users += handles[i].uid == caller_uid;
        } else if (!slot) {
            slot = &handles[i];
        }
    }
    if (!slot || count >= FS_HANDLES_PER_PROCESS)
        return RAT_EFULL;
    if (caller_uid != RAT_ROOT_UID &&
        (users >= FS_HANDLES_PER_USER || used >= MAX_HANDLES - FS_HANDLES_ROOT))
        return RAT_EFULL;
    if (number == 0) {
        number = 1;
        while (handle_find(pid, number))
            number++;
    } else if (handle_find(pid, number)) {
        return RAT_EEXIST;
    }
    int64_t w = sys_watch(pid);
    if (w < 0)
        return w;
    *slot = (struct handle){ .used = 1, .pid = pid, .uid = caller_uid, .number = number, .node = node,
                             .rights = rights };
    nodes[node].refs++;
    return number;
}

/* The node behind a caller's handle, with the rights asked for. */
static int64_t handle_use(uint32_t number, int want, struct node **out)
{
    struct handle *h = handle_find(caller_pid, number);
    if (!h || (h->rights & want) != want)
        return RAT_EBADF;
    if (nodes[h->node].stale)
        return RAT_ENOENT;
    *out = &nodes[h->node];
    return 0;
}

static void handles_drop_process(uint64_t pid)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid) {
            handles[i].used = 0;
            node_release(handles[i].node);
        }
}

/* `path` (canonical) is gone: its nodes go stale. Their FILs are not
   closed: closing writes the directory entry, which is not there now. */
static void nodes_gone(const char *path)
{
    for (int i = 0; i < MAX_NODES; i++)
        if (nodes[i].used && !nodes[i].stale && !strcmp(nodes[i].path, path))
            nodes[i].stale = 1;
}

/* `from` was renamed to `to` (both canonical): nodes at it and below it
   follow. A file's own entry moved, so its FIL is opened afresh. */
static void nodes_moved(const char *from, const char *to)
{
    size_t fl = strlen(from), tl = strlen(to);
    for (int i = 0; i < MAX_NODES; i++) {
        struct node *n = &nodes[i];
        if (!n->used || n->stale || memcmp(n->path, from, fl) ||
            (n->path[fl] != '\0' && n->path[fl] != '/'))
            continue;
        size_t rest = strlen(n->path + fl);
        if (tl + rest >= FS_PATH_MAX) {
            n->stale = 1;
            continue;
        }
        char moved[FS_PATH_MAX];
        memcpy(moved, to, tl);
        memcpy(moved + tl, n->path + fl, rest + 1);
        memcpy(n->path, moved, tl + rest + 1);
        if (rest == 0 && !n->dir &&
            f_open(&n->fil, n->path, FA_READ | (n->writable ? FA_WRITE : 0)) != FR_OK)
            n->stale = 1;
    }
}

/* Open a file node's FIL again: for writing (chmod cleared the read-only
   attribute since), or after a disk error, which FatFs keeps on the FIL
   and answers every later call with. Nothing is lost: every write was
   synced. 0, or a RAT_E* code. */
static int64_t node_reopen(struct node *n, int writable)
{
    FRESULT f = f_open(&n->fil, n->path, FA_READ | (writable ? FA_WRITE : 0));
    n->writable = writable;
    if (f == FR_WRITE_PROTECTED && writable) {
        n->writable = 0;
        f = f_open(&n->fil, n->path, FA_READ);
    }
    if (f != FR_OK) {
        n->stale = 1;                       /* no FIL to use: handles answer RAT_ENOENT */
        return fr_error(f);
    }
    return n->writable == writable ? 0 : RAT_EROFS;
}

/* The largest size a file may have: FAT keeps it in 32 bits. */
static uint64_t size_limit(void)
{
    return volume.fs_type == FS_EXFAT ? (uint64_t)1 << 62 : 0xFFFFFFFFull;
}

/* ------------------------------------------------------------------------ */
/* Stat fields                                                              */
/* ------------------------------------------------------------------------ */

static void describe_info(struct fs_reply *rp, const char *path, const FILINFO *fi)
{
    int dir = is_root(path) || (fi->fattrib & AM_DIR);
    int ro = !is_root(path) && (fi->fattrib & AM_RDO);
    rp->inode = path_inode(path);
    rp->type = dir ? FS_TYPE_DIR : FS_TYPE_FILE;
    rp->size = dir ? 0 : (uint64_t)fi->fsize;
    rp->mode = dir ? (ro ? 0555 : 0755) : (ro ? 0444 : 0644);
    rp->uid = owner_uid;
    rp->gid = owner_gid;
    rp->nlink = 1;
    rp->mtime = rp->ctime = is_root(path) ? 0 : (uint64_t)fatfs_time_unix(fi->fdate, fi->ftime);
    rp->atime = rp->mtime;
    rp->block_size = (uint32_t)volume.csize * volume.ssize;
}

static int64_t describe(struct fs_reply *rp, const char *path)
{
    static FILINFO fi;
    memset(&fi, 0, sizeof fi);
    if (!is_root(path)) {
        FRESULT r = f_stat(path, &fi);
        if (r != FR_OK)
            return fr_error(r);
    }
    describe_info(rp, path, &fi);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Changes                                                                  */
/* ------------------------------------------------------------------------ */

/* Zeros from the end of the file to `to`: FatFs leaves an extended area as
   it finds it on the disk. */
static int64_t zero_fill(FIL *f, uint64_t to)
{
    static uint8_t zeros[4096];
    FRESULT r = f_lseek(f, f_size(f));
    while (r == FR_OK && f_size(f) < to) {
        uint64_t n = to - f_size(f);
        UINT bw = 0;
        r = f_write(f, zeros, n < sizeof zeros ? (UINT)n : sizeof zeros, &bw);
        if (r == FR_OK && bw == 0)
            return RAT_ENOSPC;
    }
    return fr_error(r);
}

/* A file or empty directory, `path` normalized. */
static int64_t delete_path(const char *path)
{
    static char canon[FS_PATH_MAX];
    static FILINFO fi;
    if (is_root(path))
        return RAT_EBUSY;
    int64_t r = canonical(path, canon, 0, &fi);
    if (r < 0)
        return r;
    if (!may_change())
        return RAT_EACCES;
    if (fi.fattrib & AM_DIR) {
        static DIR d;
        static FILINFO e;
        if (f_opendir(&d, canon) != FR_OK)
            return RAT_EIO;
        int empty = 1;
        while (f_readdir(&d, &e) == FR_OK && e.fname[0]) {
            if (strcmp(e.fname, ".") && strcmp(e.fname, "..")) {
                empty = 0;
                break;
            }
        }
        f_closedir(&d);
        if (!empty)
            return RAT_ENOTEMPTY;
    }
    if (fi.fattrib & AM_RDO) {
        FRESULT f = f_chmod(canon, 0, AM_RDO);
        if (f != FR_OK)
            return fr_error(f);
    }
    nodes_gone(canon);
    return fr_error(f_unlink(canon));
}

static int64_t make_dir(const char *path, struct fs_reply *rp)
{
    static char canon[FS_PATH_MAX];
    if (is_root(path))
        return RAT_EEXIST;
    int64_t r = canonical(path, canon, 1, NULL);
    if (r < 0)
        return r;
    if (!may_change())
        return RAT_EACCES;
    FRESULT f = f_mkdir(canon);
    if (f != FR_OK)
        return fr_making(f);
    r = canonical(path, canon, 0, NULL);
    return r < 0 ? r : describe(rp, canon);
}

static int64_t rename_path(const char *from_in, const char *to_in)
{
    static char from[FS_PATH_MAX], to[FS_PATH_MAX], tmp[FS_PATH_MAX];
    static FILINFO ffi, tfi;
    if (normalize(from_in, tmp) < 0)
        return RAT_EINVAL;
    if (is_root(tmp))
        return RAT_EBUSY;
    int64_t r = canonical(tmp, from, 0, &ffi);
    if (r < 0)
        return r;
    if (normalize(to_in, tmp) < 0 || is_root(tmp))
        return RAT_EINVAL;
    r = canonical(tmp, to, 1, NULL);
    if (r < 0)
        return r;
    if (!may_change())
        return RAT_EACCES;
    size_t fl = strlen(from);
    if (!memcmp(to, from, fl) && to[fl] == '/')
        return RAT_EINVAL;                  /* a directory into itself */
    /* What is there already is replaced: a file by a file, an empty
       directory by a directory (FAT cannot do it in one step). The same
       entry under another spelling (a change of case) is no target. */
    static char tcanon[FS_PATH_MAX];
    if (canonical(to, tcanon, 0, &tfi) == 0 && strcmp(tcanon, from)) {
        int fdir = (ffi.fattrib & AM_DIR) != 0, tdir = (tfi.fattrib & AM_DIR) != 0;
        if (fdir != tdir)
            return tdir ? RAT_EISDIR : RAT_ENOTDIR;
        r = delete_path(tcanon);
        if (r < 0)
            return r;
    }
    FRESULT f = f_rename(from, to);
    if (f != FR_OK)
        return fr_making(f);
    if (canonical(to, tcanon, 0, NULL) == 0)
        nodes_moved(from, tcanon);
    return 0;
}

static int64_t change_mode(const char *path, uint32_t mode)
{
    static char canon[FS_PATH_MAX];
    if (is_root(path))
        return caller_uid == RAT_ROOT_UID || caller_uid == owner_uid ? 0 : RAT_EPERM;
    int64_t r = canonical(path, canon, 0, NULL);
    if (r < 0)
        return r;
    if (!may_change())
        return RAT_EPERM;
    return fr_error(f_chmod(canon, (mode & 0200) ? 0 : AM_RDO, AM_RDO));
}

static int64_t change_owner(const char *path, uint32_t uid, uint32_t gid)
{
    static char canon[FS_PATH_MAX];
    if (!is_root(path)) {
        int64_t r = canonical(path, canon, 0, NULL);
        if (r < 0)
            return r;
    }
    /* FAT keeps no owners: only what changes nothing is done (cp -p,
       tar as the owner). */
    if (may_change() && (uid == FS_KEEP || uid == owner_uid) &&
        (gid == FS_KEEP || gid == owner_gid))
        return 0;
    return RAT_EPERM;
}

static int64_t set_times(const char *canon, uint64_t mtime)
{
    if (mtime == FS_TIME_OMIT || is_root(canon))
        return 0;
    if (!may_change())
        return RAT_EPERM;
    static FILINFO fi;
    uint32_t t = fatfs_time_pack(mtime == FS_TIME_NOW ? fatfs_now() : (int64_t)mtime);
    fi.fdate = (WORD)(t >> 16);
    fi.ftime = (WORD)t;
    return fr_error(f_utime(canon, &fi));
}

/* ------------------------------------------------------------------------ */
/* Opening                                                                  */
/* ------------------------------------------------------------------------ */

static int64_t open_path(const char *path, uint32_t flags, uint32_t mode, int *node_out,
                         int *rights, struct fs_reply *rp)
{
    static char canon[FS_PATH_MAX];
    static FILINFO fi;
    int want = ((flags & FS_READ_ACCESS) ? MAY_R : 0) | ((flags & FS_WRITE_ACCESS) ? MAY_W : 0);
    *rights = want;
    memset(&fi, 0, sizeof fi);
    int64_t r = is_root(path) ? 0 : canonical(path, canon, 0, &fi);
    if (is_root(path))
        memcpy(canon, "/", 2);
    if (r == RAT_ENOENT && (flags & FS_CREATE)) {
        r = canonical(path, canon, 1, NULL);
        if (r < 0)
            return r;
        if (!may_change())
            return RAT_EACCES;
        int n = node_new();
        if (n < 0)
            return RAT_EFULL;
        FRESULT f = f_open(&nodes[n].fil, canon, FA_CREATE_NEW | FA_READ | FA_WRITE);
        if (f != FR_OK) {
            nodes[n].used = 0;
            return fr_making(f);
        }
        f_sync(&nodes[n].fil);
        nodes[n].writable = 1;
        if (canonical(path, canon, 0, &fi) == 0)
            memcpy(nodes[n].path, canon, strlen(canon) + 1);
        /* A new file without the owner's w bit is read-only, for the next
           opener: whoever creates a file may use it as asked (as ext2fs). */
        if (!(mode & 0200) && nodes[n].path[0] && f_chmod(nodes[n].path, AM_RDO, AM_RDO) == FR_OK)
            fi.fattrib |= AM_RDO;
        *node_out = n;
        describe_info(rp, nodes[n].path, &fi);
        return 1;                           /* created */
    }
    if (r < 0)
        return r;
    if ((flags & FS_CREATE) && (flags & FS_EXCL))
        return RAT_EEXIST;
    int dir = is_root(canon) || (fi.fattrib & AM_DIR);
    int ro = !is_root(canon) && (fi.fattrib & AM_RDO);
    if (dir && (want & MAY_W))
        return RAT_EISDIR;
    if (!allowed(want, ro) || ((want & MAY_W) && ro))
        return RAT_EACCES;                  /* FatFs lets nobody write a read-only file */
    int n = dir ? -1 : node_find(canon);
    if (n < 0) {
        n = node_new();
        if (n < 0)
            return RAT_EFULL;
        struct node *nd = &nodes[n];
        memcpy(nd->path, canon, strlen(canon) + 1);
        FRESULT f;
        if (dir) {
            nd->dir = 1;
            f = f_opendir(&nd->dobj, canon);
        } else {
            nd->writable = !ro;
            f = f_open(&nd->fil, canon, FA_READ | (ro ? 0 : FA_WRITE));
            if (f == FR_WRITE_PROTECTED) {  /* a write-protected medium */
                nd->writable = 0;
                f = f_open(&nd->fil, canon, FA_READ);
            }
        }
        if (f != FR_OK) {
            nd->used = 0;
            return fr_error(f);
        }
    }
    if ((want & MAY_W) && !nodes[n].writable) {
        /* Opened read-only while the file was; chmod has cleared it since
           (or the medium is write-protected: RAT_EROFS). */
        int64_t w = node_reopen(&nodes[n], 1);
        if (w < 0) {
            node_unused(n);
            return w;
        }
    }
    *node_out = n;
    describe_info(rp, canon, &fi);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Requests                                                                 */
/* ------------------------------------------------------------------------ */

static uint8_t request_buf[sizeof(struct fs_request) + FS_DATA_MAX];
static uint8_t reply_buf[sizeof(struct fs_reply) + FS_DATA_MAX];

/* The request's path, normalized. */
static const char *request_path(const struct fs_request *rq, const uint8_t *data, uint64_t data_len)
{
    static char raw[FS_PATH_MAX], path[FS_PATH_MAX];
    if (rq->length == 0 || rq->length > data_len || rq->length >= FS_PATH_MAX)
        return NULL;
    memcpy(raw, data, rq->length);
    raw[rq->length] = '\0';
    return normalize(raw, path) < 0 ? NULL : path;
}

static int request_two(const struct fs_request *rq, const uint8_t *data, uint64_t data_len,
                       char *a, char *b)
{
    if (rq->length == 0 || rq->length >= FS_PATH_MAX || rq->length > data_len)
        return 0;
    uint64_t blen = data_len - rq->length;
    if (blen == 0 || blen >= FS_PATH_MAX)
        return 0;
    memcpy(a, data, rq->length);
    a[rq->length] = '\0';
    memcpy(b, data + rq->length, blen);
    b[blen] = '\0';
    return 1;
}

static uint64_t handle(uint64_t len)
{
    struct fs_request *rq = (struct fs_request *)request_buf;
    struct fs_reply *rp = (struct fs_reply *)reply_buf;
    const uint8_t *data_in = request_buf + sizeof *rq;
    uint8_t *data_out = reply_buf + sizeof *rp;
    memset(rp, 0, sizeof *rp);
    if (len < sizeof *rq) {
        rp->status = RAT_EINVAL;
        return sizeof *rp;
    }
    uint64_t data_len = len - sizeof *rq;
    uint64_t extra = 0;
    const char *path;
    static char s1[FS_PATH_MAX], s2[FS_PATH_MAX], canon[FS_PATH_MAX];
    static FILINFO fi;

    switch (rq->op) {
    case FS_OPEN: {
        if (!(path = request_path(rq, data_in, data_len))) {
            rp->status = RAT_EINVAL;
            break;
        }
        int node = -1, rights = 0;
        int64_t r = open_path(path, rq->flags, rq->mode, &node, &rights, rp);
        if (r >= 0) {
            int64_t h = handle_new(caller_pid, 0, node, rights);
            if (h < 0) {
                node_unused(node);
                r = h;
            } else {
                rp->file = (uint32_t)h;
                r = 0;
            }
        }
        rp->status = r;
        break;
    }
    case FS_STAT:
    case FS_LSTAT:
        if (!(path = request_path(rq, data_in, data_len))) {
            rp->status = RAT_EINVAL;
            break;
        }
        if (is_root(path)) {
            rp->status = describe(rp, path);
            break;
        }
        rp->status = canonical(path, canon, 0, &fi);
        if (rp->status == 0)
            describe_info(rp, canon, &fi);
        break;
    case FS_MKDIR:
        path = request_path(rq, data_in, data_len);
        rp->status = path ? make_dir(path, rp) : RAT_EINVAL;
        break;
    case FS_DELETE:
        path = request_path(rq, data_in, data_len);
        rp->status = path ? delete_path(path) : RAT_EINVAL;
        break;
    case FS_CHMOD:
        path = request_path(rq, data_in, data_len);
        rp->status = path ? change_mode(path, rq->mode) : RAT_EINVAL;
        break;
    case FS_CHOWN:
        path = request_path(rq, data_in, data_len);
        rp->status = path ? change_owner(path, rq->uid, rq->gid) : RAT_EINVAL;
        break;
    case FS_FSTAT: {
        struct node *n;
        rp->status = handle_use(rq->file, 0, &n);
        if (rp->status == 0)
            rp->status = describe(rp, n->path);
        break;
    }
    case FS_CLOSE: {
        struct handle *h = handle_find(caller_pid, rq->file);
        if (h) {
            h->used = 0;
            node_release(h->node);
        }
        rp->status = h ? 0 : RAT_EBADF;
        break;
    }
    case FS_GRANT: {
        struct handle *h = handle_find(caller_pid, rq->file);
        if (!h) {
            rp->status = RAT_EBADF;
            break;
        }
        /* Only to the caller's own child: a parent passes its files to a
           child it spawned (posix_spawn). Anyone else's handle table is not
           the caller's to fill. */
        if (sys_parent(rq->offset) != (int64_t)caller_pid) {
            rp->status = RAT_EPERM;
            break;
        }
        int64_t n = handle_new(rq->offset, h->number, h->node, h->rights);
        rp->status = n < 0 ? n : 0;
        break;
    }
    case FS_READ: {
        struct node *n;
        rp->status = handle_use(rq->file, MAY_R, &n);
        if (rp->status < 0)
            break;
        if (n->dir) {
            rp->status = RAT_EISDIR;
            break;
        }
        rp->size = f_size(&n->fil);
        uint64_t want = rq->length < FS_DATA_MAX ? rq->length : FS_DATA_MAX;
        if (rq->offset >= f_size(&n->fil) || !want) {
            rp->status = 0;
            break;
        }
        UINT br = 0;
        FRESULT r = f_lseek(&n->fil, rq->offset);
        if (r == FR_OK)
            r = f_read(&n->fil, data_out, (UINT)want, &br);
        if (n->fil.err)
            node_reopen(n, n->writable);
        rp->status = r == FR_OK ? (int64_t)br : fr_error(r);
        extra = r == FR_OK ? br : 0;
        break;
    }
    case FS_WRITE:
    case FS_APPEND:
    case FS_TRUNCATE: {
        struct node *n;
        rp->status = handle_use(rq->file, MAY_W, &n);
        if (rp->status < 0)
            break;
        if (n->dir) {
            rp->status = RAT_EISDIR;
            break;
        }
        FIL *f = &n->fil;
        int64_t r = 0;
        uint64_t end = rq->op == FS_TRUNCATE ? rq->offset
                     : (rq->op == FS_APPEND ? f_size(f) : rq->offset) + rq->length;
        if (end > size_limit() || end < rq->offset) {
            rp->status = RAT_ENOSPC;        /* past what FAT can keep */
            rp->size = f_size(f);
            break;
        }
        if (rq->op == FS_TRUNCATE) {
            if (rq->offset < f_size(f)) {
                r = fr_error(f_lseek(f, rq->offset));
                if (r == 0)
                    r = fr_error(f_truncate(f));
            } else {
                r = zero_fill(f, rq->offset);
            }
        } else if (rq->length > data_len || rq->length > FS_DATA_MAX) {
            r = RAT_EINVAL;
        } else {
            uint64_t at = rq->op == FS_APPEND ? f_size(f) : rq->offset;
            if (at > f_size(f))
                r = zero_fill(f, at);
            if (r == 0)
                r = fr_error(f_lseek(f, at));
            UINT bw = 0;
            if (r == 0)
                r = fr_error(f_write(f, data_in, rq->length, &bw));
            if (r == 0)
                r = bw == 0 && rq->length ? RAT_ENOSPC : (int64_t)bw;   /* the volume is full */
        }
        FRESULT s = f_sync(f);
        if (r >= 0 && s != FR_OK)
            r = fr_error(s);
        if (f->err)                         /* a disk error stays on the FIL */
            node_reopen(n, n->writable);
        rp->status = r;
        rp->size = n->stale ? 0 : f_size(f);
        break;
    }
    case FS_LIST: {
        struct node *n;
        rp->status = handle_use(rq->file, MAY_R, &n);
        if (rp->status < 0)
            break;
        if (!n->dir) {
            rp->status = RAT_ENOTDIR;
            break;
        }
        /* Entries count from 0 in the order the directory holds them. */
        if (rq->offset < n->listed) {
            f_rewinddir(&n->dobj);
            n->listed = 0;
        }
        rp->status = RAT_ENOENT;
        for (;;) {
            FRESULT r = f_readdir(&n->dobj, &fi);
            if (r != FR_OK) {
                rp->status = fr_error(r);
                break;
            }
            if (!fi.fname[0])
                break;                      /* the end */
            if (!strcmp(fi.fname, ".") || !strcmp(fi.fname, ".."))
                continue;
            uint64_t index = n->listed++;
            if (index < rq->offset)
                continue;
            size_t pl = strlen(n->path), nl = strlen(fi.fname);
            if (pl + 1 + nl >= FS_PATH_MAX)
                continue;
            memcpy(canon, n->path, pl);
            size_t k = is_root(n->path) ? 0 : pl;
            canon[k] = '/';
            memcpy(canon + k + 1, fi.fname, nl + 1);
            memcpy(rp->name, fi.fname, nl + 1);
            describe_info(rp, canon, &fi);
            rp->status = (int64_t)index;
            break;
        }
        break;
    }
    case FS_READLINK:
        path = request_path(rq, data_in, data_len);
        rp->status = !path ? RAT_EINVAL : is_root(path) ? RAT_EINVAL
                   : canonical(path, canon, 0, NULL) < 0 ? RAT_ENOENT : RAT_EINVAL;
        break;
    case FS_RENAME:
        if (!request_two(rq, data_in, data_len, s1, s2)) {
            rp->status = RAT_EINVAL;
            break;
        }
        rp->status = rename_path(s1, s2);
        break;
    case FS_SYMLINK:
    case FS_LINK:
        rp->status = RAT_EPERM;             /* FAT has no links */
        break;
    case FS_UTIMES: {
        uint64_t t[2];
        int64_t r;
        if (rq->length == 0) {              /* by handle */
            struct node *n;
            r = data_len < sizeof t ? RAT_EINVAL : handle_use(rq->file, 0, &n);
            if (r == 0)
                memcpy(canon, n->path, strlen(n->path) + 1);
        } else {
            path = request_path(rq, data_in, data_len);
            r = !path || data_len < rq->length + sizeof t ? RAT_EINVAL
              : is_root(path) ? (memcpy(canon, "/", 2), 0) : canonical(path, canon, 0, NULL);
        }
        if (r == 0) {
            memcpy(t, data_in + rq->length, sizeof t);
            r = set_times(canon, t[1]);
        }
        rp->status = r;
        break;
    }
    case FS_STATFS: {
        DWORD free_clusters = 0;
        FATFS *fs;
        FRESULT r = f_getfree("", &free_clusters, &fs);
        rp->status = fr_error(r);
        rp->file = volume.n_fatent - 2;
        rp->size = free_clusters;
        rp->avail = free_clusters;
        rp->block_size = (uint32_t)volume.csize * volume.ssize;
        rat_snprintf(rp->name, sizeof rp->name, "fat %s", served_device);
        break;
    }
    case FS_SHUTDOWN:
        if (caller_uid != RAT_ROOT_UID)
            rp->status = RAT_EPERM;
        else if (handles_held_by_others(caller_pid))
            rp->status = RAT_EBUSY;
        else {
            handles_drop_process(caller_pid);
            f_unmount("");
            if (mount_at[0])
                fs_umount(mount_at);
            stopping = 1;
            rp->status = 0;
        }
        break;
    case FS_CHECK:
        rp->status = RAT_EINVAL;            /* no checker for FAT (yet) */
        break;
    default:
        rp->status = RAT_EINVAL;
    }
    return sizeof *rp + extra;
}

/* ------------------------------------------------------------------------ */
/* Mounting                                                                 */
/* ------------------------------------------------------------------------ */

static uint32_t number(const char *s)
{
    uint32_t n = 0;
    while (*s >= '0' && *s <= '9')
        n = n * 10 + (uint32_t)(*s++ - '0');
    return n;
}

int main(uint64_t arg0, uint64_t arg1)
{
    char **argv = (char **)arg1;
    if (!argv || arg0 < 3 || arg0 > 5) {
        print("usage: fatfs <device> <name> [uid [gid]]\n");
        return 1;
    }
    const char *device = argv[1], *name = argv[2];
    owner_session = arg0 == 4 && !strcmp(argv[3], "session");
    owner_uid = arg0 >= 4 && !owner_session ? number(argv[3]) : 0;
    owner_gid = arg0 >= 5 ? number(argv[4]) : owner_uid ? 100 : 0;
    rat_snprintf(served_device, sizeof served_device, "%s", device);

    int r = fatfs_dev_open(device, 2000);
    if (r == RAT_ENOENT) {
        rat_printf("fatfs: no block device '%s'; nothing to serve\n", device);
        return 0;
    }
    if (r < 0) {
        rat_printf("fatfs: '%s' does not answer as a block device\n", device);
        return 2;
    }
    if (fatfs_dev_claim(0) == RAT_EBUSY) {
        rat_printf("fatfs: block device '%s' is in use by another process\n", device);
        return 2;
    }
    FRESULT f = f_mount(&volume, "", 1);
    if (f != FR_OK) {
        rat_printf("fatfs: no FAT volume on '%s' (FatFs error %d)\n", device, f);
        fatfs_dev_claim(1);
        return 3;
    }
    if (sys_register(name) < 0) {
        rat_printf("fatfs: cannot register the name '%s'\n", name);
        return 4;
    }
    static char label[40];
    DWORD serial = 0;
    if (f_getlabel("", label, &serial) != FR_OK)
        label[0] = '\0';
    static const char *const kinds[] = { "?", "FAT12", "FAT16", "FAT32", "exFAT" };
    DWORD free_clusters = 0;
    FATFS *fs;
    f_getfree("", &free_clusters, &fs);
    uint32_t cluster = (uint32_t)volume.csize * volume.ssize;     /* FF_MAX_SS > FF_MIN_SS */
    char owner[24];
    if (owner_session)
        rat_snprintf(owner, sizeof owner, "the user at the screen");
    else
        rat_snprintf(owner, sizeof owner, "%u:%u", owner_uid, owner_gid);
    rat_printf("fatfs: '%s'%s%s: %s, %u clusters of %u bytes (%u free); files owned by %s\n",
               device, label[0] ? " labelled " : "", label,
               kinds[volume.fs_type <= 4 ? volume.fs_type : 0], volume.n_fatent - 2, cluster,
               free_clusters, owner);
    int64_t device_pid = fatfs_dev_pid();
    sys_watch((uint64_t)device_pid);        /* a stick pulled out: its server ends */

    int64_t m = automount(name, label, strlen(label), NULL, device, mount_at, sizeof mount_at);
    if (m < 0) {
        mount_at[0] = '\0';
        rat_printf("fatfs: could not mount '%s' under /mnt (%ld)\n", name, m);
    } else {
        rat_printf("fatfs: '%s' mounted at %s\n", name, mount_at);
    }

    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(request_buf, sizeof request_buf, &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
            struct rat_message msg;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                uint64_t pid;
                memcpy(&pid, msg.data, sizeof pid);
                if ((int64_t)pid == device_pid) {
                    if (mount_at[0])
                        fs_umount(mount_at);
                    rat_printf("fatfs: '%s' is gone; '%s' unmounted\n", device,
                               mount_at[0] ? mount_at : name);
                    return 0;
                }
                handles_drop_process(pid);
            }
            continue;
        }
        if (client < 0)
            continue;
        caller_pid = (uint64_t)client;
        caller_uid = uid;
        if (owner_session) {                /* who is at the screen now */
            uint32_t su, sg;
            session_user(&su, &sg);
            owner_uid = su == WIN_NO_SESSION ? 0 : su;
            owner_gid = sg == WIN_NO_SESSION ? 0 : sg;
        }
        uint64_t out = handle(len);
        sys_reply((uint64_t)client, reply_buf, out);
        if (stopping) {
            fatfs_dev_claim(1);
            rat_printf("fatfs: '%s' stopped\n", name);
            return 0;
        }
    }
}
