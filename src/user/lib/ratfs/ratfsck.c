/*
 * ratfsck.c - check a RatFS volume and repair it (ratfs_lib.h).
 *
 * The passes, as e2fsck's:
 *
 *   0  superblock: the primary, else the backup in the device's last
 *      sector; a finished journal transaction is replayed. A volume that
 *      says it is clean is skipped unless forced.
 *   1  inodes: the type, the size, every block pointer (in the data area,
 *      inside the file's size, claimed once). A block claimed twice is
 *      copied for the second claimant (1b), so both keep their data. What
 *      is wrong inside pointer blocks is put right after that (1c), when
 *      each belongs to one file: it may be another file's data.
 *   2  directories: "." and "..", names, entries that name free inodes or
 *      give an inode a second name (RatFS has no hard links).
 *   3  connectivity: every used inode must be reachable from the root. An
 *      orphan goes to /lost+found as "#<inode>" (an empty file is freed);
 *      ".." is set to the directory that names it.
 *   4  bitmaps and the free counts, rebuilt from what passes 1-3 found.
 *   5  the superblock: clean (or "errors" if something was left), the time
 *      of the check, and the backup copy.
 *
 * What it holds while it works: a byte per inode (type and flags), a
 * parent per inode (4 bytes) and a bit per block (used by a file); two more
 * bits per block only if a block is claimed twice. Inodes are read a table
 * block at a time; nothing else is held.
 *
 * Every write goes through problem(): a fix happens only when the mode
 * allows it, and -n writes nothing at all.
 */

#include <stdarg.h>
#include "ratfs_lib.h"

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);

#define BS_MAX   RATFS_MAX_BLOCK_SIZE
#define DE       ((uint64_t)sizeof(struct ratfs_dirent))
#define SAY_MAX  20                 /* lines per kind; the rest are counted */

/* info[]: per inode. */
#define T_MASK   7                  /* the type (enum ratfs_type); 0: free */
#define F_REACH  8                  /* reachable from the root */
#define F_NAMED  16                 /* a directory entry names it */
#define F_TRIED  32                 /* an orphan pass 3 has dealt with */
_Static_assert(RATFS_FIFO <= T_MASK, "a type does not fit in info[]");

static const char *const kind_names[RATFSCK_KINDS] = {
    "damaged superblock", "journal transaction", "inodes of no type", "root directory",
    "block pointers outside the data area", "blocks past the end of a file",
    "blocks claimed twice", "bad sizes", "bad \".\" or \"..\"", "bad names",
    "entries naming free inodes", "second names", "orphans",
    "block bitmap bits", "inode bitmap bits", "free counts", "backup superblock",
};

/* What -p fixes: what a server stopped in the middle of a change leaves. */
static int safe(int kind)
{
    switch (kind) {
    case RATFSCK_JOURNAL: case RATFSCK_PASTEND: case RATFSCK_DANGLING: case RATFSCK_ORPHAN:
    case RATFSCK_BITMAP: case RATFSCK_IBITMAP: case RATFSCK_COUNTS: case RATFSCK_BACKUP:
        return 1;
    default:
        return 0;
    }
}

static struct {
    const struct ratfs_dev *dev;
    const struct ratfsck_opts *o;
    struct ratfsck_stats *st;
    int writable;                   /* the mode lets us write at all */
    int fatal;                      /* a read error or no memory: stop */
    int super_left;                 /* a bad primary superblock was left */
    int hold;                       /* something left makes other fixes unsafe:
                                       report only, then mark the volume */
    int marked;                     /* the superblock says "in use" (put) */
    uint32_t deferred;              /* pointers pass 1c is to clear */
    struct ratfs_vol v;
    struct ratfs_super *sb;         /* &v.sb */
    uint32_t bs, ppb, per;          /* block size, pointers and entries per block */
    uint8_t *info;
    uint32_t *parent;               /* the directory naming an inode (0: none) */
    uint8_t *marks;                 /* blocks a file uses */
    uint8_t *dup, *kept;            /* blocks claimed twice; and kept by their first */
    uint64_t info_len, parent_len, map_len;
    uint32_t hint;                  /* where alloc_block looks next */
    uint32_t lf;                    /* /lost+found, once known */
    uint32_t said[RATFSCK_KINDS];
    /* pass 1: the inode being walked */
    uint32_t cur;
    uint64_t cur_blocks;            /* blocks its size covers */
    /* the inode table block in iblk_buf */
    int64_t iblk;
    uint8_t iblk_buf[BS_MAX];
    uint8_t pb[4][BS_MAX];          /* pointer blocks, one per tree level */
    uint8_t dbuf[BS_MAX];           /* directory blocks */
    uint8_t cbuf[BS_MAX];           /* blocks being copied; bitmap blocks */
    char line[200];
} S;

/* ------------------------------------------------------------------------ */
/* The report                                                               */
/* ------------------------------------------------------------------------ */

static uint32_t put_num(char *out, uint32_t room, uint64_t n)
{
    char tmp[24];
    uint32_t len = 0, k = 0;
    do {
        tmp[len++] = (char)('0' + n % 10);
        n /= 10;
    } while (n);
    while (len && k < room)
        out[k++] = tmp[--len];
    return k;
}

/* A small printf: %u (32-bit), %lu (64-bit), %s, %%. */
static uint32_t vformat(char *out, uint32_t size, uint32_t at, const char *fmt, va_list ap)
{
    while (*fmt && at + 1 < size) {
        if (*fmt != '%') {
            out[at++] = *fmt++;
            continue;
        }
        fmt++;
        if (*fmt == 'u') {
            at += put_num(out + at, size - 1 - at, va_arg(ap, uint32_t));
        } else if (fmt[0] == 'l' && fmt[1] == 'u') {
            at += put_num(out + at, size - 1 - at, va_arg(ap, uint64_t));
            fmt++;
        } else if (*fmt == 's') {
            const char *s = va_arg(ap, const char *);
            while (*s && at + 1 < size)
                out[at++] = *s++;
        } else if (*fmt == '%') {
            out[at++] = '%';
        } else {
            break;
        }
        if (*fmt)
            fmt++;
    }
    out[at] = '\0';
    return at;
}

static uint32_t append(uint32_t at, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    at = vformat(S.line, sizeof S.line, at, fmt, ap);
    va_end(ap);
    return at;
}

static void say(const char *fmt, ...)
{
    if (!S.o->say)
        return;
    va_list ap;
    va_start(ap, fmt);
    vformat(S.line, sizeof S.line, 0, fmt, ap);
    va_end(ap);
    S.o->say(S.o->say_ctx, S.line);
}

/* Does the mode let a problem of this kind be fixed? */
static int can(int kind)
{
    return S.writable && !S.hold && (S.o->mode == RATFSCK_YES || safe(kind));
}

/*
 * A problem of `kind`, `count` times over (blocks, for the bitmaps; else 1).
 * It is reported (the first SAY_MAX of each kind) with `fix` after it when
 * the mode lets it be fixed. Returns 1 if the caller is to fix it.
 */
static int problem_n(int kind, uint32_t count, const char *fix, const char *fmt, ...)
{
    int f = can(kind);
    S.st->count[kind] += count;
    S.st->problems += count;
    if (f)
        S.st->fixed += count;
    else
        S.st->left += count;
    if (S.o->say && S.said[kind]++ < SAY_MAX) {
        va_list ap;
        va_start(ap, fmt);
        uint32_t at = vformat(S.line, sizeof S.line, 0, fmt, ap);
        va_end(ap);
        if (f)
            append(at, ": %s", fix);
        else if (S.writable)
            append(at, " (left: needs -y)");
        S.o->say(S.o->say_ctx, S.line);
    }
    return f;
}

#define problem(kind, fix, ...) problem_n(kind, 1, fix, __VA_ARGS__)

/* A fix that problem() allowed could not be made after all. */
static void not_fixed(uint32_t count)
{
    S.st->fixed -= count;
    S.st->left += count;
}

/* ------------------------------------------------------------------------ */
/* Blocks and inodes                                                        */
/* ------------------------------------------------------------------------ */

static int get(uint32_t b, void *buf)
{
    if (ratfs_block_read(&S.v, b, buf) < 0) {
        if (!S.fatal)
            say("cannot read block %u: stopping", b);
        S.fatal = 1;
        return -1;
    }
    return 0;
}

/* Before the first repair the volume is marked "in use", as a server marks
   it: a check cut off half way is done again, though it was clean before
   (-f). Pass 5 writes the state it has in the end. */
static int mark_in_use(void)
{
    static uint8_t sector[RATFS_SECTOR_SIZE];
    S.marked = 1;
    S.sb->state = RATFS_STATE_IN_USE;
    memcpy(sector, S.sb, sizeof *S.sb);
    if (S.dev->write(S.dev->ctx, 0, 1, sector) == 0)
        return 0;
    say("cannot write the superblock: stopping");
    S.fatal = 1;
    return -1;
}

static int put(uint32_t b, const void *buf)
{
    if (!S.writable || (!S.marked && mark_in_use() < 0))
        return -1;
    if (ratfs_block_write(&S.v, b, buf) < 0) {
        if (!S.fatal)
            say("cannot write block %u: stopping", b);
        S.fatal = 1;
        return -1;
    }
    if ((int64_t)b == S.iblk && buf != S.iblk_buf)
        memcpy(S.iblk_buf, buf, S.bs);
    return 0;
}

static int iget(uint32_t n, struct ratfs_inode *out)
{
    uint32_t b = S.sb->inode_start + n / S.v.ipb;
    if ((int64_t)b != S.iblk) {
        S.iblk = -1;
        if (get(b, S.iblk_buf) < 0)
            return -1;
        S.iblk = b;
    }
    memcpy(out, (struct ratfs_inode *)S.iblk_buf + n % S.v.ipb, sizeof *out);
    return 0;
}

static int iput(uint32_t n, const struct ratfs_inode *in)
{
    uint32_t b = S.sb->inode_start + n / S.v.ipb;
    if ((int64_t)b != S.iblk) {
        S.iblk = -1;
        if (get(b, S.iblk_buf) < 0)
            return -1;
        S.iblk = b;
    }
    memcpy((struct ratfs_inode *)S.iblk_buf + n % S.v.ipb, in, sizeof *in);
    return put(b, S.iblk_buf);
}

static int bit(const uint8_t *map, uint64_t n)    { return (map[n / 8] >> (n % 8)) & 1; }
static void set_bit(uint8_t *map, uint64_t n)     { map[n / 8] |= (uint8_t)(1u << (n % 8)); }
static void clear_bit(uint8_t *map, uint64_t n)   { map[n / 8] &= (uint8_t)~(1u << (n % 8)); }

static int data_ok(uint32_t b)
{
    return b >= S.sb->data_start && b < S.sb->block_count;
}

static int type_of(uint32_t n)
{
    return S.info[n] & T_MASK;
}

/* A block no file uses, now marked used, or 0 if there is none. */
static uint32_t alloc_block(void)
{
    uint32_t first = S.sb->data_start, end = S.sb->block_count;
    if (S.hint < first || S.hint >= end)
        S.hint = first;
    uint32_t b = S.hint;
    for (uint64_t looked = 0; looked < end - first; looked++) {
        if (!bit(S.marks, b)) {
            set_bit(S.marks, b);
            S.hint = b + 1;
            return b;
        }
        if (++b >= end)
            b = first;
    }
    return 0;
}

/* A free inode (not the root), marked as a directory, or 0. */
static uint32_t alloc_dir_inode(void)
{
    for (uint32_t i = RATFS_ROOT + 1; i < S.sb->inode_count; i++)
        if (type_of(i) == RATFS_FREE) {
            S.info[i] = RATFS_DIR;
            return i;
        }
    return 0;
}

static void *map(uint64_t len)
{
    void *p = S.o->alloc ? S.o->alloc(len) : 0;
    if (!p && !S.fatal) {
        say("not enough memory for the check (%lu KiB)", len >> 10);
        S.fatal = 1;
    }
    return p;
}

/* ------------------------------------------------------------------------ */
/* Pass 0: the superblock and the journal                                   */
/* ------------------------------------------------------------------------ */

static int jtarget_ok(uint32_t b)
{
    if (b == 0 || b >= S.sb->block_count)
        return 0;
    return !(S.sb->journal_blocks && b >= S.sb->journal_start && b < S.sb->data_start);
}

/* A committed transaction in the journal: its block count, else 0. */
static uint32_t journal_pending(void)
{
    if (!S.sb->journal_blocks || get(S.sb->journal_start, S.dbuf) < 0)
        return 0;
    struct ratfs_jhdr *h = (struct ratfs_jhdr *)S.dbuf;
    if (memcmp(h->magic, RATFS_JRN_MAGIC, 8) != 0 || h->count == 0 ||
        h->count > RATFS_JRN_MAX || h->count >= S.sb->journal_blocks)
        return 0;
    struct ratfs_jhdr hdr = *h;
    uint32_t c = ratfs_jcsum_fields(&hdr);
    for (uint32_t i = 0; i < hdr.count; i++) {
        if (get(S.sb->journal_start + 1 + i, S.cbuf) < 0)
            return 0;
        c = ratfs_fnv1a(c, S.cbuf, S.bs);
    }
    return c == hdr.csum ? hdr.count : 0;
}

/* Redo the transaction's writes, then free the slot (as the server does):
   not if one failed, for it is the only good copy of those blocks. */
static void journal_replay(void)
{
    if (get(S.sb->journal_start, S.dbuf) < 0)
        return;
    struct ratfs_jhdr hdr = *(struct ratfs_jhdr *)S.dbuf;
    for (uint32_t i = 0; i < hdr.count; i++) {
        if (get(S.sb->journal_start + 1 + i, S.cbuf) < 0)
            return;
        if (jtarget_ok(hdr.target[i]) && put(hdr.target[i], S.cbuf) < 0)
            return;
    }
    memset(S.dbuf, 0, S.bs);
    put(S.sb->journal_start, S.dbuf);
}

/* ------------------------------------------------------------------------ */
/* Pass 1: inodes and their blocks                                          */
/* ------------------------------------------------------------------------ */

/*
 * *slot points to a block of the current file: data (level 0), or a pointer
 * block with `level` levels below it, for the file's blocks from `base` on.
 * Marks what it uses; returns 1 if *slot is to be cleared, and clears it
 * (the caller writes the inode if *slot is in it; pointer blocks are left
 * to pass 1c).
 */
static int walk(uint32_t *slot, int level, uint64_t base)
{
    uint32_t p = *slot;
    if (!p)
        return 0;
    if (!data_ok(p)) {
        if (problem(RATFSCK_BADPTR, "cleared", "inode %u: block %lu is at %u, outside the data area",
                    S.cur, base, p)) {
            *slot = 0;
            return 1;
        }
        return 0;
    }
    if (base >= S.cur_blocks &&
        problem(RATFSCK_PASTEND, "freed", "inode %u: block %lu (at %u) is past the end of the file",
                S.cur, base, p)) {
        *slot = 0;
        return 1;
    }
    if (bit(S.marks, p)) {
        if (!S.dup) {
            S.dup = map(S.map_len);
            S.kept = S.dup ? map(S.map_len) : 0;
            if (!S.kept)
                return 0;
        }
        set_bit(S.dup, p);
        problem(RATFSCK_DUP, "copied", "inode %u: block %u is claimed twice", S.cur, p);
    } else {
        set_bit(S.marks, p);
    }
    if (level == 0)
        return 0;

    uint32_t *ptrs = (uint32_t *)S.pb[level];
    if (get(p, ptrs) < 0)
        return 0;
    uint64_t span = 1;
    for (int k = 1; k < level; k++)
        span *= S.ppb;
    int changed = 0;
    for (uint32_t i = 0; i < S.ppb && !S.fatal; i++)
        changed += walk(&ptrs[i], level - 1, base + i * span);
    S.deferred += (uint32_t)changed;
    return 0;
}

/* Every block pointer of inode *ino; 1 if the inode changed. */
static int walk_inode(struct ratfs_inode *ino)
{
    int changed = 0;
    for (int d = 0; d < RATFS_DIRECT; d++)
        changed |= walk(&ino->direct[d], 0, (uint64_t)d);
    uint64_t base = RATFS_DIRECT, span = S.ppb;
    for (int level = 1; level <= 3; level++) {
        changed |= walk(ratfs_tree_root(ino, level), level, base);
        base += span;
        span *= S.ppb;
    }
    return changed;
}

static void pass1(void)
{
    uint64_t max_size = ratfs_max_file_size(S.bs);
    for (uint32_t i = 1; i < S.sb->inode_count && !S.fatal; i++) {
        struct ratfs_inode ino;
        if (iget(i, &ino) < 0)
            return;
        if (ino.type == RATFS_FREE)
            continue;
        if (i == RATFS_ROOT && ino.type != RATFS_DIR)
            continue;                       /* made again after this pass */
        int changed = 0;
        uint16_t type = ino.type;
        if (type > RATFS_FIFO) {
            if (problem(RATFSCK_BADTYPE, "cleared", "inode %u is of no known type (%u)", i,
                        (uint32_t)type)) {
                memset(&ino, 0, sizeof ino);
                iput(i, &ino);
                continue;
            }
            type = RATFS_FILE;              /* left: keep what it points to */
        }
        uint64_t size = ratfs_size(&ino);
        if (type == RATFS_FIFO && size != 0) {
            if (problem(RATFSCK_BADSIZE, "cleared", "named pipe %u holds data (%lu bytes)", i, size)) {
                memset(&ino, 0, sizeof ino);
                iput(i, &ino);
                continue;
            }
        }
        /* (An empty link is looked at in pass 2, when its name is known.) */
        if (type == RATFS_SYMLINK && size >= RATFS_PATH_MAX) {
            if (problem(RATFSCK_BADSIZE, "cleared", "symbolic link %u has a bad size (%lu)", i, size)) {
                memset(&ino, 0, sizeof ino);
                iput(i, &ino);
                continue;
            }
        }
        if (size > max_size &&
            problem(RATFSCK_BADSIZE, "cut to the largest size", "inode %u is bigger than a file can be (%lu)",
                    i, size)) {
            size = max_size;
            ratfs_set_size(&ino, size);
            changed = 1;
        }
        S.cur = i;
        S.cur_blocks = (size + S.bs - 1) / S.bs;
        changed |= walk_inode(&ino);
        if (changed)
            iput(i, &ino);
        S.info[i] = (uint8_t)type;
    }
}

/* Pass 1b: a block claimed twice stays with the first that has it as data (in
   inode order); each later one gets a copy, so neither loses data. A pointer
   block is always copied: what is in it changes here and in pass 1c, and
   the shared block must stay as it is for the others. */
static int copy_walk(uint32_t *slot, int level, uint64_t base)
{
    uint32_t p = *slot;
    if (!p || !data_ok(p))
        return 0;
    if (base >= S.cur_blocks && can(RATFSCK_PASTEND))
        return 0;                           /* pass 1 has freed it */
    int changed = 0;
    if (bit(S.dup, p)) {
        if (level == 0 && !bit(S.kept, p)) {
            set_bit(S.kept, p);
        } else {
            uint32_t nb = alloc_block();
            if (!nb) {
                say("inode %u: no free block to copy block %u into: dropped from it", S.cur, p);
                *slot = 0;
                return 1;
            }
            if (get(p, S.cbuf) < 0 || put(nb, S.cbuf) < 0)
                return 0;
            *slot = p = nb;
            changed = 1;
        }
    }
    if (level == 0)
        return changed;
    uint32_t *ptrs = (uint32_t *)S.pb[level];
    if (get(p, ptrs) < 0)
        return changed;
    uint64_t span = 1;
    for (int k = 1; k < level; k++)
        span *= S.ppb;
    int inner = 0;
    for (uint32_t i = 0; i < S.ppb && !S.fatal; i++)
        inner |= copy_walk(&ptrs[i], level - 1, base + i * span);
    if (inner)
        put(p, ptrs);
    return changed;
}

/* Pass 1c: every pointer block has one owner now, so what pass 1 found wrong
   in them (and counted) can be cleared without harm to another file. */
static int clear_walk(uint32_t *slot, int level, uint64_t base)
{
    uint32_t p = *slot;
    if (!p)
        return 0;
    if (data_ok(p) ? base >= S.cur_blocks && can(RATFSCK_PASTEND) : can(RATFSCK_BADPTR)) {
        *slot = 0;
        return 1;
    }
    if (level == 0 || !data_ok(p))
        return 0;
    uint32_t *ptrs = (uint32_t *)S.pb[level];
    if (get(p, ptrs) < 0)
        return 0;
    uint64_t span = 1;
    for (int k = 1; k < level; k++)
        span *= S.ppb;
    int inner = 0;
    for (uint32_t i = 0; i < S.ppb && !S.fatal; i++)
        inner |= clear_walk(&ptrs[i], level - 1, base + i * span);
    if (inner)
        put(p, ptrs);
    return 0;
}

static void again(int (*visit)(uint32_t *, int, uint64_t))      /* passes 1b and 1c */
{
    for (uint32_t i = 1; i < S.sb->inode_count && !S.fatal; i++) {
        if (type_of(i) == RATFS_FREE)
            continue;
        struct ratfs_inode ino;
        if (iget(i, &ino) < 0)
            return;
        S.cur = i;
        S.cur_blocks = (ratfs_size(&ino) + S.bs - 1) / S.bs;
        int changed = 0;
        for (int d = 0; d < RATFS_DIRECT; d++)
            changed |= visit(&ino.direct[d], 0, (uint64_t)d);
        uint64_t base = RATFS_DIRECT, span = S.ppb;
        for (int level = 1; level <= 3; level++) {
            changed |= visit(ratfs_tree_root(&ino, level), level, base);
            base += span;
            span *= S.ppb;
        }
        if (changed)
            iput(i, &ino);
    }
}

/* A directory's first block, with "." and "..", at a new block: 0 or -1. */
static int new_dir_block(uint32_t self, uint32_t parent, uint32_t *at)
{
    uint32_t b = alloc_block();
    if (!b)
        return -1;
    memset(S.dbuf, 0, S.bs);
    struct ratfs_dirent *e = (struct ratfs_dirent *)S.dbuf;
    e[0].inode = self;
    e[0].name[0] = '.';
    e[1].inode = parent;
    e[1].name[0] = e[1].name[1] = '.';
    if (put(b, S.dbuf) < 0)
        return -1;
    *at = b;
    return 0;
}

/* The root inode is not a directory: make an empty one (what it held turns
   up as orphans, in lost+found). */
static void remake_root(void)
{
    struct ratfs_inode ino;
    if (!problem(RATFSCK_ROOT, "made again, empty", "the root inode is not a directory")) {
        S.hold = 1;                         /* its blocks are not known: free nothing */
        return;
    }
    memset(&ino, 0, sizeof ino);
    ino.type = RATFS_DIR;
    ino.mode = RATFS_MODE_DEFAULT;
    ratfs_set_size(&ino, 2 * DE);
    if (new_dir_block(RATFS_ROOT, RATFS_ROOT, &ino.direct[0]) < 0 || iput(RATFS_ROOT, &ino) < 0) {
        not_fixed(1);
        return;
    }
    S.info[RATFS_ROOT] = RATFS_DIR;
}

/* ------------------------------------------------------------------------ */
/* Pass 2: directories                                                      */
/* ------------------------------------------------------------------------ */

static int name_ok(const char *n)
{
    uint32_t len = 0;
    while (len < RATFS_NAME_MAX && n[len])
        len++;
    if (len == 0 || len == RATFS_NAME_MAX)
        return 0;                           /* empty, or not 0-terminated */
    if ((len == 1 && n[0] == '.') || (len == 2 && n[0] == '.' && n[1] == '.'))
        return 0;
    for (uint32_t k = 0; k < len; k++)
        if (n[k] == '/')
            return 0;
    return 1;
}

static int is_name(const char *n, const char *want)
{
    uint32_t k = 0;
    for (; want[k]; k++)
        if (n[k] != want[k])
            return 0;
    return n[k] == '\0';
}

static void set_entry(struct ratfs_dirent *e, uint32_t inode, const char *name)
{
    memset(e, 0, sizeof *e);
    e->inode = inode;
    uint32_t k = 0;
    for (; name[k] && k < RATFS_NAME_MAX - 1; k++)
        e->name[k] = name[k];
}

/* A directory's size: whole entries, "." and ".." at least. 1 if usable. */
static int dir_size_ok(uint32_t d, struct ratfs_inode *ino)
{
    uint64_t size = ratfs_size(ino);
    if (size % DE == 0 && size >= 2 * DE)
        return 1;
    if (!problem(RATFSCK_BADSIZE, "fixed", "directory %u has a bad size (%lu)", d, size))
        return size >= 2 * DE;              /* left: read its whole entries */
    size -= size % DE;
    if (size < 2 * DE) {
        size = 2 * DE;
        if (!ino->direct[0] && new_dir_block(d, RATFS_ROOT, &ino->direct[0]) < 0) {
            not_fixed(1);
            return 0;
        }
    }
    ratfs_set_size(ino, size);
    return iput(d, ino) == 0;
}

static void pass2_dir(uint32_t d)
{
    struct ratfs_inode ino;
    if (iget(d, &ino) < 0 || !dir_size_ok(d, &ino))
        return;
    uint64_t count = ratfs_size(&ino) / DE;
    uint64_t blocks = (count + S.per - 1) / S.per;
    for (uint64_t k = 0; k < blocks && !S.fatal; k++) {
        int64_t b = ratfs_bmap(&S.v, &ino, k);
        if (b <= 0)
            continue;                       /* a hole, or a pointer left bad (-n) */
        if (get((uint32_t)b, S.dbuf) < 0)
            return;
        struct ratfs_dirent *e = (struct ratfs_dirent *)S.dbuf;
        int changed = 0;
        for (uint32_t j = 0; j < S.per; j++) {
            uint64_t idx = k * S.per + j;
            if (idx >= count)
                break;
            if (idx == 0) {
                if ((e[j].inode != d || !is_name(e[j].name, ".")) &&
                    problem(RATFSCK_DOTS, "fixed", "directory %u: its first entry is not \".\"", d)) {
                    set_entry(&e[j], d, ".");
                    changed = 1;
                }
                continue;
            }
            if (idx == 1) {
                /* Its inode is checked in pass 3, once parents are known. */
                if ((e[j].inode == 0 || !is_name(e[j].name, "..")) &&
                    problem(RATFSCK_DOTS, "fixed", "directory %u: its second entry is not \"..\"", d)) {
                    set_entry(&e[j], e[j].inode ? e[j].inode : RATFS_ROOT, "..");
                    changed = 1;
                }
                continue;
            }
            uint32_t t = e[j].inode;
            if (!t)
                continue;
            if (!name_ok(e[j].name)) {
                if (problem(RATFSCK_BADNAME, "entry removed", "directory %u, entry %lu: not a name",
                            d, idx)) {
                    memset(&e[j], 0, sizeof e[j]);
                    changed = 1;
                }
                continue;
            }
            if (t >= S.sb->inode_count || type_of(t) == RATFS_FREE) {
                if (problem(RATFSCK_DANGLING, "removed", "directory %u: \"%s\" names inode %u, which is free",
                            d, e[j].name, t)) {
                    memset(&e[j], 0, sizeof e[j]);
                    changed = 1;
                }
                continue;
            }
            if (t == RATFS_ROOT || (S.info[t] & F_NAMED)) {
                if (problem(RATFSCK_TWICE, "removed",
                            "directory %u: \"%s\" names inode %u, which has a name already",
                            d, e[j].name, t)) {
                    memset(&e[j], 0, sizeof e[j]);
                    changed = 1;
                }
                continue;
            }
            S.info[t] |= F_NAMED;
            S.parent[t] = d;
        }
        if (changed)
            put((uint32_t)b, S.dbuf);
    }
}

/* Free inode i and its direct blocks (an empty thing's: it has no more). */
static void free_empty(uint32_t i, struct ratfs_inode *ino)
{
    for (int d = 0; d < RATFS_DIRECT; d++)
        if (data_ok(ino->direct[d]) && !(S.dup && bit(S.dup, ino->direct[d])))
            clear_bit(S.marks, ino->direct[d]);
    memset(ino, 0, sizeof *ino);
    iput(i, ino);
    S.info[i] = RATFS_FREE;
}

static void dir_drop(uint32_t d, uint32_t t);

/* A directory too short for "." and "..", or a link to nothing. Without a
   name it is what a server stopped while making it leaves: freed. */
static void unfinished(uint32_t i, struct ratfs_inode *ino)
{
    int dir = type_of(i) == RATFS_DIR;
    if (i != RATFS_ROOT && !(S.info[i] & F_NAMED)) {
        S.info[i] |= F_TRIED;
        if (problem(RATFSCK_ORPHAN, "freed", "inode %u, a %s never finished, has no name", i,
                    dir ? "directory" : "symbolic link"))
            free_empty(i, ino);
    } else if (dir) {
        pass2_dir(i);
    } else if (problem(RATFSCK_BADSIZE, "removed", "symbolic link %u is empty", i)) {
        dir_drop(S.parent[i], i);
        free_empty(i, ino);
    }
}

static void pass2(void)
{
    uint32_t odd = 0;
    for (int late = 0; late < 2; late++) {
        for (uint32_t d = 1; d < S.sb->inode_count && !S.fatal; d++) {
            struct ratfs_inode ino;
            int type = type_of(d);
            if ((type != RATFS_DIR && type != RATFS_SYMLINK) || iget(d, &ino) < 0)
                continue;
            int is_odd = ratfs_size(&ino) < (type == RATFS_DIR ? 2 * DE : 1);
            odd += (uint32_t)is_odd;
            if (late && is_odd)
                unfinished(d, &ino);
            else if (!late && !is_odd && type == RATFS_DIR)
                pass2_dir(d);
        }
        if (!odd)
            break;
    }
}

/* ------------------------------------------------------------------------ */
/* Pass 3: connectivity                                                     */
/* ------------------------------------------------------------------------ */

/* Mark what the root reaches: an inode is reached when the directory that
   names it is. Repeats until nothing changes (once per level of depth). */
static void reach(void)
{
    for (uint32_t i = 1; i < S.sb->inode_count; i++)
        S.info[i] &= (uint8_t)~F_REACH;
    if (type_of(RATFS_ROOT) != RATFS_DIR)
        return;
    S.info[RATFS_ROOT] |= F_REACH;
    for (int more = 1; more;) {
        more = 0;
        for (uint32_t i = 1; i < S.sb->inode_count; i++) {
            uint32_t p = S.parent[i];
            if (type_of(i) && !(S.info[i] & F_REACH) && p && (S.info[p] & F_REACH) &&
                type_of(p) == RATFS_DIR) {
                S.info[i] |= F_REACH;
                more = 1;
            }
        }
    }
}

/* Add entry name -> t to directory d (a free slot, else at the end, in a new
   block if need be: direct or single-indirect). 0, or -1. */
static int dir_add(uint32_t d, const char *name, uint32_t t)
{
    struct ratfs_inode ino;
    if (iget(d, &ino) < 0)
        return -1;
    uint64_t count = ratfs_size(&ino) / DE;
    for (uint64_t idx = 2; idx < count; idx++) {
        if (idx % S.per == 0 || idx == 2) {
            int64_t b = ratfs_bmap(&S.v, &ino, idx / S.per);
            if (b <= 0) {
                idx += S.per - 1 - idx % S.per;
                continue;
            }
            if (get((uint32_t)b, S.dbuf) < 0)
                return -1;
        }
        struct ratfs_dirent *e = (struct ratfs_dirent *)S.dbuf + idx % S.per;
        if (!e->inode) {
            set_entry(e, t, name);
            return put((uint32_t)ratfs_bmap(&S.v, &ino, idx / S.per), S.dbuf);
        }
    }
    uint64_t k = count / S.per;
    if (count % S.per == 0) {
        uint32_t nb = alloc_block();
        if (!nb)
            return -1;
        memset(S.dbuf, 0, S.bs);
        if (put(nb, S.dbuf) < 0)
            return -1;
        if (k < RATFS_DIRECT) {
            ino.direct[k] = nb;
        } else if (k - RATFS_DIRECT < S.ppb) {
            uint32_t *ptrs = (uint32_t *)S.pb[1];
            if (!ino.indirect) {
                uint32_t ib = alloc_block();
                if (!ib)
                    return -1;
                memset(ptrs, 0, S.bs);
                ino.indirect = ib;
            } else if (get(ino.indirect, ptrs) < 0) {
                return -1;
            }
            ptrs[k - RATFS_DIRECT] = nb;
            if (put(ino.indirect, ptrs) < 0)
                return -1;
        } else {
            return -1;                      /* a directory this big gets no more */
        }
    }
    int64_t b = ratfs_bmap(&S.v, &ino, k);
    if (b <= 0 || get((uint32_t)b, S.dbuf) < 0)
        return -1;
    set_entry((struct ratfs_dirent *)S.dbuf + count % S.per, t, name);
    if (put((uint32_t)b, S.dbuf) < 0)
        return -1;
    ratfs_set_size(&ino, (count + 1) * DE);
    return iput(d, &ino);
}

/* Remove every entry (but "." and "..") of directory d that names t. */
static void dir_drop(uint32_t d, uint32_t t)
{
    struct ratfs_inode ino;
    if (iget(d, &ino) < 0)
        return;
    uint64_t count = ratfs_size(&ino) / DE;
    for (uint64_t k = 0; k * S.per < count; k++) {
        int64_t b = ratfs_bmap(&S.v, &ino, k);
        if (b <= 0 || get((uint32_t)b, S.dbuf) < 0)
            continue;
        struct ratfs_dirent *e = (struct ratfs_dirent *)S.dbuf;
        int changed = 0;
        for (uint32_t j = 0; j < S.per && k * S.per + j < count; j++)
            if (k * S.per + j >= 2 && e[j].inode == t) {
                memset(&e[j], 0, sizeof e[j]);
                changed = 1;
            }
        if (changed)
            put((uint32_t)b, S.dbuf);
    }
}

/* /lost+found: found in the root, or made (mode 0700, like e2fsck's). */
static uint32_t lost_found(void)
{
    if (S.lf)
        return S.lf;
    int64_t t = ratfs_lookup(&S.v, RATFS_ROOT, "lost+found");
    if (t < 0)
        t = 0;                              /* the root could not be read whole */
    if (t > 0 && (uint64_t)t < S.sb->inode_count && type_of((uint32_t)t) == RATFS_DIR &&
        (S.info[t] & F_REACH))
        return S.lf = (uint32_t)t;
    if (t != 0) {
        say("/lost+found is not a directory: orphans stay where they are");
        return 0;
    }
    uint32_t n = alloc_dir_inode();
    if (!n)
        return 0;
    struct ratfs_inode ino;
    memset(&ino, 0, sizeof ino);
    ino.type = RATFS_DIR;
    ino.mode = 0700;
    ino.mtime = (uint32_t)S.o->now;
    ratfs_set_size(&ino, 2 * DE);
    if (new_dir_block(n, RATFS_ROOT, &ino.direct[0]) < 0 || iput(n, &ino) < 0 ||
        dir_add(RATFS_ROOT, "lost+found", n) < 0) {
        S.info[n] = RATFS_FREE;
        return 0;
    }
    S.info[n] |= F_NAMED | F_REACH;
    S.parent[n] = RATFS_ROOT;
    say("made /lost+found (inode %u)", n);
    return S.lf = n;
}

static const char *type_name(int type)
{
    return type == RATFS_DIR ? "directory" : type == RATFS_SYMLINK ? "symbolic link"
         : type == RATFS_FIFO ? "named pipe" : "file";
}

/* Inode i has no name: free it if it is an empty file, else give it one in
   /lost+found. */
static void orphan(uint32_t i)
{
    struct ratfs_inode ino;
    S.info[i] |= F_TRIED;
    if (iget(i, &ino) < 0)
        return;
    int type = type_of(i);
    uint64_t size = ratfs_size(&ino);
    if (type == RATFS_FILE && size == 0) {
        if (problem(RATFSCK_ORPHAN, "freed", "inode %u, an empty file, has no name", i))
            free_empty(i, &ino);
        return;
    }
    if (!problem(RATFSCK_ORPHAN, "moved to /lost+found", "inode %u, a %s of %lu bytes, has no name",
                 i, type_name(type), size))
        return;
    char name[16];
    uint32_t at = 0;
    name[at++] = '#';
    at += put_num(name + at, sizeof name - 1 - at, i);
    name[at] = '\0';
    uint32_t lf = lost_found();
    if (!lf || dir_add(lf, name, i) < 0) {
        say("inode %u: no room for it in /lost+found", i);
        not_fixed(1);
        return;
    }
    S.info[i] |= F_NAMED;
    S.parent[i] = lf;
    if (type == RATFS_DIR) {
        /* Part of the move: its ".." names lost+found now. */
        int64_t b = ratfs_bmap(&S.v, &ino, 0);
        if (b > 0 && ratfs_size(&ino) >= 2 * DE && get((uint32_t)b, S.dbuf) == 0) {
            set_entry((struct ratfs_dirent *)S.dbuf + 1, lf, "..");
            put((uint32_t)b, S.dbuf);
        }
    }
}

/* Is directory d hanging from a loop of directories (its parents never
   reach one with no name)? The loop member found, else 0. */
static uint32_t in_loop(uint32_t d)
{
    uint32_t p = d;
    for (uint32_t steps = 0; steps < S.sb->inode_count; steps++) {
        p = S.parent[p];
        if (!p || (S.info[p] & F_TRIED))
            return 0;
    }
    return p;
}

static void pass3(void)
{
    reach();
    for (uint32_t round = 0; round < S.sb->inode_count && !S.fatal; round++) {
        for (uint32_t i = RATFS_ROOT + 1; i < S.sb->inode_count && !S.fatal; i++)
            if (type_of(i) && !(S.info[i] & (F_REACH | F_TRIED)) && !S.parent[i])
                orphan(i);
        reach();
        /* What is still unreached is named from a directory the root does
           not reach: a loop of directories. Cut one out and go on. */
        uint32_t loop = 0;
        for (uint32_t i = RATFS_ROOT + 1; i < S.sb->inode_count && !loop; i++)
            if (type_of(i) == RATFS_DIR && !(S.info[i] & (F_REACH | F_TRIED)) && S.parent[i])
                loop = in_loop(i);
        if (!loop || !problem(RATFSCK_TWICE, "cut out",
                              "directory %u is in a loop of directories the root does not reach", loop))
            break;
        dir_drop(S.parent[loop], loop);
        S.parent[loop] = 0;
        S.info[loop] &= (uint8_t)~F_NAMED;
    }
}

/* Pass 3b: ".." of every directory names the directory that names it. */
static void pass3b(void)
{
    for (uint32_t d = 1; d < S.sb->inode_count && !S.fatal; d++) {
        if (type_of(d) != RATFS_DIR)
            continue;
        uint32_t want = d == RATFS_ROOT ? RATFS_ROOT : S.parent[d];
        if (!want)
            continue;                       /* unreached (-n): nothing to compare */
        struct ratfs_inode ino;
        if (iget(d, &ino) < 0)
            return;
        if (ratfs_size(&ino) < 2 * DE)
            continue;
        int64_t b = ratfs_bmap(&S.v, &ino, 0);
        if (b <= 0 || get((uint32_t)b, S.dbuf) < 0)
            continue;
        struct ratfs_dirent *e = (struct ratfs_dirent *)S.dbuf + 1;
        if (e->inode != want &&
            problem(RATFSCK_DOTS, "fixed", "directory %u: \"..\" names %u, not its parent %u",
                    d, e->inode, want)) {
            set_entry(e, want, "..");
            put((uint32_t)b, S.dbuf);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Pass 4: bitmaps and counts                                               */
/* ------------------------------------------------------------------------ */

static int want_block(uint64_t b)
{
    return b < S.sb->data_start || bit(S.marks, b);
}

static int want_inode(uint64_t i)
{
    return i == 0 || type_of((uint32_t)i) != RATFS_FREE;
}

/*
 * Compare the bitmap at `start` (`blocks` blocks) with want() for its first
 * `bits` bits, and make it match if `fix`. Counts the differences: set but
 * not wanted (*extra), wanted but not set (*missing); *used counts wanted.
 */
static void bitmap_pass(uint32_t start, uint32_t blocks, uint64_t bits, int (*want)(uint64_t),
                        int fix, uint64_t *extra, uint64_t *missing, uint64_t *used)
{
    uint64_t per = (uint64_t)S.bs * 8;
    *extra = *missing = *used = 0;
    for (uint32_t j = 0; j < blocks && !S.fatal; j++) {
        if (get(start + j, S.cbuf) < 0)
            return;
        int changed = 0;
        for (uint64_t k = 0; k < per; k++) {
            uint64_t n = j * per + k;
            if (n >= bits)
                break;
            int w = want(n), h = bit(S.cbuf, k);
            *used += (uint64_t)w;
            if (w == h)
                continue;
            if (h)
                (*extra)++;
            else
                (*missing)++;
            if (fix) {
                if (w)
                    set_bit(S.cbuf, k);
                else
                    clear_bit(S.cbuf, k);
                changed = 1;
            }
        }
        if (changed)
            put(start + j, S.cbuf);
    }
}

static void pass4(void)
{
    uint64_t extra, missing, used;
    bitmap_pass(S.sb->bitmap_start, S.sb->bitmap_blocks, S.sb->block_count, want_block, 0,
                &extra, &missing, &used);
    if (S.fatal)
        return;
    if ((extra || missing) &&
        problem_n(RATFSCK_BITMAP, (uint32_t)(extra + missing), "fixed",
                  "block bitmap: %lu block(s) marked used that no file has, %lu in use but marked free",
                  extra, missing))
        bitmap_pass(S.sb->bitmap_start, S.sb->bitmap_blocks, S.sb->block_count, want_block, 1,
                    &extra, &missing, &used);
    uint32_t free_blocks = S.sb->block_count - (uint32_t)used;
    S.st->blocks_used = (uint32_t)used;

    bitmap_pass(S.sb->ibitmap_start, S.sb->ibitmap_blocks, S.sb->inode_count, want_inode, 0,
                &extra, &missing, &used);
    if (S.fatal)
        return;
    if ((extra || missing) &&
        problem_n(RATFSCK_IBITMAP, (uint32_t)(extra + missing), "fixed",
                  "inode bitmap: %lu inode(s) marked used that are free, %lu in use but marked free",
                  extra, missing))
        bitmap_pass(S.sb->ibitmap_start, S.sb->ibitmap_blocks, S.sb->inode_count, want_inode, 1,
                    &extra, &missing, &used);
    uint32_t free_inodes = S.sb->inode_count - (uint32_t)used;     /* inode 0 is counted used */
    S.st->inodes_used = (uint32_t)used - 1;

    if ((S.sb->free_blocks != free_blocks || S.sb->free_inodes != free_inodes) &&
        problem(RATFSCK_COUNTS, "fixed", "free counts: %u blocks and %u inodes, counted %u and %u",
                S.sb->free_blocks, S.sb->free_inodes, free_blocks, free_inodes)) {
        S.sb->free_blocks = free_blocks;
        S.sb->free_inodes = free_inodes;
    }
}

/* ------------------------------------------------------------------------ */
/* Pass 5: the superblocks                                                  */
/* ------------------------------------------------------------------------ */

/* Does the backup describe the same layout as sb? */
static int same_layout(const struct ratfs_super *a, const struct ratfs_super *b)
{
    return memcmp(a->magic, b->magic, 8) == 0 && a->block_size == b->block_size &&
           a->block_count == b->block_count && a->bitmap_start == b->bitmap_start &&
           a->bitmap_blocks == b->bitmap_blocks && a->inode_start == b->inode_start &&
           a->inode_blocks == b->inode_blocks && a->inode_count == b->inode_count &&
           a->data_start == b->data_start && a->journal_start == b->journal_start &&
           a->journal_blocks == b->journal_blocks && a->ibitmap_start == b->ibitmap_start &&
           a->ibitmap_blocks == b->ibitmap_blocks;
}

static int write_sector(uint64_t sector, const struct ratfs_super *sb)
{
    memset(S.cbuf, 0, RATFS_SECTOR_SIZE);
    memcpy(S.cbuf, sb, sizeof *sb);
    return S.dev->write(S.dev->ctx, sector, 1, S.cbuf);
}

static void pass5(void)
{
    /* The backup lives in the device's last sector when the filesystem
       leaves room for it (diskinit, mkfs.ratfs). */
    uint64_t last = S.dev->sectors - 1;
    if (last >= (uint64_t)S.sb->block_count * S.v.spb) {
        if (S.dev->read(S.dev->ctx, last, 1, S.cbuf) < 0)
            memset(S.cbuf, 0, RATFS_SECTOR_SIZE);
        struct ratfs_super b;
        memcpy(&b, S.cbuf, sizeof b);
        if ((!ratfs_super_ok(&b, S.dev->sectors) || !same_layout(&b, S.sb)) &&
            problem(RATFSCK_BACKUP, "written again", "the backup superblock is missing or out of date") &&
            write_sector(last, S.sb) < 0)
            not_fixed(1);
    }
    if (!S.writable || S.super_left)
        return;
    S.sb->state = S.st->left ? RATFS_STATE_ERRORS : RATFS_STATE_CLEAN;
    if (!S.st->left && S.o->now)
        S.sb->last_check = S.o->now;
    if (write_sector(0, S.sb) < 0) {
        say("cannot write the superblock");
        S.fatal = 1;
    }
}

/* ------------------------------------------------------------------------ */
/* The check                                                                */
/* ------------------------------------------------------------------------ */

static void release_maps(void)
{
    if (!S.o->release)
        return;
    if (S.info)
        S.o->release(S.info, S.info_len);
    if (S.parent)
        S.o->release(S.parent, S.parent_len);
    if (S.marks)
        S.o->release(S.marks, S.map_len);
    if (S.dup)
        S.o->release(S.dup, S.map_len);
    if (S.kept)
        S.o->release(S.kept, S.map_len);
}

const char *ratfsck_kind_name(enum ratfsck_kind k)
{
    return (unsigned)k < RATFSCK_KINDS ? kind_names[k] : "?";
}

int ratfsck(const struct ratfs_dev *dev, const struct ratfsck_opts *opts, struct ratfsck_stats *st)
{
    memset(&S, 0, sizeof S);
    memset(st, 0, sizeof *st);
    S.dev = dev;
    S.o = opts;
    S.st = st;
    S.iblk = -1;
    S.sb = &S.v.sb;

    int r = ratfs_open(&S.v, dev);
    if (r < 0) {
        say(r == RATFS_E_IO ? "cannot read the device" : "no RatFS here: neither superblock is good");
        return RATFSCK_EXIT_ERROR;
    }
    S.bs = S.v.bs;
    S.ppb = S.v.ppb;
    S.per = (uint32_t)(S.bs / DE);
    st->block_count = S.sb->block_count;
    st->inode_count = S.sb->inode_count;
    st->blocks_used = S.sb->block_count - S.sb->free_blocks;
    st->inodes_used = S.sb->inode_count - 1 - S.sb->free_inodes;
    if (S.sb->features) {
        say("features this checker does not know (%u): not checked", S.sb->features);
        return RATFSCK_EXIT_ERROR;
    }

    /* Pass 0. Nothing is written in it: problem() decides for pass 5. */
    uint32_t pending = journal_pending();
    if (S.fatal)
        return RATFSCK_EXIT_ERROR;
    int clean = S.sb->version == RATFS_VERSION && S.sb->state == RATFS_STATE_CLEAN &&
                !S.v.from_backup && !pending;
    if (clean && !opts->force) {
        st->skipped = 1;
        return RATFSCK_EXIT_CLEAN;
    }
    if (S.sb->version < RATFS_VERSION)
        say("version %u: checked before its first version %u mount", S.sb->version, RATFS_VERSION);
    else if (S.sb->state == RATFS_STATE_IN_USE)
        say("it was not left clean: its server stopped in the middle");
    else if (S.sb->state == RATFS_STATE_ERRORS)
        say("a check left errors on it last time");
    S.writable = opts->mode != RATFSCK_CHECK;
    if (S.v.from_backup &&
        !problem(RATFSCK_SUPER, "written again from the backup", "the primary superblock is damaged")) {
        S.super_left = 1;
        S.writable = 0;                     /* not without a superblock to say so */
    }
    if (pending &&
        problem(RATFSCK_JOURNAL, "replayed", "the journal holds a finished transaction of %u block(s)",
                pending))
        journal_replay();

    S.info_len = S.sb->inode_count;
    S.parent_len = (uint64_t)S.sb->inode_count * 4;
    S.map_len = ((uint64_t)S.sb->block_count + 7) / 8;
    S.info = map(S.info_len);
    S.parent = S.info ? map(S.parent_len) : 0;
    S.marks = S.parent ? map(S.map_len) : 0;

    if (!S.fatal)
        pass1();
    if (!S.fatal && type_of(RATFS_ROOT) != RATFS_DIR)
        remake_root();
    if (S.dup && S.writable && opts->mode != RATFSCK_YES) {
        S.hold = 1;                         /* a fix in one file could harm the other */
        say("nothing more is fixed in this run");
    }
    if (!S.fatal && S.dup && S.writable && !S.hold)
        again(copy_walk);
    if (!S.fatal && S.dup && S.writable && !S.hold)
        for (uint64_t b = S.sb->data_start; b < S.sb->block_count; b++)
            if (bit(S.dup, b) && !bit(S.kept, b))
                clear_bit(S.marks, b);      /* pointer blocks alone: all copied */
    if (S.deferred && S.hold)
        not_fixed(S.deferred);
    else if (S.deferred && !S.fatal)
        again(clear_walk);
    if (!S.fatal && type_of(RATFS_ROOT) == RATFS_DIR) {
        pass2();
        if (!S.fatal)
            pass3();
        if (!S.fatal)
            pass3b();
    }
    if (!S.fatal)
        pass4();
    if (!S.fatal)
        pass5();

    for (int k = 0; k < RATFSCK_KINDS; k++)
        if (S.said[k] > SAY_MAX)
            say("... and %u more: %s", S.said[k] - SAY_MAX, kind_names[k]);
    if (S.info)
        for (uint32_t i = 1; i < S.sb->inode_count; i++) {
            int t = type_of(i);
            st->files += t == RATFS_FILE;
            st->dirs += t == RATFS_DIR;
            st->symlinks += t == RATFS_SYMLINK;
        }
    release_maps();
    if (S.fatal)
        return RATFSCK_EXIT_ERROR;
    if (st->left)
        return RATFSCK_EXIT_LEFT;
    return st->fixed ? RATFSCK_EXIT_FIXED : RATFSCK_EXIT_CLEAN;
}
