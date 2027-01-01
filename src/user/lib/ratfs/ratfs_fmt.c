/*
 * ratfs_fmt.c - format a device as RatFS and fill it (ratfs_lib.h).
 *
 * Blocks and inodes are handed out one after another, as mkratfs always
 * did, so the bitmaps need not be held: at the end every block below
 * next_block and every inode below next_inode is in use. File data goes
 * straight to the device; directory, pointer and inode blocks go through a
 * small write-back cache, since they are changed many times. Block 0 is
 * zeroed first and the superblock written last: until then the device does
 * not read as RatFS.
 */

#include "ratfs_lib.h"

void *memcpy(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
size_t strlen(const char *s);

static const uint8_t zeros[RATFS_MAX_BLOCK_SIZE];

static int raw_write(struct ratfs_build *b, uint32_t block, const void *buf)
{
    const struct ratfs_dev *d = b->v.dev;
    return d->write(d->ctx, (uint64_t)block * b->v.spb, b->v.spb, buf) < 0 ? RATFS_E_IO : 0;
}

static int64_t alloc_block(struct ratfs_build *b)
{
    if (b->next_block >= b->v.sb.block_count)
        return RATFS_E_NOSPC;
    return b->next_block++;
}

/* A new pointer or directory block: zeroed, in the cache. */
static int64_t alloc_zeroed(struct ratfs_build *b)
{
    int64_t n = alloc_block(b);
    if (n < 0)
        return n;
    if (ratfs_block_write(&b->v, (uint32_t)n, zeros) < 0)
        return RATFS_E_IO;
    return n;
}

static int64_t alloc_inode(struct ratfs_build *b)
{
    if (b->next_inode >= b->v.sb.inode_count)
        return RATFS_E_NOSPC;
    return b->next_inode++;
}

/* Make `blk` block `index` of the file *ino, creating pointer blocks on the
   way. The caller writes the inode back. */
static int set_block(struct ratfs_build *b, struct ratfs_inode *ino, uint64_t index, uint32_t blk)
{
    uint32_t idx[3];
    int level = ratfs_block_path(b->v.bs, index, idx);
    if (level < 0)
        return RATFS_E_NOSPC;               /* past the largest file */
    if (level == 0) {
        ino->direct[idx[0]] = blk;
        return 0;
    }
    uint32_t *root = ratfs_tree_root(ino, level);
    if (!*root) {
        int64_t n = alloc_zeroed(b);
        if (n < 0)
            return (int)n;
        *root = (uint32_t)n;
    }
    uint32_t cur = *root;
    for (int k = 0; k < level; k++) {
        uint32_t *p = (uint32_t *)b->v.pbuf[k];
        if (ratfs_block_read(&b->v, cur, p) < 0)
            return RATFS_E_IO;
        if (k == level - 1) {
            p[idx[k]] = blk;
            return ratfs_block_write(&b->v, cur, p);
        }
        if (!p[idx[k]]) {
            int64_t n = alloc_zeroed(b);
            if (n < 0)
                return (int)n;
            p[idx[k]] = (uint32_t)n;
            if (ratfs_block_write(&b->v, cur, p) < 0)
                return RATFS_E_IO;
        }
        cur = p[idx[k]];
    }
    return 0;
}

static int name_ok(const char *name)
{
    size_t n = strlen(name);
    if (n == 0 || n >= RATFS_NAME_MAX)
        return 0;
    for (size_t i = 0; i < n; i++)
        if (name[i] == '/')
            return 0;
    return 1;
}

/* Append the entry (inode, name) to directory dir. */
static int add_entry(struct ratfs_build *b, uint32_t dir, const char *name, uint32_t inode)
{
    struct ratfs_inode d;
    if (ratfs_inode_get(&b->v, dir, &d) < 0)
        return RATFS_E_IO;
    uint64_t per = b->v.bs / sizeof(struct ratfs_dirent);
    uint64_t n = ratfs_size(&d) / sizeof(struct ratfs_dirent);
    int64_t blk;
    if (n % per == 0) {
        blk = alloc_zeroed(b);
        if (blk < 0)
            return (int)blk;
        int r = set_block(b, &d, n / per, (uint32_t)blk);
        if (r < 0)
            return r;
    } else {
        blk = ratfs_bmap(&b->v, &d, n / per);
        if (blk <= 0)
            return RATFS_E_IO;
    }
    if (ratfs_block_read(&b->v, (uint32_t)blk, b->v.dbuf) < 0)
        return RATFS_E_IO;
    struct ratfs_dirent *e = (struct ratfs_dirent *)b->v.dbuf + n % per;
    memset(e, 0, sizeof *e);
    e->inode = inode;
    memcpy(e->name, name, strlen(name) + 1);
    if (ratfs_block_write(&b->v, (uint32_t)blk, b->v.dbuf) < 0)
        return RATFS_E_IO;
    ratfs_set_size(&d, ratfs_size(&d) + sizeof(struct ratfs_dirent));
    return ratfs_inode_put(&b->v, dir, &d);
}

static int64_t new_inode(struct ratfs_build *b, uint16_t type, uint32_t mode, uint32_t uid, uint32_t gid)
{
    int64_t n = alloc_inode(b);
    if (n < 0)
        return n;
    struct ratfs_inode ino;
    memset(&ino, 0, sizeof ino);
    ino.type = type;
    ino.mode = (uint16_t)mode;
    ino.uid = uid;
    ino.gid = gid;
    ino.mtime = b->mtime;
    if (ratfs_inode_put(&b->v, (uint32_t)n, &ino) < 0)
        return RATFS_E_IO;
    return n;
}

int ratfs_fmt_begin(struct ratfs_build *b, const struct ratfs_dev *dev,
                    const struct ratfs_fmt_opts *opts)
{
    memset(b, 0, sizeof *b);
    b->mtime = opts->mtime;
    uint32_t bs = opts->block_size ? opts->block_size : 4096;
    if (!ratfs_block_size_ok(bs))
        return RATFS_E_INVAL;
    uint32_t spb = bs / RATFS_SECTOR_SIZE;
    uint64_t dev_blocks = dev->sectors / spb;
    uint64_t blocks = opts->blocks ? opts->blocks : dev_blocks;
    if (blocks > dev_blocks)
        return RATFS_E_INVAL;
    if (blocks > 0xFFFFFFFFull)
        blocks = 0xFFFFFFFFull;             /* block numbers are 32-bit */
    if (blocks * bs < 64 * 1024)
        return RATFS_E_INVAL;

    uint64_t inodes = opts->inodes;
    if (!inodes) {
        inodes = blocks * bs / 16384;
        if (inodes < 256)
            inodes = 256;
        if (inodes > 1048576)
            inodes = 1048576;
    }
    if (inodes < 16 || inodes > 0xFFFFFFFFull)
        return RATFS_E_INVAL;

    struct ratfs_super *sb = &b->v.sb;
    uint64_t bits = (uint64_t)bs * 8;
    memcpy(sb->magic, RATFS_MAGIC, 8);
    sb->version = RATFS_VERSION;
    sb->block_size = bs;
    sb->block_count = (uint32_t)blocks;
    sb->bitmap_start = 1;
    sb->bitmap_blocks = (uint32_t)((blocks + bits - 1) / bits);
    sb->ibitmap_start = sb->bitmap_start + sb->bitmap_blocks;
    sb->ibitmap_blocks = (uint32_t)((inodes + bits - 1) / bits);
    sb->inode_start = sb->ibitmap_start + sb->ibitmap_blocks;
    sb->inode_count = (uint32_t)inodes;
    sb->inode_blocks = (uint32_t)((inodes * sizeof(struct ratfs_inode) + bs - 1) / bs);
    sb->journal_blocks = opts->journal_blocks;
    sb->journal_start = opts->journal_blocks ? sb->inode_start + sb->inode_blocks : 0;
    uint64_t data_start = (uint64_t)sb->inode_start + sb->inode_blocks + opts->journal_blocks;
    if (data_start + 1 >= blocks)
        return RATFS_E_NOSPC;               /* no room even for the root */
    sb->data_start = (uint32_t)data_start;

    b->v.dev = dev;
    b->v.bs = bs;
    b->v.spb = spb;
    b->v.ppb = ratfs_ptrs_per_block(bs);
    b->v.ipb = ratfs_inodes_per_block(bs);
    b->v.cache = &b->cache;

    /* Block 0 first, so a half-made volume does not read as RatFS; then the
       inode table (a used inode is one with a type) and the journal (an empty
       one has no header). The bitmaps are written whole at the end. */
    for (uint32_t i = 0; i < sb->data_start; i++)
        if ((i == 0 || i >= sb->inode_start) && raw_write(b, i, zeros) < 0)
            return RATFS_E_IO;

    b->next_block = sb->data_start;
    b->next_inode = RATFS_ROOT;
    int64_t root = new_inode(b, RATFS_DIR, 0755, 0, 0);
    if (root != RATFS_ROOT ||
        add_entry(b, RATFS_ROOT, ".", RATFS_ROOT) < 0 ||
        add_entry(b, RATFS_ROOT, "..", RATFS_ROOT) < 0)     /* the root's parent: itself */
        return RATFS_E_IO;
    b->dirs = 1;
    return 0;
}

int ratfs_fmt_close(struct ratfs_build *b)
{
    if (!b->cur)
        return 0;
    if (b->tail_len) {
        memset(b->tail + b->tail_len, 0, b->v.bs - b->tail_len);
        int64_t blk = alloc_block(b);
        if (blk < 0)
            return (int)blk;
        if (raw_write(b, (uint32_t)blk, b->tail) < 0)
            return RATFS_E_IO;
        int r = set_block(b, &b->cur_ino, b->cur_blocks++, (uint32_t)blk);
        if (r < 0)
            return r;
        b->tail_len = 0;
    }
    uint32_t n = b->cur;
    b->cur = 0;
    return ratfs_inode_put(&b->v, n, &b->cur_ino);
}

int64_t ratfs_fmt_mkdir(struct ratfs_build *b, uint32_t parent, const char *name,
                        uint32_t mode, uint32_t uid, uint32_t gid)
{
    if (!name_ok(name))
        return RATFS_E_INVAL;
    int r = ratfs_fmt_close(b);
    if (r < 0)
        return r;
    int64_t n = new_inode(b, RATFS_DIR, mode, uid, gid);
    if (n < 0)
        return n;
    if ((r = add_entry(b, (uint32_t)n, ".", (uint32_t)n)) < 0 ||
        (r = add_entry(b, (uint32_t)n, "..", parent)) < 0 ||
        (r = add_entry(b, parent, name, (uint32_t)n)) < 0)
        return r;
    b->dirs++;
    return n;
}

int64_t ratfs_fmt_create(struct ratfs_build *b, uint32_t parent, const char *name,
                         uint16_t type, uint32_t mode, uint32_t uid, uint32_t gid)
{
    if (!name_ok(name) || (type != RATFS_FILE && type != RATFS_SYMLINK))
        return RATFS_E_INVAL;
    int r = ratfs_fmt_close(b);
    if (r < 0)
        return r;
    int64_t n = new_inode(b, type, mode, uid, gid);
    if (n < 0)
        return n;
    if ((r = add_entry(b, parent, name, (uint32_t)n)) < 0)
        return r;
    if (ratfs_inode_get(&b->v, (uint32_t)n, &b->cur_ino) < 0)
        return RATFS_E_IO;
    b->cur = (uint32_t)n;
    b->cur_blocks = 0;
    b->tail_len = 0;
    b->files++;
    return n;
}

int ratfs_fmt_append(struct ratfs_build *b, const void *data, uint64_t len)
{
    if (!b->cur)
        return RATFS_E_INVAL;
    uint64_t size = ratfs_size(&b->cur_ino);
    if (size + len < size || size + len > ratfs_max_file_size(b->v.bs))
        return RATFS_E_NOSPC;
    const uint8_t *p = data;
    while (len) {
        uint32_t chunk = b->v.bs - b->tail_len;
        if (chunk > len)
            chunk = (uint32_t)len;
        memcpy(b->tail + b->tail_len, p, chunk);
        b->tail_len += chunk;
        p += chunk;
        len -= chunk;
        size += chunk;
        if (b->tail_len == b->v.bs) {
            int64_t blk = alloc_block(b);
            if (blk < 0)
                return (int)blk;
            if (raw_write(b, (uint32_t)blk, b->tail) < 0)
                return RATFS_E_IO;
            int r = set_block(b, &b->cur_ino, b->cur_blocks++, (uint32_t)blk);
            if (r < 0)
                return r;
            b->tail_len = 0;
        }
    }
    ratfs_set_size(&b->cur_ino, size);
    return 0;
}

int ratfs_fmt_attrs(struct ratfs_build *b, uint32_t n, uint32_t mode, uint32_t uid, uint32_t gid)
{
    struct ratfs_inode local, *ino = n == b->cur ? &b->cur_ino : &local;
    if (ino == &local && ratfs_inode_get(&b->v, n, &local) < 0)
        return RATFS_E_IO;
    ino->mode = (uint16_t)mode;
    ino->uid = uid;
    ino->gid = gid;
    return ino == &local ? ratfs_inode_put(&b->v, n, &local) : 0;
}

int ratfs_fmt_time(struct ratfs_build *b, uint32_t n, uint32_t mtime)
{
    struct ratfs_inode local, *ino = n == b->cur ? &b->cur_ino : &local;
    if (ino == &local && ratfs_inode_get(&b->v, n, &local) < 0)
        return RATFS_E_IO;
    ino->mtime = mtime;
    return ino == &local ? ratfs_inode_put(&b->v, n, &local) : 0;
}

int64_t ratfs_fmt_lookup(struct ratfs_build *b, uint32_t dir, const char *name)
{
    return ratfs_lookup(&b->v, dir, name);
}

/* Write a bitmap: `blocks` blocks from `start`, the first `used` bits set. */
static int write_bitmap(struct ratfs_build *b, uint32_t start, uint32_t blocks, uint64_t used)
{
    uint64_t bits = (uint64_t)b->v.bs * 8;
    uint8_t *buf = b->v.dbuf;
    for (uint32_t i = 0; i < blocks; i++) {
        uint64_t first = i * bits;
        uint64_t n = used > first ? used - first : 0;   /* bits set in this block */
        if (n > bits)
            n = bits;
        memset(buf, 0, b->v.bs);
        memset(buf, 0xFF, n / 8);
        if (n % 8)
            buf[n / 8] = (uint8_t)((1u << (n % 8)) - 1);
        if (raw_write(b, start + i, buf) < 0)
            return RATFS_E_IO;
    }
    return 0;
}

int ratfs_fmt_finish(struct ratfs_build *b)
{
    int r = ratfs_fmt_close(b);
    if (r < 0)
        return r;
    struct ratfs_cache *c = &b->cache;
    for (int i = 0; i < RATFS_CACHE_BLOCKS; i++)
        if (c->e[i].valid && c->e[i].dirty) {
            if (raw_write(b, c->e[i].block, c->e[i].data) < 0)
                return RATFS_E_IO;
            c->e[i].dirty = 0;
        }

    struct ratfs_super *sb = &b->v.sb;
    if (write_bitmap(b, sb->bitmap_start, sb->bitmap_blocks, b->next_block) < 0 ||
        write_bitmap(b, sb->ibitmap_start, sb->ibitmap_blocks, b->next_inode) < 0)
        return RATFS_E_IO;
    sb->free_inodes = sb->inode_count - b->next_inode;
    sb->free_blocks = sb->block_count - b->next_block;
    sb->state = RATFS_STATE_CLEAN;

    uint8_t *buf = b->v.dbuf;
    memset(buf, 0, b->v.bs);
    memcpy(buf, sb, sizeof *sb);
    return raw_write(b, 0, buf);            /* last: now it is RatFS */
}

/* ---- Copying a whole tree in (diskinit, mkbootdisk, leptinstall) ---- */

struct copy_ctx {
    struct ratfs_build *b;
    struct ratfs_vol *src;
    uint8_t *buf;
    uint64_t buf_len;
    uint32_t to;                        /* the directory being filled */
    uint32_t files;
    const uint32_t *skip;               /* inodes of src not to copy (0s ignored) */
    int nskip;
};

static int copy_entry(void *arg, uint64_t index, const struct ratfs_dirent *e)
{
    (void)index;
    struct copy_ctx *c = arg;
    if ((e->name[0] == '.' && e->name[1] == '\0') ||
        (e->name[0] == '.' && e->name[1] == '.' && e->name[2] == '\0'))
        return 0;
    for (int i = 0; i < c->nskip; i++)
        if (c->skip[i] && e->inode == c->skip[i])
            return 0;
    struct ratfs_inode ino;
    if (ratfs_inode_get(c->src, e->inode, &ino) < 0)
        return RATFS_E_IO;
    if (ino.type == RATFS_DIR) {
        int64_t n = ratfs_fmt_mkdir(c->b, c->to, e->name, ino.mode, ino.uid, ino.gid);
        if (n < 0)
            return (int)n;
        if (ratfs_fmt_time(c->b, (uint32_t)n, ino.mtime) < 0)
            return RATFS_E_IO;
        uint32_t parent = c->to;
        c->to = (uint32_t)n;
        int r = ratfs_dir_each(c->src, e->inode, copy_entry, c);
        c->to = parent;
        return r;
    }
    if (ino.type != RATFS_FILE && ino.type != RATFS_SYMLINK)
        return 0;
    int64_t n = ratfs_fmt_create(c->b, c->to, e->name, ino.type, ino.mode, ino.uid, ino.gid);
    if (n < 0)
        return (int)n;
    if (ratfs_fmt_time(c->b, (uint32_t)n, ino.mtime) < 0)
        return RATFS_E_IO;
    uint64_t size = ratfs_size(&ino);
    for (uint64_t off = 0; off < size; ) {
        int64_t r = ratfs_file_read(c->src, &ino, off, c->buf, c->buf_len);
        if (r <= 0)
            return r < 0 ? (int)r : RATFS_E_IO;
        int w = ratfs_fmt_append(c->b, c->buf, (uint64_t)r);
        if (w < 0)
            return w;
        off += (uint64_t)r;
    }
    c->files++;
    return 0;
}

int ratfs_fmt_copy_tree(struct ratfs_build *b, struct ratfs_vol *src, void *buf,
                        uint64_t buf_len)
{
    return ratfs_fmt_copy_tree_skip(b, src, buf, buf_len, NULL, 0);
}

int ratfs_fmt_copy_tree_skip(struct ratfs_build *b, struct ratfs_vol *src, void *buf,
                             uint64_t buf_len, const uint32_t *skip, int nskip)
{
    struct ratfs_inode top;
    if (ratfs_inode_get(src, RATFS_ROOT, &top) == 0) {
        ratfs_fmt_attrs(b, RATFS_ROOT, top.mode, top.uid, top.gid);
        ratfs_fmt_time(b, RATFS_ROOT, top.mtime);
    }
    struct copy_ctx c = { b, src, buf, buf_len, RATFS_ROOT, 0, skip, nskip };
    int r = ratfs_dir_each(src, RATFS_ROOT, copy_entry, &c);
    return r < 0 ? r : (int)c.files;
}
