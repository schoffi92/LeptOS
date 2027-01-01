/*
 * isofs - a CD, DVD or ISO image's filesystem, ISO 9660, served read-only.
 *
 *   isofs <device> <name>
 *
 * The volume descriptors start at sector 16 (2048-byte sectors; the
 * device's 512-byte blocks four to a sector). The names on it come, in
 * this order of preference, from:
 *
 *   Rock Ridge   (SUSP entries in each directory record: NM names, PX
 *                 modes and owners, SL symbolic links, TF times, CL/RE
 *                 relocated deep directories) on the primary tree;
 *   Joliet       (a supplementary descriptor: UCS-2 names) without it;
 *   ISO 9660     plain 8.3 names, ";1" taken off and lower-cased, as a
 *                 last resort.
 *
 * Without Rock Ridge every directory is 0555 and every file 0444, root's.
 * With it the modes on the disc count, as on any filesystem (a file 0600
 * of uid 1000 is that user's only), but nothing can be changed: every
 * change is RAT_EROFS.
 *
 * It mounts itself at /mnt/<volume id> (automount), claims its device (a
 * mounted disc is not ejected under it: disks eject unmounts it first),
 * and ends when the device does: satacd ends a drive's device when the
 * disc is taken out, and the mount goes with it.
 *
 * Not served: files of several extents (over 4 GiB; only the first
 * extent is read), interleaved files, and a disc's later sessions beyond
 * the descriptors the drive shows at sector 16.
 */

#include "rat.h"
#include "fs.h"
#include "automount.h"
#include <rat/fs.h>
#include <rat/block.h>

#define SECTOR 2048
#define PER    (SECTOR / BLOCK_SIZE)
#define CACHE  64                       /* sectors kept: 128 KiB */
#define SYMLOOP_MAX 8
#define MAX_HANDLES FS_HANDLES

#define MAY_R 4
#define MAY_X 1

int64_t fs_umount(const char *at);      /* lib/fs.c */

static int64_t dev;
static char served_device[16];
static char mount_at[MOUNT_POINT_MAX];
static uint64_t volume_sectors;
static int rock;                        /* Rock Ridge: its SUSP skip, +1 (0: none) */
static int joliet;                      /* the tree read is Joliet's */
static int stopping;
static uint64_t caller_pid;
static uint32_t caller_uid, caller_gid;

/* ------------------------------------------------------------------------ */
/* Sectors                                                                  */
/* ------------------------------------------------------------------------ */

static struct {
    uint32_t lba;
    int valid;
    uint8_t data[SECTOR];
} cache[CACHE];

/* Sector lba, through the cache: its 2048 bytes, or NULL. */
static const uint8_t *sector(uint32_t lba)
{
    int slot = (int)(lba % CACHE);
    if (cache[slot].valid && cache[slot].lba == lba)
        return cache[slot].data;
    if (volume_sectors && lba >= volume_sectors)
        return NULL;
    struct block_request rq = { .op = BLOCK_READ, .count = PER, .first = (uint64_t)lba * PER };
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, rep, sizeof rep);
    struct block_reply *rp = (struct block_reply *)rep;
    if (n < (int64_t)(sizeof *rp + SECTOR) || rp->status < 0) {
        cache[slot].valid = 0;
        return NULL;
    }
    memcpy(cache[slot].data, rp + 1, SECTOR);
    cache[slot].lba = lba;
    cache[slot].valid = 1;
    return cache[slot].data;
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/* ------------------------------------------------------------------------ */
/* Nodes: what a directory record says                                      */
/* ------------------------------------------------------------------------ */

struct node {
    uint32_t extent, size;
    uint32_t type;                      /* FS_TYPE_* */
    uint32_t mode, uid, gid, nlink;
    uint64_t mtime, atime, ctime;
    uint32_t inode;
    int relocated;                      /* RE: shown at its CL entry instead */
    char link[FS_PATH_MAX];             /* a symbolic link's target */
};

static struct node root;

/* Seconds since 1970 of a date (a 7-byte directory record time, or a
   short TF time): year since 1900, month, day, hour, minute, second, and
   the offset from GMT in 15 minutes. */
static uint64_t epoch7(const uint8_t *t)
{
    int y = 1900 + t[0], m = t[1], d = t[2];
    if (m < 1 || m > 12 || d < 1 || d > 31 || y < 1970)
        return 0;
    /* Days since 1970 (Howard Hinnant's days_from_civil). */
    y -= m <= 2;
    int era = y / 400;
    int yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + doe - 719468;
    int64_t s = days * 86400 + t[3] * 3600 + t[4] * 60 + t[5] - (int8_t)t[6] * 15 * 60;
    return s < 0 ? 0 : (uint64_t)s;
}

/* A long TF time (17 bytes: "YYYYMMDDhhmmsscc" digits and the offset). */
static uint64_t epoch17(const uint8_t *t)
{
    int v[7];
    static const int len[6] = { 4, 2, 2, 2, 2, 2 };
    const uint8_t *p = t;
    for (int i = 0; i < 6; i++) {
        v[i] = 0;
        for (int k = 0; k < len[i]; k++, p++)
            v[i] = v[i] * 10 + (*p >= '0' && *p <= '9' ? *p - '0' : 0);
    }
    uint8_t s7[7] = { (uint8_t)(v[0] - 1900), (uint8_t)v[1], (uint8_t)v[2], (uint8_t)v[3],
                      (uint8_t)v[4], (uint8_t)v[5], t[16] };
    return v[0] < 1970 ? 0 : epoch7(s7);
}

/* The bytes of a code point in UTF-8, at out; how many. */
static int utf8(uint32_t c, char *out)
{
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 0x3F)); return 2; }
    if (c < 0x10000) {
        out[0] = (char)(0xE0 | c >> 12);
        out[1] = (char)(0x80 | ((c >> 6) & 0x3F));
        out[2] = (char)(0x80 | (c & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | c >> 18);
    out[1] = (char)(0x80 | ((c >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((c >> 6) & 0x3F));
    out[3] = (char)(0x80 | (c & 0x3F));
    return 4;
}

/* The name a record gives without Rock Ridge: Joliet's UCS-2, or the
   plain name, ";1" and a trailing "." taken off, lower-cased. */
static void plain_name(const uint8_t *r, char *out, size_t n)
{
    uint32_t len = r[32];
    const uint8_t *p = r + 33;
    size_t o = 0;
    if (joliet) {
        for (uint32_t i = 0; i + 1 < len && o + 5 < n; i += 2) {
            uint32_t c = (uint32_t)p[i] << 8 | p[i + 1];
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {
                uint32_t lo = (uint32_t)p[i + 2] << 8 | p[i + 3];
                if (lo >= 0xDC00 && lo < 0xE000) {
                    c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                    i += 2;
                }
            }
            if (c == ';')
                break;
            if (c == '/' || c < 0x20)
                c = '_';
            o += (size_t)utf8(c, out + o);
        }
    } else {
        for (uint32_t i = 0; i < len && o + 1 < n && p[i] != ';'; i++) {
            char c = (char)p[i];
            out[o++] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c == '/' ? '_' : c;
        }
        if (o && out[o - 1] == '.')
            o--;
    }
    out[o] = '\0';
}

/* The SUSP entries of a record: the system use area, then CE continuation
   areas. `visit` sees each entry (2-byte signature, its length, the
   bytes); it returns 0 to go on. */
typedef int (*susp_visit)(const uint8_t *e, uint32_t len, void *ctx);

static void susp(const uint8_t *r, susp_visit visit, void *ctx)
{
    if (!rock)
        return;
    uint32_t len = r[0], nl = r[32];
    uint32_t off = 33 + nl + !(nl & 1) + (uint32_t)(rock - 1);
    const uint8_t *area = r;
    uint32_t end = len;
    static uint8_t ce_buf[SECTOR];
    for (int hops = 0; hops < 16; hops++) {
        uint32_t ce_lba = 0, ce_off = 0, ce_len = 0;
        while (off + 4 <= end) {
            const uint8_t *e = area + off;
            uint32_t elen = e[2];
            if (elen < 4 || off + elen > end)
                break;
            if (e[0] == 'S' && e[1] == 'T')
                return;
            if (e[0] == 'C' && e[1] == 'E' && elen >= 28) {
                ce_lba = le32(e + 4);
                ce_off = le32(e + 12);
                ce_len = le32(e + 20);
            } else if (visit(e, elen, ctx)) {
                return;
            }
            off += elen;
        }
        if (!ce_len || ce_off >= SECTOR || ce_len > SECTOR - ce_off)
            return;
        const uint8_t *s = sector(ce_lba);
        if (!s)
            return;
        memcpy(ce_buf, s, SECTOR);
        area = ce_buf;
        off = ce_off;
        end = ce_off + ce_len;
    }
}

struct rr {
    struct node *nd;
    char *name;
    size_t name_n, name_len;
    int has_name, name_more;
    size_t link_len;
    int link_more;                      /* the last SL component goes on */
    uint32_t child;                     /* CL: the directory's real place */
};

static int rr_visit(const uint8_t *e, uint32_t len, void *ctx)
{
    struct rr *x = ctx;
    if (e[0] == 'P' && e[1] == 'X' && len >= 36) {
        uint32_t mode = le32(e + 4);
        x->nd->mode = mode & 07777;
        uint32_t fmt = mode & 0170000;
        x->nd->type = fmt == 0040000 ? FS_TYPE_DIR : fmt == 0120000 ? FS_TYPE_SYMLINK : FS_TYPE_FILE;
        x->nd->nlink = le32(e + 12);
        x->nd->uid = le32(e + 20);
        x->nd->gid = le32(e + 28);
    } else if (e[0] == 'N' && e[1] == 'M' && len >= 5 && x->name) {
        uint8_t flags = e[4];
        if (!x->has_name || x->name_more) {
            if (!x->name_more)
                x->name_len = 0;
            if (flags & 2) {
                x->name_len = 0;
                x->name[x->name_len++] = '.';
            } else if (flags & 4) {
                x->name_len = 0;
                x->name[x->name_len++] = '.';
                x->name[x->name_len++] = '.';
            } else {
                for (uint32_t i = 5; i < len && x->name_len + 1 < x->name_n; i++)
                    x->name[x->name_len++] = e[i] == '/' ? '_' : (char)e[i];
            }
            x->name[x->name_len] = '\0';
            x->has_name = 1;
            x->name_more = flags & 1;
        }
    } else if (e[0] == 'S' && e[1] == 'L' && len >= 5) {
        char *t = x->nd->link;
        size_t cap = sizeof x->nd->link, o = x->link_len;
        uint32_t p = 5;
        while (p + 2 <= len) {
            uint8_t cf = e[p], cl = e[p + 1];
            if (p + 2 + cl > len)
                break;
            const char *part = NULL;
            if (cf & 2) part = ".";
            else if (cf & 4) part = "..";
            else if (cf & 8) part = "";       /* the root */
            if (!x->link_more && o > 0 && !(o == 1 && t[0] == '/') && o + 1 < cap)
                t[o++] = '/';
            if (cf & 8) {
                o = 0;
                t[o++] = '/';
            } else if (part) {
                for (const char *c = part; *c && o + 1 < cap; c++)
                    t[o++] = *c;
            } else {
                for (uint32_t i = 0; i < cl && o + 1 < cap; i++)
                    t[o++] = (char)e[p + 2 + i];
            }
            x->link_more = cf & 1;
            p += 2u + cl;
        }
        t[o] = '\0';
        x->link_len = o;
    } else if (e[0] == 'T' && e[1] == 'F' && len >= 5) {
        uint8_t flags = e[4];
        uint32_t size = flags & 0x80 ? 17 : 7, p = 5;
        for (int bit = 0; bit < 7 && p + size <= len; bit++) {
            if (!(flags & (1u << bit)))
                continue;
            uint64_t t = size == 17 ? epoch17(e + p) : epoch7(e + p);
            if (bit == 1) x->nd->mtime = t;
            if (bit == 2) x->nd->atime = t;
            if (bit == 3) x->nd->ctime = t;
            p += size;
        }
    } else if (e[0] == 'C' && e[1] == 'L' && len >= 12) {
        x->child = le32(e + 4);
    } else if (e[0] == 'R' && e[1] == 'E') {
        x->nd->relocated = 1;
    }
    return 0;
}

/* A directory record as a node, and its name (into name, n bytes). */
static void record(const uint8_t *r, struct node *nd, char *name, size_t n)
{
    memset(nd, 0, sizeof *nd);
    nd->extent = le32(r + 2);
    nd->size = le32(r + 10);
    nd->type = r[25] & 2 ? FS_TYPE_DIR : FS_TYPE_FILE;
    nd->mode = nd->type == FS_TYPE_DIR ? 0555 : 0444;
    nd->nlink = 1;
    nd->mtime = nd->atime = nd->ctime = epoch7(r + 18);
    struct rr x = { .nd = nd, .name = name, .name_n = n };
    if (name) {
        if (r[32] == 1 && r[33] == 0)
            memcpy(name, ".", 2);
        else if (r[32] == 1 && r[33] == 1)
            memcpy(name, "..", 3);
        else
            plain_name(r, name, n);
    }
    susp(r, rr_visit, &x);
    if (x.child) {                      /* a relocated directory: where it is */
        const uint8_t *s = sector(x.child);
        nd->extent = x.child;
        nd->type = FS_TYPE_DIR;
        if (s && s[0] >= 34)
            nd->size = le32(s + 10);
    }
    /* The same file, the same number: a directory's extent; a file's too
       (hard links share it); an empty file's has none of its own. */
    nd->inode = nd->size || nd->type == FS_TYPE_DIR ? nd->extent : 0x80000000u | nd->extent;
}

/* ------------------------------------------------------------------------ */
/* Directories                                                              */
/* ------------------------------------------------------------------------ */

/* Walk directory d from byte position `from`: each record at or past it
   (the first two, "." and "..", too) goes to visit with its position.
   Returns what visit returned to stop (> 0), or 0 at the end, or RAT_EIO. */
typedef int (*dir_visit)(const uint8_t *r, uint32_t pos, void *ctx);

static int dir_walk(const struct node *d, uint32_t from, dir_visit visit, void *ctx)
{
    for (uint32_t s = from / SECTOR; s * SECTOR < d->size; s++) {
        const uint8_t *sec = sector(d->extent + s);
        if (!sec)
            return RAT_EIO;
        static uint8_t copy[SECTOR];    /* the cache may move under visit */
        memcpy(copy, sec, SECTOR);
        for (uint32_t o = 0; o + 33 < SECTOR; ) {
            uint32_t len = copy[o];
            if (len == 0)
                break;                  /* the rest of this sector is padding */
            if (len < 34 || o + len > SECTOR || 33u + copy[o + 32] > len)
                break;
            uint32_t pos = s * SECTOR + o;
            if (pos >= d->size)
                return 0;
            if (pos >= from) {
                int r = visit(copy + o, pos, ctx);
                if (r)
                    return r;
            }
            o += len;
        }
    }
    return 0;
}

struct find {
    const char *want;
    struct node *out;
    int found;
};

static int visit_find(const uint8_t *r, uint32_t pos, void *ctx)
{
    (void)pos;
    struct find *f = ctx;
    static char name[FS_NAME_MAX];
    static struct node nd;
    record(r, &nd, name, sizeof name);
    if (nd.relocated)
        return 0;
    int same = !strcmp(name, f->want);
    if (!same && !rock && !joliet) {    /* plain names: any case */
        const char *a = name, *b = f->want;
        while (*a && *b) {
            char ca = *a >= 'A' && *a <= 'Z' ? (char)(*a - 'A' + 'a') : *a;
            char cb = *b >= 'A' && *b <= 'Z' ? (char)(*b - 'A' + 'a') : *b;
            if (ca != cb)
                break;
            a++;
            b++;
        }
        same = !*a && !*b;
    }
    if (!same)
        return 0;
    *f->out = nd;
    f->found = 1;
    return 1;
}

static int64_t dir_find(const struct node *d, const char *name, struct node *out)
{
    struct find f = { .want = name, .out = out };
    int r = dir_walk(d, 0, visit_find, &f);
    if (r < 0)
        return r;
    return f.found ? 0 : RAT_ENOENT;
}

static int allowed(const struct node *nd, int want)
{
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    unsigned shift = caller_uid == nd->uid ? 6 : caller_gid == nd->gid ? 3 : 0;
    return ((nd->mode >> shift) & (unsigned)want) == (unsigned)want;
}

/* Path to node, as the other servers do it: every directory on the way
   needs x; links in the middle are followed, the last only with
   follow_last; an absolute target starts again at this volume's root. */
static int64_t resolve(const char *path, int follow_last, struct node *out)
{
    static char work[FS_PATH_MAX], rebuilt[FS_PATH_MAX];
    size_t plen = strlen(path);
    if (plen >= sizeof work)
        return RAT_EINVAL;
    memcpy(work, path, plen + 1);
    struct node cur = root;
    const char *p = work;
    int loops = 0;
    for (;;) {
        while (*p == '/')
            p++;
        if (!*p) {
            *out = cur;
            return 0;
        }
        char comp[FS_NAME_MAX];
        size_t len = 0;
        while (*p && *p != '/') {
            if (len == FS_NAME_MAX - 1)
                return RAT_ENAMETOOLONG;
            comp[len++] = *p++;
        }
        comp[len] = '\0';
        const char *rest = p;
        while (*rest == '/')
            rest++;
        int is_last = *rest == '\0';
        if (cur.type != FS_TYPE_DIR)
            return RAT_ENOTDIR;
        if (!allowed(&cur, MAY_X))
            return RAT_EACCES;
        if (!strcmp(comp, ".")) {
            p = rest;
            continue;
        }
        struct node next;
        int64_t r = dir_find(&cur, comp, &next);  /* ".." is a record too */
        if (r < 0)
            return r;
        if (!strcmp(comp, "..") && cur.extent == root.extent)
            next = root;
        else if (!strcmp(comp, "..")) {   /* its own "." holds what PX says */
            struct node self;
            if (dir_find(&next, ".", &self) == 0)
                next = self;
        }
        if (next.type == FS_TYPE_SYMLINK && (follow_last || !is_last)) {
            if (++loops > SYMLOOP_MAX)
                return RAT_ELOOP;
            size_t tl = strlen(next.link), rl = strlen(rest);
            if (tl + (rl ? rl + 1 : 0) + 1 > sizeof rebuilt)
                return RAT_EINVAL;
            memcpy(rebuilt, next.link, tl);
            size_t pos = tl;
            if (rl) {
                rebuilt[pos++] = '/';
                memcpy(rebuilt + pos, rest, rl);
                pos += rl;
            }
            rebuilt[pos] = '\0';
            memcpy(work, rebuilt, pos + 1);
            p = work;
            if (next.link[0] == '/')
                cur = root;
            continue;
        }
        if (next.type == FS_TYPE_DIR) {    /* its "." record carries its own PX */
            struct node self;
            if (dir_find(&next, ".", &self) == 0 && rock) {
                next.mode = self.mode;
                next.uid = self.uid;
                next.gid = self.gid;
            }
        }
        cur = next;
        p = rest;
    }
}

/* ------------------------------------------------------------------------ */
/* Handles (as the other servers keep them)                                 */
/* ------------------------------------------------------------------------ */

static struct handle {
    int used;
    uint64_t pid;
    uint32_t uid;               /* whose: the user who opened or granted it */
    uint32_t number;
    struct node nd;
} handles[MAX_HANDLES];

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

static int64_t handle_new(uint64_t pid, uint32_t number, const struct node *nd)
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
    slot->used = 1;
    slot->pid = pid;
    slot->uid = caller_uid;
    slot->number = number;
    slot->nd = *nd;
    return number;
}

static void handles_drop_process(uint64_t pid)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid)
            handles[i].used = 0;
}

/* ------------------------------------------------------------------------ */
/* Requests                                                                 */
/* ------------------------------------------------------------------------ */

static uint8_t request_buf[sizeof(struct fs_request) + FS_DATA_MAX];
static uint8_t reply_buf[sizeof(struct fs_reply) + FS_DATA_MAX];

static void describe(struct fs_reply *rp, const struct node *nd)
{
    rp->inode = nd->inode;
    rp->size = nd->type == FS_TYPE_SYMLINK ? strlen(nd->link) : nd->size;
    rp->type = nd->type;
    rp->mode = nd->mode;
    rp->uid = nd->uid;
    rp->gid = nd->gid;
    rp->nlink = nd->nlink ? nd->nlink : 1;
    rp->atime = nd->atime ? nd->atime : nd->mtime;
    rp->mtime = nd->mtime;
    rp->ctime = nd->ctime ? nd->ctime : nd->mtime;
    rp->block_size = SECTOR;
}

static int64_t file_read(const struct node *nd, uint64_t off, uint8_t *out, uint64_t n)
{
    if (off >= nd->size)
        return 0;
    if (n > nd->size - off)
        n = nd->size - off;
    uint64_t done = 0;
    while (done < n) {
        uint64_t at = off + done;
        const uint8_t *s = sector(nd->extent + (uint32_t)(at / SECTOR));
        if (!s)
            return done ? (int64_t)done : RAT_EIO;
        uint64_t in = at % SECTOR, take = SECTOR - in;
        if (take > n - done)
            take = n - done;
        memcpy(out + done, s + in, take);
        done += take;
    }
    return (int64_t)done;
}

static struct { char name[FS_NAME_MAX]; struct node nd; uint32_t pos; } listed;

static int visit_list(const uint8_t *r, uint32_t pos, void *ctx)
{
    (void)ctx;
    record(r, &listed.nd, listed.name, sizeof listed.name);
    if (listed.nd.relocated || !strcmp(listed.name, ".") || !strcmp(listed.name, ".."))
        return 0;
    listed.pos = pos;
    return 1;
}

static const char *request_path(const struct fs_request *rq, const uint8_t *data,
                                 uint64_t data_len)
{
    static char path[FS_PATH_MAX];
    if (rq->length == 0 || rq->length > data_len || rq->length >= FS_PATH_MAX)
        return NULL;
    memcpy(path, data, rq->length);
    path[rq->length] = '\0';
    return path;
}

static uint64_t handle(uint64_t len)
{
    struct fs_request *rq = (struct fs_request *)request_buf;
    struct fs_reply *rp = (struct fs_reply *)reply_buf;
    uint8_t *data_in = request_buf + sizeof *rq;
    uint8_t *data_out = reply_buf + sizeof *rp;
    memset(rp, 0, sizeof *rp);
    if (len < sizeof *rq || len > sizeof request_buf) {
        rp->status = RAT_EINVAL;
        return sizeof *rp;
    }
    uint64_t data_len = len - sizeof *rq, extra = 0;
    const char *path;
    struct node nd;

    switch (rq->op) {
    case FS_OPEN:
    case FS_STAT:
    case FS_LSTAT:
        path = request_path(rq, data_in, data_len);
        if (!path) {
            rp->status = RAT_EINVAL;
            break;
        }
        rp->status = resolve(path, rq->op != FS_LSTAT, &nd);
        if (rq->op == FS_OPEN) {
            if (rp->status == RAT_ENOENT && (rq->flags & FS_CREATE))
                rp->status = RAT_EROFS;
            if (rp->status < 0)
                break;
            if (rq->flags & FS_WRITE_ACCESS) {
                rp->status = RAT_EROFS;
                break;
            }
            if ((rq->flags & FS_CREATE) && (rq->flags & FS_EXCL)) {
                rp->status = RAT_EEXIST;
                break;
            }
            if ((rq->flags & FS_READ_ACCESS) && !allowed(&nd, MAY_R)) {
                rp->status = RAT_EACCES;
                break;
            }
            int64_t h = handle_new(caller_pid, 0, &nd);
            if (h < 0) {
                rp->status = h;
                break;
            }
            rp->file = (uint32_t)h;
        }
        if (rp->status == 0)
            describe(rp, &nd);
        break;
    case FS_FSTAT: {
        struct handle *h = handle_find(caller_pid, rq->file);
        rp->status = h ? 0 : RAT_EBADF;
        if (h)
            describe(rp, &h->nd);
        break;
    }
    case FS_CLOSE: {
        struct handle *h = handle_find(caller_pid, rq->file);
        if (h)
            h->used = 0;
        rp->status = h ? 0 : RAT_EBADF;
        break;
    }
    case FS_GRANT: {
        struct handle *h = handle_find(caller_pid, rq->file);
        if (!h) {
            rp->status = RAT_EBADF;
            break;
        }
        /* Only to the caller's own child (posix_spawn). */
        if (sys_parent(rq->offset) != (int64_t)caller_pid) {
            rp->status = RAT_EPERM;
            break;
        }
        int64_t n = handle_new(rq->offset, h->number, &h->nd);
        rp->status = n < 0 ? n : 0;
        break;
    }
    case FS_READ: {
        struct handle *h = handle_find(caller_pid, rq->file);
        if (!h) {
            rp->status = RAT_EBADF;
            break;
        }
        if (h->nd.type == FS_TYPE_DIR) {
            rp->status = RAT_EISDIR;
            break;
        }
        uint64_t n = rq->length < FS_DATA_MAX ? rq->length : FS_DATA_MAX;
        rp->status = file_read(&h->nd, rq->offset, data_out, n);
        rp->size = h->nd.size;
        if (rp->status > 0)
            extra = (uint64_t)rp->status;
        break;
    }
    case FS_LIST: {
        struct handle *h = handle_find(caller_pid, rq->file);
        if (!h) {
            rp->status = RAT_EBADF;
            break;
        }
        if (h->nd.type != FS_TYPE_DIR) {
            rp->status = RAT_ENOTDIR;
            break;
        }
        if (rq->offset > 0xFFFFFFFFull) {
            rp->status = RAT_ENOENT;
            break;
        }
        /* An entry's index is its record's byte position. */
        int r = dir_walk(&h->nd, (uint32_t)rq->offset, visit_list, NULL);
        if (r < 0) {
            rp->status = r;
            break;
        }
        if (r == 0) {
            rp->status = RAT_ENOENT;    /* past the last entry */
            break;
        }
        rp->status = listed.pos;
        memcpy(rp->name, listed.name, sizeof rp->name);
        describe(rp, &listed.nd);
        break;
    }
    case FS_READLINK:
        path = request_path(rq, data_in, data_len);
        if (!path) {
            rp->status = RAT_EINVAL;
            break;
        }
        rp->status = resolve(path, 0, &nd);
        if (rp->status < 0)
            break;
        if (nd.type != FS_TYPE_SYMLINK) {
            rp->status = RAT_EINVAL;
            break;
        }
        extra = strlen(nd.link);
        memcpy(data_out, nd.link, extra);
        rp->status = (int64_t)extra;
        break;
    case FS_STATFS:
        rp->status = 0;
        rp->file = volume_sectors;
        rp->size = 0;                   /* nothing free: it is read-only */
        rp->avail = 0;
        rp->block_size = SECTOR;
        rat_snprintf(rp->name, sizeof rp->name, "iso9660 %s", served_device);
        break;
    case FS_SHUTDOWN:
        if (caller_uid != RAT_ROOT_UID)
            rp->status = RAT_EPERM;
        else if (handles_held_by_others(caller_pid))
            rp->status = RAT_EBUSY;
        else {
            if (mount_at[0])
                fs_umount(mount_at);
            stopping = 1;
            rp->status = 0;
        }
        break;
    default:
        /* WRITE, APPEND, TRUNCATE, DELETE, MKDIR, CHMOD, CHOWN, RENAME,
           SYMLINK, LINK, UTIMES, CHECK: a disc does not change. */
        rp->status = RAT_EROFS;
        break;
    }
    return sizeof *rp + extra;
}

/* ------------------------------------------------------------------------ */
/* The volume                                                               */
/* ------------------------------------------------------------------------ */

static int load(const char *device, char label[33])
{
    const uint8_t *pvd = NULL;
    static uint8_t pvd_copy[SECTOR], svd_copy[SECTOR];
    int have_svd = 0;
    for (uint32_t lba = 16; lba < 16 + 32; lba++) {
        const uint8_t *s = sector(lba);
        if (!s || memcmp(s + 1, "CD001", 5)) {
            rat_printf("isofs: '%s' holds no ISO 9660 volume\n", device);
            return -1;
        }
        if (s[0] == 255)
            break;
        if (s[0] == 1 && !pvd) {
            memcpy(pvd_copy, s, SECTOR);
            pvd = pvd_copy;
        }
        if (s[0] == 2 && s[88] == '%' && s[89] == '/' &&
            (s[90] == '@' || s[90] == 'C' || s[90] == 'E')) {
            memcpy(svd_copy, s, SECTOR);
            have_svd = 1;
        }
    }
    if (!pvd) {
        rat_printf("isofs: '%s': no primary volume descriptor\n", device);
        return -1;
    }
    if (le16(pvd + 128) != SECTOR) {
        rat_printf("isofs: '%s': %u-byte logical blocks are not served\n", device,
                   le16(pvd + 128));
        return -1;
    }
    volume_sectors = le32(pvd + 80);
    memcpy(label, pvd + 40, 32);
    label[32] = '\0';
    for (int i = 31; i >= 0 && (label[i] == ' ' || label[i] == '\0'); i--)
        label[i] = '\0';

    /* Rock Ridge: the root's "." record starts with SUSP's SP entry. */
    record(pvd + 156, &root, NULL, 0);
    const uint8_t *s = sector(root.extent);
    if (s && s[0] >= 34) {
        uint32_t nl = s[32], off = 33 + nl + !(nl & 1);
        if (off + 7 <= s[0] && s[off] == 'S' && s[off + 1] == 'P' && s[off + 4] == 0xBE &&
            s[off + 5] == 0xEF)
            rock = 1 + s[off + 6];
    }
    if (!rock && have_svd) {
        joliet = 1;
        record(svd_copy + 156, &root, NULL, 0);
    } else {
        record(pvd + 156, &root, NULL, 0);
    }
    struct node self;                   /* the root's own record: its PX */
    if (rock && dir_find(&root, ".", &self) == 0) {
        root.mode = self.mode;
        root.uid = self.uid;
        root.gid = self.gid;
        root.mtime = self.mtime;
    }
    return 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    char **argv = (char **)arg1;
    if (arg0 != 3 || !argv) {
        print("usage: isofs <device> <name>\n");
        return 1;
    }
    const char *device = argv[1], *name = argv[2];
    rat_snprintf(served_device, sizeof served_device, "%s", device);
    dev = -1;
    for (int i = 0; i < 200 && dev < 0; i++) {
        dev = sys_lookup(device);
        if (dev < 0)
            sys_sleep(10);
    }
    if (dev < 0) {
        rat_printf("isofs: no block device '%s'; nothing to serve\n", device);
        return 0;
    }
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0 ||
        !rp.block_count) {
        rat_printf("isofs: '%s' has no disc in\n", device);
        return 2;
    }
    /* Claimed: a mounted disc is not ejected under us. */
    struct block_request claim = { .op = BLOCK_CLAIM };
    if (sys_call((uint64_t)dev, &claim, sizeof claim, &rp, sizeof rp) >= 0 &&
        rp.status == RAT_EBUSY) {
        rat_printf("isofs: '%s' is in use by another process\n", device);
        return 2;
    }
    char label[33];
    if (load(device, label) < 0)
        return 3;
    if (sys_register(name) < 0) {
        rat_printf("isofs: cannot register the name '%s'\n", name);
        return 4;
    }
    rat_printf("isofs: '%s'%s%s: %lu MiB, %s names\n", device, label[0] ? " labelled " : "",
               label, volume_sectors / 512, rock ? "Rock Ridge" : joliet ? "Joliet" : "ISO 9660");
    int64_t r = automount(name, label, strlen(label), NULL, device, mount_at, sizeof mount_at);
    if (r < 0) {
        mount_at[0] = '\0';
        rat_printf("isofs: could not mount '%s' under /mnt (%ld)\n", name, r);
    } else
        rat_printf("isofs: '%s' mounted at %s\n", name, mount_at);

    sys_watch((uint64_t)dev);           /* it ends when the disc is taken out */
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
                if (pid == (uint64_t)dev) {
                    if (mount_at[0])
                        fs_umount(mount_at);
                    rat_printf("isofs: the disc of '%s' is gone; unmounted\n", name);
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
        caller_gid = gid;
        uint64_t out = handle(len);
        sys_reply((uint64_t)client, reply_buf, out);
        if (stopping) {
            struct block_request release = { .op = BLOCK_RELEASE };
            struct block_reply rr;
            sys_call((uint64_t)dev, &release, sizeof release, &rr, sizeof rr);
            rat_printf("isofs: '%s' stopped\n", name);
            return 0;
        }
    }
}
