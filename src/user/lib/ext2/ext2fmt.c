/*
 * The ext2 formatter (ext2fmt.h). Two passes over the same arithmetic:
 * first the geometry (block size, groups, inodes per group), then the
 * blocks, group by group, written once each:
 *
 *   superblock copy + group descriptor table   (groups with a copy)
 *   block bitmap, inode bitmap                  (used blocks and inodes set,
 *                                                and the padding past the
 *                                                group's end, as e2fsck wants)
 *   inode table                                 (zeros; in group 0 the root
 *                                                and lost+found inodes)
 *   and in group 0: the root directory's block and lost+found's blocks.
 *
 * Data blocks are not touched: free space keeps whatever was there.
 * No library: the helpers below stand in for memset/memcpy, and the
 * buffers are static (a native LeptOS program has a 16 KiB stack).
 */

#include "ext2fmt.h"
#include "ext2.h"

#include <stddef.h>

static uint8_t blk[EXT2_MAX_BLOCK_SIZE];
static const uint8_t zeros[EXT2_MAX_BLOCK_SIZE];

static void fill(void *p, int v, size_t n)
{
    volatile uint8_t *d = p;            /* volatile: no call to memset */
    while (n--)
        *d++ = (uint8_t)v;
}

static void copy(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--)
        *d++ = *s++;
}

static void set_bit(uint8_t *map, uint32_t bit)
{
    map[bit / 8] |= (uint8_t)(1u << (bit % 8));
}

/* The volume's shape, worked out once. */
struct geometry {
    uint32_t bs;                        /* block size */
    uint32_t blocks;                    /* in the volume */
    uint32_t first;                     /* s_first_data_block */
    uint32_t bpg;                       /* blocks per group */
    uint32_t groups;
    uint32_t gdt_blocks;                /* group descriptor table, per copy */
    uint32_t ipg;                       /* inodes per group */
    uint32_t itb;                       /* inode table blocks per group */
    uint32_t lf_blocks;                 /* lost+found's size in blocks */
};

static uint32_t div_up(uint64_t a, uint64_t b)
{
    return (uint32_t)((a + b - 1) / b);
}

/* Group g: where it starts, how many blocks it has, where its bitmaps and
   inode table are, and how many of its blocks the metadata takes. */
struct group {
    uint32_t start, size;
    uint32_t block_bitmap, inode_bitmap, inode_table;
    uint32_t meta;                      /* blocks from start to the first data block */
};

static struct group group_of(const struct geometry *g, uint32_t n)
{
    struct group r;
    r.start = g->first + n * g->bpg;
    r.size = n == g->groups - 1 ? g->blocks - r.start : g->bpg;
    uint32_t pos = r.start;
    if (ext2_group_has_super(n))
        pos += 1 + g->gdt_blocks;
    r.block_bitmap = pos;
    r.inode_bitmap = pos + 1;
    r.inode_table = pos + 2;
    r.meta = pos + 2 + g->itb - r.start;
    return r;
}

/* The first data blocks of group 0: the root directory, then lost+found. */
static uint32_t root_block(const struct geometry *g)
{
    struct group g0 = group_of(g, 0);
    return g0.start + g0.meta;
}

/* Blocks group n uses (metadata, and the two directories in group 0). */
static uint32_t used_blocks(const struct geometry *g, uint32_t n)
{
    struct group r = group_of(g, n);
    return r.meta + (n == 0 ? 1 + g->lf_blocks : 0);
}

static void inodes_per_group(struct geometry *g, uint64_t inodes)
{
    uint32_t per_block = g->bs / EXT2_GOOD_OLD_INODE_SIZE;
    uint32_t ipg = div_up(inodes, g->groups);
    if (ipg < 16)
        ipg = 16;                       /* the 11 reserved ones, and some */
    ipg = div_up(ipg, per_block) * per_block;   /* whole inode table blocks */
    if (ipg > 8 * g->bs)
        ipg = 8 * g->bs;                /* one bitmap block's worth */
    g->ipg = ipg;
    g->itb = ipg / per_block;
}

static int plan(struct geometry *g, const struct ext2fmt_dev *dev, const struct ext2fmt_opts *o)
{
    uint64_t bytes = dev->bytes;
    g->bs = o->block_size ? o->block_size : (bytes < (512ull << 20) ? 1024 : 4096);
    if (g->bs != 1024 && g->bs != 2048 && g->bs != 4096)
        return -1;
    uint64_t n = bytes / g->bs;
    if (n > 0xFFFFFFFFull)
        n = 0xFFFFFFFFull;              /* ext2 counts blocks in 32 bits */
    if (n < 64)
        return -1;
    g->blocks = (uint32_t)n;
    g->first = g->bs == 1024 ? 1 : 0;
    g->bpg = 8 * g->bs;
    g->lf_blocks = 16384 / g->bs;       /* lost+found: 16 KiB, as mke2fs */
    if (g->lf_blocks > EXT2_NDIR_BLOCKS)
        g->lf_blocks = EXT2_NDIR_BLOCKS;    /* direct blocks only */

    uint32_t bpi = o->bytes_per_inode ? o->bytes_per_inode
                 : bytes < (512ull << 20) ? 4096
                 : bytes < (16ull << 30) ? 16384 : 65536;
    uint64_t inodes = bytes / bpi;

    g->groups = div_up(g->blocks - g->first, g->bpg);
    for (;;) {
        g->gdt_blocks = div_up((uint64_t)g->groups * sizeof(struct ext2_group_desc), g->bs);
        inodes_per_group(g, inodes);
        struct group last = group_of(g, g->groups - 1);
        uint32_t need = last.meta + (g->groups == 1 ? 1 + g->lf_blocks : 0) + 16;
        if (last.size >= need)
            break;
        if (g->groups == 1)
            return -1;                  /* not even one group fits */
        g->groups--;                    /* drop the stub at the end */
        g->blocks = g->first + g->groups * g->bpg;
    }
    return 0;
}

static int put(const struct ext2fmt_dev *dev, uint64_t offset, const void *data, uint32_t len)
{
    return dev->write(dev->ctx, offset, data, len) < 0 ? -2 : 0;
}

static int put_block(const struct ext2fmt_dev *dev, const struct geometry *g, uint32_t b,
                     const void *data)
{
    return put(dev, (uint64_t)b * g->bs, data, g->bs);
}

static void make_super(struct ext2_super *s, const struct geometry *g,
                       const struct ext2fmt_opts *o, uint32_t free_blocks)
{
    fill(s, 0, sizeof(*s));
    s->s_inodes_count = g->ipg * g->groups;
    s->s_blocks_count = g->blocks;
    s->s_r_blocks_count = (uint32_t)((uint64_t)g->blocks * o->reserved_percent / 100);
    s->s_free_blocks_count = free_blocks;
    s->s_free_inodes_count = g->ipg * g->groups - (EXT2_GOOD_OLD_FIRST_INO);
    s->s_first_data_block = g->first;
    uint32_t log = 0;
    while ((1024u << log) < g->bs)
        log++;
    s->s_log_block_size = log;
    s->s_log_frag_size = log;
    s->s_blocks_per_group = g->bpg;
    s->s_frags_per_group = g->bpg;
    s->s_inodes_per_group = g->ipg;
    s->s_wtime = o->now;
    s->s_max_mnt_count = -1;
    s->s_magic = EXT2_MAGIC;
    s->s_state = EXT2_VALID_FS;
    s->s_errors = EXT2_ERRORS_CONTINUE;
    s->s_lastcheck = o->now;
    s->s_creator_os = EXT2_OS_LINUX;
    s->s_rev_level = EXT2_DYNAMIC_REV;
    s->s_first_ino = EXT2_GOOD_OLD_FIRST_INO;
    s->s_inode_size = EXT2_GOOD_OLD_INODE_SIZE;
    s->s_feature_incompat = EXT2_FEATURE_INCOMPAT_FILETYPE;
    s->s_feature_ro_compat = EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER |
                             EXT2_FEATURE_RO_COMPAT_LARGE_FILE;
    copy(s->s_uuid, o->uuid, 16);
    copy(s->s_volume_name, o->label, 16);
    copy(s->s_hash_seed, o->hash_seed, 16);
    s->s_def_hash_version = 1;          /* half_md4: what mke2fs records */
    s->s_mkfs_time = o->now;
}

/* Fill blk with block j of the group descriptor table. */
static void make_gdt_block(const struct geometry *g, uint32_t j)
{
    fill(blk, 0, g->bs);
    uint32_t per = g->bs / sizeof(struct ext2_group_desc);
    struct ext2_group_desc *d = (struct ext2_group_desc *)blk;
    for (uint32_t i = 0; i < per; i++) {
        uint32_t n = j * per + i;
        if (n >= g->groups)
            break;
        struct group r = group_of(g, n);
        d[i].bg_block_bitmap = r.block_bitmap;
        d[i].bg_inode_bitmap = r.inode_bitmap;
        d[i].bg_inode_table = r.inode_table;
        d[i].bg_free_blocks_count = (uint16_t)(r.size - used_blocks(g, n));
        d[i].bg_free_inodes_count = (uint16_t)(g->ipg - (n == 0 ? EXT2_GOOD_OLD_FIRST_INO : 0));
        d[i].bg_used_dirs_count = n == 0 ? 2 : 0;
    }
}

static void make_dir_inode(struct ext2_inode *in, uint16_t mode, uint16_t links,
                           uint32_t first_block, uint32_t nblocks,
                           const struct geometry *g, uint32_t now)
{
    fill(in, 0, sizeof(*in));
    in->i_mode = (uint16_t)(EXT2_S_IFDIR | mode);
    in->i_size = nblocks * g->bs;
    in->i_atime = in->i_ctime = in->i_mtime = now;
    in->i_links_count = links;
    in->i_blocks = nblocks * (g->bs / 512);
    for (uint32_t i = 0; i < nblocks; i++)
        in->i_block[i] = first_block + i;
}

/* Put a directory entry at blk + off; returns the offset after it. */
static uint32_t dirent_at(uint32_t off, uint32_t ino, uint32_t rec_len, const char *name,
                          uint8_t type)
{
    struct ext2_dirent *e = (struct ext2_dirent *)(blk + off);
    uint32_t len = 0;
    while (name[len])
        len++;
    e->inode = ino;
    e->rec_len = (uint16_t)rec_len;
    e->name_len = (uint8_t)len;
    e->file_type = type;
    copy(e->name, name, len);
    return off + rec_len;
}

int ext2fmt_format(const struct ext2fmt_dev *dev, const struct ext2fmt_opts *o,
                   struct ext2fmt_result *out)
{
    struct geometry g;
    if (plan(&g, dev, o) < 0)
        return -1;

    uint32_t free_blocks = 0;
    for (uint32_t n = 0; n < g.groups; n++)
        free_blocks += group_of(&g, n).size - used_blocks(&g, n);

    int r;
    /* The boot area and the superblock: whatever filesystem was here before
       loses its mark. The new superblock is written last of all, so a format
       cut off leaves no volume rather than half of one. */
    if ((r = put(dev, 0, zeros, EXT2_SUPER_OFFSET + EXT2_SUPER_SIZE)) < 0)
        return r;

    static struct ext2_super sb;
    for (uint32_t n = 0; n < g.groups; n++) {
        struct group grp = group_of(&g, n);

        if (ext2_group_has_super(n)) {
            make_super(&sb, &g, o, free_blocks);
            sb.s_block_group_nr = (uint16_t)n;
            if (n > 0 && (r = put(dev, (uint64_t)grp.start * g.bs, &sb, sizeof sb)) < 0)
                return r;
            for (uint32_t j = 0; j < g.gdt_blocks; j++) {
                make_gdt_block(&g, j);
                if ((r = put_block(dev, &g, grp.start + 1 + j, blk)) < 0)
                    return r;
            }
        }

        /* Block bitmap: bit i is block start + i. */
        fill(blk, 0, g.bs);
        uint32_t used = used_blocks(&g, n);
        for (uint32_t i = 0; i < used; i++)
            set_bit(blk, i);
        for (uint32_t i = grp.size; i < 8 * g.bs; i++)
            set_bit(blk, i);            /* past the end of a short last group */
        if ((r = put_block(dev, &g, grp.block_bitmap, blk)) < 0)
            return r;

        /* Inode bitmap: bit i is inode n * ipg + i + 1. */
        fill(blk, 0, g.bs);
        if (n == 0)
            for (uint32_t i = 0; i < EXT2_GOOD_OLD_FIRST_INO; i++)
                set_bit(blk, i);        /* 1-10 reserved, 11 lost+found */
        for (uint32_t i = g.ipg; i < 8 * g.bs; i++)
            set_bit(blk, i);
        if ((r = put_block(dev, &g, grp.inode_bitmap, blk)) < 0)
            return r;

        /* Inode table. */
        uint32_t per_block = g.bs / EXT2_GOOD_OLD_INODE_SIZE;
        for (uint32_t k = 0; k < g.itb; k++) {
            const void *data = zeros;
            if (n == 0 && k * per_block < EXT2_GOOD_OLD_FIRST_INO) {
                fill(blk, 0, g.bs);
                struct ext2_inode *t = (struct ext2_inode *)blk;
                uint32_t root = EXT2_ROOT_INO - 1, lf = EXT2_GOOD_OLD_FIRST_INO - 1;
                if (root / per_block == k)
                    make_dir_inode(&t[root % per_block], 0755, 3, root_block(&g), 1, &g, o->now);
                if (lf / per_block == k)
                    make_dir_inode(&t[lf % per_block], 0700, 2, root_block(&g) + 1,
                                   g.lf_blocks, &g, o->now);
                data = blk;
            }
            if ((r = put_block(dev, &g, grp.inode_table + k, data)) < 0)
                return r;
        }
    }

    /* The root directory: ".", "..", "lost+found". */
    fill(blk, 0, g.bs);
    uint32_t off = dirent_at(0, EXT2_ROOT_INO, 12, ".", EXT2_FT_DIR);
    off = dirent_at(off, EXT2_ROOT_INO, 12, "..", EXT2_FT_DIR);
    dirent_at(off, EXT2_GOOD_OLD_FIRST_INO, g.bs - off, "lost+found", EXT2_FT_DIR);
    if ((r = put_block(dev, &g, root_block(&g), blk)) < 0)
        return r;

    /* lost+found: "." and ".." in its first block, empty blocks after (made
       beforehand, so e2fsck can put entries there without allocating). */
    fill(blk, 0, g.bs);
    off = dirent_at(0, EXT2_GOOD_OLD_FIRST_INO, 12, ".", EXT2_FT_DIR);
    dirent_at(off, EXT2_ROOT_INO, g.bs - off, "..", EXT2_FT_DIR);
    if ((r = put_block(dev, &g, root_block(&g) + 1, blk)) < 0)
        return r;
    fill(blk, 0, g.bs);
    ((struct ext2_dirent *)blk)->rec_len = (uint16_t)g.bs;   /* one unused entry */
    for (uint32_t i = 1; i < g.lf_blocks; i++)
        if ((r = put_block(dev, &g, root_block(&g) + 1 + i, blk)) < 0)
            return r;

    make_super(&sb, &g, o, free_blocks);
    if ((r = put(dev, EXT2_SUPER_OFFSET, &sb, sizeof sb)) < 0)
        return r;

    if (out) {
        out->block_size = g.bs;
        out->blocks = g.blocks;
        out->free_blocks = free_blocks;
        out->inodes = g.ipg * g.groups;
        out->groups = g.groups;
    }
    return 0;
}
