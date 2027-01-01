/*
 * ratfs_rd.c - reading a RatFS volume through block callbacks (ratfs_lib.h).
 */

#include "ratfs_lib.h"

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
int strcmp(const char *a, const char *b);

int ratfs_super_ok(const struct ratfs_super *sb, uint64_t sectors)
{
    if (memcmp(sb->magic, RATFS_MAGIC, 8) != 0 ||
        sb->version < RATFS_OLDEST_VERSION || sb->version > RATFS_VERSION ||
        !ratfs_block_size_ok(sb->block_size))
        return 0;
    return ratfs_geometry_ok(sb, sectors / (sb->block_size / RATFS_SECTOR_SIZE));
}

static int dev_rw(struct ratfs_vol *v, int write, uint32_t block, void *buf)
{
    uint64_t sector = (uint64_t)block * v->spb;
    if (sector + v->spb > v->dev->sectors)
        return RATFS_E_INVAL;
    int r = write ? v->dev->write(v->dev->ctx, sector, v->spb, buf)
                  : v->dev->read(v->dev->ctx, sector, v->spb, buf);
    return r < 0 ? RATFS_E_IO : 0;
}

/* The cache entry holding `block`, or -1. */
static int cache_find(struct ratfs_cache *c, uint32_t block)
{
    for (int i = 0; i < RATFS_CACHE_BLOCKS; i++)
        if (c->e[i].valid && c->e[i].block == block)
            return i;
    return -1;
}

/* Put a block's image into the cache (dirty), writing out the least recently
   used dirty block if there is no room. */
static int cache_put(struct ratfs_vol *v, uint32_t block, const void *buf)
{
    struct ratfs_cache *c = v->cache;
    int i = cache_find(c, block);
    if (i < 0) {
        i = 0;
        for (int k = 0; k < RATFS_CACHE_BLOCKS; k++) {
            if (!c->e[k].valid) {
                i = k;
                break;
            }
            if (c->e[k].used < c->e[i].used)
                i = k;
        }
        if (c->e[i].valid && c->e[i].dirty &&
            dev_rw(v, 1, c->e[i].block, c->e[i].data) < 0)
            return RATFS_E_IO;
        c->e[i].block = block;
        c->e[i].valid = 1;
    }
    memcpy(c->e[i].data, buf, v->bs);
    c->e[i].dirty = 1;
    c->e[i].used = ++c->tick;
    return 0;
}

int ratfs_block_read(struct ratfs_vol *v, uint32_t block, void *buf)
{
    if (v->cache) {
        int i = cache_find(v->cache, block);
        if (i >= 0) {
            memcpy(buf, v->cache->e[i].data, v->bs);
            v->cache->e[i].used = ++v->cache->tick;
            return 0;
        }
    }
    return dev_rw(v, 0, block, buf);
}

int ratfs_block_write(struct ratfs_vol *v, uint32_t block, const void *buf)
{
    if (v->cache)
        return cache_put(v, block, buf);
    return dev_rw(v, 1, block, (void *)buf);
}

int ratfs_open(struct ratfs_vol *v, const struct ratfs_dev *dev)
{
    v->dev = dev;
    v->cache = 0;
    v->from_backup = 0;
    if (dev->sectors < 2)
        return RATFS_E_FORMAT;

    /* The superblock is in the first sector whatever the block size. */
    uint8_t *s = v->dbuf;
    if (dev->read(dev->ctx, 0, 1, s) < 0)
        memset(s, 0, RATFS_SECTOR_SIZE);
    memcpy(&v->sb, s, sizeof v->sb);
    if (!ratfs_super_ok(&v->sb, dev->sectors)) {
        if (dev->read(dev->ctx, dev->sectors - 1, 1, s) < 0)
            return RATFS_E_IO;
        memcpy(&v->sb, s, sizeof v->sb);
        if (!ratfs_super_ok(&v->sb, dev->sectors))
            return RATFS_E_FORMAT;
        v->from_backup = 1;
    }
    v->bs = v->sb.block_size;
    v->spb = v->bs / RATFS_SECTOR_SIZE;
    v->ppb = ratfs_ptrs_per_block(v->bs);
    v->ipb = ratfs_inodes_per_block(v->bs);
    return 0;
}

int ratfs_inode_get(struct ratfs_vol *v, uint32_t n, struct ratfs_inode *out)
{
    if (n == 0 || n >= v->sb.inode_count)
        return RATFS_E_INVAL;
    if (ratfs_block_read(v, v->sb.inode_start + n / v->ipb, v->ibuf) < 0)
        return RATFS_E_IO;
    memcpy(out, (struct ratfs_inode *)v->ibuf + n % v->ipb, sizeof *out);
    return 0;
}

int ratfs_inode_put(struct ratfs_vol *v, uint32_t n, const struct ratfs_inode *in)
{
    if (n == 0 || n >= v->sb.inode_count)
        return RATFS_E_INVAL;
    uint32_t b = v->sb.inode_start + n / v->ipb;
    if (ratfs_block_read(v, b, v->ibuf) < 0)
        return RATFS_E_IO;
    memcpy((struct ratfs_inode *)v->ibuf + n % v->ipb, in, sizeof *in);
    return ratfs_block_write(v, b, v->ibuf);
}

int ratfs_data_block(const struct ratfs_vol *v, uint32_t b)
{
    return b >= v->sb.data_start && b < v->sb.block_count;
}

int64_t ratfs_bmap(struct ratfs_vol *v, const struct ratfs_inode *ino, uint64_t index)
{
    uint32_t idx[3];
    int level = ratfs_block_path(v->bs, index, idx);
    if (level < 0)
        return RATFS_E_INVAL;
    uint32_t b = level == 0 ? ino->direct[idx[0]]
                            : *ratfs_tree_root((struct ratfs_inode *)ino, level);
    for (int k = 0; k < level && b; k++) {
        if (!ratfs_data_block(v, b))
            return RATFS_E_INVAL;
        if (ratfs_block_read(v, b, v->pbuf[k]) < 0)
            return RATFS_E_IO;
        b = ((uint32_t *)v->pbuf[k])[idx[k]];
    }
    if (b && !ratfs_data_block(v, b))
        return RATFS_E_INVAL;
    return b;
}

int64_t ratfs_file_read(struct ratfs_vol *v, const struct ratfs_inode *ino,
                        uint64_t offset, void *buf, uint64_t len)
{
    uint64_t size = ratfs_size(ino);
    if (offset >= size)
        return 0;
    if (len > size - offset)
        len = size - offset;
    uint8_t *out = buf;
    uint64_t done = 0;
    while (done < len) {
        uint64_t pos = offset + done;
        uint64_t in_block = pos % v->bs;
        uint64_t chunk = v->bs - in_block;
        if (chunk > len - done)
            chunk = len - done;
        int64_t b = ratfs_bmap(v, ino, pos / v->bs);
        if (b < 0)
            return b;
        if (b == 0)
            memset(v->dbuf, 0, v->bs);          /* a hole */
        else if (ratfs_block_read(v, (uint32_t)b, v->dbuf) < 0)
            return RATFS_E_IO;
        memcpy(out + done, v->dbuf + in_block, chunk);
        done += chunk;
    }
    return (int64_t)done;
}

int ratfs_dir_each(struct ratfs_vol *v, uint32_t dir, ratfs_dir_fn fn, void *arg)
{
    struct ratfs_inode ino;
    if (ratfs_inode_get(v, dir, &ino) < 0)
        return RATFS_E_IO;
    if (ino.type != RATFS_DIR)
        return RATFS_E_INVAL;
    uint64_t per = v->bs / sizeof(struct ratfs_dirent);
    uint64_t count = ratfs_size(&ino) / sizeof(struct ratfs_dirent);
    for (uint64_t i = 0; i < count; i++) {
        if (i % per == 0) {
            int64_t b = ratfs_bmap(v, &ino, i / per);
            if (b < 0)
                return (int)b;
            if (b == 0)
                memset(v->dbuf, 0, v->bs);
            else if (ratfs_block_read(v, (uint32_t)b, v->dbuf) < 0)
                return RATFS_E_IO;
        }
        /* Copy it out: fn may read blocks of its own (into dbuf too). */
        struct ratfs_dirent e;
        memcpy(&e, (struct ratfs_dirent *)v->dbuf + i % per, sizeof e);
        if (!e.inode)
            continue;
        e.name[RATFS_NAME_MAX - 1] = '\0';
        int r = fn(arg, i, &e);
        if (r)
            return r;
        /* fn may have used dbuf: load this block again for the next entry. */
        if ((i + 1) % per != 0 && i + 1 < count) {
            int64_t b = ratfs_bmap(v, &ino, i / per);
            if (b < 0)
                return (int)b;
            if (b == 0)
                memset(v->dbuf, 0, v->bs);
            else if (ratfs_block_read(v, (uint32_t)b, v->dbuf) < 0)
                return RATFS_E_IO;
        }
    }
    return 0;
}

struct lookup_arg {
    const char *name;
    uint32_t found;
};

static int lookup_fn(void *arg, uint64_t index, const struct ratfs_dirent *e)
{
    (void)index;
    struct lookup_arg *a = arg;
    if (strcmp(e->name, a->name) == 0) {
        a->found = e->inode;
        return 1;
    }
    return 0;
}

int64_t ratfs_lookup(struct ratfs_vol *v, uint32_t dir, const char *name)
{
    struct lookup_arg a = { name, 0 };
    int r = ratfs_dir_each(v, dir, lookup_fn, &a);
    if (r < 0)
        return r;
    return a.found;
}
