/*
 * ext2fs - the ext2 filesystem server.
 *
 *   ext2fs <device> <name>        e.g. ext2fs part2 ext2t
 *
 * Serves the ext2 volume on block device <device> under the registered name
 * <name>, with the same file protocol as the RatFS server (rat/fs.h), and
 * mounts itself at /mnt/<label>, /mnt/<uuid> or /mnt/<device>
 * (lib/automount.c). The on-disk format is in lib/ext2/ext2.h.
 *
 * What it takes: ext2 revision 0 or 1 with 1, 2 or 4 KiB blocks and the
 * features filetype, sparse_super and large_file. Others:
 *
 *   INCOMPAT ones (ext3 with a journal to replay, ext4's extents, 64bit,
 *   ...): not served at all; reading them as ext2 would be wrong.
 *   RO_COMPAT ones it does not know: served read-only (RAT_EROFS).
 *   COMPAT ones (dir_index, ext_attr, resize_inode, an ext3 journal that
 *   is clean): served. A directory index is read as the plain directory it
 *   also is; changing an indexed directory drops its index flag (as old
 *   ext2 drivers do), and e2fsck -D can index it again.
 *
 * Writing. Every request is finished on the disk before it is answered:
 * the blocks a request changes collect in the block cache and are written
 * when it is done (superblock and group descriptors too), so the protocol's
 * promise holds -- what a write returned for is on the disk. There is no
 * journal: a crash in the middle of a request can leave what fsck.ext2 -p
 * (or e2fsck) fixes: a leaked block, a count, an inode without a name. For
 * that the blocks go out in order (flush): new blocks, then inodes and
 * bitmaps, then the directories that name them. New blocks and inodes come
 * from the bitmaps, an inode near its parent's group, blocks near their
 * inode's.
 *
 * The clean flag. The superblock's "valid" state is cleared before the
 * first change and set again after 2 seconds without requests, so a volume
 * that was idle when the machine stopped is clean for fsck.ext2, e2fsck and
 * Linux. A volume that came unclean stays so: only a checker may call it
 * clean (at boot, fsck.ext2 -p runs before ext2fs: launch.list).
 *
 * The server claims its device (BLOCK_CLAIM): while it runs, nobody else
 * writes to it, and fsck.ext2 can only check it with -n.
 *
 * Access times are never updated (as mount -o noatime).
 *
 * Like the RatFS server: one request at a time, no threads, static buffers
 * (a native program has a 16 KiB stack), permissions from the caller's uid
 * and gid as the kernel reports them, handles per process.
 */

#include "rat.h"
#include "automount.h"
#include "ext2/ext2.h"
#include <rat/block.h>
#include <rat/fs.h>
#include <rat/mount.h>
#include "wallclock.h"

#define MAX_GROUPS   524288         /* all that 32-bit block numbers reach (1 KiB blocks) */
#define CACHE_BLOCKS 64             /* 256 KiB of blocks at 4 KiB */
#define SYMLOOP_MAX  25
#define CLEAN_AFTER_MS 2000         /* idle this long: mark the volume clean */
#define EXT2_XATTR_MAGIC 0xEA020000u

/* ------------------------------------------------------------------------ */
/* The block device                                                         */
/* ------------------------------------------------------------------------ */

static int64_t dev;
static uint64_t dev_sectors;
static char served_device[RAT_NAME_MAX];    /* FS_STATFS names it */
static char mount_at[MOUNT_POINT_MAX];      /* where automount put us; "" if nowhere */
static int stopping;                        /* FS_SHUTDOWN answered: end after the reply */

int64_t fs_umount(const char *at);          /* lib/fs.c */

static int dev_read(uint64_t first, uint32_t count, void *buf)
{
    struct block_request rq = { .op = BLOCK_READ, .count = count, .first = first };
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    int64_t n = sys_call((uint64_t)dev, &rq, sizeof rq, rep, sizeof rep);
    struct block_reply *rp = (struct block_reply *)rep;
    if (n < (int64_t)(sizeof(*rp) + (uint64_t)count * BLOCK_SIZE) || rp->status < 0)
        return RAT_EIO;
    memcpy(buf, rp + 1, (uint64_t)count * BLOCK_SIZE);
    return 0;
}

static int dev_write(uint64_t first, uint32_t count, const void *buf)
{
    static uint8_t req[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    *rq = (struct block_request){ .op = BLOCK_WRITE, .count = count, .first = first };
    memcpy(rq + 1, buf, (uint64_t)count * BLOCK_SIZE);
    struct block_reply rp;
    int64_t n = sys_call((uint64_t)dev, req, sizeof(*rq) + (uint64_t)count * BLOCK_SIZE,
                         &rp, sizeof rp);
    return n < (int64_t)sizeof rp || rp.status < 0 ? RAT_EIO : 0;
}

/* ------------------------------------------------------------------------ */
/* The volume                                                               */
/* ------------------------------------------------------------------------ */

static struct ext2_super sb;
static uint32_t bs;                 /* block size */
static uint32_t ppb;                /* block numbers per block */
static uint32_t groups;
static uint32_t inode_size;
static uint32_t first_ino;          /* the first inode files may have */
static int read_only;
static const char *ro_reason;       /* why, for the log */
static struct ext2_group_desc *gdt;  /* groups of them */

static int sb_dirty;                            /* write the superblock */
static uint8_t gdt_dirty[MAX_GROUPS / 32 / 8 + 1];  /* write descriptor block k */
static int marked_unclean;          /* the disk says "not valid" because of us */
static int was_clean;               /* it was valid when we mounted it */
static int io_error;                /* a write failed: say so once */

/* The block cache. A block changed by a request is marked dirty and written
   when the request is done (flush), or earlier if it must make room. Least
   recently used goes first. */
static struct {
    uint32_t block;
    uint32_t age;
    int valid, dirty;
    int fresh;                      /* just allocated: nothing on the disk names it yet */
    uint8_t data[EXT2_MAX_BLOCK_SIZE];
} cache[CACHE_BLOCKS];
static uint32_t cache_clock;

static int cache_write(int i)
{
    if (dev_write((uint64_t)cache[i].block * (bs / BLOCK_SIZE), bs / BLOCK_SIZE,
                  cache[i].data) < 0) {
        if (!io_error)
            rat_printf("ext2fs: cannot write block %u\n", cache[i].block);
        io_error = 1;
        return RAT_EIO;
    }
    cache[i].dirty = cache[i].fresh = 0;
    return 0;
}

/* The cache slot for block b: read from the disk if `read`, else zeros. */
static int bget(uint32_t b, int read)
{
    if (b >= sb.s_blocks_count)
        return -1;
    int victim = 0;
    for (int i = 0; i < CACHE_BLOCKS; i++) {
        if (cache[i].valid && cache[i].block == b) {
            cache[i].age = ++cache_clock;
            return i;
        }
        if (!cache[i].valid || cache[i].age < cache[victim].age)
            victim = i;
    }
    if (cache[victim].valid && cache[victim].dirty && cache_write(victim) < 0)
        return -1;
    cache[victim].valid = 0;
    if (read) {
        if (dev_read((uint64_t)b * (bs / BLOCK_SIZE), bs / BLOCK_SIZE, cache[victim].data) < 0)
            return -1;
    } else {
        memset(cache[victim].data, 0, bs);
    }
    cache[victim].valid = 1;
    cache[victim].dirty = cache[victim].fresh = 0;
    cache[victim].block = b;
    cache[victim].age = ++cache_clock;
    return victim;
}

/* Block b to read; NULL if it cannot be read. The pointer stays good until
   the next bread/bmod/bnew: copy what you need. */
static const uint8_t *bread(uint32_t b)
{
    int i = bget(b, 1);
    return i < 0 ? NULL : cache[i].data;
}

/* Block b to change (read first): it is written at the end of the request. */
static uint8_t *bmod(uint32_t b)
{
    int i = bget(b, 1);
    if (i < 0)
        return NULL;
    cache[i].dirty = 1;
    return cache[i].data;
}

/* A block just allocated: zeros, not read, written at the end. */
static uint8_t *bnew(uint32_t b)
{
    int i = bget(b, 0);
    if (i < 0)
        return NULL;
    memset(cache[i].data, 0, bs);
    cache[i].dirty = cache[i].fresh = 1;
    return cache[i].data;
}

/* ------------------------------------------------------------------------ */
/* Time                                                                     */
/* Seconds since 1970. Without a clock, those since boot: never 0, which in
   a deleted inode's i_dtime would mean "not deleted" to a checker. */
static uint32_t now(void)
{
    int64_t t = wall_seconds();
    return (uint32_t)(t ? t : sys_clock() / 1000000000 + 1);
}

/* ------------------------------------------------------------------------ */
/* Superblock, descriptors, the clean flag                                  */
/* ------------------------------------------------------------------------ */

static void put_super(void)
{
    uint32_t b = bs == 1024 ? 1 : 0;
    uint8_t *p = bmod(b);
    if (p)
        memcpy(p + (bs == 1024 ? 0 : 1024), &sb, sizeof sb);
}

static void gdt_changed(uint32_t g)
{
    uint32_t k = g / (bs / sizeof(struct ext2_group_desc));
    gdt_dirty[k / 8] |= (uint8_t)(1u << (k % 8));
    sb_dirty = 1;               /* every descriptor change changes a total */
}

/* When a changed block is written: 0 new ones, 1 the volume's own (inodes,
   bitmaps, descriptors, superblock), 2 the rest (directories, indirect
   blocks): a name never reaches the disk before what it names. */
static int turn(int i)
{
    uint32_t b = cache[i].block, first = sb.s_first_data_block;
    if (cache[i].fresh)
        return 0;
    if (b < first)
        return 1;
    uint32_t g = (b - first) / sb.s_blocks_per_group;
    if (g >= groups)
        return 2;
    if (g == 0 && b <= first + groups / (bs / sizeof(struct ext2_group_desc)) + 1)
        return 1;
    uint32_t tb = (sb.s_inodes_per_group * inode_size + bs - 1) / bs;
    return b == gdt[g].bg_block_bitmap || b == gdt[g].bg_inode_bitmap ||
           (b >= gdt[g].bg_inode_table && b - gdt[g].bg_inode_table < tb) ? 1 : 2;
}

/* The end of a request: everything it changed goes to the disk. */
static int flush(void)
{
    uint32_t per = bs / sizeof(struct ext2_group_desc);
    for (uint32_t k = 0; k * per < groups; k++) {
        if (!(gdt_dirty[k / 8] & (1u << (k % 8))))
            continue;
        gdt_dirty[k / 8] &= (uint8_t)~(1u << (k % 8));
        uint8_t *p = bmod(sb.s_first_data_block + 1 + k);
        uint32_t n = groups - k * per < per ? groups - k * per : per;
        if (p)
            memcpy(p, &gdt[k * per], n * sizeof(struct ext2_group_desc));
    }
    if (sb_dirty) {
        sb_dirty = 0;
        sb.s_wtime = now();
        put_super();
    }
    int r = 0;
    for (int t = 0; t < 3; t++)
        for (int i = 0; i < CACHE_BLOCKS; i++)
            if (cache[i].valid && cache[i].dirty && turn(i) <= t && cache_write(i) < 0)
                r = RAT_EIO;
    return r;
}

/* Before the first change after an idle spell: the disk says "in use". */
static void about_to_change(void)
{
    if (marked_unclean)
        return;
    marked_unclean = 1;
    sb.s_state &= (uint16_t)~EXT2_VALID_FS;
    sb_dirty = 1;
    flush();
}

/* After CLEAN_AFTER_MS without requests. */
static void mark_clean(void)
{
    if (!marked_unclean)
        return;
    marked_unclean = 0;
    if (was_clean)
        sb.s_state |= EXT2_VALID_FS;
    sb_dirty = 1;
    flush();
}

/* ------------------------------------------------------------------------ */
/* Allocation                                                               */
/* ------------------------------------------------------------------------ */

static uint64_t caller_pid;
static uint32_t caller_uid, caller_gid;

static uint32_t group_blocks(uint32_t g)
{
    uint32_t start = sb.s_first_data_block + g * sb.s_blocks_per_group;
    return g == groups - 1 ? sb.s_blocks_count - start : sb.s_blocks_per_group;
}

/* The first 0 bit from `from` below `bits` in a bitmap, or -1. */
static int64_t first_zero(const uint8_t *map, uint32_t bits, uint32_t from)
{
    for (uint32_t i = from; i < bits; i++) {
        if (i % 8 == 0 && map[i / 8] == 0xFF) {
            i += 7;
            continue;
        }
        if (!(map[i / 8] >> (i % 8) & 1))
            return i;
    }
    return -1;
}

/* A free block, zeroed in the cache, searching from group `goal`. The last
   s_r_blocks_count blocks are root's. */
static int64_t alloc_block(uint32_t goal)
{
    if (sb.s_free_blocks_count == 0 ||
        (caller_uid != RAT_ROOT_UID && sb.s_free_blocks_count <= sb.s_r_blocks_count))
        return RAT_ENOSPC;
    for (uint32_t k = 0; k < groups; k++) {
        uint32_t g = (goal + k) % groups;
        if (gdt[g].bg_free_blocks_count == 0)
            continue;
        const uint8_t *m = bread(gdt[g].bg_block_bitmap);
        if (!m)
            return RAT_EIO;
        int64_t i = first_zero(m, group_blocks(g), 0);
        if (i < 0)
            continue;                   /* the count was wrong; e2fsck's business */
        uint8_t *w = bmod(gdt[g].bg_block_bitmap);
        if (!w)
            return RAT_EIO;
        w[i / 8] |= (uint8_t)(1u << (i % 8));
        gdt[g].bg_free_blocks_count--;
        sb.s_free_blocks_count--;
        gdt_changed(g);
        uint32_t b = sb.s_first_data_block + g * sb.s_blocks_per_group + (uint32_t)i;
        if (!bnew(b))
            return RAT_EIO;
        return b;
    }
    return RAT_ENOSPC;
}

static void free_block(uint32_t b)
{
    if (b < sb.s_first_data_block || b >= sb.s_blocks_count)
        return;
    uint32_t g = (b - sb.s_first_data_block) / sb.s_blocks_per_group;
    uint32_t i = (b - sb.s_first_data_block) % sb.s_blocks_per_group;
    uint8_t *w = bmod(gdt[g].bg_block_bitmap);
    if (!w || !(w[i / 8] >> (i % 8) & 1))
        return;
    w[i / 8] &= (uint8_t)~(1u << (i % 8));
    gdt[g].bg_free_blocks_count++;
    sb.s_free_blocks_count++;
    gdt_changed(g);
}

/* A free inode, searching from group `goal`. */
static int64_t alloc_inode(uint32_t goal, int dir)
{
    if (sb.s_free_inodes_count == 0)
        return RAT_ENOSPC;
    for (uint32_t k = 0; k < groups; k++) {
        uint32_t g = (goal + k) % groups;
        if (gdt[g].bg_free_inodes_count == 0)
            continue;
        const uint8_t *m = bread(gdt[g].bg_inode_bitmap);
        if (!m)
            return RAT_EIO;
        uint32_t from = 0;
        if (g * sb.s_inodes_per_group + 1 < first_ino)
            from = first_ino - 1 - g * sb.s_inodes_per_group;   /* the reserved ones */
        int64_t i = first_zero(m, sb.s_inodes_per_group, from);
        if (i < 0)
            continue;
        uint32_t ino = g * sb.s_inodes_per_group + (uint32_t)i + 1;
        if (ino > sb.s_inodes_count)
            continue;
        uint8_t *w = bmod(gdt[g].bg_inode_bitmap);
        if (!w)
            return RAT_EIO;
        w[i / 8] |= (uint8_t)(1u << (i % 8));
        gdt[g].bg_free_inodes_count--;
        if (dir)
            gdt[g].bg_used_dirs_count++;
        sb.s_free_inodes_count--;
        gdt_changed(g);
        return ino;
    }
    return RAT_ENOSPC;
}

static void free_inode_bit(uint32_t ino, int dir)
{
    uint32_t g = (ino - 1) / sb.s_inodes_per_group;
    uint32_t i = (ino - 1) % sb.s_inodes_per_group;
    uint8_t *w = bmod(gdt[g].bg_inode_bitmap);
    if (!w || !(w[i / 8] >> (i % 8) & 1))
        return;
    w[i / 8] &= (uint8_t)~(1u << (i % 8));
    gdt[g].bg_free_inodes_count++;
    if (dir && gdt[g].bg_used_dirs_count)
        gdt[g].bg_used_dirs_count--;
    sb.s_free_inodes_count++;
    gdt_changed(g);
}

/* ------------------------------------------------------------------------ */
/* Inodes                                                                   */
/* ------------------------------------------------------------------------ */

static uint32_t ino_group(uint32_t ino) { return (ino - 1) / sb.s_inodes_per_group; }

/* Inode ino (its first 128 bytes: the rest, in a bigger inode, is ext4's). */
static int read_inode(uint32_t ino, struct ext2_inode *out)
{
    if (ino == 0 || ino > sb.s_inodes_count)
        return RAT_EIO;
    uint32_t g = ino_group(ino);
    uint64_t off = (uint64_t)((ino - 1) % sb.s_inodes_per_group) * inode_size;
    const uint8_t *p = bread(gdt[g].bg_inode_table + (uint32_t)(off / bs));
    if (!p)
        return RAT_EIO;
    memcpy(out, p + off % bs, sizeof *out);
    return 0;
}

/* Write the first 128 bytes back; a new inode (`fresh`) is all zeros past
   them, as Linux's ext2 makes them. */
static int write_inode(uint32_t ino, const struct ext2_inode *in, int fresh)
{
    uint32_t g = ino_group(ino);
    uint64_t off = (uint64_t)((ino - 1) % sb.s_inodes_per_group) * inode_size;
    uint8_t *p = bmod(gdt[g].bg_inode_table + (uint32_t)(off / bs));
    if (!p)
        return RAT_EIO;
    if (fresh)
        memset(p + off % bs, 0, inode_size);
    memcpy(p + off % bs, in, sizeof *in);
    return 0;
}

static uint32_t i_type(const struct ext2_inode *in)  { return in->i_mode & EXT2_S_IFMT; }
static int i_is_dir(const struct ext2_inode *in)     { return i_type(in) == EXT2_S_IFDIR; }
static int i_is_reg(const struct ext2_inode *in)     { return i_type(in) == EXT2_S_IFREG; }
static int i_is_link(const struct ext2_inode *in)    { return i_type(in) == EXT2_S_IFLNK; }
static int i_is_fifo(const struct ext2_inode *in)    { return i_type(in) == EXT2_S_IFIFO; }
static uint32_t i_uid(const struct ext2_inode *in)   { return in->i_uid | (uint32_t)in->i_uid_high << 16; }
static uint32_t i_gid(const struct ext2_inode *in)   { return in->i_gid | (uint32_t)in->i_gid_high << 16; }

static void set_uid(struct ext2_inode *in, uint32_t uid)
{
    in->i_uid = (uint16_t)uid;
    in->i_uid_high = (uint16_t)(uid >> 16);
}

static void set_gid(struct ext2_inode *in, uint32_t gid)
{
    in->i_gid = (uint16_t)gid;
    in->i_gid_high = (uint16_t)(gid >> 16);
}

static uint64_t i_size(const struct ext2_inode *in)
{
    uint64_t s = in->i_size;
    if (i_is_reg(in))
        s |= (uint64_t)in->i_size_high << 32;      /* large_file */
    return s;
}

static void set_size(struct ext2_inode *in, uint64_t s)
{
    in->i_size = (uint32_t)s;
    if (i_is_reg(in))
        in->i_size_high = (uint32_t)(s >> 32);
    if (s > 0x7FFFFFFFu && !(sb.s_feature_ro_compat & EXT2_FEATURE_RO_COMPAT_LARGE_FILE)) {
        sb.s_feature_ro_compat |= EXT2_FEATURE_RO_COMPAT_LARGE_FILE;
        sb_dirty = 1;
    }
}

/* A symbolic link whose target sits in i_block itself (under 60 bytes, no
   data block; an extended-attribute block does not count). */
static int i_fast_link(const struct ext2_inode *in)
{
    uint32_t ea = in->i_file_acl ? bs / 512 : 0;
    return i_is_link(in) && in->i_blocks <= ea && in->i_size < sizeof in->i_block;
}

static int is_dir(uint32_t ino)
{
    struct ext2_inode in;
    return read_inode(ino, &in) == 0 && i_is_dir(&in);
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
    return EXT2_FT_UNKNOWN;
}

/* Blocks mapped below one block number at each depth: 1, ppb, ppb^2, ppb^3. */
static uint64_t level_span(int depth)
{
    uint64_t s = 1;
    for (int k = 0; k < depth; k++)
        s *= ppb;
    return s;
}

/* Where block n of a file is mapped: depth 0 for a direct block, else the
   depth of the indirect tree (the inode slot 11 + depth) and the index in
   it, in *rest. -1 past what an inode can map. */
static int map_slot(uint64_t n, uint64_t *rest)
{
    if (n < EXT2_NDIR_BLOCKS) {
        *rest = n;
        return 0;
    }
    n -= EXT2_NDIR_BLOCKS;
    for (int depth = 1; depth <= 3; depth++) {
        if (n < level_span(depth)) {
            *rest = n;
            return depth;
        }
        n -= level_span(depth);
    }
    return -1;
}

/* The disk block holding block n of a file: 0 for a hole, negative if the
   indirect blocks cannot be read or point outside the volume. */
static int64_t bmap(const struct ext2_inode *in, uint64_t n)
{
    int depth = map_slot(n, &n);
    if (depth < 0)
        return 0;
    if (depth == 0)
        return in->i_block[n];
    uint32_t b = in->i_block[EXT2_NDIR_BLOCKS + depth - 1];
    for (int d = depth - 1; d >= 0; d--) {
        if (b == 0)
            return 0;
        if (b >= sb.s_blocks_count)
            return RAT_EIO;
        const uint32_t *p = (const uint32_t *)bread(b);
        if (!p)
            return RAT_EIO;
        b = p[(n / level_span(d)) % ppb];
    }
    if (b >= sb.s_blocks_count)
        return RAT_EIO;
    return b;
}

/* As bmap, but a missing block (and the indirect blocks on the way) is
   allocated, zeroed; i_blocks counts them. The caller writes the inode. */
static int64_t bmap_alloc(struct ext2_inode *in, uint32_t ino, uint64_t n)
{
    uint32_t goal = ino_group(ino);
    int depth = map_slot(n, &n);
    if (depth < 0)
        return RAT_ENOSPC;              /* past what an inode can map */
    uint32_t *slot = &in->i_block[depth == 0 ? n : (uint64_t)(EXT2_NDIR_BLOCKS + depth - 1)];
    if (*slot == 0) {
        int64_t b = alloc_block(goal);
        if (b < 0)
            return b;
        *slot = (uint32_t)b;
        in->i_blocks += bs / 512;
    }
    uint32_t cur = *slot;
    for (int d = depth - 1; d >= 0; d--) {
        if (cur >= sb.s_blocks_count)
            return RAT_EIO;
        uint32_t idx = (uint32_t)((n / level_span(d)) % ppb);
        const uint32_t *p = (const uint32_t *)bread(cur);
        if (!p)
            return RAT_EIO;
        uint32_t next = p[idx];
        if (next == 0) {
            int64_t b = alloc_block(goal);
            if (b < 0)
                return b;
            uint32_t *w = (uint32_t *)bmod(cur);
            if (!w)
                return RAT_EIO;
            w[idx] = (uint32_t)b;
            in->i_blocks += bs / 512;
            next = (uint32_t)b;
        }
        cur = next;
    }
    if (cur >= sb.s_blocks_count)
        return RAT_EIO;
    return cur;
}

/* Read up to len bytes of a file from offset; holes read as zeros. */
static int64_t file_read(const struct ext2_inode *in, uint64_t offset, uint8_t *out, uint64_t len)
{
    uint64_t size = i_size(in);
    if (offset >= size)
        return 0;
    if (len > size - offset)
        len = size - offset;
    uint64_t done = 0;
    while (done < len) {
        uint64_t pos = offset + done;
        uint32_t in_block = (uint32_t)(pos % bs);
        uint64_t n = bs - in_block < len - done ? bs - in_block : len - done;
        int64_t b = bmap(in, pos / bs);
        if (b < 0)
            return b;
        if (b == 0) {
            memset(out + done, 0, n);
        } else {
            const uint8_t *p = bread((uint32_t)b);
            if (!p)
                return RAT_EIO;
            memcpy(out + done, p + in_block, n);
        }
        done += n;
    }
    return (int64_t)done;
}

/* The largest size a file may have: 2 GiB - 1 on revision 0 (no
   large_file); otherwise what its block tree maps, and what i_blocks
   (512-byte units, 32 bits) can count. */
static uint64_t size_max(void)
{
    if (sb.s_rev_level == 0)
        return 0x7FFFFFFFu;
    uint64_t blocks = EXT2_NDIR_BLOCKS + level_span(1) + level_span(2) + level_span(3);
    uint64_t mapped = blocks * bs, counted = 0xFFFFFFFFull * 512;
    return mapped < counted ? mapped : counted;
}

/* Write len bytes at offset, allocating blocks as needed; the size grows
   past the end. Returns the bytes written (fewer if the disk filled up). */
static int64_t file_write(uint32_t ino, struct ext2_inode *in, uint64_t offset,
                          const uint8_t *data, uint64_t len)
{
    if (offset + len < offset || offset + len > size_max())
        return RAT_ENOSPC;              /* past what the file can hold */
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        uint64_t pos = offset + done;
        uint32_t in_block = (uint32_t)(pos % bs);
        uint64_t n = bs - in_block < len - done ? bs - in_block : len - done;
        int64_t b = bmap_alloc(in, ino, pos / bs);
        if (b < 0) {
            err = b;
            break;
        }
        uint8_t *w = bmod((uint32_t)b);
        if (!w) {
            err = RAT_EIO;
            break;
        }
        memcpy(w + in_block, data + done, n);
        done += n;
    }
    if (done && offset + done > i_size(in))     /* nothing written: no new size */
        set_size(in, offset + done);
    if (done)
        in->i_mtime = in->i_ctime = now();
    if (write_inode(ino, in, 0) < 0)
        return RAT_EIO;
    return done || !err ? (int64_t)done : err;
}

/* Free the blocks of the subtree under *ptr (depth 0: a data block) from
   its block `from` on; the indirect block itself goes when from is 0. */
static void trunc_ptr(struct ext2_inode *in, uint32_t *ptr, int depth, uint64_t from)
{
    if (*ptr == 0 || *ptr >= sb.s_blocks_count)
        return;
    if (depth > 0) {
        static uint32_t tables[3][EXT2_MAX_BLOCK_SIZE / 4];     /* one per level */
        uint32_t *t = tables[depth - 1];
        const uint8_t *p = bread(*ptr);
        if (!p)
            return;                     /* leaked: e2fsck finds it */
        memcpy(t, p, bs);
        uint64_t sub = level_span(depth - 1);
        for (uint64_t i = from / sub; i < ppb; i++)
            trunc_ptr(in, &t[i], depth - 1, i == from / sub ? from % sub : 0);
        if (from) {
            uint8_t *w = bmod(*ptr);
            if (w)
                memcpy(w, t, bs);
            return;
        }
    } else if (from) {
        return;
    }
    free_block(*ptr);
    in->i_blocks -= bs / 512;
    *ptr = 0;
}

/* Cut or extend a file to `size`; the caller writes the inode. Bytes past
   the end of the last block are kept zero, so growing needs no writes. */
static void truncate_blocks(struct ext2_inode *in, uint64_t size)
{
    /* To 0 frees every block, whatever the size says: a write that ran out
       of space can leave an indirect block behind an empty file. */
    if ((size < i_size(in) || size == 0) && !i_fast_link(in)) {
        uint64_t keep = (size + bs - 1) / bs;
        for (uint64_t i = keep; i < EXT2_NDIR_BLOCKS; i++)
            trunc_ptr(in, &in->i_block[i], 0, 0);
        uint64_t base = EXT2_NDIR_BLOCKS;
        for (int depth = 1; depth <= 3; depth++) {
            uint64_t span = level_span(depth);
            if (keep < base + span)
                trunc_ptr(in, &in->i_block[EXT2_NDIR_BLOCKS + depth - 1], depth,
                          keep > base ? keep - base : 0);
            base += span;
        }
        if (size % bs) {
            int64_t b = bmap(in, size / bs);
            uint8_t *w = b > 0 ? bmod((uint32_t)b) : NULL;
            if (w)
                memset(w + size % bs, 0, bs - size % bs);
        }
    }
    set_size(in, size);
}

/* An extended-attribute block is shared by reference count. */
static void drop_xattr(struct ext2_inode *in)
{
    uint32_t b = in->i_file_acl;
    in->i_file_acl = 0;
    if (b == 0 || b >= sb.s_blocks_count)
        return;
    uint8_t *w = bmod(b);
    if (!w)
        return;
    uint32_t magic, refs;
    memcpy(&magic, w, 4);
    memcpy(&refs, w + 4, 4);
    if (magic == EXT2_XATTR_MAGIC && refs > 1) {
        refs--;
        memcpy(w + 4, &refs, 4);
    } else {
        free_block(b);
    }
    in->i_blocks -= in->i_blocks >= bs / 512 ? bs / 512 : in->i_blocks;
}

static void handles_forget(uint32_t ino);

/* The last name is gone: blocks, attributes and the inode itself. */
static void free_inode(uint32_t ino, struct ext2_inode *in)
{
    handles_forget(ino);
    int dir = i_is_dir(in);
    if (dir || i_is_reg(in) || i_is_link(in))
        truncate_blocks(in, 0);         /* a device's i_block is its number, not blocks */
    drop_xattr(in);
    in->i_links_count = 0;
    in->i_dtime = now();
    write_inode(ino, in, 0);
    free_inode_bit(ino, dir);
}

/* A symbolic link's target, 0-terminated in buf (n bytes); its length. */
static int64_t read_symlink(const struct ext2_inode *in, char *buf, uint64_t n)
{
    uint64_t len = i_size(in);
    if (len >= n)
        return RAT_EINVAL;              /* longer than a path may be */
    if (i_fast_link(in)) {
        memcpy(buf, in->i_block, len);
    } else {
        int64_t r = file_read(in, 0, (uint8_t *)buf, len);
        if (r < 0)
            return r;
        len = (uint64_t)r;
    }
    buf[len] = '\0';
    return (int64_t)len;
}

/* ------------------------------------------------------------------------ */
/* Permissions                                                              */
/* ------------------------------------------------------------------------ */

enum { MAY_X = 1, MAY_W = 2, MAY_R = 4 };

/* As the RatFS server: exactly one class of bits counts. */
static int allowed(uint32_t ino, int want)
{
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    struct ext2_inode in;
    if (read_inode(ino, &in) < 0)
        return 0;
    unsigned shift = caller_uid == i_uid(&in) ? 6 : caller_gid == i_gid(&in) ? 3 : 0;
    return ((in.i_mode >> shift) & want) == want;
}

static int is_owner(uint32_t ino)
{
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    struct ext2_inode in;
    return read_inode(ino, &in) == 0 && i_uid(&in) == caller_uid;
}

static int is_sticky(uint32_t ino)
{
    struct ext2_inode in;
    return read_inode(ino, &in) == 0 && (in.i_mode & 01000);
}

/* ------------------------------------------------------------------------ */
/* Directories                                                              */
/* ------------------------------------------------------------------------ */

/* Calls visit(entry, ctx) for each entry in use at a byte position >=
   start, until visit returns non-zero; returns that position, RAT_ENOENT
   at the end, or RAT_EIO for a damaged directory. The entry is in a copy
   of its block, so visit may read other blocks. */
static uint8_t dir_block[EXT2_MAX_BLOCK_SIZE];

static int64_t dir_walk(const struct ext2_inode *dir, uint64_t start,
                        int (*visit)(const struct ext2_dirent *, void *), void *ctx)
{
    uint64_t size = i_size(dir);
    for (uint64_t bi = start / bs; bi * bs < size; bi++) {
        int64_t b = bmap(dir, bi);
        if (b <= 0)
            return RAT_EIO;             /* a directory has no holes */
        const uint8_t *p = bread((uint32_t)b);
        if (!p)
            return RAT_EIO;
        memcpy(dir_block, p, bs);
        for (uint32_t off = 0; off < bs; ) {
            const struct ext2_dirent *e = (const struct ext2_dirent *)(dir_block + off);
            if (e->rec_len < 8 || e->rec_len % 4 || e->rec_len > bs - off ||
                (e->inode && 8u + e->name_len > e->rec_len))
                return RAT_EIO;
            uint64_t pos = bi * bs + off;
            if (e->inode && pos >= start) {
                if (e->inode > sb.s_inodes_count)
                    return RAT_EIO;
                if (visit(e, ctx))
                    return (int64_t)pos;
            }
            off += e->rec_len;
        }
    }
    return RAT_ENOENT;
}

static int name_is(const struct ext2_dirent *e, const char *name)
{
    size_t len = strlen(name);
    return e->name_len == len && memcmp(e->name, name, len) == 0;
}

struct find { const char *name; uint32_t ino; };

static int visit_find(const struct ext2_dirent *e, void *ctx)
{
    struct find *f = ctx;
    if (!name_is(e, f->name))
        return 0;
    f->ino = e->inode;
    return 1;
}

/* The inode called `name` in directory dir, or RAT_ENOENT; with pos, the
   entry's byte position too. */
static int64_t dir_find(uint32_t dir, const char *name, uint64_t *pos)
{
    struct ext2_inode in;
    if (read_inode(dir, &in) < 0)
        return RAT_EIO;
    struct find f = { name, 0 };
    int64_t r = dir_walk(&in, 0, visit_find, &f);
    if (r < 0)
        return r;
    if (pos)
        *pos = (uint64_t)r;
    return f.ino;
}

static int visit_listable(const struct ext2_dirent *e, void *ctx)
{
    (void)ctx;
    return !(e->name_len == 1 && e->name[0] == '.') &&
           !(e->name_len == 2 && e->name[0] == '.' && e->name[1] == '.');
}

/* 1 if a directory holds nothing but "." and "..". */
static int64_t dir_is_empty(uint32_t dir)
{
    struct ext2_inode in;
    if (read_inode(dir, &in) < 0)
        return RAT_EIO;
    int64_t r = dir_walk(&in, 0, visit_listable, NULL);
    return r == RAT_ENOENT ? 1 : r < 0 ? r : 0;
}

/* The directory changed: new times, and an index no longer up to date. */
static void dir_touched(struct ext2_inode *din)
{
    din->i_flags &= ~(uint32_t)EXT2_INDEX_FL;
    din->i_mtime = din->i_ctime = now();
}

/* Add the entry name -> ino to directory dir: in the slack of an entry
   that has room, else in a new block at the end. */
static int64_t dir_add(uint32_t dir, const char *name, uint32_t ino, uint8_t ftype)
{
    struct ext2_inode din;
    if (read_inode(dir, &din) < 0)
        return RAT_EIO;
    size_t len = strlen(name);
    uint32_t need = ext2_dirent_size((uint32_t)len);
    uint64_t size = i_size(&din);
    uint32_t at_block = 0, at_off = 0, at_used = 0;
    int found = 0;
    for (uint64_t bi = 0; bi * bs < size && !found; bi++) {
        int64_t b = bmap(&din, bi);
        if (b <= 0)
            return RAT_EIO;
        const uint8_t *p = bread((uint32_t)b);
        if (!p)
            return RAT_EIO;
        for (uint32_t off = 0; off < bs; ) {
            const struct ext2_dirent *e = (const struct ext2_dirent *)(p + off);
            if (e->rec_len < 8 || e->rec_len % 4 || e->rec_len > bs - off)
                return RAT_EIO;
            uint32_t used = e->inode ? ext2_dirent_size(e->name_len) : 0;
            if (e->rec_len >= used + need) {
                at_block = (uint32_t)b;
                at_off = off;
                at_used = used;
                found = 1;
                break;
            }
            off += e->rec_len;
        }
    }
    struct ext2_dirent *e;
    if (found) {
        uint8_t *w = bmod(at_block);
        if (!w)
            return RAT_EIO;
        e = (struct ext2_dirent *)(w + at_off);
        if (at_used) {                  /* split: the new one gets the slack */
            struct ext2_dirent *n = (struct ext2_dirent *)(w + at_off + at_used);
            n->rec_len = (uint16_t)(e->rec_len - at_used);
            e->rec_len = (uint16_t)at_used;
            e = n;
        }
    } else {
        int64_t b = bmap_alloc(&din, dir, size / bs);
        if (b < 0) {
            write_inode(dir, &din, 0);  /* it may hold a new indirect block */
            return b;
        }
        uint8_t *w = bmod((uint32_t)b);
        if (!w)
            return RAT_EIO;
        e = (struct ext2_dirent *)w;
        e->rec_len = (uint16_t)bs;
        set_size(&din, size + bs);
    }
    e->inode = ino;
    e->name_len = (uint8_t)len;
    e->file_type = (sb.s_feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) ? ftype : 0;
    memcpy(e->name, name, len);
    dir_touched(&din);
    return write_inode(dir, &din, 0);
}

/* The block holding the entry at byte position pos of directory dir, to
   change, and the entry's offset in it. */
static uint8_t *dir_entry_at(uint32_t dir, struct ext2_inode *din, uint64_t pos,
                             uint32_t *off)
{
    if (read_inode(dir, din) < 0)
        return NULL;
    int64_t b = bmap(din, pos / bs);
    if (b <= 0)
        return NULL;
    *off = (uint32_t)(pos % bs);
    return bmod((uint32_t)b);
}

/* Drop the entry at pos: merged into the one before it, or (the first in
   its block) left as an unused entry. */
static int64_t dir_remove(uint32_t dir, uint64_t pos)
{
    struct ext2_inode din;
    uint32_t off;
    uint8_t *w = dir_entry_at(dir, &din, pos, &off);
    if (!w)
        return RAT_EIO;
    struct ext2_dirent *e = (struct ext2_dirent *)(w + off);
    if (off == 0) {
        e->inode = 0;
    } else {
        uint32_t prev = 0;
        for (uint32_t o = 0; o < off; ) {
            const struct ext2_dirent *x = (const struct ext2_dirent *)(w + o);
            if (x->rec_len < 8)
                return RAT_EIO;
            prev = o;
            o += x->rec_len;
        }
        struct ext2_dirent *p = (struct ext2_dirent *)(w + prev);
        p->rec_len = (uint16_t)(p->rec_len + e->rec_len);
    }
    dir_touched(&din);
    return write_inode(dir, &din, 0);
}

/* Point the entry at pos at another inode (a rename's replace, "..").
   Its name stays. */
static int64_t dir_repoint(uint32_t dir, uint64_t pos, uint32_t ino, uint8_t ftype)
{
    struct ext2_inode din;
    uint32_t off;
    uint8_t *w = dir_entry_at(dir, &din, pos, &off);
    if (!w)
        return RAT_EIO;
    struct ext2_dirent *e = (struct ext2_dirent *)(w + off);
    e->inode = ino;
    if (sb.s_feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE)
        e->file_type = ftype;
    dir_touched(&din);
    return write_inode(dir, &din, 0);
}

static int streq(const char *a, const char *b)
{
    return strcmp(a, b) == 0;
}

/* A name a new entry may have. */
static int name_ok(const char *name)
{
    return name[0] && !streq(name, ".") && !streq(name, "..");
}

/* Add delta to an inode's link count; at 0 the inode goes. */
static int64_t links_add(uint32_t ino, int delta)
{
    struct ext2_inode in;
    if (read_inode(ino, &in) < 0)
        return RAT_EIO;
    int n = in.i_links_count + delta;
    if (n <= 0) {
        free_inode(ino, &in);
        return 0;
    }
    in.i_links_count = (uint16_t)n;
    in.i_ctime = now();
    return write_inode(ino, &in, 0);
}

/*
 * Path to inode, as the RatFS server does it: every directory on the way
 * needs x; symbolic links in the middle are always followed, the last one
 * only with follow_last; at most SYMLOOP_MAX of them. With `parent`, stop at
 * the directory that holds the last part and put that part in last.
 */
static int64_t resolve_ex(const char *path, int parent, char last[EXT2_NAME_LEN + 1],
                          int follow_last)
{
    static char work[FS_PATH_MAX];
    size_t plen = strlen(path);
    if (plen >= sizeof work)
        return RAT_EINVAL;
    memcpy(work, path, plen + 1);

    uint32_t cur = EXT2_ROOT_INO;
    const char *p = work;
    int loops = 0;

    for (;;) {
        while (*p == '/')
            p++;
        if (!*p)
            return parent ? RAT_EINVAL : (int64_t)cur;

        char comp[EXT2_NAME_LEN + 1];
        size_t len = 0;
        while (*p && *p != '/') {
            if (len == EXT2_NAME_LEN)
                return RAT_ENAMETOOLONG;
            comp[len++] = *p++;
        }
        comp[len] = '\0';
        const char *rest = p;
        while (*rest == '/')
            rest++;
        int is_last = (*rest == '\0');

        if (!is_dir(cur))
            return RAT_ENOTDIR;
        if (parent && is_last) {
            memcpy(last, comp, len + 1);
            return cur;
        }
        if (!allowed(cur, MAY_X))
            return RAT_EACCES;
        if (streq(comp, ".")) {
            p = rest;
            continue;
        }
        int64_t next = dir_find(cur, comp, NULL);  /* ".." is an entry in ext2 */
        if (next < 0)
            return next;

        struct ext2_inode in;
        if (read_inode((uint32_t)next, &in) < 0)
            return RAT_EIO;
        if (i_is_link(&in) && (follow_last || !is_last)) {
            if (++loops > SYMLOOP_MAX)
                return RAT_ELOOP;
            static char target[FS_PATH_MAX], rebuilt[FS_PATH_MAX];
            int64_t tlen = read_symlink(&in, target, sizeof target);
            if (tlen < 0)
                return tlen;
            size_t tl = (size_t)tlen, rl = strlen(rest);
            if (tl + (rl ? rl + 1 : 0) + 1 > sizeof rebuilt)
                return RAT_EINVAL;
            memcpy(rebuilt, target, tl);
            size_t pos = tl;
            if (rl) {
                rebuilt[pos++] = '/';
                memcpy(rebuilt + pos, rest, rl);
                pos += rl;
            }
            rebuilt[pos] = '\0';
            memcpy(work, rebuilt, pos + 1);
            p = work;
            if (target[0] == '/')
                cur = EXT2_ROOT_INO;    /* absolute: from this volume's root */
            continue;
        }
        cur = (uint32_t)next;
        p = rest;
    }
}

static int64_t resolve(const char *path)
{
    return resolve_ex(path, 0, NULL, 1);
}

/* ------------------------------------------------------------------------ */
/* Open handles (as the RatFS server's)                                     */
/* ------------------------------------------------------------------------ */

#define MAX_HANDLES FS_HANDLES

struct handle {
    int used;
    uint64_t pid;
    uint32_t uid;               /* whose: the user who opened or granted it */
    uint32_t number;
    uint32_t inode;             /* 0: the file was deleted (stale) */
    int rights;                 /* MAY_R, MAY_W */
};

static struct handle handles[MAX_HANDLES];

/* Has a process other than `pid` a file open here? */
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

static int64_t handle_new(uint64_t pid, uint32_t number, uint32_t inode, int rights)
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
    *slot = (struct handle){ .used = 1, .pid = pid, .uid = caller_uid, .number = number, .inode = inode,
                             .rights = rights };
    return number;
}

static int64_t handle_use(uint32_t number, int want, uint32_t *ino)
{
    struct handle *h = handle_find(caller_pid, number);
    if (!h || (h->rights & want) != want)
        return RAT_EBADF;
    if (!h->inode)
        return RAT_ENOENT;
    *ino = h->inode;
    return 0;
}

/* The inode is gone: handles to it go stale, before it can be reused. */
static void handles_forget(uint32_t ino)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].inode == ino)
            handles[i].inode = 0;
}

static void handles_drop_process(uint64_t pid)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid)
            handles[i].used = 0;
}

/* ------------------------------------------------------------------------ */
/* Changes                                                                  */
/* ------------------------------------------------------------------------ */

/* A new inode for the caller, near directory d; not yet written. */
static int64_t new_inode(uint32_t d, uint32_t mode, struct ext2_inode *in)
{
    int64_t ino = alloc_inode(ino_group(d), (mode & EXT2_S_IFMT) == EXT2_S_IFDIR);
    if (ino < 0)
        return ino;
    memset(in, 0, sizeof *in);
    in->i_mode = (uint16_t)mode;
    set_uid(in, caller_uid);
    set_gid(in, caller_gid);
    in->i_atime = in->i_ctime = in->i_mtime = now();
    in->i_links_count = 1;
    return ino;
}

/* Write the new inode and give it its entry; if the entry cannot be made,
   the inode goes again. */
static int64_t create_node(uint32_t d, const char *name, struct ext2_inode *in, uint32_t ino)
{
    if (write_inode(ino, in, 1) < 0)
        return RAT_EIO;
    int64_t r = dir_add(d, name, ino, ftype_of(in->i_mode));
    if (r < 0) {
        free_inode(ino, in);
        return r;
    }
    return ino;
}

static int64_t create_file(uint32_t d, const char *name, uint32_t mode)
{
    struct ext2_inode in;
    int64_t ino = new_inode(d, EXT2_S_IFREG | (mode & 01777), &in);
    if (ino < 0)
        return ino;
    return create_node(d, name, &in, (uint32_t)ino);
}

static int64_t make_dir(const char *path, uint32_t mode)
{
    char name[EXT2_NAME_LEN + 1];
    int64_t d = resolve_ex(path, 1, name, 1);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    int64_t existing = dir_find((uint32_t)d, name, NULL);
    if (existing != RAT_ENOENT)
        return existing < 0 ? existing : RAT_EEXIST;
    struct ext2_inode parent;
    if (read_inode((uint32_t)d, &parent) < 0)
        return RAT_EIO;
    if (parent.i_links_count >= EXT2_LINK_MAX)
        return RAT_EMLINK;

    struct ext2_inode in;
    int64_t ino = new_inode((uint32_t)d, EXT2_S_IFDIR | (mode & 01777), &in);
    if (ino < 0)
        return ino;
    in.i_links_count = 2;               /* its entry and its "." */
    int64_t b = bmap_alloc(&in, (uint32_t)ino, 0);
    uint8_t *w = b > 0 ? bmod((uint32_t)b) : NULL;
    if (!w) {
        write_inode((uint32_t)ino, &in, 1);
        free_inode((uint32_t)ino, &in);
        return b < 0 ? b : RAT_EIO;
    }
    int ft = (sb.s_feature_incompat & EXT2_FEATURE_INCOMPAT_FILETYPE) != 0;
    struct ext2_dirent *dot = (struct ext2_dirent *)w;
    dot->inode = (uint32_t)ino;
    dot->rec_len = 12;
    dot->name_len = 1;
    dot->file_type = ft ? EXT2_FT_DIR : 0;
    dot->name[0] = '.';
    struct ext2_dirent *dotdot = (struct ext2_dirent *)(w + 12);
    dotdot->inode = (uint32_t)d;
    dotdot->rec_len = (uint16_t)(bs - 12);
    dotdot->name_len = 2;
    dotdot->file_type = ft ? EXT2_FT_DIR : 0;
    dotdot->name[0] = dotdot->name[1] = '.';
    set_size(&in, bs);
    int64_t r = create_node((uint32_t)d, name, &in, (uint32_t)ino);
    if (r < 0)
        return r;
    links_add((uint32_t)d, 1);          /* the new ".." */
    return r;
}

/* FS_MKFIFO: a named pipe, an inode with no blocks; its bytes go through
   the pty service (opening it here only checks the permissions). */
static int64_t make_fifo(const char *path, uint32_t mode)
{
    char name[EXT2_NAME_LEN + 1];
    int64_t d = resolve_ex(path, 1, name, 1);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    int64_t existing = dir_find((uint32_t)d, name, NULL);
    if (existing != RAT_ENOENT)
        return existing < 0 ? existing : RAT_EEXIST;
    struct ext2_inode in;
    int64_t ino = new_inode((uint32_t)d, EXT2_S_IFIFO | (mode & 0777), &in);
    if (ino < 0)
        return ino;
    return create_node((uint32_t)d, name, &in, (uint32_t)ino);
}

static int64_t make_symlink(const char *target, const char *linkpath)
{
    size_t tlen = strlen(target);
    if (tlen == 0 || tlen >= FS_PATH_MAX)
        return RAT_EINVAL;
    char name[EXT2_NAME_LEN + 1];
    int64_t d = resolve_ex(linkpath, 1, name, 1);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    int64_t existing = dir_find((uint32_t)d, name, NULL);
    if (existing != RAT_ENOENT)
        return existing < 0 ? existing : RAT_EEXIST;

    struct ext2_inode in;
    int64_t ino = new_inode((uint32_t)d, EXT2_S_IFLNK | 0777, &in);   /* links: rwx for all */
    if (ino < 0)
        return ino;
    if (tlen < sizeof in.i_block) {     /* fast: the target in the inode */
        memcpy(in.i_block, target, tlen);
        set_size(&in, tlen);
        if (write_inode((uint32_t)ino, &in, 1) < 0)
            return RAT_EIO;
    } else {
        if (write_inode((uint32_t)ino, &in, 1) < 0)
            return RAT_EIO;
        int64_t w = file_write((uint32_t)ino, &in, 0, (const uint8_t *)target, tlen);
        if (w != (int64_t)tlen) {
            free_inode((uint32_t)ino, &in);
            return w < 0 ? w : RAT_ENOSPC;
        }
    }
    int64_t r = dir_add((uint32_t)d, name, (uint32_t)ino, EXT2_FT_SYMLINK);
    if (r < 0) {
        free_inode((uint32_t)ino, &in);
        return r;
    }
    return ino;
}

static int64_t delete_path(const char *path)
{
    char name[EXT2_NAME_LEN + 1];
    int64_t d = resolve_ex(path, 1, name, 1);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    uint64_t pos;
    int64_t f = dir_find((uint32_t)d, name, &pos);
    if (f < 0)
        return f;
    /* Sticky directory: everyone may write to /tmp, but not delete each
       other's files there. */
    if (is_sticky((uint32_t)d) && !is_owner((uint32_t)f) && !is_owner((uint32_t)d))
        return RAT_EPERM;
    struct ext2_inode in;
    if (read_inode((uint32_t)f, &in) < 0)
        return RAT_EIO;
    int dir = i_is_dir(&in);
    if (dir) {
        int64_t empty = dir_is_empty((uint32_t)f);
        if (empty <= 0)
            return empty < 0 ? empty : RAT_ENOTEMPTY;
    }
    /* The entry first, then the inode: the reverse of creating. */
    int64_t r = dir_remove((uint32_t)d, pos);
    if (r < 0)
        return r;
    if (dir) {
        if (read_inode((uint32_t)f, &in) == 0)
            free_inode((uint32_t)f, &in);
        links_add((uint32_t)d, -1);     /* its ".." is gone */
        return 0;
    }
    return links_add((uint32_t)f, -1);
}

/* Is directory `anc` the directory `d` or above it? */
static int64_t is_ancestor(uint32_t anc, uint32_t d)
{
    for (int i = 0; i < 4096; i++) {
        if (d == anc)
            return 1;
        if (d == EXT2_ROOT_INO)
            return 0;
        int64_t up = dir_find(d, "..", NULL);
        if (up < 0)
            return up;
        d = (uint32_t)up;
    }
    return RAT_ELOOP;
}

static int64_t rename_path(const char *from, const char *to)
{
    char sname[EXT2_NAME_LEN + 1], dname[EXT2_NAME_LEN + 1];
    int64_t sd = resolve_ex(from, 1, sname, 1);
    if (sd < 0)
        return sd;
    if (!name_ok(sname))
        return RAT_EINVAL;                      /* cannot move "/", "." or ".." */
    int64_t dd = resolve_ex(to, 1, dname, 1);
    if (dd < 0)
        return dd;
    if (!name_ok(dname))
        return RAT_EINVAL;
    if (!allowed((uint32_t)sd, MAY_W | MAY_X) || !allowed((uint32_t)dd, MAY_W | MAY_X))
        return RAT_EACCES;

    uint64_t spos;
    int64_t f = dir_find((uint32_t)sd, sname, &spos);
    if (f < 0)
        return f;                               /* the source must exist */
    if (sd == dd && streq(sname, dname))
        return 0;                               /* same name: nothing to do */
    if (is_sticky((uint32_t)sd) && !is_owner((uint32_t)f) && !is_owner((uint32_t)sd))
        return RAT_EPERM;

    struct ext2_inode fin;
    if (read_inode((uint32_t)f, &fin) < 0)
        return RAT_EIO;
    int src_dir = i_is_dir(&fin);
    /* A directory moving to another parent gets a new "..": a change to the
       directory itself, so it needs its write permission (as on Linux). */
    if (src_dir && sd != dd && !allowed((uint32_t)f, MAY_W))
        return RAT_EACCES;
    if (src_dir) {
        int64_t anc = is_ancestor((uint32_t)f, (uint32_t)dd);
        if (anc < 0)
            return anc;
        if (anc)
            return RAT_EINVAL;                  /* into itself or a descendant */
    }

    uint64_t tpos;
    int64_t g = dir_find((uint32_t)dd, dname, &tpos);
    if (g < 0 && g != RAT_ENOENT)
        return g;
    int g_dir = 0;
    if (g >= 0) {
        if (g == f)
            return 0;                           /* already there under this name */
        struct ext2_inode gin;
        if (read_inode((uint32_t)g, &gin) < 0)
            return RAT_EIO;
        g_dir = i_is_dir(&gin);
        if (g_dir) {
            if (!src_dir)
                return RAT_EISDIR;
            int64_t empty = dir_is_empty((uint32_t)g);
            if (empty <= 0)
                return empty < 0 ? empty : RAT_ENOTEMPTY;
        } else if (src_dir) {
            return RAT_ENOTDIR;
        }
        if (is_sticky((uint32_t)dd) && !is_owner((uint32_t)g) && !is_owner((uint32_t)dd))
            return RAT_EPERM;
    } else if (src_dir && sd != dd) {
        struct ext2_inode din;
        if (read_inode((uint32_t)dd, &din) < 0)
            return RAT_EIO;
        if (din.i_links_count >= EXT2_LINK_MAX)
            return RAT_EMLINK;
    }

    /* The new name first (the file is never without one), then the moved
       directory's "..", then the old name, then whatever was replaced.
       Entry positions do not move when others are added or removed. */
    uint8_t ft = ftype_of(fin.i_mode);
    int64_t r = g >= 0 ? dir_repoint((uint32_t)dd, tpos, (uint32_t)f, ft)
                       : dir_add((uint32_t)dd, dname, (uint32_t)f, ft);
    if (r < 0)
        return r;
    if (src_dir && sd != dd) {
        uint64_t upos;
        if (dir_find((uint32_t)f, "..", &upos) >= 0)
            dir_repoint((uint32_t)f, upos, (uint32_t)dd, EXT2_FT_DIR);
        links_add((uint32_t)sd, -1);
        if (!g_dir)
            links_add((uint32_t)dd, 1);         /* (a replaced dir's ".." was dd's) */
    }
    r = dir_remove((uint32_t)sd, spos);
    if (r < 0)
        return r;
    if (read_inode((uint32_t)f, &fin) == 0) {
        fin.i_ctime = now();
        write_inode((uint32_t)f, &fin, 0);
    }
    if (g >= 0) {
        if (g_dir) {
            struct ext2_inode gin;
            if (read_inode((uint32_t)g, &gin) == 0)
                free_inode((uint32_t)g, &gin);
            if (sd == dd)
                links_add((uint32_t)dd, -1);    /* its ".." pointed here */
        } else {
            links_add((uint32_t)g, -1);
        }
    }
    return 0;
}

static int64_t link_path(const char *existing, const char *newpath)
{
    int64_t f = resolve_ex(existing, 0, NULL, 0);       /* a link to a link: itself */
    if (f < 0)
        return f;
    struct ext2_inode in;
    if (read_inode((uint32_t)f, &in) < 0)
        return RAT_EIO;
    if (i_is_dir(&in))
        return RAT_EPERM;
    if (in.i_links_count >= EXT2_LINK_MAX)
        return RAT_EMLINK;
    char name[EXT2_NAME_LEN + 1];
    int64_t d = resolve_ex(newpath, 1, name, 1);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    int64_t g = dir_find((uint32_t)d, name, NULL);
    if (g != RAT_ENOENT)
        return g < 0 ? g : RAT_EEXIST;
    int64_t r = dir_add((uint32_t)d, name, (uint32_t)f, ftype_of(in.i_mode));
    if (r < 0)
        return r;
    links_add((uint32_t)f, 1);
    return f;
}

static int64_t change_mode(const char *path, uint32_t mode)
{
    int64_t f = resolve(path);
    if (f < 0)
        return f;
    if (!is_owner((uint32_t)f))
        return RAT_EPERM;
    struct ext2_inode in;
    if (read_inode((uint32_t)f, &in) < 0)
        return RAT_EIO;
    /* The set-ID bits are kept (ls shows them), though LeptOS honours
       them only on the root volume. */
    mode &= 07777;
    if (caller_uid != RAT_ROOT_UID && caller_gid != i_gid(&in))
        mode &= ~02000u;                /* POSIX: not of its group, no setgid */
    in.i_mode = (uint16_t)((in.i_mode & EXT2_S_IFMT) | mode);
    in.i_ctime = now();
    return write_inode((uint32_t)f, &in, 0) < 0 ? RAT_EIO : f;
}

/* Root may give anything to anyone; an owner may only change the group, to
   its own. */
static int64_t change_owner(const char *path, uint32_t uid, uint32_t gid)
{
    int64_t f = resolve(path);
    if (f < 0)
        return f;
    struct ext2_inode in;
    if (read_inode((uint32_t)f, &in) < 0)
        return RAT_EIO;
    if (caller_uid != RAT_ROOT_UID) {
        if (caller_uid != i_uid(&in) ||
            (uid != FS_KEEP && uid != i_uid(&in)) ||
            (gid != FS_KEEP && gid != caller_gid))
            return RAT_EPERM;
    }
    if (uid != FS_KEEP)
        set_uid(&in, uid);
    if (gid != FS_KEEP)
        set_gid(&in, gid);
    if (i_is_reg(&in))                  /* given away: not set-ID any more */
        in.i_mode &= (uint16_t)~06000u;
    in.i_ctime = now();
    return write_inode((uint32_t)f, &in, 0) < 0 ? RAT_EIO : f;
}

/* The owner or root sets any times; whoever may write sets both to now. */
static int64_t set_times(uint32_t f, uint64_t atime, uint64_t mtime)
{
    if (!is_owner(f)) {
        if (atime != FS_TIME_NOW || mtime != FS_TIME_NOW)
            return RAT_EPERM;
        if (!allowed(f, MAY_W))
            return RAT_EACCES;
    }
    struct ext2_inode in;
    if (read_inode(f, &in) < 0)
        return RAT_EIO;
    uint32_t t = now();
    if (atime != FS_TIME_OMIT)
        in.i_atime = atime == FS_TIME_NOW ? t : (uint32_t)atime;
    if (mtime != FS_TIME_OMIT)
        in.i_mtime = mtime == FS_TIME_NOW ? t : (uint32_t)mtime;
    in.i_ctime = t;
    return write_inode(f, &in, 0);
}

/* ------------------------------------------------------------------------ */
/* Requests                                                                 */
/* ------------------------------------------------------------------------ */

static int64_t open_path(const char *path, uint32_t flags, uint32_t mode, int *rights)
{
    int want = ((flags & FS_READ_ACCESS) ? MAY_R : 0) | ((flags & FS_WRITE_ACCESS) ? MAY_W : 0);
    *rights = want;
    int64_t f;
    if (flags & FS_CREATE) {
        char name[EXT2_NAME_LEN + 1];
        int64_t d = resolve_ex(path, 1, name, 1);
        if (d < 0)
            return d;
        if (!allowed((uint32_t)d, MAY_X))
            return RAT_EACCES;
        f = dir_find((uint32_t)d, name, NULL);
        if (f == RAT_ENOENT) {
            if (!name_ok(name))
                return RAT_EINVAL;
            if (read_only)
                return RAT_EROFS;
            if (!allowed((uint32_t)d, MAY_W))
                return RAT_EACCES;
            /* Whoever creates a file may use it as asked, whatever mode it
               gets (as the RatFS server). */
            about_to_change();
            return create_file((uint32_t)d, name, mode);
        }
        if (f < 0)
            return f;
        if (flags & FS_EXCL)
            return RAT_EEXIST;
        struct ext2_inode in;
        if (read_inode((uint32_t)f, &in) < 0)
            return RAT_EIO;
        if (i_is_link(&in)) {           /* O_CREAT on an existing link: follow it */
            f = resolve(path);
            if (f < 0)
                return f;
        }
    } else {
        f = resolve(path);
        if (f < 0)
            return f;
    }
    struct ext2_inode in;
    if (read_inode((uint32_t)f, &in) < 0)
        return RAT_EIO;
    if (i_is_dir(&in) && (want & MAY_W))
        return RAT_EISDIR;
    if (!i_is_dir(&in) && !i_is_reg(&in) && !i_is_fifo(&in))
        return RAT_EPERM;               /* devices, sockets: not ours to open */
    if (!allowed((uint32_t)f, want))
        return RAT_EACCES;
    if ((want & MAY_W) && read_only && !i_is_fifo(&in))
        return RAT_EROFS;               /* (a FIFO's bytes do not touch the volume) */
    return f;
}

static uint8_t request_buf[sizeof(struct fs_request) + FS_DATA_MAX];
static uint8_t reply_buf[sizeof(struct fs_reply) + FS_DATA_MAX];

static const char *request_path(const struct fs_request *rq, uint8_t *data, uint64_t data_len)
{
    static char path[FS_PATH_MAX];
    if (rq->length == 0 || rq->length > data_len || rq->length >= FS_PATH_MAX)
        return NULL;
    memcpy(path, data, rq->length);
    path[rq->length] = '\0';
    return path;
}

/* Two strings: the first rq->length bytes, and the rest. */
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

/* The stat fields of inode ino. A device, pipe or socket reads as a file. */
static void describe(struct fs_reply *rp, uint32_t ino)
{
    struct ext2_inode in;
    if (read_inode(ino, &in) < 0)
        return;
    rp->inode = ino;
    rp->size = i_size(&in);
    rp->type = i_is_dir(&in) ? FS_TYPE_DIR : i_is_link(&in) ? FS_TYPE_SYMLINK
             : i_is_fifo(&in) ? FS_TYPE_FIFO : FS_TYPE_FILE;
    rp->mode = in.i_mode & 07777;
    rp->uid = i_uid(&in);
    rp->gid = i_gid(&in);
    rp->nlink = in.i_links_count;
    rp->atime = in.i_atime;
    rp->mtime = in.i_mtime;
    rp->ctime = in.i_ctime;
    rp->block_size = bs;
}

static struct { uint32_t ino; char name[EXT2_NAME_LEN + 1]; } listed;

static int visit_list(const struct ext2_dirent *e, void *ctx)
{
    if (!visit_listable(e, ctx))
        return 0;
    listed.ino = e->inode;
    memcpy(listed.name, e->name, e->name_len);
    listed.name[e->name_len] = '\0';
    return 1;
}

/* FS_CHECK, light: the free counts in the group descriptors against the
   bitmaps, and the superblock's totals against both. file = blocks the
   bitmaps mark used, size = blocks the descriptors say are used. */
static uint64_t count_zero_bits(const uint8_t *map, uint32_t bits)
{
    uint64_t n = 0;
    for (uint32_t i = 0; i < bits; i++)
        n += !(map[i / 8] >> (i % 8) & 1);
    return n;
}

static void check(struct fs_reply *rp)
{
    uint64_t free_by_maps = 0, free_by_desc = 0, ifree_desc = 0;
    int bad = 0;
    for (uint32_t g = 0; g < groups; g++) {
        const uint8_t *map = bread(gdt[g].bg_block_bitmap);
        if (!map) {
            rp->status = RAT_EIO;
            return;
        }
        uint64_t f = count_zero_bits(map, group_blocks(g));
        bad |= f != gdt[g].bg_free_blocks_count;
        free_by_maps += f;
        free_by_desc += gdt[g].bg_free_blocks_count;
        map = bread(gdt[g].bg_inode_bitmap);
        if (!map) {
            rp->status = RAT_EIO;
            return;
        }
        f = count_zero_bits(map, sb.s_inodes_per_group);
        bad |= f != gdt[g].bg_free_inodes_count;
        ifree_desc += gdt[g].bg_free_inodes_count;
    }
    bad |= free_by_desc != sb.s_free_blocks_count || ifree_desc != sb.s_free_inodes_count;
    rp->file = (uint32_t)(sb.s_blocks_count - sb.s_first_data_block - free_by_maps);
    rp->size = sb.s_blocks_count - sb.s_first_data_block - free_by_desc;
    rp->status = bad ? RAT_EIO : 0;
}

static int changes_volume(uint32_t op)
{
    switch (op) {
    case FS_WRITE: case FS_APPEND: case FS_TRUNCATE: case FS_DELETE: case FS_MKDIR:
    case FS_CHMOD: case FS_CHOWN: case FS_RENAME: case FS_SYMLINK: case FS_LINK:
    case FS_UTIMES: case FS_MKFIFO:
        return 1;
    }
    return 0;
}

static uint64_t handle(uint64_t len)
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
    static char s1[FS_PATH_MAX], s2[FS_PATH_MAX];
    uint64_t extra = 0;                 /* data bytes in the reply */

    if (changes_volume(rq->op)) {
        if (read_only) {
            rp->status = RAT_EROFS;
            return sizeof(*rp);
        }
        about_to_change();
    }

    switch (rq->op) {
    case FS_OPEN:
    case FS_STAT:
    case FS_LSTAT:
    case FS_MKDIR:
    case FS_MKFIFO:
    case FS_DELETE:
    case FS_CHMOD:
    case FS_CHOWN: {
        path = request_path(rq, data_in, data_len);
        if (!path) {
            rp->status = RAT_EINVAL;
            break;
        }
        int rights = 0;
        int64_t f;
        switch (rq->op) {
        case FS_OPEN:  f = open_path(path, rq->flags, rq->mode, &rights); break;
        case FS_STAT:  f = resolve(path); break;
        case FS_LSTAT: f = resolve_ex(path, 0, NULL, 0); break;
        case FS_MKDIR: f = make_dir(path, rq->mode); break;
        case FS_MKFIFO: f = make_fifo(path, rq->mode); break;
        case FS_CHMOD: f = change_mode(path, rq->mode); break;
        case FS_CHOWN: f = change_owner(path, rq->uid, rq->gid); break;
        default:       f = delete_path(path); break;
        }
        if (f > 0 && rq->op == FS_OPEN) {
            int64_t h = handle_new(caller_pid, 0, (uint32_t)f, rights);
            if (h < 0)
                f = h;                  /* (a file just created stays: it exists) */
            else
                rp->file = (uint32_t)h;
        }
        rp->status = f < 0 ? f : 0;
        if (f > 0 && rq->op != FS_DELETE)
            describe(rp, (uint32_t)f);
        break;
    }
    case FS_FSTAT: {
        uint32_t f;
        rp->status = handle_use(rq->file, 0, &f);
        if (rp->status == 0)
            describe(rp, f);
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
        /* Only to the caller's own child: a parent passes its files to a
           child it spawned (posix_spawn). Anyone else's handle table is not
           the caller's to fill. */
        if (sys_parent(rq->offset) != (int64_t)caller_pid) {
            rp->status = RAT_EPERM;
            break;
        }
        int64_t n = handle_new(rq->offset, h->number, h->inode, h->rights);
        rp->status = n < 0 ? n : 0;
        break;
    }
    case FS_READ: {
        uint32_t f;
        rp->status = handle_use(rq->file, MAY_R, &f);
        if (rp->status < 0)
            break;
        struct ext2_inode in;
        if (read_inode(f, &in) < 0) {
            rp->status = RAT_EIO;
            break;
        }
        if (!i_is_reg(&in)) {
            rp->status = RAT_EISDIR;
            break;
        }
        uint64_t n = rq->length < FS_DATA_MAX ? rq->length : FS_DATA_MAX;
        rp->status = file_read(&in, rq->offset, data_out, n);
        rp->size = i_size(&in);
        if (rp->status > 0)
            extra = (uint64_t)rp->status;
        break;
    }
    case FS_WRITE:
    case FS_APPEND:
    case FS_TRUNCATE: {
        uint32_t f;
        rp->status = handle_use(rq->file, MAY_W, &f);
        if (rp->status < 0)
            break;
        struct ext2_inode in;
        if (read_inode(f, &in) < 0) {
            rp->status = RAT_EIO;
            break;
        }
        if (!i_is_reg(&in)) {
            rp->status = RAT_EISDIR;
            break;
        }
        if (rq->op == FS_TRUNCATE) {
            if (rq->offset > size_max()) {
                rp->status = RAT_ENOSPC;    /* past what the file can hold */
                break;
            }
            truncate_blocks(&in, rq->offset);
            in.i_mtime = in.i_ctime = now();
            rp->status = write_inode(f, &in, 0);
        } else {
            if (rq->length > data_len || rq->length > FS_DATA_MAX) {
                rp->status = RAT_EINVAL;
                break;
            }
            /* An append is one request: two clients appending at once
               cannot overwrite each other. */
            uint64_t offset = rq->op == FS_APPEND ? i_size(&in) : rq->offset;
            rp->status = file_write(f, &in, offset, data_in, rq->length);
        }
        rp->size = i_size(&in);
        break;
    }
    case FS_LIST: {
        uint32_t d;
        rp->status = handle_use(rq->file, MAY_R, &d);
        if (rp->status < 0)
            break;
        struct ext2_inode in;
        if (read_inode(d, &in) < 0) {
            rp->status = RAT_EIO;
            break;
        }
        if (!i_is_dir(&in)) {
            rp->status = RAT_ENOTDIR;
            break;
        }
        /* An entry's index is its byte position in the directory: it
           stays put while other entries come and go. */
        int64_t pos = dir_walk(&in, rq->offset, visit_list, NULL);
        rp->status = pos;
        if (pos >= 0) {
            memcpy(rp->name, listed.name, sizeof listed.name);
            describe(rp, listed.ino);
        }
        break;
    }
    case FS_READLINK: {
        path = request_path(rq, data_in, data_len);
        if (!path) {
            rp->status = RAT_EINVAL;
            break;
        }
        int64_t f = resolve_ex(path, 0, NULL, 0);
        struct ext2_inode in;
        if (f >= 0 && read_inode((uint32_t)f, &in) < 0)
            f = RAT_EIO;
        if (f >= 0 && !i_is_link(&in))
            f = RAT_EINVAL;
        if (f < 0) {
            rp->status = f;
            break;
        }
        static char target[FS_DATA_MAX + 1];
        int64_t n = read_symlink(&in, target, sizeof target);
        rp->status = n;
        if (n >= 0) {
            memcpy(data_out, target, (size_t)n);
            extra = (uint64_t)n;
        }
        break;
    }
    case FS_RENAME:
    case FS_SYMLINK:
    case FS_LINK: {
        if (!request_two(rq, data_in, data_len, s1, s2)) {
            rp->status = RAT_EINVAL;
            break;
        }
        int64_t r = rq->op == FS_RENAME ? rename_path(s1, s2)
                  : rq->op == FS_SYMLINK ? make_symlink(s1, s2) : link_path(s1, s2);
        rp->status = r < 0 ? r : 0;
        break;
    }
    case FS_UTIMES: {
        uint64_t t[2];
        int64_t f;
        if (rq->length == 0) {          /* by handle */
            uint32_t h = 0;
            f = data_len < sizeof t ? RAT_EINVAL : handle_use(rq->file, 0, &h);
            if (f == 0)
                f = h;
        } else {
            path = request_path(rq, data_in, data_len);
            f = !path || data_len < rq->length + sizeof t ? RAT_EINVAL : resolve(path);
        }
        if (f > 0) {
            memcpy(t, data_in + rq->length, sizeof t);
            f = set_times((uint32_t)f, t[0], t[1]);
        }
        rp->status = f < 0 ? f : 0;
        break;
    }
    case FS_STATFS: {
        rp->status = 0;
        rp->file = sb.s_blocks_count - sb.s_first_data_block;
        rp->size = sb.s_free_blocks_count;
        rp->avail = sb.s_free_blocks_count > sb.s_r_blocks_count
                  ? sb.s_free_blocks_count - sb.s_r_blocks_count : 0;
        rp->block_size = bs;
        rp->files = sb.s_inodes_count;
        rp->files_free = sb.s_free_inodes_count;
        rat_snprintf(rp->name, sizeof rp->name, "ext2 %s", served_device);
        break;
    }
    case FS_SHUTDOWN:
        /* disks unmount: everything is on the disk already (each request
           flushes), so only the clean mark is left to write. */
        if (caller_uid != RAT_ROOT_UID)
            rp->status = RAT_EPERM;
        else if (handles_held_by_others(caller_pid))
            rp->status = RAT_EBUSY;
        else {
            mark_clean();
            if (mount_at[0])
                fs_umount(mount_at);
            stopping = 1;
            rp->status = 0;
        }
        break;
    case FS_CHECK:
        check(rp);
        break;
    default:
        rp->status = RAT_EINVAL;
    }

    if (flush() < 0 && rp->status >= 0) {
        rp->status = RAT_EIO;
        extra = 0;
    }
    return sizeof(*rp) + extra;
}

/* ------------------------------------------------------------------------ */
/* Mounting                                                                 */
/* ------------------------------------------------------------------------ */

/* Read and check the superblock and the group descriptors. */
static int load(const char *device)
{
    static uint8_t buf[EXT2_SUPER_SIZE];
    if (dev_read(EXT2_SUPER_OFFSET / BLOCK_SIZE, EXT2_SUPER_SIZE / BLOCK_SIZE, buf) < 0) {
        rat_printf("ext2fs: cannot read '%s'\n", device);
        return -1;
    }
    memcpy(&sb, buf, sizeof sb);
    if (sb.s_magic != EXT2_MAGIC) {
        rat_printf("ext2fs: no ext2 on '%s'\n", device);
        return -1;
    }
    if (sb.s_log_block_size > 2) {
        rat_printf("ext2fs: '%s': blocks of %u KiB (at most 4 KiB here)\n", device,
                   1u << sb.s_log_block_size);
        return -1;
    }
    bs = 1024u << sb.s_log_block_size;
    ppb = bs / 4;
    uint32_t incompat = 0, ro_compat = 0;
    if (sb.s_rev_level == 0) {          /* revision 0: fixed inode size, no features */
        inode_size = EXT2_GOOD_OLD_INODE_SIZE;
        first_ino = EXT2_GOOD_OLD_FIRST_INO;
    } else {
        inode_size = sb.s_inode_size;
        first_ino = sb.s_first_ino;
        incompat = sb.s_feature_incompat;
        ro_compat = sb.s_feature_ro_compat;
    }
    if (inode_size < EXT2_GOOD_OLD_INODE_SIZE || inode_size > bs || (inode_size & (inode_size - 1))) {
        rat_printf("ext2fs: '%s': inodes of %u bytes?\n", device, inode_size);
        return -1;
    }
    uint32_t unknown = incompat & ~(uint32_t)EXT2_INCOMPAT_SUPPORTED;
    if (unknown) {
        rat_printf("ext2fs: '%s' needs features this server does not have (incompat %x%s); "
                   "not mounted\n", device, unknown,
                   unknown & EXT3_FEATURE_INCOMPAT_RECOVER ? ": an ext3 journal to replay" :
                   unknown & EXT4_FEATURE_INCOMPAT_EXTENTS ? ": ext4" : "");
        return -1;
    }
    if (ro_compat & ~(uint32_t)EXT2_RO_COMPAT_SUPPORTED) {
        read_only = 1;
        ro_reason = "features it can read but not write";
    }
    if (sb.s_rev_level > 1) {           /* as Linux: a revision it does not know */
        read_only = 1;
        ro_reason = "a revision after 1";
    }
    /* A group's bitmaps are one block each: a count past what a block holds
       would index past it (a corrupt or hostile image). */
    if (sb.s_blocks_per_group == 0 || sb.s_inodes_per_group == 0 ||
        sb.s_blocks_per_group > 8 * bs || sb.s_inodes_per_group > 8 * bs ||
        first_ino < EXT2_GOOD_OLD_FIRST_INO || first_ino > sb.s_inodes_count ||
        sb.s_first_data_block >= sb.s_blocks_count ||
        (uint64_t)sb.s_blocks_count * bs > dev_sectors * BLOCK_SIZE) {
        rat_printf("ext2fs: '%s': the superblock does not fit the device\n", device);
        return -1;
    }
    groups = (sb.s_blocks_count - sb.s_first_data_block + sb.s_blocks_per_group - 1) /
             sb.s_blocks_per_group;
    if (groups > MAX_GROUPS || (uint64_t)groups * sb.s_inodes_per_group < sb.s_inodes_count) {
        rat_printf("ext2fs: '%s': %u groups (at most %u here)\n", device, groups, MAX_GROUPS);
        return -1;
    }

    /* The descriptor table follows the superblock's block. */
    uint32_t per = bs / sizeof(struct ext2_group_desc);
    int64_t mem = sys_mmap(0, ((uint64_t)groups * sizeof *gdt + 4095) & ~4095ull);
    if (mem < 0) {
        rat_printf("ext2fs: '%s': no memory for %u groups\n", device, groups);
        return -1;
    }
    gdt = (struct ext2_group_desc *)mem;
    for (uint32_t g = 0; g < groups; g += per) {
        const uint8_t *p = bread(sb.s_first_data_block + 1 + g / per);
        if (!p) {
            rat_printf("ext2fs: '%s': cannot read the group descriptors\n", device);
            return -1;
        }
        uint32_t n = groups - g < per ? groups - g : per;
        memcpy(&gdt[g], p, n * sizeof(struct ext2_group_desc));
    }
    for (uint32_t g = 0; g < groups; g++)
        if (gdt[g].bg_block_bitmap >= sb.s_blocks_count ||
            gdt[g].bg_inode_bitmap >= sb.s_blocks_count ||
            gdt[g].bg_inode_table >= sb.s_blocks_count) {
            rat_printf("ext2fs: '%s': group %u points outside the volume\n", device, g);
            return -1;
        }
    if (!is_dir(EXT2_ROOT_INO)) {
        rat_printf("ext2fs: '%s': inode 2 is not a directory\n", device);
        return -1;
    }
    was_clean = (sb.s_state & EXT2_VALID_FS) && !(sb.s_state & EXT2_ERROR_FS);
    if (!was_clean)
        rat_printf("ext2fs: '%s' was not left clean, or has errors, and has not been checked "
                   "(fsck.ext2 -p)\n", device);
    return 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    char **argv = (char **)arg1;
    if (arg0 != 3 || !argv) {
        print("usage: ext2fs <device> <name>\n");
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
        /* Not an error: a machine without the disk (or the partition) has
           nothing to serve. */
        rat_printf("ext2fs: no block device '%s'; nothing to serve\n", device);
        return 0;
    }
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        rat_printf("ext2fs: '%s' does not answer as a block device\n", device);
        return 2;
    }
    dev_sectors = rp.block_count;
    /* The only writer from now on: fsck.ext2 cannot repair it under us (a
       device whose driver keeps no claims answers RAT_EINVAL). */
    struct block_request claim = { .op = BLOCK_CLAIM };
    if (sys_call((uint64_t)dev, &claim, sizeof claim, &rp, sizeof rp) >= 0 && rp.status == RAT_EBUSY) {
        rat_printf("ext2fs: block device '%s' is in use by another process\n", device);
        return 2;
    }
    if (load(device) < 0)
        return 3;

    if (sys_register(name) < 0) {
        rat_printf("ext2fs: cannot register the name '%s'\n", name);
        return 4;
    }
    if (!read_only) {                   /* the mount itself is recorded */
        sb.s_mnt_count++;
        sb.s_mtime = now();
        sb_dirty = 1;
        if (flush() < 0) {
            read_only = 1;
            ro_reason = "the device refuses writes";
        }
    }
    char label[17];
    memcpy(label, sb.s_volume_name, 16);
    label[16] = '\0';
    rat_printf("ext2fs: '%s'%s%s: %u blocks of %u bytes (%u free), %u inodes (%u free), "
               "%u groups%s%s\n", device, label[0] ? " labelled " : "", label,
               sb.s_blocks_count, bs, sb.s_free_blocks_count, sb.s_inodes_count,
               sb.s_free_inodes_count, groups, read_only ? "; read-only: " : "",
               read_only ? ro_reason : "");

    int64_t r = automount(name, sb.s_volume_name, sizeof sb.s_volume_name,
                          sb.s_uuid, device, mount_at, sizeof mount_at);
    if (r < 0) {
        mount_at[0] = '\0';
        rat_printf("ext2fs: could not mount '%s' under /mnt (%ld)\n", name, r);
    } else
        rat_printf("ext2fs: '%s' mounted at %s\n", name, mount_at);

    sys_watch((uint64_t)dev);      /* it ends when a stick is pulled out */
    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_timeout(request_buf, sizeof(request_buf), &len, 1,
                                            &uid, &gid, marked_unclean ? CLEAN_AFTER_MS : 0);
        if (client == RAT_ETIMEOUT) {
            mark_clean();
            continue;
        }
        if (client == RAT_EMSG) {
            struct rat_message msg;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                uint64_t pid;
                memcpy(&pid, msg.data, sizeof(pid));
                if (pid == (uint64_t)dev) {    /* the device went (a stick pulled out) */
                    if (mount_at[0])
                        fs_umount(mount_at);
                    rat_printf("ext2fs: the device of '%s' is gone; unmounted\n", name);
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
            rat_printf("ext2fs: '%s' stopped; '%s' is clean\n", name, device);
            return 0;
        }
    }
}
