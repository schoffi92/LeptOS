/*
 * ext2fsck.c - check an ext2 volume and repair it (ext2fsck.h).
 *
 * The passes, as e2fsck's:
 *
 *   0  the superblock and the group descriptors: the primary copy, else
 *      the backup at the start of group 1 (tried for each block size). The
 *      features must be ones ext2fs knows. A volume that says it is clean
 *      is skipped unless forced (or mounted too often since its last check).
 *   1  inodes: the type, the flags, every block pointer (on the volume, not
 *      on its metadata, claimed once), i_blocks and the size against the
 *      blocks found, the extended-attribute block. A block claimed twice is
 *      copied for the second claimant (1b), so both keep their data.
 *   2  directories: every entry's length, name and file type; "." and "..";
 *      entries naming free inodes; a second name for a directory.
 *   3  connectivity: every directory must be reachable from the root; one
 *      that is not goes to /lost+found as "#<inode>"; ".." must name the
 *      directory that names it.
 *   4  link counts; a file no entry names goes to /lost+found (an empty
 *      one is freed).
 *   5  the block and inode bitmaps, each group's counts, the superblock's
 *      free counts: rebuilt from what passes 1-4 found.
 *   6  the superblock: clean (or "errors" if something was left), the time
 *      of the check, the mount count back to 0.
 *
 * What it holds while it works: per inode a byte (type and flags), a
 * parent (4 bytes) and a link count (2 bytes); per block two bits (the
 * volume's metadata, and used by a file), and two more only if a block is
 * claimed twice. Inodes are read a table block at a time.
 *
 * Every write follows problem(): a fix happens only when the mode allows
 * it, and -n writes nothing at all. Directory blocks a fix adds come only
 * from direct pointers (lost+found's twelfth block is its last).
 */

#include <stdarg.h>
#include <stddef.h>
#include "ext2fsck.h"
#include "ext2.h"

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);

#define BS_MAX   EXT2_MAX_BLOCK_SIZE
#define SAY_MAX  20                 /* lines per kind; the rest are counted */
#define XA_MAX   1024               /* attribute blocks whose references are counted */
#define RESIZE_INO 7

/* info[]: per inode. */
#define FT_MASK  7                  /* EXT2_FT_* of an inode in use; 0: free */
#define F_RES    8                  /* reserved (1-10 but the root): used, never named */
#define F_BAD    16                 /* in use, but a problem with it was left */
#define F_WALKED 32                 /* has a block tree (files, directories, slow links) */
#define F_REACH  64                 /* a directory reachable from the root */
#define F_DOTDOT 128                /* its ".." was rewritten: pass 3 sets it quietly */

#define IN_USE(i) ((i) & (FT_MASK | F_RES | F_BAD))

static const char *const kind_names[EXT2FSCK_KINDS] = {
    "damaged superblock", "bad inodes", "deletion times", "root directory",
    "bad block pointers", "blocks claimed twice", "block counts", "bad sizes",
    "broken directory entries", "bad names", "bad \".\" or \"..\"", "file types",
    "entries naming free inodes", "second names of directories", "orphans", "link counts",
    "attribute block references", "block bitmap bits", "inode bitmap bits",
    "group counts", "free counts",
};

/* What -p fixes: what a server stopped in the middle of a change leaves. */
static int safe(int kind)
{
    switch (kind) {
    case EXT2FSCK_DTIME: case EXT2FSCK_IBLOCKS: case EXT2FSCK_BADSIZE: case EXT2FSCK_FILETYPE:
    case EXT2FSCK_DANGLING: case EXT2FSCK_ORPHAN: case EXT2FSCK_LINKS: case EXT2FSCK_XATTR:
    case EXT2FSCK_BITMAP: case EXT2FSCK_IBITMAP: case EXT2FSCK_GROUPS: case EXT2FSCK_COUNTS:
        return 1;
    default:
        return 0;
    }
}

/* Left unfixed, these make what the later passes see untrustworthy (names
   hidden behind a broken entry, a directory's links): nothing more is
   fixed in this run, and -y deals with the whole. */
static int holds(int kind)
{
    switch (kind) {
    case EXT2FSCK_SUPER: case EXT2FSCK_BADINODE: case EXT2FSCK_ROOT: case EXT2FSCK_DIRENT:
    case EXT2FSCK_DOTS: case EXT2FSCK_DIRLINK: case EXT2FSCK_DUP:
        return 1;
    default:
        return 0;
    }
}

struct xa { uint32_t block, refs; };

static struct {
    const struct ext2fsck_dev *dev;
    const struct ext2fsck_opts *o;
    struct ext2fsck_stats *st;
    int writable;                   /* the mode lets us write at all */
    int fatal;                      /* a read error or no memory: stop */
    int hold;                       /* something left makes other fixes unsafe */
    int from_backup;                /* the superblock came from group 1 */
    int marked;                     /* the superblock says "not valid" (put) */
    uint32_t deferred;              /* pointers pass 1c is to clear */
    int root_bad;
    struct ext2_super sb;
    uint32_t bs, ppb, groups, ipg, bpg, isz, first_ino, ninodes, nblocks, first_data;
    uint32_t gdt_blocks, itb, journal_ino;
    int filetype, resize, sparse;
    struct ext2_group_desc *gdt;
    uint64_t gdt_len;
    int gdt_dirty;
    uint8_t *info;
    uint32_t *parent;               /* the directory naming a directory (0: none) */
    uint16_t *links;                /* entries naming an inode */
    uint8_t *meta, *marks;          /* the volume's own blocks; blocks files use */
    uint8_t *dup, *kept;            /* blocks claimed twice; and kept by their first */
    struct xa *xa;
    uint32_t nxa;
    uint64_t info_len, parent_len, links_len, map_len, xa_len;
    uint32_t hint, ihint, lf;
    uint32_t said[EXT2FSCK_KINDS];
    /* pass 1: the inode being walked */
    uint32_t cur;
    uint64_t cur_count;             /* blocks it has (data and indirect) */
    int64_t cur_last;               /* its last data block's number in the file */
    /* the inode table block in iblk_buf */
    int64_t iblk;
    uint8_t iblk_buf[BS_MAX];
    uint8_t pb[4][BS_MAX];          /* walks: pointer blocks, one per tree level */
    uint8_t mb[4][BS_MAX];          /* bmap: the same */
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

/*
 * A problem of `kind`, `count` times over (blocks or inodes, for the
 * bitmaps; else 1). It is reported (the first SAY_MAX of each kind) with
 * `fix` after it when the mode lets it be fixed. Returns 1 if the caller
 * is to fix it.
 */
static int problem_n(int kind, uint32_t count, const char *fix, const char *fmt, ...)
{
    int f = S.writable && !S.hold && (S.o->mode == EXT2FSCK_YES || safe(kind));
    S.st->count[kind] += count;
    S.st->problems += count;
    if (f)
        S.st->fixed += count;
    else
        S.st->left += count;
    int hold_now = !f && S.writable && holds(kind);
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
    if (hold_now && !S.hold) {
        S.hold = 1;
        say("nothing more is fixed in this run");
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

static const char *type_name(uint32_t ft)
{
    switch (ft) {
    case EXT2_FT_REG_FILE: return "a file";
    case EXT2_FT_DIR:      return "a directory";
    case EXT2_FT_SYMLINK:  return "a symbolic link";
    case EXT2_FT_CHRDEV:   return "a character device";
    case EXT2_FT_BLKDEV:   return "a block device";
    case EXT2_FT_FIFO:     return "a pipe";
    case EXT2_FT_SOCK:     return "a socket";
    }
    return "an inode";
}

/* ------------------------------------------------------------------------ */
/* Bits, blocks, inodes                                                     */
/* ------------------------------------------------------------------------ */

static int bit(const uint8_t *m, uint64_t n)  { return m[n / 8] >> (n % 8) & 1; }
static void set(uint8_t *m, uint64_t n)       { m[n / 8] |= (uint8_t)(1u << (n % 8)); }
static void clr(uint8_t *m, uint64_t n)       { m[n / 8] &= (uint8_t)~(1u << (n % 8)); }

static int get(uint32_t b, void *buf)
{
    if (b >= S.nblocks || S.dev->read(S.dev->ctx, (uint64_t)b * S.bs, buf, S.bs) < 0) {
        if (!S.fatal)
            say("cannot read block %u", b);
        S.fatal = 1;
        return -1;
    }
    return 0;
}

/* Before the first repair the volume is marked "not valid", as a mount to
   write marks it: a check cut off half way is done again, though it was
   clean before (-f). finish() writes the state it has in the end. */
static int mark_in_use(void)
{
    S.marked = 1;
    S.sb.s_state &= (uint16_t)~EXT2_VALID_FS;
    S.sb.s_block_group_nr = 0;
    if (S.dev->write(S.dev->ctx, EXT2_SUPER_OFFSET, &S.sb, EXT2_SUPER_SIZE) == 0)
        return 0;
    say("cannot write the superblock");
    S.fatal = 1;
    return -1;
}

static int put(uint32_t b, const void *buf)
{
    if (!S.writable || b >= S.nblocks || (!S.marked && mark_in_use() < 0))
        return -1;
    if (S.dev->write(S.dev->ctx, (uint64_t)b * S.bs, buf, S.bs) < 0) {
        if (!S.fatal)
            say("cannot write block %u", b);
        S.fatal = 1;
        return -1;
    }
    if (S.iblk == (int64_t)b && buf != S.iblk_buf)
        S.iblk = -1;                /* the cached inode block is stale */
    return 0;
}

/* Where inode n lives: its table block and the offset in it. */
static uint32_t inode_at(uint32_t ino, uint32_t *off)
{
    uint32_t g = (ino - 1) / S.ipg;
    uint64_t byte = (uint64_t)((ino - 1) % S.ipg) * S.isz;
    *off = (uint32_t)(byte % S.bs);
    return S.gdt[g].bg_inode_table + (uint32_t)(byte / S.bs);
}

static int iget(uint32_t ino, struct ext2_inode *out)
{
    uint32_t off, b = inode_at(ino, &off);
    if (S.iblk != (int64_t)b) {
        if (get(b, S.iblk_buf) < 0)
            return -1;
        S.iblk = b;
    }
    memcpy(out, S.iblk_buf + off, sizeof *out);
    return 0;
}

static void iput(uint32_t ino, const struct ext2_inode *in)
{
    uint32_t off, b = inode_at(ino, &off);
    if (S.iblk != (int64_t)b) {
        if (get(b, S.iblk_buf) < 0)
            return;
        S.iblk = b;
    }
    memcpy(S.iblk_buf + off, in, sizeof *in);
    put(b, S.iblk_buf);
}

static uint8_t ftype_of(uint32_t mode)
{
    switch (mode & EXT2_S_IFMT) {
    case EXT2_S_IFREG:  return EXT2_FT_REG_FILE;
    case EXT2_S_IFDIR:  return EXT2_FT_DIR;
    case EXT2_S_IFLNK:  return EXT2_FT_SYMLINK;
    case EXT2_S_IFCHR:  return EXT2_FT_CHRDEV;
    case EXT2_S_IFBLK:  return EXT2_FT_BLKDEV;
    case EXT2_S_IFIFO:  return EXT2_FT_FIFO;
    case EXT2_S_IFSOCK: return EXT2_FT_SOCK;
    }
    return 0;
}

static uint64_t i_size(const struct ext2_inode *in)
{
    uint64_t s = in->i_size;
    if ((in->i_mode & EXT2_S_IFMT) == EXT2_S_IFREG)
        s |= (uint64_t)in->i_size_high << 32;
    return s;
}

static void set_size(struct ext2_inode *in, uint64_t s)
{
    in->i_size = (uint32_t)s;
    if ((in->i_mode & EXT2_S_IFMT) == EXT2_S_IFREG)
        in->i_size_high = (uint32_t)(s >> 32);
}

/* A symbolic link whose target sits in i_block (as ext2fs decides it). */
static int fast_link(const struct ext2_inode *in)
{
    uint32_t ea = in->i_file_acl ? S.bs / 512 : 0;
    return (in->i_mode & EXT2_S_IFMT) == EXT2_S_IFLNK && in->i_blocks <= ea &&
           in->i_size < sizeof in->i_block;
}

/* A block a file may point at: on the volume, not its metadata. */
static int usable(uint32_t b)
{
    return b >= S.first_data && b < S.nblocks && !bit(S.meta, b);
}

static uint64_t span(int depth)
{
    uint64_t s = 1;
    for (int k = 0; k < depth; k++)
        s *= S.ppb;
    return s;
}

/* A free block (no file, not metadata), now marked used; 0 if none. */
static uint32_t alloc_block(void)
{
    for (uint32_t pass = 0; pass < 2; pass++) {
        uint32_t from = pass ? S.first_data : S.hint, to = pass ? S.hint : S.nblocks;
        for (uint32_t b = from; b < to; b++)
            if (!bit(S.meta, b) && !bit(S.marks, b)) {
                set(S.marks, b);
                S.hint = b + 1;
                return b;
            }
    }
    return 0;
}

/* A free inode number for lost+found or the root's files; 0 if none. */
static uint32_t alloc_inode(void)
{
    for (uint32_t i = S.first_ino; i <= S.ninodes; i++)
        if (!IN_USE(S.info[i]))
            return i;
    return 0;
}

/* The disk block holding block n of a file: 0 for a hole or a pointer that
   is not usable. Uses S.mb. */
static uint32_t bmap(const struct ext2_inode *in, uint64_t n)
{
    if (n < EXT2_NDIR_BLOCKS)
        return usable(in->i_block[n]) ? in->i_block[n] : 0;
    n -= EXT2_NDIR_BLOCKS;
    for (int depth = 1; depth <= 3; depth++) {
        if (n >= span(depth)) {
            n -= span(depth);
            continue;
        }
        uint32_t b = in->i_block[EXT2_NDIR_BLOCKS + depth - 1];
        for (int d = depth - 1; d >= 0; d--) {
            if (!usable(b) || get(b, S.mb[d]) < 0)
                return 0;
            b = ((const uint32_t *)S.mb[d])[(n / span(d)) % S.ppb];
        }
        return usable(b) ? b : 0;
    }
    return 0;
}

/* Clear an inode: no links, deleted now. Its blocks are freed by pass 5. */
static void clear_inode(uint32_t ino, struct ext2_inode *in)
{
    in->i_links_count = 0;
    in->i_dtime = S.o->now ? S.o->now : 1;
    iput(ino, in);
    S.info[ino] = 0;
}

/* ------------------------------------------------------------------------ */
/* Pass 0: the superblock and the descriptors                               */
/* ------------------------------------------------------------------------ */

static int sb_ok(const struct ext2_super *s, uint32_t want_bs)
{
    if (s->s_magic != EXT2_MAGIC || s->s_log_block_size > 2 || s->s_rev_level > 1)
        return 0;
    uint32_t bs = EXT2_MIN_BLOCK_SIZE << s->s_log_block_size;
    if (want_bs && bs != want_bs)
        return 0;
    if (s->s_blocks_per_group == 0 || s->s_blocks_per_group > 8 * bs ||
        s->s_blocks_per_group % 8 || s->s_inodes_per_group == 0 ||
        s->s_inodes_per_group > 8 * bs || s->s_first_data_block != (bs == 1024 ? 1u : 0u) ||
        s->s_blocks_count <= s->s_first_data_block + 1 ||
        (uint64_t)s->s_blocks_count * bs > S.dev->bytes)
        return 0;
    uint32_t groups = (s->s_blocks_count - s->s_first_data_block + s->s_blocks_per_group - 1) /
                      s->s_blocks_per_group;
    if (s->s_inodes_count == 0 || s->s_inodes_count > (uint64_t)groups * s->s_inodes_per_group)
        return 0;
    if (s->s_rev_level >= 1) {
        uint32_t isz = s->s_inode_size;
        if (isz < EXT2_GOOD_OLD_INODE_SIZE || isz > bs || (isz & (isz - 1)) ||
            s->s_first_ino < EXT2_GOOD_OLD_FIRST_INO || s->s_first_ino > s->s_inodes_count)
            return 0;
    }
    return 1;
}

/* The geometry from S.sb. */
static void geometry(void)
{
    S.bs = EXT2_MIN_BLOCK_SIZE << S.sb.s_log_block_size;
    S.ppb = S.bs / 4;
    S.bpg = S.sb.s_blocks_per_group;
    S.ipg = S.sb.s_inodes_per_group;
    S.nblocks = S.sb.s_blocks_count;
    S.ninodes = S.sb.s_inodes_count;
    S.first_data = S.sb.s_first_data_block;
    S.groups = (S.nblocks - S.first_data + S.bpg - 1) / S.bpg;
    S.isz = S.sb.s_rev_level ? S.sb.s_inode_size : EXT2_GOOD_OLD_INODE_SIZE;
    S.first_ino = S.sb.s_rev_level ? S.sb.s_first_ino : EXT2_GOOD_OLD_FIRST_INO;
    S.gdt_blocks = (S.groups + S.bs / 32 - 1) / (S.bs / 32);
    S.itb = (uint32_t)(((uint64_t)S.ipg * S.isz + S.bs - 1) / S.bs);
    uint32_t ro = S.sb.s_rev_level ? S.sb.s_feature_ro_compat : 0;
    uint32_t in = S.sb.s_rev_level ? S.sb.s_feature_incompat : 0;
    uint32_t co = S.sb.s_rev_level ? S.sb.s_feature_compat : 0;
    S.sparse = (ro & EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER) != 0;
    S.filetype = (in & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0;
    S.resize = (co & EXT2_FEATURE_COMPAT_RESIZE_INODE) != 0;
    S.journal_ino = (co & EXT3_FEATURE_COMPAT_HAS_JOURNAL) ? S.sb.s_journal_inum : 0;
}

static int has_super(uint32_t g)
{
    return !S.sparse || ext2_group_has_super(g);
}

/* Read the descriptor table that follows block `sblock`; then the metadata
   map from it. 0 if every group's bitmaps and table are where they can be. */
static int load_gdt(uint32_t sblock)
{
    uint64_t len = (uint64_t)S.gdt_blocks * S.bs;
    if (S.gdt && S.gdt_len != len) {
        S.o->release(S.gdt, S.gdt_len);
        S.gdt = NULL;
    }
    if (!S.gdt) {
        S.gdt = S.o->alloc(len);
        S.gdt_len = len;
        if (!S.gdt) {
            S.fatal = 1;
            return -1;
        }
    }
    uint64_t mlen = ((uint64_t)S.nblocks + 7) / 8;
    if (S.meta && S.map_len != mlen) {
        S.o->release(S.meta, S.map_len);
        S.meta = NULL;
    }
    if (!S.meta) {
        S.meta = S.o->alloc(mlen);
        S.map_len = mlen;
        if (!S.meta) {
            S.fatal = 1;
            return -1;
        }
    }
    memset(S.meta, 0, mlen);
    for (uint32_t k = 0; k < S.gdt_blocks; k++)
        if (sblock + 1 + k >= S.nblocks ||
            S.dev->read(S.dev->ctx, (uint64_t)(sblock + 1 + k) * S.bs,
                        (uint8_t *)S.gdt + (uint64_t)k * S.bs, S.bs) < 0)
            return -1;
    uint32_t reserved = S.resize ? S.sb.s_reserved_gdt_blocks : 0;
    for (uint32_t g = 0; g < S.groups; g++) {
        uint32_t start = S.first_data + g * S.bpg;
        uint32_t count = S.nblocks - start < S.bpg ? S.nblocks - start : S.bpg;
        if (has_super(g)) {
            uint32_t n = 1 + S.gdt_blocks + reserved;
            if (n > count)
                return -1;
            for (uint32_t k = 0; k < n; k++)
                set(S.meta, start + k);
        }
        const struct ext2_group_desc *d = &S.gdt[g];
        uint32_t own[2] = { d->bg_block_bitmap, d->bg_inode_bitmap };
        for (int k = 0; k < 2; k++) {
            if (own[k] < S.first_data || own[k] >= S.nblocks || bit(S.meta, own[k]))
                return -1;
            set(S.meta, own[k]);
        }
        if (d->bg_inode_table < S.first_data || (uint64_t)d->bg_inode_table + S.itb > S.nblocks)
            return -1;
        for (uint32_t k = 0; k < S.itb; k++) {
            if (bit(S.meta, d->bg_inode_table + k))
                return -1;
            set(S.meta, d->bg_inode_table + k);
        }
    }
    return 0;
}

/* The superblock and descriptors: the primary's, else group 1's. 0, or -1
   with nothing usable. */
static int load_super(void)
{
    static uint8_t buf[EXT2_SUPER_SIZE];
    if (S.dev->read(S.dev->ctx, EXT2_SUPER_OFFSET, buf, EXT2_SUPER_SIZE) < 0) {
        say("cannot read the superblock");
        return -1;
    }
    memcpy(&S.sb, buf, sizeof S.sb);
    if (sb_ok(&S.sb, 0)) {
        geometry();
        if (load_gdt(S.first_data) == 0)
            return 0;
        if (S.fatal)
            return -1;
    }
    /* The backup: the first block of group 1, for each block size the
       volume could have (the primary's own, if it is readable). */
    uint32_t sizes[3] = { 1024, 2048, 4096 };
    for (int k = 0; k < 3; k++) {
        uint32_t bs = sizes[k];
        uint32_t first = bs == 1024 ? 1 : 0;
        uint64_t at = ((uint64_t)first + 8 * bs) * bs;
        if (at + EXT2_SUPER_SIZE > S.dev->bytes ||
            S.dev->read(S.dev->ctx, at, buf, EXT2_SUPER_SIZE) < 0)
            continue;
        memcpy(&S.sb, buf, sizeof S.sb);
        if (!sb_ok(&S.sb, bs) || S.sb.s_blocks_per_group != 8 * bs)
            continue;
        geometry();
        if (load_gdt(first + S.bpg) == 0) {
            S.from_backup = 1;
            return 0;
        }
        if (S.fatal)
            return -1;
    }
    say("no ext2 superblock, nor a backup of it in group 1");
    return -1;
}

/* ------------------------------------------------------------------------ */
/* Pass 1: inodes                                                           */
/* ------------------------------------------------------------------------ */

static int need_dup_maps(void)
{
    if (S.dup)
        return 0;
    S.dup = S.o->alloc(S.map_len);
    S.kept = S.o->alloc(S.map_len);
    if (!S.dup || !S.kept) {
        say("not enough memory for the map of blocks claimed twice");
        S.fatal = 1;
        return -1;
    }
    return 0;
}

/* One pointer of the inode S.cur at `depth` (0: a data block), mapping the
   file's blocks from lbase. 1 if *p was changed (cleared). A change in an
   indirect block waits for pass 1c: the block may be another file's data. */
static int walk_ptr(uint32_t *p, int depth, uint64_t lbase)
{
    uint32_t b = *p;
    if (b == 0 || S.fatal)
        return 0;
    if (!usable(b)) {
        if (problem(EXT2FSCK_BADPTR, "cleared", "inode %u: %s %u %s", S.cur,
                    depth ? "indirect block" : "block", b,
                    b >= S.nblocks || b < S.first_data ? "is outside the volume"
                                                       : "is one of the volume's own")) {
            *p = 0;
            return 1;
        }
        return 0;
    }
    if (bit(S.marks, b)) {
        if (need_dup_maps() < 0)
            return 0;
        set(S.dup, b);
    } else {
        set(S.marks, b);
    }
    S.cur_count++;
    if (depth == 0) {
        if ((int64_t)lbase > S.cur_last)
            S.cur_last = (int64_t)lbase;
        return 0;
    }
    uint8_t *buf = S.pb[depth];
    if (get(b, buf) < 0)
        return 0;
    uint32_t *q = (uint32_t *)buf;
    uint64_t sp = span(depth - 1);
    int changed = 0;
    for (uint32_t i = 0; i < S.ppb; i++)
        if (q[i])
            changed += walk_ptr(&q[i], depth - 1, lbase + i * sp);
    S.deferred += (uint32_t)changed;
    return 0;
}

/* Walk an inode's whole tree; 1 if the inode's own pointers changed. */
static int walk_inode(uint32_t ino, struct ext2_inode *in)
{
    S.cur = ino;
    S.cur_count = 0;
    S.cur_last = -1;
    int changed = 0;
    for (uint32_t i = 0; i < EXT2_NDIR_BLOCKS; i++)
        changed |= walk_ptr(&in->i_block[i], 0, i);
    uint64_t base = EXT2_NDIR_BLOCKS;
    for (int depth = 1; depth <= 3; depth++) {
        changed |= walk_ptr(&in->i_block[EXT2_NDIR_BLOCKS + depth - 1], depth, base);
        base += span(depth);
    }
    return changed;
}

/* The extended-attribute block: 1 if it is kept (and so counted). */
static int check_xattr(uint32_t ino, struct ext2_inode *in, int *dirty)
{
    uint32_t b = in->i_file_acl;
    if (b == 0)
        return 0;
    for (uint32_t k = 0; k < S.nxa; k++)
        if (S.xa[k].block == b) {
            S.xa[k].refs++;
            return 1;
        }
    const char *why = NULL;
    uint32_t magic = 0;
    if (!usable(b))
        why = "is not a block a file may have";
    else if (bit(S.marks, b) && S.nxa >= XA_MAX)
        return 1;                           /* past the table: taken as shared */
    else if (bit(S.marks, b))
        why = "is a file's block";
    else if (get(b, S.cbuf) < 0)
        return 0;
    else if (memcpy(&magic, S.cbuf, 4), magic != 0xEA020000u)
        why = "holds no attributes";
    if (why) {
        if (problem(EXT2FSCK_BADPTR, "cleared", "inode %u: its attribute block %u %s", ino, b, why)) {
            in->i_file_acl = 0;
            *dirty = 1;
        }
        return 0;
    }
    set(S.marks, b);
    if (S.nxa < XA_MAX) {
        S.xa[S.nxa].block = b;
        S.xa[S.nxa].refs = 1;
        S.nxa++;
    }
    return 1;
}

static void pass1_inode(uint32_t ino, struct ext2_inode *in)
{
    int dirty = 0;
    uint32_t type = in->i_mode & EXT2_S_IFMT;
    if (ino < S.first_ino && ino != EXT2_ROOT_INO) {
        S.info[ino] = F_RES;
        if (ino == RESIZE_INO && S.resize) {
            uint32_t b = in->i_block[EXT2_DIND_BLOCK];
            if (usable(b))
                set(S.marks, b);
        } else if (ino == 1 || (ino == S.journal_ino && S.journal_ino)) {
            S.info[ino] |= F_WALKED;
            if (walk_inode(ino, in))
                iput(ino, in);
        }
        return;
    }
    if (in->i_links_count == 0)
        return;                             /* free */
    uint8_t ft = ftype_of(in->i_mode);
    if (ino == EXT2_ROOT_INO && type != EXT2_S_IFDIR) {
        S.root_bad = 1;                     /* made again after pass 1 */
        return;
    }
    const char *bad = NULL;
    if (!ft)
        bad = "has no type";
    else if (in->i_flags & (EXT4_EXTENTS_FL | 0x10000000u))
        bad = "uses ext4's extents or inline data";
    else if (type == EXT2_S_IFDIR && !usable(in->i_block[0]))
        bad = "is a directory without its first block";
    if (bad) {
        if (problem(EXT2FSCK_BADINODE, "cleared", "inode %u %s", ino, bad))
            clear_inode(ino, in);
        else
            S.info[ino] = F_BAD;
        return;
    }
    if (in->i_dtime && problem(EXT2FSCK_DTIME, "fixed", "inode %u is in use but has a deletion time",
                               ino)) {
        in->i_dtime = 0;
        dirty = 1;
    }
    S.info[ino] = ft;
    if (ft == EXT2_FT_REG_FILE)
        S.st->files++;
    else if (ft == EXT2_FT_DIR)
        S.st->dirs++;
    else if (ft == EXT2_FT_SYMLINK)
        S.st->symlinks++;

    S.cur = ino;
    S.cur_count = 0;
    S.cur_last = -1;
    if (type == EXT2_S_IFREG || type == EXT2_S_IFDIR || (type == EXT2_S_IFLNK && !fast_link(in))) {
        S.info[ino] |= F_WALKED;
        dirty |= walk_inode(ino, in);
    }
    if (S.fatal)
        return;
    uint64_t count = S.cur_count;
    int64_t last = S.cur_last;
    count += (uint64_t)check_xattr(ino, in, &dirty);

    uint64_t want = count * (S.bs / 512);
    if (in->i_blocks != want &&
        problem(EXT2FSCK_IBLOCKS, "fixed", "inode %u: i_blocks is %u, it has %lu", ino,
                in->i_blocks, want)) {
        in->i_blocks = (uint32_t)want;
        dirty = 1;
    }
    uint64_t size = i_size(in), good = (uint64_t)(last + 1) * S.bs;
    int bad_size = 0;
    if (type == EXT2_S_IFDIR)
        bad_size = size % S.bs || size / S.bs != (uint64_t)(last + 1);
    else if (type == EXT2_S_IFREG)
        bad_size = last >= 0 && size < (uint64_t)last * S.bs;
    if (bad_size && problem(EXT2FSCK_BADSIZE, "fixed", "inode %u (%s): its size %lu does not cover "
                            "its blocks (%lu bytes)", ino, type_name(ft), size, good)) {
        set_size(in, good);
        dirty = 1;
    }
    if (dirty)
        iput(ino, in);
}

static void pass1(void)
{
    struct ext2_inode in;
    for (uint32_t ino = 1; ino <= S.ninodes && !S.fatal; ino++) {
        if (iget(ino, &in) < 0)
            return;
        pass1_inode(ino, &in);
    }
}

/* ------------------------------------------------------------------------ */
/* Pass 1b: blocks claimed twice                                            */
/* ------------------------------------------------------------------------ */

/* The first that has the block as data keeps it, the others get a copy. An
   indirect block is always copied: what is in it changes here and in pass
   1c, and the shared block must stay as it is for the others. */
static int copy_ptr(uint32_t *p, int depth)
{
    uint32_t b = *p;
    int changed = 0;
    if (!usable(b) || S.fatal)
        return 0;
    if (bit(S.dup, b)) {
        if (depth == 0 && !bit(S.kept, b)) {
            set(S.kept, b);
        } else if (problem(EXT2FSCK_DUP, "copied", "inode %u: block %u is claimed twice", S.cur, b)) {
            uint32_t nb = alloc_block();
            if (!nb || get(b, S.cbuf) < 0 || put(nb, S.cbuf) < 0) {
                not_fixed(1);
                set(S.kept, b);
                S.hold = 1;                 /* still shared: a fix in one harms the other */
                say("no free block to copy it to: nothing more is fixed in this run");
            } else {
                *p = b = nb;
                changed = 1;
            }
        }
    }
    if (depth == 0)
        return changed;
    uint8_t *buf = S.pb[depth];
    if (get(b, buf) < 0)
        return changed;
    uint32_t *q = (uint32_t *)buf;
    int inner = 0;
    for (uint32_t i = 0; i < S.ppb; i++)
        if (q[i])
            inner |= copy_ptr(&q[i], depth - 1);
    if (inner)
        put(b, buf);
    return changed;
}

/* Pass 1c: every indirect block has one owner now, so the bad pointers pass
   1 found in them (and counted) can be cleared. */
static int clear_ptr(uint32_t *p, int depth)
{
    uint32_t b = *p;
    if (b == 0 || S.fatal)
        return 0;
    if (!usable(b)) {
        *p = 0;
        return 1;
    }
    if (depth == 0)
        return 0;
    uint8_t *buf = S.pb[depth];
    if (get(b, buf) < 0)
        return 0;
    uint32_t *q = (uint32_t *)buf;
    int inner = 0;
    for (uint32_t i = 0; i < S.ppb; i++)
        inner |= clear_ptr(&q[i], depth - 1);
    if (inner)
        put(b, buf);
    return 0;
}

static void again(int (*visit)(uint32_t *, int))
{
    struct ext2_inode in;
    for (uint32_t ino = 1; ino <= S.ninodes && !S.fatal; ino++) {
        if (!(S.info[ino] & F_WALKED) || iget(ino, &in) < 0)
            continue;
        S.cur = ino;
        int changed = 0;
        for (uint32_t i = 0; i < EXT2_NDIR_BLOCKS; i++)
            changed |= visit(&in.i_block[i], 0);
        for (int depth = 1; depth <= 3; depth++)
            changed |= visit(&in.i_block[EXT2_NDIR_BLOCKS + depth - 1], depth);
        if (changed)
            iput(ino, &in);
    }
}

static void pass1b(void)
{
    if (S.dup) {
        for (uint32_t k = 0; k < S.nxa; k++)    /* attribute blocks stay their owners' */
            set(S.kept, S.xa[k].block);
        again(copy_ptr);
        for (uint64_t b = S.first_data; b < S.nblocks && !S.hold && !S.fatal; b++)
            if (bit(S.dup, b) && !bit(S.kept, b))
                clr(S.marks, b);                /* indirect blocks alone: all copied */
    }
    if (S.deferred && S.hold)
        not_fixed(S.deferred);
    else if (S.deferred && !S.fatal)
        again(clear_ptr);
}

/* ------------------------------------------------------------------------ */
/* Directories: entries                                                     */
/* ------------------------------------------------------------------------ */

static struct ext2_dirent *entry(uint8_t *blk, uint32_t off)
{
    return (struct ext2_dirent *)(blk + off);
}

static void entry_set(struct ext2_dirent *e, uint32_t ino, const char *name, uint32_t len,
                      uint8_t ft)
{
    e->inode = ino;
    e->name_len = (uint8_t)len;
    e->file_type = S.filetype ? ft : 0;
    memcpy(e->name, name, len);
}

/* A changed directory loses its index (dir_index): e2fsck -D rebuilds it. */
static void dir_changed(uint32_t dir)
{
    struct ext2_inode in;
    if (iget(dir, &in) == 0 && (in.i_flags & EXT2_INDEX_FL)) {
        in.i_flags &= ~(uint32_t)EXT2_INDEX_FL;
        iput(dir, &in);
    }
}

/* Count a name of ino (".." names count only for directories in use). */
static void link_add(uint32_t ino, int delta)
{
    if (ino < 1 || ino > S.ninodes || !IN_USE(S.info[ino]))
        return;
    if (delta > 0 && S.links[ino] < 0xFFFF)
        S.links[ino]++;
    else if (delta < 0 && S.links[ino] > 0)
        S.links[ino]--;
}

/* Put an entry for ino (type ft) into directory dir: into the slack of a
   block it has, else into a new block (a direct one). 0, or -1. */
static int dir_add(uint32_t dir, const char *name, uint32_t len, uint32_t ino, uint8_t ft)
{
    struct ext2_inode in;
    if (iget(dir, &in) < 0)
        return -1;
    uint32_t need = ext2_dirent_size(len);
    uint64_t nblk = i_size(&in) / S.bs;
    for (uint64_t k = 0; k < nblk; k++) {
        uint32_t b = bmap(&in, k);
        if (!b || get(b, S.dbuf) < 0)
            continue;
        for (uint32_t off = 0; off + 8 <= S.bs;) {
            struct ext2_dirent *e = entry(S.dbuf, off);
            if (e->rec_len < 8 || off + e->rec_len > S.bs)
                break;
            uint32_t used = e->inode ? ext2_dirent_size(e->name_len) : 0;
            if (e->rec_len >= used + need) {
                if (used) {
                    struct ext2_dirent *n = entry(S.dbuf, off + used);
                    n->rec_len = (uint16_t)(e->rec_len - used);
                    e->rec_len = (uint16_t)used;
                    e = n;
                }
                entry_set(e, ino, name, len, ft);
                if (put(b, S.dbuf) < 0)
                    return -1;
                dir_changed(dir);
                return 0;
            }
            off += e->rec_len;
        }
    }
    if (nblk >= EXT2_NDIR_BLOCKS)
        return -1;
    uint32_t nb = alloc_block();
    if (!nb)
        return -1;
    memset(S.dbuf, 0, S.bs);
    struct ext2_dirent *e = entry(S.dbuf, 0);
    e->rec_len = (uint16_t)S.bs;
    entry_set(e, ino, name, len, ft);
    if (put(nb, S.dbuf) < 0 || iget(dir, &in) < 0)
        return -1;
    in.i_block[nblk] = nb;
    set_size(&in, (nblk + 1) * S.bs);
    in.i_blocks += S.bs / 512;
    in.i_flags &= ~(uint32_t)EXT2_INDEX_FL;
    iput(dir, &in);
    return 0;
}

/* Drop the entry in dir that names ino (not "." or ".."). */
static void dir_drop(uint32_t dir, uint32_t ino)
{
    struct ext2_inode in;
    if (iget(dir, &in) < 0)
        return;
    uint64_t nblk = i_size(&in) / S.bs;
    for (uint64_t k = 0; k < nblk; k++) {
        uint32_t b = bmap(&in, k);
        if (!b || get(b, S.dbuf) < 0)
            continue;
        for (uint32_t off = 0; off + 8 <= S.bs;) {
            struct ext2_dirent *e = entry(S.dbuf, off);
            if (e->rec_len < 8 || off + e->rec_len > S.bs)
                break;
            int dots = e->name[0] == '.' && (e->name_len == 1 ||
                                             (e->name_len == 2 && e->name[1] == '.'));
            if (e->inode == ino && !dots) {
                e->inode = 0;
                put(b, S.dbuf);
                dir_changed(dir);
                link_add(ino, -1);
                return;
            }
            off += e->rec_len;
        }
    }
}

/* The inode named `name` in dir; 0 if none. */
static uint32_t dir_find(uint32_t dir, const char *name, uint32_t len)
{
    struct ext2_inode in;
    if (iget(dir, &in) < 0)
        return 0;
    uint64_t nblk = i_size(&in) / S.bs;
    for (uint64_t k = 0; k < nblk; k++) {
        uint32_t b = bmap(&in, k);
        if (!b || get(b, S.dbuf) < 0)
            continue;
        for (uint32_t off = 0; off + 8 <= S.bs;) {
            struct ext2_dirent *e = entry(S.dbuf, off);
            if (e->rec_len < 8 || off + e->rec_len > S.bs)
                break;
            if (e->inode && e->name_len == len && !memcmp(e->name, name, len))
                return e->inode;
            off += e->rec_len;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Pass 2: directories                                                      */
/* ------------------------------------------------------------------------ */

static int is_name(const struct ext2_dirent *e, const char *s, uint32_t len)
{
    return e->name_len == len && !memcmp(e->name, s, len);
}

/* Block k of directory dir, in S.dbuf. 1 if it changed. */
static int pass2_block(uint32_t dir, uint64_t k)
{
    int changed = 0;
    uint32_t off = 0;
    int nth = 0;                            /* entries seen in block 0 */
    while (off < S.bs) {
        struct ext2_dirent *e = entry(S.dbuf, off);
        uint32_t rl = off + 8 <= S.bs ? e->rec_len : 0;
        if (off + 8 > S.bs || rl < 8 || rl % 4 || off + rl > S.bs ||
            (e->inode && (e->name_len == 0 || ext2_dirent_size(e->name_len) > rl))) {
            if (!problem(EXT2FSCK_DIRENT, "the rest of the block emptied", "directory %u, block "
                         "%lu: a broken entry at byte %u", dir, k, off))
                return changed;
            e->inode = 0;
            e->rec_len = (uint16_t)(S.bs - off);
            e->name_len = 0;
            e->file_type = 0;
            changed = 1;
            continue;                       /* now an empty entry; look at it again */
        }
        if (k == 0 && nth == 0) {           /* "." */
            if (e->inode != dir || !is_name(e, ".", 1)) {
                if (rl < 12 || !problem(EXT2FSCK_DOTS, "fixed", "directory %u has no \".\"", dir)) {
                    nth++;
                    off += rl;
                    continue;
                }
                entry_set(e, dir, ".", 1, EXT2_FT_DIR);
                changed = 1;
            }
            if (rl >= 24 && problem(EXT2FSCK_DOTS, "split", "directory %u: its \".\" entry takes "
                                    "%u bytes", dir, rl)) {
                e->rec_len = 12;
                struct ext2_dirent *n = entry(S.dbuf, off + 12);
                n->inode = 0;
                n->rec_len = (uint16_t)(rl - 12);
                n->name_len = 0;
                n->file_type = 0;
                rl = 12;
                changed = 1;
            }
            if (S.filetype && e->file_type != EXT2_FT_DIR &&
                problem(EXT2FSCK_FILETYPE, "fixed", "directory %u: \".\" has the wrong type", dir)) {
                e->file_type = EXT2_FT_DIR;
                changed = 1;
            }
            link_add(dir, 1);
            nth++;
            off += rl;
            continue;
        }
        if (k == 0 && nth == 1) {           /* ".." */
            nth++;
            if (!is_name(e, "..", 2)) {
                if (rl < 12 || !problem(EXT2FSCK_DOTS, "fixed", "directory %u has no \"..\"", dir)) {
                    off += rl;
                    continue;
                }
                entry_set(e, 0, "..", 2, EXT2_FT_DIR);      /* pass 3 sets the inode */
                S.info[dir] |= F_DOTDOT;
                changed = 1;
            }
            if (S.filetype && e->file_type != EXT2_FT_DIR &&
                problem(EXT2FSCK_FILETYPE, "fixed", "directory %u: \"..\" has the wrong type", dir)) {
                e->file_type = EXT2_FT_DIR;
                changed = 1;
            }
            if (e->inode >= 1 && e->inode <= S.ninodes &&
                (S.info[e->inode] & FT_MASK) == EXT2_FT_DIR)
                link_add(e->inode, 1);
            off += rl;
            continue;
        }
        nth++;
        uint32_t t = e->inode;
        if (t == 0) {
            off += rl;
            continue;
        }
        if (is_name(e, ".", 1) || is_name(e, "..", 2)) {
            if (problem(EXT2FSCK_BADNAME, "removed", "directory %u: a second \"%s\" entry", dir,
                        e->name_len == 1 ? "." : "..")) {
                e->inode = 0;
                changed = 1;
            }
            off += rl;
            continue;
        }
        int odd = 0;
        for (uint32_t i = 0; i < e->name_len; i++)
            odd |= e->name[i] == '/' || e->name[i] == '\0';
        if (odd && problem(EXT2FSCK_BADNAME, "'/' and 0 bytes made '.'", "directory %u: entry at "
                           "byte %u has '/' or a 0 byte in its name", dir, off)) {
            for (uint32_t i = 0; i < e->name_len; i++)
                if (e->name[i] == '/' || e->name[i] == '\0')
                    e->name[i] = '.';
            changed = 1;
        }
        int bad = t > S.ninodes || (t < S.first_ino && t != EXT2_ROOT_INO) || !IN_USE(S.info[t]);
        if (bad) {
            if (problem(EXT2FSCK_DANGLING, "removed", "directory %u: an entry names inode %u, "
                        "which is %s", dir, t, t > S.ninodes ? "past the last inode"
                        : t < S.first_ino ? "reserved" : "free")) {
                e->inode = 0;
                changed = 1;
            }
            off += rl;
            continue;
        }
        uint8_t ft = S.info[t] & FT_MASK;
        if (ft == EXT2_FT_DIR) {
            if (S.parent[t]) {
                if (problem(EXT2FSCK_DIRLINK, "removed", "directory %u: an entry names directory "
                            "%u, which %u names already", dir, t, S.parent[t])) {
                    e->inode = 0;
                    changed = 1;
                    off += rl;
                    continue;
                }
            } else {
                S.parent[t] = dir;
            }
        }
        uint8_t want = S.filetype ? ft : 0;        /* 0 for an inode left bad */
        if ((ft || !S.filetype) && e->file_type != want) {
            if (problem(EXT2FSCK_FILETYPE, "fixed", "directory %u: the entry for inode %u has "
                        "type %u, not %u", dir, t, e->file_type, want)) {
                e->file_type = want;
                changed = 1;
            }
        }
        link_add(t, 1);
        off += rl;
    }
    return changed;
}

static void pass2(void)
{
    struct ext2_inode in;
    S.parent[EXT2_ROOT_INO] = EXT2_ROOT_INO;
    for (uint32_t d = 1; d <= S.ninodes && !S.fatal; d++) {
        if ((S.info[d] & (FT_MASK | F_BAD)) != EXT2_FT_DIR || iget(d, &in) < 0)
            continue;
        uint64_t nblk = i_size(&in) / S.bs;
        int changed = 0;
        for (uint64_t k = 0; k < nblk && !S.fatal; k++) {
            uint32_t b = bmap(&in, k);
            if (!b || get(b, S.dbuf) < 0)
                continue;
            if (pass2_block(d, k)) {
                put(b, S.dbuf);
                changed = 1;
            }
        }
        if (changed)
            dir_changed(d);
    }
}

/* ------------------------------------------------------------------------ */
/* Pass 3: connectivity                                                     */
/* ------------------------------------------------------------------------ */

/* Set dir's ".." to `to`, counting the names. quiet: part of another fix. */
static void set_dotdot(uint32_t dir, uint32_t to, int quiet)
{
    struct ext2_inode in;
    uint32_t b;
    if (iget(dir, &in) < 0 || !(b = bmap(&in, 0)) || get(b, S.dbuf) < 0)
        return;
    struct ext2_dirent *d = entry(S.dbuf, 0);
    uint32_t r0 = d->rec_len;
    if (r0 < 12 || r0 + 12 > S.bs)
        return;
    struct ext2_dirent *e = entry(S.dbuf, r0);
    if (!is_name(e, "..", 2) || e->inode == to)
        return;
    if (!quiet && !(S.info[dir] & F_DOTDOT) &&
        !problem(EXT2FSCK_DOTS, "fixed", "directory %u: \"..\" names %u, not its parent %u", dir,
                 e->inode, to))
        return;
    if (!S.writable || S.hold)              /* a quiet change needs the fix it is part of */
        return;
    if (e->inode >= 1 && e->inode <= S.ninodes && (S.info[e->inode] & FT_MASK) == EXT2_FT_DIR)
        link_add(e->inode, -1);
    e->inode = to;
    link_add(to, 1);
    put(b, S.dbuf);
    dir_changed(dir);
}

/* /lost+found, made if it is missing; 0 if there is none to be had. */
static uint32_t lost_found(void)
{
    if (S.lf)
        return S.lf;
    if ((S.info[EXT2_ROOT_INO] & FT_MASK) != EXT2_FT_DIR)
        return 0;
    uint32_t lf = dir_find(EXT2_ROOT_INO, "lost+found", 10);
    if (lf) {
        if (lf <= S.ninodes && (S.info[lf] & (FT_MASK | F_BAD)) == EXT2_FT_DIR)
            return S.lf = lf;
        say("/lost+found is not a directory");
        return 0;
    }
    uint32_t ino = alloc_inode(), b = alloc_block();
    if (!ino || !b)
        return 0;
    memset(S.dbuf, 0, S.bs);
    struct ext2_dirent *e = entry(S.dbuf, 0);
    e->rec_len = 12;
    entry_set(e, ino, ".", 1, EXT2_FT_DIR);
    e = entry(S.dbuf, 12);
    e->rec_len = (uint16_t)(S.bs - 12);
    entry_set(e, EXT2_ROOT_INO, "..", 2, EXT2_FT_DIR);
    if (put(b, S.dbuf) < 0)
        return 0;
    struct ext2_inode in;
    memset(&in, 0, sizeof in);
    in.i_mode = EXT2_S_IFDIR | 0700;
    in.i_links_count = 2;
    in.i_size = S.bs;
    in.i_blocks = S.bs / 512;
    in.i_block[0] = b;
    in.i_atime = in.i_ctime = in.i_mtime = S.o->now;
    iput(ino, &in);
    S.info[ino] = EXT2_FT_DIR | F_WALKED | F_REACH;
    S.parent[ino] = EXT2_ROOT_INO;
    S.st->dirs++;
    link_add(ino, 1);                       /* "." */
    link_add(EXT2_ROOT_INO, 1);             /* its ".." */
    if (dir_add(EXT2_ROOT_INO, "lost+found", 10, ino, EXT2_FT_DIR) < 0)
        return 0;
    link_add(ino, 1);
    say("made /lost+found (inode %u)", ino);
    return S.lf = ino;
}

/* Give ino a name in /lost+found: "#<ino>". 0, or -1. */
static int attach(uint32_t ino)
{
    uint32_t lf = lost_found();
    if (!lf)
        return -1;
    char name[16] = "#";
    uint32_t len = 1 + put_num(name + 1, sizeof name - 2, ino);
    uint8_t ft = S.info[ino] & FT_MASK;
    if (dir_add(lf, name, len, ino, ft) < 0)
        return -1;
    link_add(ino, 1);
    if (ft == EXT2_FT_DIR) {
        S.parent[ino] = lf;
        set_dotdot(ino, lf, 1);
    }
    return 0;
}

/* The root, made again: an empty directory. */
static void remake_root(void)
{
    uint32_t b = alloc_block();
    if (!b) {
        not_fixed(1);
        S.hold = 1;
        return;
    }
    memset(S.dbuf, 0, S.bs);
    struct ext2_dirent *e = entry(S.dbuf, 0);
    e->rec_len = 12;
    entry_set(e, EXT2_ROOT_INO, ".", 1, EXT2_FT_DIR);
    e = entry(S.dbuf, 12);
    e->rec_len = (uint16_t)(S.bs - 12);
    entry_set(e, EXT2_ROOT_INO, "..", 2, EXT2_FT_DIR);
    put(b, S.dbuf);
    struct ext2_inode in;
    memset(&in, 0, sizeof in);
    in.i_mode = EXT2_S_IFDIR | 0755;
    in.i_links_count = 2;
    in.i_size = S.bs;
    in.i_blocks = S.bs / 512;
    in.i_block[0] = b;
    in.i_atime = in.i_ctime = in.i_mtime = S.o->now;
    iput(EXT2_ROOT_INO, &in);
    S.info[EXT2_ROOT_INO] = EXT2_FT_DIR | F_WALKED;
    S.st->dirs++;
}

static void mark_reached(uint32_t d)
{
    while (d && !(S.info[d] & F_REACH)) {
        S.info[d] |= F_REACH;
        d = S.parent[d];
    }
}

static void pass3(void)
{
    if ((S.info[EXT2_ROOT_INO] & FT_MASK) == EXT2_FT_DIR)
        S.info[EXT2_ROOT_INO] |= F_REACH;
    for (uint32_t d = 1; d <= S.ninodes && !S.fatal; d++) {
        if ((S.info[d] & (FT_MASK | F_BAD)) != EXT2_FT_DIR || (S.info[d] & F_REACH))
            continue;
        /* Climb: the root (or a reached directory) above, or a top that
           has no name, or a loop. */
        uint32_t x = d, steps = 0;
        while (!(S.info[x] & F_REACH) && S.parent[x] && steps <= S.st->dirs) {
            x = S.parent[x];
            steps++;
        }
        if (S.info[x] & F_REACH) {
            mark_reached(d);
            continue;
        }
        uint32_t was = S.parent[x];
        int fix = was ? problem(EXT2FSCK_ORPHAN, "moved to /lost+found", "directory %u is in a "
                                "loop of directories (named in %u)", x, was)
                      : problem(EXT2FSCK_ORPHAN, "moved to /lost+found", "directory %u has no name",
                                x);
        if (fix) {
            if (was)
                dir_drop(was, x);
            S.parent[x] = 0;
            if (attach(x) < 0) {
                not_fixed(1);
                say("no room in /lost+found");
            }
        }
        /* Fixed or not, the climb ends here from now on. */
        S.info[x] |= F_REACH;
        mark_reached(d);
    }
    /* Every ".." names the directory naming it. */
    for (uint32_t d = 1; d <= S.ninodes && !S.fatal; d++)
        if ((S.info[d] & (FT_MASK | F_BAD)) == EXT2_FT_DIR) {
            uint32_t want = d == EXT2_ROOT_INO ? EXT2_ROOT_INO : S.parent[d];
            if (want)
                set_dotdot(d, want, 0);
        }
}

/* ------------------------------------------------------------------------ */
/* Pass 4: link counts                                                      */
/* ------------------------------------------------------------------------ */

static void pass4(void)
{
    struct ext2_inode in;
    for (uint32_t ino = EXT2_ROOT_INO; ino <= S.ninodes && !S.fatal; ino++) {
        uint8_t i = S.info[ino];
        if (!(i & FT_MASK) || (i & (F_RES | F_BAD)) || iget(ino, &in) < 0)
            continue;
        uint8_t ft = i & FT_MASK;
        if (S.links[ino] == 0 && ft != EXT2_FT_DIR) {
            if (ft == EXT2_FT_REG_FILE && in.i_blocks == 0 && i_size(&in) == 0) {
                if (problem(EXT2FSCK_ORPHAN, "cleared", "inode %u, an empty file, has no name",
                            ino)) {
                    clear_inode(ino, &in);
                    S.st->files--;
                }
                continue;
            }
            if (problem(EXT2FSCK_ORPHAN, "moved to /lost+found", "inode %u, %s of %lu bytes, has "
                        "no name", ino, type_name(ft), i_size(&in))) {
                if (attach(ino) < 0) {
                    not_fixed(1);
                    say("no room in /lost+found");
                }
                if (iget(ino, &in) < 0)
                    continue;
            }
        }
        uint32_t want = S.links[ino];
        if (want && in.i_links_count != want &&
            problem(EXT2FSCK_LINKS, "fixed", "inode %u has %u links, counted %u", ino,
                    in.i_links_count, want)) {
            in.i_links_count = (uint16_t)want;
            iput(ino, &in);
        }
    }
    /* Attribute blocks: their reference counts. */
    for (uint32_t k = 0; k < S.nxa && !S.fatal; k++) {
        uint32_t refs;
        if (get(S.xa[k].block, S.cbuf) < 0)
            return;
        memcpy(&refs, S.cbuf + 4, 4);
        if (refs != S.xa[k].refs &&
            problem(EXT2FSCK_XATTR, "fixed", "attribute block %u: %u references, counted %u",
                    S.xa[k].block, refs, S.xa[k].refs)) {
            memcpy(S.cbuf + 4, &S.xa[k].refs, 4);
            put(S.xa[k].block, S.cbuf);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Pass 5: bitmaps and counts                                               */
/* ------------------------------------------------------------------------ */

static int block_used(uint32_t b) { return bit(S.meta, b) || bit(S.marks, b); }

static int inode_used(uint32_t ino)
{
    return ino < S.first_ino || IN_USE(S.info[ino]);
}

/* The block bitmap of group g against what is used: the differences
   (marked used but unused; used but marked free; padding not set), and
   with fix, the bitmap rewritten. Returns the group's used blocks. */
static uint32_t block_bits(uint32_t g, uint32_t diff[3], int fix)
{
    uint32_t start = S.first_data + g * S.bpg;
    uint32_t count = S.nblocks - start < S.bpg ? S.nblocks - start : S.bpg, used = 0;
    if (get(S.gdt[g].bg_block_bitmap, S.cbuf) < 0)
        return 0;
    int changed = 0;
    for (uint32_t i = 0; i < S.bpg; i++) {
        int want = i < count ? block_used(start + i) : 1;
        int have = bit(S.cbuf, i);
        used += i < count && want;
        if (want == have)
            continue;
        diff[i >= count ? 2 : have ? 0 : 1]++;
        if (fix) {
            if (want)
                set(S.cbuf, i);
            else
                clr(S.cbuf, i);
            changed = 1;
        }
    }
    if (changed)
        put(S.gdt[g].bg_block_bitmap, S.cbuf);
    return used;
}

static uint32_t inode_bits(uint32_t g, uint32_t diff[2], int fix, uint32_t *dirs)
{
    uint32_t used = 0;
    *dirs = 0;
    if (get(S.gdt[g].bg_inode_bitmap, S.cbuf) < 0)
        return 0;
    int changed = 0;
    for (uint32_t i = 0; i < S.ipg; i++) {
        uint32_t ino = g * S.ipg + i + 1;
        if (ino > S.ninodes)
            break;
        int want = inode_used(ino), have = bit(S.cbuf, i);
        used += want;
        *dirs += (S.info[ino] & FT_MASK) == EXT2_FT_DIR;
        if (want == have)
            continue;
        diff[have ? 0 : 1]++;
        if (fix) {
            if (want)
                set(S.cbuf, i);
            else
                clr(S.cbuf, i);
            changed = 1;
        }
    }
    if (changed)
        put(S.gdt[g].bg_inode_bitmap, S.cbuf);
    return used;
}

static void pass5(void)
{
    uint32_t bd[3] = { 0, 0, 0 }, id[2] = { 0, 0 }, dirs;
    for (uint32_t g = 0; g < S.groups && !S.fatal; g++) {
        block_bits(g, bd, 0);
        inode_bits(g, id, 0, &dirs);
    }
    if (S.fatal)
        return;
    int fix_b = 0, fix_i = 0;
    if (bd[0] + bd[1] + bd[2])
        fix_b = problem_n(EXT2FSCK_BITMAP, bd[0] + bd[1] + bd[2], "fixed", "block bitmap: %u "
                          "block(s) marked used that nothing uses, %u in use but marked free%s",
                          bd[0], bd[1], bd[2] ? ", padding not set" : "");
    if (id[0] + id[1])
        fix_i = problem_n(EXT2FSCK_IBITMAP, id[0] + id[1], "fixed", "inode bitmap: %u inode(s) "
                          "marked used that are free, %u in use but marked free", id[0], id[1]);
    uint64_t free_b = 0, free_i = 0;
    for (uint32_t g = 0; g < S.groups && !S.fatal; g++) {
        uint32_t start = S.first_data + g * S.bpg;
        uint32_t count = S.nblocks - start < S.bpg ? S.nblocks - start : S.bpg;
        uint32_t ipg = S.ninodes - g * S.ipg < S.ipg ? S.ninodes - g * S.ipg : S.ipg;
        uint32_t d3[3] = { 0, 0, 0 }, d2[2] = { 0, 0 };
        uint32_t fb = count - block_bits(g, d3, fix_b);
        uint32_t fi = ipg - inode_bits(g, d2, fix_i, &dirs);
        free_b += fb;
        free_i += fi;
        struct ext2_group_desc *d = &S.gdt[g];
        if ((d->bg_free_blocks_count != fb || d->bg_free_inodes_count != fi ||
             d->bg_used_dirs_count != dirs) &&
            problem(EXT2FSCK_GROUPS, "fixed", "group %u: %u free blocks, %u free inodes, %u "
                    "directories; counted %u, %u, %u", g, d->bg_free_blocks_count,
                    d->bg_free_inodes_count, d->bg_used_dirs_count, fb, fi, dirs)) {
            d->bg_free_blocks_count = (uint16_t)fb;
            d->bg_free_inodes_count = (uint16_t)fi;
            d->bg_used_dirs_count = (uint16_t)dirs;
            S.gdt_dirty = 1;
        }
    }
    if (S.fatal)
        return;
    if ((S.sb.s_free_blocks_count != free_b || S.sb.s_free_inodes_count != free_i) &&
        problem(EXT2FSCK_COUNTS, "fixed", "free counts: %u blocks and %u inodes, counted %lu and "
                "%lu", S.sb.s_free_blocks_count, S.sb.s_free_inodes_count, free_b, free_i)) {
        S.sb.s_free_blocks_count = (uint32_t)free_b;
        S.sb.s_free_inodes_count = (uint32_t)free_i;
    }
    S.st->blocks_used = S.nblocks - (uint32_t)free_b;
    S.st->inodes_used = S.ninodes - (uint32_t)free_i;
}

/* ------------------------------------------------------------------------ */
/* The check                                                                */
/* ------------------------------------------------------------------------ */

static void *take(uint64_t bytes, uint64_t *len)
{
    *len = bytes;
    void *p = S.o->alloc(bytes);
    if (!p) {
        say("not enough memory to check it (%lu bytes)", bytes);
        S.fatal = 1;
    }
    return p;
}

static void give_back(void)
{
    void **ptrs[] = { (void **)&S.gdt, (void **)&S.meta, (void **)&S.marks, (void **)&S.dup,
                      (void **)&S.kept, (void **)&S.info, (void **)&S.parent, (void **)&S.links,
                      (void **)&S.xa };
    uint64_t lens[] = { S.gdt_len, S.map_len, S.map_len, S.map_len, S.map_len, S.info_len,
                        S.parent_len, S.links_len, S.xa_len };
    for (uint32_t k = 0; k < sizeof lens / sizeof lens[0]; k++)
        if (*ptrs[k]) {
            S.o->release(*ptrs[k], lens[k]);
            *ptrs[k] = NULL;
        }
}

/* The superblock (and descriptors) to the disk: the end of the check. */
static void finish(void)
{
    if (!S.writable || (S.from_backup && S.hold))   /* a damaged primary stays as it is */
        return;
    if (S.gdt_dirty || S.from_backup)
        for (uint32_t k = 0; k < S.gdt_blocks; k++)
            put(S.first_data + 1 + k, (uint8_t *)S.gdt + (uint64_t)k * S.bs);
    if (S.st->left) {
        S.sb.s_state = (uint16_t)((S.sb.s_state & ~EXT2_VALID_FS) | EXT2_ERROR_FS);
    } else {
        S.sb.s_state = EXT2_VALID_FS;
        S.sb.s_mnt_count = 0;
        if (S.o->now)
            S.sb.s_lastcheck = S.o->now;
    }
    if (S.o->now)
        S.sb.s_wtime = S.o->now;
    S.sb.s_block_group_nr = 0;
    if (S.dev->write(S.dev->ctx, EXT2_SUPER_OFFSET, &S.sb, EXT2_SUPER_SIZE) < 0) {
        say("cannot write the superblock");
        S.fatal = 1;
    }
}

const char *ext2fsck_kind_name(enum ext2fsck_kind k)
{
    return (unsigned)k < EXT2FSCK_KINDS ? kind_names[k] : "?";
}

int ext2fsck(const struct ext2fsck_dev *dev, const struct ext2fsck_opts *opts,
             struct ext2fsck_stats *st)
{
    memset(&S, 0, sizeof S);
    memset(st, 0, sizeof *st);
    S.dev = dev;
    S.o = opts;
    S.st = st;
    S.iblk = -1;
    S.writable = opts->mode != EXT2FSCK_CHECK;
    if (load_super() < 0) {
        give_back();
        return EXT2FSCK_EXIT_ERROR;
    }
    st->block_count = S.nblocks;
    st->inode_count = S.ninodes;

    /* Features: the ones ext2fs knows, as it decides. */
    uint32_t incompat = S.sb.s_rev_level ? S.sb.s_feature_incompat : 0;
    uint32_t ro = S.sb.s_rev_level ? S.sb.s_feature_ro_compat : 0;
    uint32_t unknown = incompat & ~(uint32_t)EXT2_INCOMPAT_SUPPORTED;
    if (unknown) {
        say("it needs features this checker does not have (incompat %u%s): not checked", unknown,
            unknown & EXT3_FEATURE_INCOMPAT_RECOVER ? ", an ext3 journal to replay: Linux's "
            "e2fsck replays it" : unknown & EXT4_FEATURE_INCOMPAT_EXTENTS ? ", ext4" : "");
        give_back();
        return EXT2FSCK_EXIT_ERROR;
    }
    if ((ro & ~(uint32_t)EXT2_RO_COMPAT_SUPPORTED) && S.writable) {
        say("it has features this checker can read but not write: checked, not repaired");
        S.writable = 0;
    }

    if (S.from_backup &&
        !problem(EXT2FSCK_SUPER, "written again from the backup", "the primary superblock or "
                 "group descriptors are damaged"))
        S.hold = 1;
    int clean = (S.sb.s_state & EXT2_VALID_FS) && !(S.sb.s_state & EXT2_ERROR_FS);
    int too_often = S.sb.s_max_mnt_count > 0 && S.sb.s_mnt_count >= (uint16_t)S.sb.s_max_mnt_count;
    int too_long = S.sb.s_checkinterval && opts->now &&
                   opts->now >= (uint64_t)S.sb.s_lastcheck + S.sb.s_checkinterval;
    if (clean && !opts->force && !S.from_backup && !too_often && !too_long) {
        st->skipped = 1;
        st->blocks_used = S.nblocks - S.sb.s_free_blocks_count;
        st->inodes_used = S.ninodes - S.sb.s_free_inodes_count;
        give_back();
        return EXT2FSCK_EXIT_CLEAN;
    }
    if (!(S.sb.s_state & EXT2_VALID_FS))
        say("it was not left clean: its server stopped in the middle");
    else if (S.sb.s_state & EXT2_ERROR_FS)
        say("a check left errors on it last time");
    else if (too_often)
        say("mounted %u times without a check", (uint32_t)S.sb.s_mnt_count);
    else if (too_long)
        say("its last check is too long ago");

    S.info = take((uint64_t)S.ninodes + 1, &S.info_len);
    if (S.info)
        S.parent = take(((uint64_t)S.ninodes + 1) * 4, &S.parent_len);
    if (S.parent)
        S.links = take(((uint64_t)S.ninodes + 1) * 2, &S.links_len);
    if (S.links)
        S.marks = take(S.map_len, &S.map_len);
    if (S.marks)
        S.xa = take((uint64_t)XA_MAX * sizeof(struct xa), &S.xa_len);
    S.hint = S.first_data;

    if (!S.fatal)
        pass1();
    if (!S.fatal)
        pass1b();
    if (!S.fatal && S.root_bad) {
        if (problem(EXT2FSCK_ROOT, "made again (what it held goes to /lost+found)",
                    "the root inode is not a directory"))
            remake_root();
        else
            S.hold = 1;
    }
    if (!S.fatal)
        pass2();
    if (!S.fatal)
        pass3();
    if (!S.fatal)
        pass4();
    if (!S.fatal)
        pass5();
    if (!S.fatal)
        finish();
    give_back();
    if (S.fatal)
        return EXT2FSCK_EXIT_ERROR;
    if (st->left)
        return EXT2FSCK_EXIT_LEFT;
    return st->problems ? EXT2FSCK_EXIT_FIXED : EXT2FSCK_EXIT_CLEAN;
}
