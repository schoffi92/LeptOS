/*
 * simfs: a folder on the PC served as a LeptOS filesystem.
 *
 *   simfs [--pack | --owners FILE] <host folder> <name>
 *
 * Registers <name> and answers the fs protocol (<rat/fs.h>) as LeptOS's
 * fs server does, with the files kept as ordinary files in the folder.
 * siminit starts three: the sim root as "fs" (mountd's "/"), and its dev/
 * and proc/ folders as "devfs" and "procfs" (mountd mounts those too); and
 * one more per app folder it runs (mounted at /apps/<app>), with --pack:
 * served as packfs serves the app's pack, read-only (every change is
 * RAT_EPERM), owned by root, each file with its mode from the manifest's
 * "files" list less the write bits (0444 if not listed), directories 0555.
 *
 * What LeptOS's fs decides, simfs decides the same way (programs/fs/fs.c):
 * the permission bits (one class: owner, else group, else others; root may
 * do anything), search permission on each directory walked, the sticky
 * bit (/tmp), who may chmod and chown, the handles (per process and
 * number, rights fixed at open, closed when the process ends, granted to
 * another), the RatFS limits on names (123 bytes; no control characters)
 * and on truncating (only to 0 or longer), symbolic links (resolved here,
 * against the served root, never by the PC). So an app that works here
 * meets the same answers on LeptOS.
 *
 * What the PC cannot keep, simfs works out:
 *   - Owners. The PC's files all belong to whoever runs the simulator. A
 *     file under a user's home (/home/<name>, from etc/passwd) belongs to
 *     that user, everything else to root; a file made or chowned keeps
 *     the owner it got, by its path, in the --owners file (siminit: beside
 *     the root, root.owners), from one run to the next.
 *   - Modes are the PC file's own bits (and the sticky bit), as LeptOS
 *     sets them: chmod sets the PC's.
 * A file deleted while open stays readable through its handle (the PC
 * keeps it); on LeptOS that handle would answer RAT_ENOENT.
 */
#define _GNU_SOURCE
#ifndef _WIN32
#include <dirent.h>
#endif
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifndef _WIN32                          /* MinGW's unistd.h would find lib/io.h for its <io.h> */
#include <sys/statvfs.h>
#include <unistd.h>
#endif
#include <sys/time.h>
#include <time.h>

#include <rat/fs.h>
#include <rat/ratfs.h>
#include "cJSON.h"
#include "rat.h"
#ifdef _WIN32
#include "simfs_win32.h"                /* the same calls, on NTFS */
#endif

#define SYMLOOP_MAX  8
#define MAX_HANDLES  256
#define MAX_OWNERS   4096
#define MAX_HOMES    32

static char host_root[4096];
static size_t host_root_len;

static int pack_mode;                   /* --pack: an app's folder, read-only */

static uint64_t caller_pid;
static uint32_t caller_uid, caller_gid;

enum { MAY_X = 1, MAY_W = 2, MAY_R = 4 };

/* ---- owners ------------------------------------------------------------ */

/* The homes under /home, from etc/passwd: whose they are. */
static struct { char dir[128]; size_t len; uint32_t uid, gid; } homes[MAX_HOMES];
static int nhomes;

static void read_passwd(void)
{
    char path[4200];
    snprintf(path, sizeof path, "%s/etc/passwd", host_root);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[512];
    while (fgets(line, sizeof line, f) && nhomes < MAX_HOMES) {
        /* name:x:uid:gid:gecos:home:shell */
        char *field[7] = { 0 };
        int n = 0;
        for (char *p = line, *s; n < 7 && (s = strsep(&p, ":\n")); )
            field[n++] = s;
        if (n < 6 || strncmp(field[5], "/home/", 6) != 0 || strlen(field[5]) >= sizeof homes[0].dir)
            continue;
        snprintf(homes[nhomes].dir, sizeof homes[0].dir, "%s", field[5]);
        homes[nhomes].len = strlen(field[5]);
        homes[nhomes].uid = (uint32_t)strtoul(field[2], NULL, 10);
        homes[nhomes].gid = (uint32_t)strtoul(field[3], NULL, 10);
        nhomes++;
    }
    fclose(f);
}

/* A served file: its path in the served tree ("/a/b"), and the PC's stat. */
struct node {
    char rel[FS_PATH_MAX];
    struct stat st;
};

/* Owners given to files (made, or chowned), by path; kept in owners_file. */
static struct { char rel[FS_PATH_MAX]; uint32_t uid, gid; } owners[MAX_OWNERS];
static int nowners;
static char owners_file[4200];

static void save_owners(void)
{
    if (!owners_file[0])
        return;
    char tmp[4300];
    snprintf(tmp, sizeof tmp, "%s.new", owners_file);
    FILE *f = fopen(tmp, "w");
    if (!f)
        return;
    for (int i = 0; i < nowners; i++)
        fprintf(f, "%u %u %s\n", owners[i].uid, owners[i].gid, owners[i].rel);
    if (fclose(f) == 0)
        rename(tmp, owners_file);       /* all of it, or the old one */
}

static int find_owner(const char *rel)
{
    for (int i = 0; i < nowners; i++)
        if (!strcmp(owners[i].rel, rel))
            return i;
    return -1;
}

static void add_owner(const char *rel, uint32_t uid, uint32_t gid)
{
    int i = find_owner(rel);
    if (i < 0) {
        if (nowners == MAX_OWNERS)
            return;                     /* full: it falls back to its place's owner */
        i = nowners++;
    }
    snprintf(owners[i].rel, sizeof owners[i].rel, "%s", rel);
    owners[i].uid = uid;
    owners[i].gid = gid;
}

static void set_owner(const struct node *n, uint32_t uid, uint32_t gid)
{
    add_owner(n->rel, uid, gid);
    save_owners();
}

/* Is `rel` the path `top`, or under it? */
static int within(const char *rel, const char *top)
{
    size_t n = strlen(top);
    return !strncmp(rel, top, n) && (rel[n] == '\0' || rel[n] == '/');
}

/* `rel` and everything under it are gone. */
static void forget_owner(const char *rel)
{
    for (int i = 0; i < nowners; )
        if (within(owners[i].rel, rel))
            owners[i] = owners[--nowners];
        else
            i++;
    save_owners();
}

/* `from` (and what is under it) is now called `to`. */
static void move_owner(const char *from, const char *to)
{
    for (int i = 0; i < nowners; )
        if (within(owners[i].rel, to) && !within(owners[i].rel, from))
            owners[i] = owners[--nowners];      /* what `to` replaced */
        else
            i++;
    for (int i = 0; i < nowners; i++)
        if (within(owners[i].rel, from)) {
            char moved[FS_PATH_MAX * 2];
            snprintf(moved, sizeof moved, "%s%s", to, owners[i].rel + strlen(from));
            if (strlen(moved) < FS_PATH_MAX)
                memcpy(owners[i].rel, moved, strlen(moved) + 1);
        }
    save_owners();
}

static void owner_of(const struct node *n, uint32_t *uid, uint32_t *gid)
{
    int i = find_owner(n->rel);
    if (i >= 0) {
        *uid = owners[i].uid;
        *gid = owners[i].gid;
        return;
    }
    for (int i = 0; i < nhomes; i++)
        if (strncmp(n->rel, homes[i].dir, homes[i].len) == 0 &&
            (n->rel[homes[i].len] == '\0' || n->rel[homes[i].len] == '/')) {
            *uid = homes[i].uid;
            *gid = homes[i].gid;
            return;
        }
    *uid = *gid = 0;
}

/* --pack: the manifest's file modes, as packfs takes them. */
#define MAX_PACK_FILES 256
static struct { char path[FS_PATH_MAX]; uint32_t mode; } pack_files[MAX_PACK_FILES];
static int npack_files;

static void read_pack_modes(void)
{
    char path[4200];
    snprintf(path, sizeof path, "%s/manifest.json", host_root);
    FILE *f = fopen(path, "rb");
    if (!f)
        return;
    static char text[256 * 1024];
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = '\0';
    cJSON *m = cJSON_Parse(text);
    const cJSON *e;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(m, "files")) {
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(e, "path");
        const cJSON *md = cJSON_GetObjectItemCaseSensitive(e, "mode");
        if (npack_files < MAX_PACK_FILES && cJSON_IsString(p) && cJSON_IsString(md)) {
            snprintf(pack_files[npack_files].path, FS_PATH_MAX, "/%s", p->valuestring);
            pack_files[npack_files++].mode = (uint32_t)strtoul(md->valuestring, NULL, 8);
        }
    }
    cJSON_Delete(m);
}

static uint32_t mode_of(const struct node *n)
{
    if (pack_mode) {
        if (S_ISDIR(n->st.st_mode))
            return 0555;
        for (int i = 0; i < npack_files; i++)
            if (!strcmp(pack_files[i].path, n->rel))
                return pack_files[i].mode & 0555;
        return 0444;
    }
    return (uint32_t)n->st.st_mode & (RATFS_MODE_PERMS | RATFS_MODE_STICKY);
}

static int allowed(const struct node *n, int want)
{
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    uint32_t uid, gid;
    owner_of(n, &uid, &gid);
    unsigned shift = caller_uid == uid ? 6 : caller_gid == gid ? 3 : 0;
    return ((mode_of(n) >> shift) & (unsigned)want) == (unsigned)want;
}

static int is_owner(const struct node *n)
{
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    uint32_t uid, gid;
    owner_of(n, &uid, &gid);
    return caller_uid == uid;
}

static int is_dir(const struct node *n)  { return S_ISDIR(n->st.st_mode); }
static int is_file(const struct node *n) { return S_ISREG(n->st.st_mode); }
static int is_link(const struct node *n) { return S_ISLNK(n->st.st_mode); }

/* ---- paths ------------------------------------------------------------- */

static int64_t from_errno(int e)
{
    switch (e) {
    case ENOENT:       return RAT_ENOENT;
    case EEXIST:       return RAT_EEXIST;
    case EACCES:       return RAT_EACCES;
    case EPERM:        return RAT_EPERM;
    case EISDIR:       return RAT_EISDIR;
    case ENOTDIR:      return RAT_ENOTDIR;
    case ENOTEMPTY:    return RAT_ENOTEMPTY;
    case ENOSPC:       return RAT_ENOSPC;
    case ENAMETOOLONG: return RAT_ENAMETOOLONG;
    case ELOOP:        return RAT_ELOOP;
    case EXDEV:        return RAT_EXDEV;
    case EROFS:        return RAT_EROFS;
    case EBUSY:        return RAT_EBUSY;
    case EINVAL:       return RAT_EINVAL;
    default:           return RAT_EIO;
    }
}

/* The PC's path of a served one. */
static const char *host_path(const char *rel, char *out, size_t size)
{
    snprintf(out, size, "%s%s", host_root, strcmp(rel, "/") == 0 ? "" : rel);
    return out;
}

static int64_t load(struct node *n)
{
    char hp[4400];
    if (lstat(host_path(n->rel, hp, sizeof hp), &n->st) < 0)
        return from_errno(errno);
    return 0;
}

/* The owners file: "uid gid path" lines; a path no longer there is dropped. */
static void load_owners(void)
{
    FILE *f = owners_file[0] ? fopen(owners_file, "r") : NULL;
    if (!f)
        return;
    char line[FS_PATH_MAX + 64], hp[4400];
    while (fgets(line, sizeof line, f)) {
        unsigned uid, gid;
        int at = 0;
        line[strcspn(line, "\n")] = '\0';
        struct stat st;
        if (sscanf(line, "%u %u %n", &uid, &gid, &at) == 2 && at > 0 && line[at] == '/' &&
            lstat(host_path(line + at, hp, sizeof hp), &st) == 0)
            add_owner(line + at, uid, gid);
    }
    fclose(f);
}

static int name_ok(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len >= RATFS_NAME_MAX || !strcmp(name, ".") || !strcmp(name, ".."))
        return 0;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)name[i] < ' ' || name[i] == '/' || name[i] == 127)
            return 0;
    return 1;
}

/* rel += "/" name, or drop its last part for ".." (the root's ".." is the root). */
static int64_t step(char rel[FS_PATH_MAX], const char *name)
{
    if (!strcmp(name, "..")) {
        char *slash = strrchr(rel, '/');
        if (slash == rel)
            rel[1] = '\0';
        else if (slash)
            *slash = '\0';
        return 0;
    }
    size_t rl = strlen(rel), nl = strlen(name);
    size_t at = (rl == 1) ? 1 : rl + 1;
    if (at + nl >= FS_PATH_MAX)
        return RAT_EINVAL;
    if (rl != 1)
        rel[rl] = '/';
    memcpy(rel + at, name, nl + 1);
    return 0;
}

/*
 * Find `path` (absolute, within the served tree) the way fs.c's resolve_ex
 * does: part by part, needing search permission on each directory, following
 * symbolic links (an absolute target from the served root, a relative one
 * from the link's directory). With `parent`, stop at the directory that
 * holds the last part, and put that part in `last`. With !follow_last, the
 * last part is not followed if it is a link.
 */
static int64_t resolve_ex(const char *path, int parent, char last[RATFS_NAME_MAX],
                          int follow_last, struct node *out)
{
    char work[FS_PATH_MAX];
    size_t plen = strlen(path);
    if (plen >= sizeof work)
        return RAT_EINVAL;
    memcpy(work, path, plen + 1);

    struct node cur = { .rel = "/" };
    int64_t r = load(&cur);
    if (r < 0)
        return r;
    const char *p = work;
    int loops = 0;

    for (;;) {
        while (*p == '/')
            p++;
        if (!*p) {
            if (parent)
                return RAT_EINVAL;      /* "/" has no last part */
            *out = cur;
            return 0;
        }
        char comp[RATFS_NAME_MAX];
        size_t len = 0;
        while (*p && *p != '/') {
            if (len == RATFS_NAME_MAX - 1)
                return RAT_ENAMETOOLONG;
            comp[len++] = *p++;
        }
        comp[len] = '\0';
        const char *rest = p;
        while (*rest == '/')
            rest++;
        int is_last = (*rest == '\0');

        if (!is_dir(&cur))
            return RAT_ENOTDIR;
        if (parent && is_last) {
            memcpy(last, comp, len + 1);
            *out = cur;
            return 0;
        }
        if (!allowed(&cur, MAY_X))
            return RAT_EACCES;
        if (!strcmp(comp, ".")) {
            p = rest;
            continue;
        }

        struct node next = cur;
        if (step(next.rel, comp) < 0)
            return RAT_EINVAL;
        if (strcmp(comp, "..") != 0 && !name_ok(comp))
            return RAT_ENOENT;          /* no such name can exist */
        r = load(&next);
        if (r < 0)
            return r;

        if (is_link(&next) && (follow_last || !is_last)) {
            if (++loops > SYMLOOP_MAX)
                return RAT_ELOOP;
            char hp[4400], target[FS_PATH_MAX], rebuilt[FS_PATH_MAX];
            ssize_t tl = readlink(host_path(next.rel, hp, sizeof hp), target, sizeof target - 1);
            if (tl < 0)
                return from_errno(errno);
            target[tl] = '\0';
            size_t rl = strlen(rest);
            if ((size_t)tl + (rl ? rl + 1 : 0) + 1 > sizeof rebuilt)
                return RAT_EINVAL;
            /* rebuilt = target [ "/" rest ] (the length is checked above) */
            size_t pos = (size_t)tl;
            memcpy(rebuilt, target, pos);
            if (rl) {
                rebuilt[pos++] = '/';
                memcpy(rebuilt + pos, rest, rl);
                pos += rl;
            }
            rebuilt[pos] = '\0';
            memcpy(work, rebuilt, pos + 1);
            p = work;
            if (target[0] == '/') {
                cur = (struct node){ .rel = "/" };
                if ((r = load(&cur)) < 0)
                    return r;
            }
            continue;                   /* a relative target: from `cur` */
        }
        cur = next;
        p = rest;
    }
}

static int64_t resolve(const char *path, struct node *out)
{
    return resolve_ex(path, 0, NULL, 1, out);
}

/* The directory holding the last part of `path`, and the node of that last
   part in *child (child->st zeroed, RAT_ENOENT returned in *exists, if there
   is none yet). */
static int64_t resolve_parent(const char *path, struct node *dir, char name[RATFS_NAME_MAX],
                              struct node *child, int64_t *exists)
{
    int64_t r = resolve_ex(path, 1, name, 1, dir);
    if (r < 0)
        return r;
    if (!name_ok(name))
        return RAT_EINVAL;
    *child = *dir;
    if (step(child->rel, name) < 0)
        return RAT_EINVAL;
    *exists = load(child);
    return 0;
}

/* ---- handles ----------------------------------------------------------- */

struct handle {
    int used;
    uint64_t pid;
    uint32_t number;
    int rights;
    int fd;                         /* the open PC file; -1 for a directory */
    struct node node;               /* what was opened */
    char **names;                   /* a directory's names, read at FS_LIST 0 */
    int nnames;
};

static struct handle handles[MAX_HANDLES];

static struct handle *handle_find(uint64_t pid, uint32_t number)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid && handles[i].number == number)
            return &handles[i];
    return NULL;
}

static void handle_free(struct handle *h)
{
    if (h->fd >= 0)
        close(h->fd);
    for (int i = 0; i < h->nnames; i++)
        free(h->names[i]);
    free(h->names);
    memset(h, 0, sizeof *h);
}

/* A new handle for `pid` (number 0: its lowest free one) on node n, with
   its own PC descriptor (a copy of `fd`). Returns the number. */
static int64_t handle_new(uint64_t pid, uint32_t number, const struct node *n, int fd, int rights)
{
    int count = 0;
    struct handle *slot = NULL;
    for (int i = 0; i < MAX_HANDLES; i++) {
        if (handles[i].used && handles[i].pid == pid)
            count++;
        else if (!handles[i].used && !slot)
            slot = &handles[i];
    }
    if (!slot || count >= FS_HANDLES_PER_PROCESS)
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
    int copy = -1;
    if (fd >= 0 && (copy = dup(fd)) < 0)
        return from_errno(errno);
    *slot = (struct handle){ .used = 1, .pid = pid, .number = number, .rights = rights,
                             .fd = copy, .node = *n };
    return number;
}

static int64_t handle_use(uint32_t number, int want, struct handle **out)
{
    struct handle *h = handle_find(caller_pid, number);
    if (!h || (h->rights & want) != want)
        return RAT_EBADF;
    *out = h;
    return 0;
}

static void handles_drop_process(uint64_t pid)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid)
            handle_free(&handles[i]);
}

/* The node behind a handle, as it is now. */
static int64_t handle_stat(struct handle *h, struct node *n)
{
    *n = h->node;
    if (h->fd >= 0)
        return fstat(h->fd, &n->st) < 0 ? from_errno(errno) : 0;
    return load(n);
}

/* ---- operations -------------------------------------------------------- */

static void describe(struct fs_reply *rp, const struct node *n)
{
    uint32_t uid, gid;
    owner_of(n, &uid, &gid);
    rp->inode = (uint32_t)n->st.st_ino;
    rp->size = (uint64_t)n->st.st_size;
    rp->type = is_dir(n) ? FS_TYPE_DIR : is_link(n) ? FS_TYPE_SYMLINK : FS_TYPE_FILE;
    rp->mode = mode_of(n);
    rp->uid = uid;
    rp->gid = gid;
    rp->nlink = 1;
    rp->block_size = 4096;
    rp->atime = rp->mtime = rp->ctime = (uint64_t)n->st.st_mtime;   /* RatFS's one time */
}

/* FS_OPEN: as fs.c's open_path; *fd is the PC file opened (-1: a directory). */
static int64_t open_path(const char *path, uint32_t flags, uint32_t mode, int *rights,
                         struct node *out, int *fd)
{
    int want = ((flags & FS_READ_ACCESS) ? MAY_R : 0) | ((flags & FS_WRITE_ACCESS) ? MAY_W : 0);
    *rights = want;
    *fd = -1;
    char hp[4400];

    if (flags & FS_CREATE) {
        struct node d;
        char name[RATFS_NAME_MAX];
        int64_t exists;
        int64_t r = resolve_parent(path, &d, name, out, &exists);
        if (r < 0)
            return r;
        if (!allowed(&d, MAY_X))
            return RAT_EACCES;
        if (exists == RAT_ENOENT) {
            if (!allowed(&d, MAY_W))
                return RAT_EACCES;
            /* Whoever creates a file may use it as asked, whatever mode it gets. */
            int f = open(host_path(out->rel, hp, sizeof hp), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            if (f < 0)
                return from_errno(errno);
            fchmod(f, mode & RATFS_MODE_PERMS);
            fstat(f, &out->st);
            set_owner(out, caller_uid, caller_gid);
            *fd = f;
            return 0;
        }
        if (exists < 0)
            return exists;
        if (flags & FS_EXCL)
            return RAT_EEXIST;
        if (is_link(out) && (r = resolve(path, out)) < 0)
            return r;
    } else {
        int64_t r = resolve(path, out);
        if (r < 0)
            return r;
    }
    if (is_dir(out) && (want & MAY_W))
        return RAT_EISDIR;
    if (!allowed(out, want))
        return RAT_EACCES;
    if (is_dir(out))
        return 0;
    if (!is_file(out))
        return RAT_EINVAL;
    *fd = open(host_path(out->rel, hp, sizeof hp), O_RDWR | O_NOFOLLOW);
    if (*fd < 0)
        *fd = open(hp, O_RDONLY | O_NOFOLLOW);  /* a PC file we may only read */
    if (*fd < 0)
        return from_errno(errno);
    return 0;
}

static int64_t make_dir(const char *path, uint32_t mode, struct node *out)
{
    struct node d;
    char name[RATFS_NAME_MAX], hp[4400];
    int64_t exists;
    int64_t r = resolve_parent(path, &d, name, out, &exists);
    if (r < 0)
        return r;
    if (!allowed(&d, MAY_W | MAY_X))
        return RAT_EACCES;
    if (exists != RAT_ENOENT)
        return exists < 0 ? exists : RAT_EEXIST;
    if (mkdir(host_path(out->rel, hp, sizeof hp), 0700) < 0)
        return from_errno(errno);
    chmod(hp, mode & (RATFS_MODE_PERMS | RATFS_MODE_STICKY));
    lstat(hp, &out->st);
    set_owner(out, caller_uid, caller_gid);
    return 0;
}

static int64_t make_symlink(const char *target, const char *linkpath)
{
    if (!target[0] || strlen(target) >= FS_PATH_MAX)
        return RAT_EINVAL;
    struct node d, l;
    char name[RATFS_NAME_MAX], hp[4400];
    int64_t exists;
    int64_t r = resolve_parent(linkpath, &d, name, &l, &exists);
    if (r < 0)
        return r;
    if (!allowed(&d, MAY_W | MAY_X))
        return RAT_EACCES;
    if (exists != RAT_ENOENT)
        return exists < 0 ? exists : RAT_EEXIST;
    if (symlink(target, host_path(l.rel, hp, sizeof hp)) < 0)
        return from_errno(errno);
    lstat(hp, &l.st);
    set_owner(&l, caller_uid, caller_gid);
    return 0;
}

static int64_t delete_path(const char *path)
{
    struct node d, f;
    char name[RATFS_NAME_MAX], hp[4400];
    int64_t exists;
    int64_t r = resolve_parent(path, &d, name, &f, &exists);
    if (r < 0)
        return r;
    if (!allowed(&d, MAY_W | MAY_X))
        return RAT_EACCES;
    if (exists < 0)
        return exists;
    if ((mode_of(&d) & RATFS_MODE_STICKY) && !is_owner(&f) && !is_owner(&d))
        return RAT_EPERM;
    host_path(f.rel, hp, sizeof hp);
    if ((is_dir(&f) ? rmdir(hp) : unlink(hp)) < 0)
        return from_errno(errno);
    forget_owner(f.rel);
    return 0;
}

static int64_t rename_path(const char *from, const char *to)
{
    struct node sd, dd, f, g;
    char sname[RATFS_NAME_MAX], dname[RATFS_NAME_MAX], hf[4400], ht[4400];
    int64_t fexists, gexists;
    int64_t r = resolve_parent(from, &sd, sname, &f, &fexists);
    if (r < 0)
        return r;
    if ((r = resolve_parent(to, &dd, dname, &g, &gexists)) < 0)
        return r;
    if (!allowed(&sd, MAY_W | MAY_X) || !allowed(&dd, MAY_W | MAY_X))
        return RAT_EACCES;
    if (fexists < 0)
        return fexists;
    if (!strcmp(f.rel, g.rel))
        return 0;
    if ((mode_of(&sd) & RATFS_MODE_STICKY) && !is_owner(&f) && !is_owner(&sd))
        return RAT_EPERM;
    if (gexists == 0 && (mode_of(&dd) & RATFS_MODE_STICKY) && !is_owner(&g) && !is_owner(&dd))
        return RAT_EPERM;
    if (rename(host_path(f.rel, hf, sizeof hf), host_path(g.rel, ht, sizeof ht)) < 0)
        return from_errno(errno);
    move_owner(f.rel, g.rel);
    return 0;
}

static int64_t change_mode(const char *path, uint32_t mode, struct node *n)
{
    int64_t r = resolve(path, n);
    if (r < 0)
        return r;
    if (!is_owner(n))
        return RAT_EPERM;
    char hp[4400];
    if (chmod(host_path(n->rel, hp, sizeof hp), mode & (RATFS_MODE_PERMS | RATFS_MODE_STICKY)) < 0)
        return from_errno(errno);
    return load(n);
}

static int64_t change_owner(const char *path, uint32_t uid, uint32_t gid, struct node *n)
{
    int64_t r = resolve(path, n);
    if (r < 0)
        return r;
    uint32_t ou, og;
    owner_of(n, &ou, &og);
    if (caller_uid != RAT_ROOT_UID) {
        if (caller_uid != ou || (uid != FS_KEEP && uid != ou) ||
            (gid != FS_KEEP && gid != caller_gid))
            return RAT_EPERM;
    }
    set_owner(n, uid != FS_KEEP ? uid : ou, gid != FS_KEEP ? gid : og);
    return 0;
}

/* FS_LIST: the entry at index >= start (indexes 0 and 1 are "." and "..",
   as on RatFS); the names are read when a listing starts. */
/* fs.c's set_times: only the modification time is kept. `fd` is the open
   file's, or -1. */
static int64_t set_times(const struct node *n, int fd, uint64_t atime, uint64_t mtime)
{
    if (!is_owner(n)) {
        if (atime != FS_TIME_NOW || mtime != FS_TIME_NOW)
            return RAT_EPERM;
        if (!allowed(n, MAY_W))
            return RAT_EACCES;
    }
    if (mtime == FS_TIME_OMIT)
        return 0;
    if (mtime != FS_TIME_NOW && mtime > 0xFFFFFFFFu)
        return RAT_EINVAL;
    char hp[4400];
    int64_t t = mtime == FS_TIME_NOW ? (int64_t)time(NULL) : (int64_t)mtime;
#ifdef _WIN32
    (void)fd;                           /* it may be open to read only */
    int r = nt_set_mtime(host_path(n->rel, hp, sizeof hp), t);
#else
    struct timespec ts[2] = { { .tv_nsec = UTIME_OMIT }, { .tv_sec = t } };
    int r = fd >= 0 ? futimens(fd, ts)
                    : utimensat(AT_FDCWD, host_path(n->rel, hp, sizeof hp), ts, AT_SYMLINK_NOFOLLOW);
#endif
    return r < 0 ? from_errno(errno) : 0;
}

static int64_t list_entry(struct handle *h, uint64_t start, struct fs_reply *rp)
{
    if (start <= 2 || !h->names) {
        for (int i = 0; i < h->nnames; i++)
            free(h->names[i]);
        free(h->names);
        h->names = NULL;
        h->nnames = 0;
        char hp[4400];
        DIR *dir = opendir(host_path(h->node.rel, hp, sizeof hp));
        if (!dir)
            return from_errno(errno);
        int cap = 0;
        struct dirent *e;
        while ((e = readdir(dir))) {
            if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || !name_ok(e->d_name))
                continue;
            if (h->nnames == cap) {
                cap = cap ? cap * 2 : 32;
                char **more = realloc(h->names, (size_t)cap * sizeof *more);
                if (!more)
                    break;
                h->names = more;
            }
            h->names[h->nnames++] = strdup(e->d_name);
        }
        closedir(dir);
    }
    for (uint64_t i = start < 2 ? 0 : start - 2; i < (uint64_t)h->nnames; i++) {
        struct node n = h->node;
        if (step(n.rel, h->names[i]) < 0 || load(&n) < 0)
            continue;                   /* gone since */
        snprintf(rp->name, sizeof rp->name, "%s", h->names[i]);
        describe(rp, &n);
        return (int64_t)i + 2;
    }
    return RAT_ENOENT;
}

static uint8_t request_buf[sizeof(struct fs_request) + FS_DATA_MAX];
static uint8_t reply_buf[sizeof(struct fs_reply) + FS_DATA_MAX];

static const char *request_path(const struct fs_request *rq, const uint8_t *data, uint64_t data_len)
{
    static char path[FS_PATH_MAX];
    if (rq->length == 0 || rq->length > data_len || rq->length >= FS_PATH_MAX)
        return NULL;
    memcpy(path, data, rq->length);
    path[rq->length] = '\0';
    return path;
}

/* Two strings in the data, no terminators: the first rq->length bytes, and
   the rest. */
static int two_strings(const struct fs_request *rq, const uint8_t *data, uint64_t data_len,
                       char a[FS_PATH_MAX], char b[FS_PATH_MAX])
{
    if (rq->length == 0 || rq->length >= FS_PATH_MAX || rq->length > data_len)
        return 0;
    uint64_t bl = data_len - rq->length;
    if (bl == 0 || bl >= FS_PATH_MAX)
        return 0;
    memcpy(a, data, rq->length);
    a[rq->length] = '\0';
    memcpy(b, data + rq->length, bl);
    b[bl] = '\0';
    return 1;
}

static uint64_t handle_request(uint64_t len)
{
    struct fs_request *rq = (struct fs_request *)request_buf;
    struct fs_reply *rp = (struct fs_reply *)reply_buf;
    uint8_t *data_in = request_buf + sizeof(*rq);
    uint8_t *data_out = reply_buf + sizeof(*rp);
    memset(rp, 0, sizeof(*rp));
    if (len < sizeof(*rq)) {
        rp->status = RAT_EINVAL;
        return sizeof(*rp);
    }
    uint64_t data_len = len - sizeof(*rq);
    const char *path;
    struct node n;
    struct handle *h;

    switch (rq->op) {
    case FS_OPEN:
    case FS_STAT:
    case FS_LSTAT:
    case FS_MKDIR:
    case FS_DELETE:
    case FS_CHMOD:
    case FS_CHOWN: {
        path = request_path(rq, data_in, data_len);
        if (!path) {
            rp->status = RAT_EINVAL;
            break;
        }
        int64_t r;
        int rights = 0, fd = -1;
        switch (rq->op) {
        case FS_OPEN:  r = open_path(path, rq->flags, rq->mode, &rights, &n, &fd); break;
        case FS_STAT:  r = resolve(path, &n); break;
        case FS_LSTAT: r = resolve_ex(path, 0, NULL, 0, &n); break;
        case FS_MKDIR: r = make_dir(path, rq->mode, &n); break;
        case FS_CHMOD: r = change_mode(path, rq->mode, &n); break;
        case FS_CHOWN: r = change_owner(path, rq->uid, rq->gid, &n); break;
        default:       r = delete_path(path); break;
        }
        if (r == 0 && rq->op == FS_OPEN) {
            int64_t num = handle_new(caller_pid, 0, &n, fd, rights);
            if (num < 0)
                r = num;
            else
                rp->file = (uint32_t)num;
        }
        if (fd >= 0)
            close(fd);                  /* the handle holds its own copy */
        rp->status = r;
        if (r == 0 && rq->op != FS_DELETE) {
            describe(rp, &n);
            if (rq->op == FS_MKDIR)
                rp->status = rp->inode;
        }
        break;
    }
    case FS_RENAME: {
        static char from[FS_PATH_MAX], to[FS_PATH_MAX];
        rp->status = two_strings(rq, data_in, data_len, from, to) ? rename_path(from, to)
                                                                  : RAT_EINVAL;
        break;
    }
    case FS_SYMLINK: {
        static char target[FS_PATH_MAX], linkp[FS_PATH_MAX];
        rp->status = two_strings(rq, data_in, data_len, target, linkp) ? make_symlink(target, linkp)
                                                                       : RAT_EINVAL;
        break;
    }
    case FS_READLINK: {
        path = request_path(rq, data_in, data_len);
        if (!path) {
            rp->status = RAT_EINVAL;
            break;
        }
        int64_t r = resolve_ex(path, 0, NULL, 0, &n);
        if (r == 0 && !is_link(&n))
            r = RAT_EINVAL;
        if (r < 0) {
            rp->status = r;
            break;
        }
        char hp[4400];
        ssize_t tl = readlink(host_path(n.rel, hp, sizeof hp), (char *)data_out, FS_DATA_MAX);
        rp->status = tl < 0 ? from_errno(errno) : tl;
        if (tl > 0)
            return sizeof(*rp) + (uint64_t)tl;
        break;
    }
    case FS_FSTAT:
        if ((rp->status = handle_use(rq->file, 0, &h)) == 0 &&
            (rp->status = handle_stat(h, &n)) == 0)
            describe(rp, &n);
        break;
    case FS_CLOSE:
        h = handle_find(caller_pid, rq->file);
        if (h)
            handle_free(h);
        rp->status = h ? 0 : RAT_EBADF;
        break;
    case FS_GRANT: {
        h = handle_find(caller_pid, rq->file);
        if (!h) {
            rp->status = RAT_EBADF;
            break;
        }
        if (sys_parent(rq->offset) != (int64_t)caller_pid) {
            rp->status = RAT_EPERM;     /* only to the caller's own child */
            break;
        }
        int64_t num = handle_new(rq->offset, h->number, &h->node, h->fd, h->rights);
        rp->status = num < 0 ? num : 0;
        break;
    }
    case FS_READ: {
        if ((rp->status = handle_use(rq->file, MAY_R, &h)) < 0)
            break;
        if (h->fd < 0) {
            rp->status = RAT_EISDIR;
            break;
        }
        uint64_t want = rq->length < FS_DATA_MAX ? rq->length : FS_DATA_MAX;
        ssize_t got = pread(h->fd, data_out, want, (off_t)rq->offset);
        rp->status = got < 0 ? from_errno(errno) : got;
        struct stat st;
        if (fstat(h->fd, &st) == 0)
            rp->size = (uint64_t)st.st_size;
        if (got > 0)
            return sizeof(*rp) + (uint64_t)got;
        break;
    }
    case FS_WRITE:
    case FS_APPEND: {
        if ((rp->status = handle_use(rq->file, MAY_W, &h)) < 0)
            break;
        if (h->fd < 0 || rq->length > data_len) {
            rp->status = h->fd < 0 ? RAT_EISDIR : RAT_EINVAL;
            break;
        }
        struct stat st;
        if (fstat(h->fd, &st) < 0) {
            rp->status = from_errno(errno);
            break;
        }
        off_t at = rq->op == FS_APPEND ? st.st_size : (off_t)rq->offset;
        ssize_t put = pwrite(h->fd, data_in, rq->length, at);
        rp->status = put < 0 ? from_errno(errno) : put;
        if (fstat(h->fd, &st) == 0)
            rp->size = (uint64_t)st.st_size;
        break;
    }
    case FS_TRUNCATE: {
        if ((rp->status = handle_use(rq->file, MAY_W, &h)) < 0)
            break;
        if (h->fd < 0) {
            rp->status = RAT_EISDIR;
            break;
        }
        struct stat st;
        if (ftruncate(h->fd, (off_t)rq->offset) < 0)
            rp->status = from_errno(errno);
        if (fstat(h->fd, &st) == 0)
            rp->size = (uint64_t)st.st_size;
        break;
    }
    case FS_LINK:
        rp->status = RAT_EPERM;         /* RatFS: one name per inode */
        break;
    case FS_UTIMES: {
        uint64_t t[2];
        int fd = -1;
        if (rq->length == 0) {          /* by handle */
            rp->status = data_len < sizeof t ? RAT_EINVAL : handle_use(rq->file, 0, &h);
            if (rp->status == 0)
                rp->status = handle_stat(h, &n);
            if (rp->status == 0)
                fd = h->fd;
        } else {
            path = request_path(rq, data_in, data_len);
            rp->status = path && data_len >= rq->length + sizeof t ? resolve(path, &n) : RAT_EINVAL;
        }
        if (rp->status == 0) {
            memcpy(t, data_in + rq->length, sizeof t);
            rp->status = set_times(&n, fd, t[0], t[1]);
        }
        break;
    }
    case FS_LIST:
        if ((rp->status = handle_use(rq->file, MAY_R, &h)) < 0)
            break;
        if (h->fd >= 0) {
            rp->status = RAT_ENOTDIR;
            break;
        }
        rp->status = list_entry(h, rq->offset, rp);
        break;
    case FS_CHECK:
        rp->status = 0;                 /* the PC's filesystem checks itself */
        break;
    case FS_STATFS: {
        struct statvfs v;
        if (statvfs(host_root, &v) < 0) {
            rp->status = from_errno(errno);
            break;
        }
        uint64_t scale = v.f_frsize / 4096 ? v.f_frsize / 4096 : 1;
        rp->status = 0;
        rp->file = (uint32_t)(v.f_blocks * scale > 0xFFFFFFFFu ? 0xFFFFFFFFu : v.f_blocks * scale);
        rp->size = v.f_bfree * scale;
        rp->avail = v.f_bavail * scale;
        rp->block_size = 4096;
        rp->files = (uint32_t)(v.f_files > 0xFFFFFFFFu ? 0xFFFFFFFFu : v.f_files);
        rp->files_free = (uint32_t)(v.f_ffree > 0xFFFFFFFFu ? 0xFFFFFFFFu : v.f_ffree);
        break;
    }
    default:
        rp->status = RAT_EINVAL;
    }
    return sizeof(*rp);
}

/* --pack: what packfs refuses (a pack cannot be written). */
static int refused(const struct fs_request *rq)
{
    switch (rq->op) {
    case FS_OPEN:
        return (rq->flags & (FS_WRITE_ACCESS | FS_CREATE)) != 0;
    case FS_WRITE: case FS_APPEND: case FS_TRUNCATE: case FS_DELETE: case FS_MKDIR:
    case FS_CHMOD: case FS_CHOWN: case FS_RENAME: case FS_SYMLINK: case FS_LINK:
    case FS_UTIMES:
        return 1;
    default:
        return 0;
    }
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "--pack")) {
        pack_mode = 1;
        argv++;
        argc--;
    } else if (argc >= 3 && !strcmp(argv[1], "--owners")) {
        snprintf(owners_file, sizeof owners_file, "%s", argv[2]);
        argv += 2;
        argc -= 2;
    }
    if (argc < 3) {
        fprintf(stderr, "usage: simfs [--pack | --owners FILE] <host folder> <name>\n");
        return 1;
    }
    if (!realpath(argv[1], host_root)) {
        fprintf(stderr, "simfs: no folder %s\n", argv[1]);
        return 2;
    }
    host_root_len = strlen(host_root);
    if (host_root_len == 1)
        host_root[0] = '\0', host_root_len = 0;     /* "/": paths are already PC ones */
    if (pack_mode)
        read_pack_modes();                          /* and everything is root's */
    else
        read_passwd();
    load_owners();
#ifdef _WIN32
    if (owners_file[0])
        nt_import_modes(owners_file);               /* the root's, as built */
#endif

    if (sys_register(argv[2]) < 0) {
        fprintf(stderr, "simfs: cannot register the name '%s'\n", argv[2]);
        return 3;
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
                handles_drop_process(pid);
            }
            continue;
        }
        if (client < 0)
            continue;
        caller_pid = (uint64_t)client;
        caller_uid = uid;
        caller_gid = gid;
        uint64_t out;
        if (pack_mode && len >= sizeof(struct fs_request) &&
            refused((const struct fs_request *)request_buf)) {
            struct fs_reply *rp = (struct fs_reply *)reply_buf;
            memset(rp, 0, sizeof *rp);
            rp->status = RAT_EPERM;
            out = sizeof *rp;
        } else {
            out = handle_request(len);
        }
        sys_reply((uint64_t)client, reply_buf, out);
    }
}
