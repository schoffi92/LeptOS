/*
 * fs - the RatFS filesystem server.
 *
 * An ordinary user process with no hardware rights at all: it reaches the
 * disk only by calling the block driver ("drive"), and serves files to
 * anyone who calls "fs" (protocol: rat/fs.h, format: rat/ratfs.h).
 *
 * Nothing is held whole in memory, so a volume may be as big as the
 * format allows (32-bit block numbers: 16 TiB at 4 KiB blocks). Blocks pass
 * through a cache of 1/64 of the RAM, which is write-through: every change is on the
 * disk before the request is answered (no cache to lose). The bitmaps are
 * read a block at a time through it; free counts live in the superblock.
 *
 * Clean state (v9): on the persistent disk the superblock says "in use"
 * from just before the first change until the server has been idle for 2
 * seconds, then "clean" with exact free counts. A volume that is not clean
 * had its server stopped mid-change: the checker (fsck.ratfs, which the
 * kernel runs on the root before starting us) repairs it. The server does
 * no repair of its own; it serves an unchecked volume with a warning.
 *
 * The server claims its device (BLOCK_CLAIM): while it runs, nobody else
 * may write to it, not even a checker.
 *
 * Everything read from the disk is checked before use: a damaged image
 * must give errors, not make the server read or write the wrong blocks.
 *
 * Directories (RatFS v4) are files of name -> inode entries; paths are
 * resolved from the root one component at a time.
 *
 * Permissions (RatFS v5): every inode has an owner, a group and rwx bits.
 * The caller's uid and gid come from the kernel with each call (accept);
 * files are read and written through handles bound to the caller's pid.
 * The rules are in rat/fs.h.
 *
 * The block size (512, 2048 or 4096 bytes) comes from the superblock. The
 * block device works in 512-byte sectors, so one filesystem block is 1, 4
 * or 8 sectors.
 */

#include "rat.h"
#include "wallclock.h"
#include "automount.h"
#include "parttable/parttable.h"
#include <rat/block.h>
#include <rat/mount.h>
#include <rat/fs.h>
#include <rat/ratfs.h>

_Static_assert(RATFS_SECTOR_SIZE == BLOCK_SIZE, "device sectors are 512 bytes");
_Static_assert(RATFS_MAX_BLOCK_SIZE / BLOCK_SIZE <= BLOCK_MAX_PER_REQUEST,
               "one filesystem block must fit in one block request");
_Static_assert(FS_NAME_MAX >= RATFS_NAME_MAX, "a RatFS name must fit in a reply");

#define MAX_BS RATFS_MAX_BLOCK_SIZE
#define MAX_JOURNAL_BYTES (128 * 1024)  /* sanity cap on the journal region */
#define CHUNK_BLOCKS 64             /* the block cache grows by 256 KiB */
#define CACHE_MAX    16384          /* and holds at most 64 MiB (cache_size) */
#define CACHE_HEADS  4096
#define IDLE_MS      2000           /* idle this long: the volume is marked clean */

static uint64_t drive;
static char served_device[RAT_NAME_MAX];    /* FS_STATFS names it */
static char mount_at[MOUNT_POINT_MAX];      /* a partition's /mnt/<device>; "" for the root */
static int is_root;                         /* serving "/": never stops */
static int stopping;                        /* FS_SHUTDOWN answered: end after the reply */

int64_t fs_umount(const char *at);          /* lib/fs.c */
static struct ratfs_super sb;
static int mounted;                      /* set once mount() is done */
static int track_state;                  /* the persistent disk: keep sb.state */
static uint32_t block_hint;              /* where the next block search starts */
static uint32_t inode_hint;              /* and the next inode search */

/* Set by mount() from the superblock. */
static uint32_t bs = RATFS_SECTOR_SIZE;  /* block size in bytes */
static uint32_t spb = 1;                 /* device sectors per block */
static uint32_t ppb;                     /* block numbers per pointer block */
static uint32_t ipb;                     /* inodes per block */
static uint64_t max_file_size;
static int journal_on;                   /* journal active (persistent device + region) */

/*
 * Working buffers. Static, not on the stack: with 4 KiB blocks, a data
 * block plus a pointer block for each level of a recursive walk would take
 * most of the 16 KiB user stack. The server handles one request at a time,
 * so each buffer has exactly one user at any moment:
 *   ptr_buf[0]       pointer_get
 *   ptr_buf[1..3]    the tree walks, one per level (they recurse), and file_cut
 */
static uint8_t blk_buf[MAX_BS];
static uint32_t ptr_buf[4][MAX_BS / 4];
static const uint8_t zero_block[MAX_BS];
static uint8_t inode_blk[MAX_BS];   /* read_inode/write_inode only, its own buffer */
static uint8_t bitmap_buf[MAX_BS];  /* set_used/set_inode_used: the changed bitmap block */

/* ------------------------------------------------------------------------ */
/* The block device                                                         */
/* ------------------------------------------------------------------------ */

static struct {
    struct block_request rq;
    uint8_t data[MAX_BS];
} dev_req;

static struct {
    struct block_reply rp;
    uint8_t data[MAX_BS];
} dev_rep;

/*
 * The block cache: the blocks read or written last, least recently used out
 * first. Write-through, so it never holds anything the disk does not. Keyed
 * by block number, so it is emptied whenever the block size changes (while
 * the superblock is being found).
 *
 * It may hold cache_limit blocks (cache_size decides), and takes memory for
 * them a chunk at a time as it fills, so a volume little used costs little.
 * `heads` finds a block (chains by its number's low bits); newer/older are
 * the order of use. All are entry numbers, NONE for no entry.
 */
#define NONE (-1)
static struct cache_entry {
    uint32_t block;
    int valid;                      /* in a chain */
    int next;                       /* the next in its chain */
    int newer, older;
} cache[CACHE_MAX];
static uint8_t cache_first[CHUNK_BLOCKS][MAX_BS];   /* chunk 0: there is always one */
static uint8_t (*chunks[CACHE_MAX / CHUNK_BLOCKS])[MAX_BS] = { cache_first };
static int cache_limit = CHUNK_BLOCKS;
static int cache_count;             /* entries in use so far, 0..cache_limit */
static int heads[CACHE_HEADS];
static int newest = NONE, oldest = NONE;

static uint8_t *cache_data(int i)
{
    return chunks[i / CHUNK_BLOCKS][i % CHUNK_BLOCKS];
}

static void cache_reset(void)
{
    for (int i = 0; i < CACHE_HEADS; i++)
        heads[i] = NONE;
    cache_count = 0;
    newest = oldest = NONE;
}

/* How much to hold: 1/64 of the RAM for a disk; a RAM drive is as fast as
   the cache, so one chunk. */
static void cache_size(int persistent)
{
    struct rat_procstat ps = { .max = 0 };
    uint64_t n = 0;
    if (persistent && sys_procstat(&ps) >= 0)
        n = ps.mem_total_kib * 1024 / 64 / MAX_BS;
    if (n > CACHE_MAX)
        n = CACHE_MAX;
    cache_limit = n < CHUNK_BLOCKS ? CHUNK_BLOCKS : (int)(n - n % CHUNK_BLOCKS);
}

static void use_unlink(int i)
{
    struct cache_entry *e = &cache[i];
    if (e->newer != NONE) cache[e->newer].older = e->older; else newest = e->older;
    if (e->older != NONE) cache[e->older].newer = e->newer; else oldest = e->newer;
}

static void use_newest(int i)
{
    cache[i].newer = NONE;
    cache[i].older = newest;
    if (newest != NONE) cache[newest].newer = i; else oldest = i;
    newest = i;
}

static int cache_find(uint32_t block)
{
    for (int i = heads[block % CACHE_HEADS]; i != NONE; i = cache[i].next)
        if (cache[i].block == block) {
            if (i != newest) {
                use_unlink(i);
                use_newest(i);
            }
            return i;
        }
    return NONE;
}

/* Entry i no longer holds its block. */
static void cache_drop(int i)
{
    if (!cache[i].valid)
        return;
    int *at = &heads[cache[i].block % CACHE_HEADS];
    while (*at != i)
        at = &cache[*at].next;
    *at = cache[i].next;
    cache[i].valid = 0;
}

/* An entry for `block`, which has none: a new one while there may be more,
   else the least recently used. Its data is the caller's to fill. */
static int cache_slot(uint32_t block)
{
    if (cache_count < cache_limit && !chunks[cache_count / CHUNK_BLOCKS]) {
        int64_t a = sys_mmap(0, sizeof cache_first);
        if (a < 0)
            cache_limit = cache_count;      /* no more memory: as big as it is */
        else
            chunks[cache_count / CHUNK_BLOCKS] = (uint8_t (*)[MAX_BS])a;
    }
    int i;
    if (cache_count < cache_limit) {
        i = cache_count++;
        cache[i].valid = 0;
    } else {
        i = oldest;
        use_unlink(i);
        cache_drop(i);
    }
    use_newest(i);
    cache[i].block = block;
    cache[i].valid = 1;
    cache[i].next = heads[block % CACHE_HEADS];
    heads[block % CACHE_HEADS] = i;
    return i;
}

/* Filesystem block `block` = device sectors block * spb ... + spb - 1.
   Its cached image, loaded if need be: valid until the next cache use. */
static uint8_t *cache_get(uint32_t block)
{
    int i = cache_find(block);
    if (i >= 0)
        return cache_data(i);
    struct block_request rq = { .op = BLOCK_READ, .count = spb,
                                .first = (uint64_t)block * spb };
    int64_t n = sys_call(drive, &rq, sizeof(rq), &dev_rep, sizeof(dev_rep.rp) + bs);
    if (n != (int64_t)(sizeof(dev_rep.rp) + bs) || dev_rep.rp.status != 0)
        return NULL;
    i = cache_slot(block);
    memcpy(cache_data(i), dev_rep.data, bs);
    return cache_data(i);
}

static int dev_read_raw(uint32_t block, void *out)
{
    uint8_t *p = cache_get(block);
    if (!p)
        return RAT_EIO;
    memcpy(out, p, bs);
    return 0;
}

static int dev_write_raw(uint32_t block, const void *in)
{
    dev_req.rq = (struct block_request){ .op = BLOCK_WRITE, .count = spb,
                                         .first = (uint64_t)block * spb };
    memcpy(dev_req.data, in, bs);
    struct block_reply rp;
    int64_t n = sys_call(drive, &dev_req, sizeof(dev_req.rq) + bs, &rp, sizeof(rp));
    int i = cache_find(block);
    if (n != (int64_t)sizeof(rp) || rp.status != 0) {
        if (i >= 0)
            cache_drop(i);                  /* unknown now: read it again */
        return RAT_EIO;
    }
    if (i < 0)
        i = cache_slot(block);
    memcpy(cache_data(i), dev_req.data, bs);    /* `in` may be in the cache itself */
    return 0;
}

/* The superblock (with the counts and state) to block 0's first sector. */
static int write_super(void)
{
    static uint8_t buf[MAX_BS];
    if (dev_read_raw(0, buf) < 0)
        return RAT_EIO;
    memcpy(buf, &sb, sizeof(sb));
    return dev_write_raw(0, buf);
}

/* Before the first change to a clean volume: say "in use" on the disk, so a
   stop before the next clean mark is noticed at the next mount. */
static void about_to_change(void)
{
    if (mounted && track_state && sb.state == RATFS_STATE_CLEAN) {
        sb.state = RATFS_STATE_IN_USE;
        write_super();
    }
}

/* Idle: everything is on the disk; write the exact counts and "clean". */
static void mark_clean(void)
{
    if (mounted && track_state && sb.state == RATFS_STATE_IN_USE) {
        sb.state = RATFS_STATE_CLEAN;
        write_super();
    }
}

/*
 * A metadata transaction. While one is open (jtx_active), every block a write
 * would send to the device is held in RAM instead -- and a read of a held block
 * returns that held image -- so the operation sees a consistent overlay and the
 * device is untouched until jcommit() applies the whole group atomically. Only
 * the journaled paths (rename, file_cut) open one; with the journal off nothing opens one
 * and dev_read/dev_write are the raw device, exactly as before.
 */
static int jtx_active;
static uint32_t jtx_count;
static uint32_t jtx_block[RATFS_JRN_MAX];
static uint8_t jtx_image[RATFS_JRN_MAX][MAX_BS];

static int jtx_find(uint32_t block)
{
    for (uint32_t i = 0; i < jtx_count; i++)
        if (jtx_block[i] == block)
            return (int)i;
    return -1;
}

static int jstage(uint32_t block, const void *image)
{
    int i = jtx_find(block);                /* same block again: last write wins */
    if (i < 0) {
        if (jtx_count >= RATFS_JRN_MAX)
            return RAT_EFULL;               /* transaction too large */
        i = (int)jtx_count++;
        jtx_block[i] = block;
    }
    memcpy(jtx_image[i], image, bs);
    return 0;
}

static int dev_read(uint32_t block, void *out)
{
    if (jtx_active) {
        int i = jtx_find(block);
        if (i >= 0) {
            memcpy(out, jtx_image[i], bs);
            return 0;
        }
    }
    return dev_read_raw(block, out);
}

static int dev_write(uint32_t block, const void *in)
{
    about_to_change();
    if (jtx_active)
        return jstage(block, in);
    return dev_write_raw(block, in);
}

/* Defined later (they need the superblock layout); used by rename and file_cut above them. */
static void jbegin(void);
static void jabort(void);
static int jcommit(void);

/* ------------------------------------------------------------------------ */
/* Metadata                                                                 */
/* ------------------------------------------------------------------------ */

/* A metadata block as the operation sees it: a transaction's staged image
   if it holds one, else the cached block. Valid until the next block read;
   NULL if it cannot be read. */
static uint8_t *meta_block(uint32_t block)
{
    if (jtx_active) {
        int i = jtx_find(block);
        if (i >= 0)
            return jtx_image[i];
    }
    return cache_get(block);
}

/* Bit n of a bitmap that starts at block `start` (1 = used); an unreadable
   bitmap block reads as "used", so nothing is handed out twice. */
static int bitmap_bit(uint32_t start, uint32_t n)
{
    const uint8_t *p = meta_block(start + n / (bs * 8));
    uint32_t k = n % (bs * 8);
    return p ? (p[k / 8] >> (k % 8)) & 1 : 1;
}

/* Change one bit and write back the bitmap block that holds it. */
static int bitmap_set(uint32_t start, uint32_t n, int used)
{
    uint32_t block = start + n / (bs * 8);
    const uint8_t *p = meta_block(block);
    if (!p)
        return RAT_EIO;
    memcpy(bitmap_buf, p, bs);
    uint32_t k = n % (bs * 8);
    if (used)
        bitmap_buf[k / 8] |= (uint8_t)(1 << (k % 8));
    else
        bitmap_buf[k / 8] &= (uint8_t)~(1 << (k % 8));
    return dev_write(block, bitmap_buf);
}

static int set_used(uint32_t b, int used)      { return bitmap_set(sb.bitmap_start, b, used); }

/* The inode bitmap works exactly like the block bitmap: one bit per inode,
   1 = in use. It lets alloc_inode find a free inode without reading any inode. */
static int inode_bit(uint32_t n)               { return bitmap_bit(sb.ibitmap_start, n); }
static int set_inode_used(uint32_t n, int used) { return bitmap_set(sb.ibitmap_start, n, used); }

/* The first 0 bit at or after `from` (wrapping at `bits`, skipping bits
   below `low`) in the bitmap at `start`; -1 if none. Whole 0xFF bytes are
   skipped, a bitmap block at a time. */
static int64_t bitmap_find_free(uint32_t start, uint32_t low, uint32_t bits, uint32_t from)
{
    if (from < low || from >= bits)
        from = low;
    uint64_t per = (uint64_t)bs * 8;
    uint64_t total = bits - low;            /* bits to look at, once each */
    uint64_t n = from;
    for (uint64_t looked = 0; looked < total; ) {
        const uint8_t *p = meta_block(start + (uint32_t)(n / per));
        if (!p)
            return -1;
        uint64_t k = n % per;
        uint64_t stop = n - k + per;        /* the end of this bitmap block */
        if (stop > bits)
            stop = bits;
        while (n < stop && looked < total) {
            if (k % 8 == 0 && n + 8 <= stop && p[k / 8] == 0xFF) {
                n += 8;                     /* a full byte */
                k += 8;
                looked += 8;
                continue;
            }
            if (!((p[k / 8] >> (k % 8)) & 1))
                return (int64_t)n;
            n++;
            k++;
            looked++;
        }
        if (n >= bits)
            n = low;                        /* wrap around */
    }
    return -1;
}

/* The time for an inode's mtime; 0 ("not known") without a clock. */
static uint32_t now(void)
{
    return (uint32_t)wall_seconds();
}

/* Inodes are no longer held resident: read one out of its table block into a
   caller-owned struct (private storage, so it is safe to keep across other
   block reads), and write one back by splicing it into its block. */
static int read_inode(uint32_t n, struct ratfs_inode *out)
{
    if (dev_read(sb.inode_start + n / ipb, inode_blk) < 0)
        return RAT_EIO;
    memcpy(out, (struct ratfs_inode *)inode_blk + (n % ipb), sizeof *out);
    return 0;
}

static int write_inode(uint32_t n, const struct ratfs_inode *in)
{
    if (dev_read(sb.inode_start + n / ipb, inode_blk) < 0)
        return RAT_EIO;
    memcpy((struct ratfs_inode *)inode_blk + (n % ipb), in, sizeof *in);
    return dev_write(sb.inode_start + n / ipb, inode_blk);
}

/* Is b a block a file may point to? Anything else is damage. */
static int data_block_ok(uint32_t b)
{
    return b >= sb.data_start && b < sb.block_count;
}

/* A free block, zeroed on disk (new file blocks and indirect blocks must
   read as zeros), and marked used. The search goes on from the last one
   handed out, so a file written in one go lies in one run of blocks, and
   a full first part of the volume is not walked again every time. */
static int64_t alloc_block(void)
{
    if (sb.free_blocks == 0)
        return RAT_ENOSPC;
    int64_t b = bitmap_find_free(sb.bitmap_start, sb.data_start, sb.block_count, block_hint);
    if (b < 0)
        return RAT_ENOSPC;
    if (dev_write((uint32_t)b, zero_block) < 0 || set_used((uint32_t)b, 1) < 0)
        return RAT_EIO;
    sb.free_blocks--;
    block_hint = (uint32_t)b + 1;
    return b;
}

static void free_block(uint32_t b)
{
    if (data_block_ok(b)) {
        set_used(b, 0);
        sb.free_blocks++;
    }
}

/* ------------------------------------------------------------------------ */
/* Files                                                                    */
/* ------------------------------------------------------------------------ */

/* A block number from the disk: 0 ("none"), or a block of the data area. */
static int64_t checked(uint32_t b)
{
    return (b && !data_block_ok(b)) ? (int64_t)RAT_EIO : (int64_t)b;
}

/*
 * Entry i of a pointer block (a block full of ppb block numbers).
 * *table is the pointer block's number: in an inode, or in a higher pointer
 * block. With `allocate`, a missing pointer block and a missing entry are
 * created (and *table is updated: the caller saves whatever holds it).
 * Returns the entry's block number, 0 for "none", or an error.
 */
static int64_t pointer_get(uint32_t *table, uint32_t i, int allocate)
{
    if (!*table) {
        if (!allocate)
            return 0;
        int64_t b = alloc_block();      /* comes zeroed: all entries "none" */
        if (b < 0)
            return b;
        *table = (uint32_t)b;
    }
    if (!data_block_ok(*table))
        return RAT_EIO;

    uint32_t *ptrs = ptr_buf[0];
    if (dev_read(*table, ptrs) < 0)
        return RAT_EIO;
    if (!ptrs[i] && allocate) {
        int64_t b = alloc_block();
        if (b < 0)
            return b;
        ptrs[i] = (uint32_t)b;
        if (dev_write(*table, ptrs) < 0)
            return RAT_EIO;
    }
    return checked(ptrs[i]);
}

/*
 * Disk block of the file's block number `index`: direct[index] for the
 * first RATFS_DIRECT, then through the indirect, double- and
 * triple-indirect trees (ratfs_block_path says which, and the entry at each
 * level). With `allocate`, missing blocks are created. Returns 0 for "not
 * allocated" (reads as zeros). The caller writes the inode back.
 */
static int64_t file_block(struct ratfs_inode *ino, uint64_t index, int allocate)
{
    uint32_t idx[3];
    int level = ratfs_block_path(bs, index, idx);
    if (level < 0)
        return RAT_ENOSPC;              /* past the largest possible file */
    if (level == 0) {
        if (!ino->direct[idx[0]] && allocate) {
            int64_t b = alloc_block();
            if (b < 0)
                return b;
            ino->direct[idx[0]] = (uint32_t)b;
        }
        return checked(ino->direct[idx[0]]);
    }

    /* One pointer block per level: the inode's tree root, then the entry
       each level names. */
    uint32_t *table = ratfs_tree_root(ino, level);
    uint32_t next;
    int64_t b = 0;
    for (int k = 0; k < level; k++) {
        b = pointer_get(table, idx[k], allocate);
        if (b <= 0)
            return b;                   /* error, or "none" when only reading */
        next = (uint32_t)b;
        table = &next;
    }
    return b;
}

static int64_t file_read(uint32_t f, uint64_t offset, uint8_t *out, uint64_t len)
{
    struct ratfs_inode local;
    if (read_inode(f, &local) < 0)
        return RAT_EIO;
    struct ratfs_inode *ino = &local;
    uint64_t size = ratfs_size(ino);
    if (offset >= size)
        return 0;
    if (len > size - offset)
        len = size - offset;

    uint8_t *blk = blk_buf;
    uint64_t done = 0;
    while (done < len) {
        uint64_t pos = offset + done;
        uint64_t in_block = pos % bs;
        uint64_t chunk = bs - in_block;
        if (chunk > len - done)
            chunk = len - done;

        int64_t b = file_block(ino, pos / bs, 0);
        if (b < 0)
            return b;
        if (b == 0)
            memset(blk, 0, bs);                 /* a hole: never written */
        else if (dev_read((uint32_t)b, blk) < 0)
            return RAT_EIO;

        memcpy(out + done, blk + in_block, chunk);
        done += chunk;
    }
    return (int64_t)done;
}

static int64_t file_write(uint32_t f, uint64_t offset, const uint8_t *data, uint64_t len)
{
    struct ratfs_inode local;
    if (read_inode(f, &local) < 0)
        return RAT_EIO;
    struct ratfs_inode *ino = &local;
    if (offset + len < offset || offset + len > max_file_size)
        return RAT_ENOSPC;

    uint8_t *blk = blk_buf;
    uint64_t done = 0;
    int64_t err = 0;
    while (done < len) {
        uint64_t pos = offset + done;
        uint64_t in_block = pos % bs;
        uint64_t chunk = bs - in_block;
        if (chunk > len - done)
            chunk = len - done;

        int64_t b = file_block(ino, pos / bs, 1);
        if (b < 0) {
            err = b;
            break;
        }
        /* Part of a block: read it, change our part, write it all back. */
        if (chunk < bs && dev_read((uint32_t)b, blk) < 0) {
            err = RAT_EIO;
            break;
        }
        memcpy(blk + in_block, data + done, chunk);
        if (dev_write((uint32_t)b, blk) < 0) {
            err = RAT_EIO;
            break;
        }
        done += chunk;
    }

    if (done) {                         /* nothing written: no new size or time */
        if (offset + done > ratfs_size(ino))
            ratfs_set_size(ino, offset + done);
        ino->mtime = now();
    }
    if (write_inode(f, ino) < 0)        /* size, time and block numbers: */
        return RAT_EIO;                 /* without them nothing was written */
    return done ? (int64_t)done : err;
}

/* Free a pointer block and everything below it. `levels` is how many
   levels of pointer blocks there are: 1 for the indirect block (its
   entries are data blocks), 2 for the double-indirect one, 3 for the
   triple. */
static void free_pointer_tree(uint32_t table, int levels)
{
    if (!data_block_ok(table))
        return;
    uint32_t *ptrs = ptr_buf[levels];   /* the level below uses another one */
    if (dev_read(table, ptrs) == 0) {
        for (uint32_t i = 0; i < ppb; i++) {
            if (levels > 1)
                free_pointer_tree(ptrs[i], levels - 1);
            else
                free_block(ptrs[i]);
        }
    }
    free_block(table);
}

/* How many blocks a pointer tree occupies: the pointer blocks themselves
   and the data blocks they point to (the same walk as free_pointer_tree). */
static uint32_t count_pointer_tree(uint32_t table, int levels)
{
    if (!data_block_ok(table))
        return 0;
    uint32_t n = 1;
    uint32_t *ptrs = ptr_buf[levels];
    if (dev_read(table, ptrs) == 0)
        for (uint32_t i = 0; i < ppb; i++)
            n += levels > 1 ? count_pointer_tree(ptrs[i], levels - 1)
                            : (uint32_t)data_block_ok(ptrs[i]);
    return n;
}

/* Every block a file points to, for the consistency check. */
static uint32_t file_blocks_referenced(const struct ratfs_inode *ino)
{
    uint32_t n = 0;
    for (int i = 0; i < RATFS_DIRECT; i++)
        n += data_block_ok(ino->direct[i]);
    return n + count_pointer_tree(ino->indirect, 1) + count_pointer_tree(ino->double_indirect, 2) +
           count_pointer_tree(ino->triple_indirect, 3);
}

/* Give back every block of a file; afterwards it has size 0 and no blocks. */
static void free_file_blocks(struct ratfs_inode *ino)
{
    for (int i = 0; i < RATFS_DIRECT; i++) {
        free_block(ino->direct[i]);
        ino->direct[i] = 0;
    }
    free_pointer_tree(ino->indirect, 1);
    free_pointer_tree(ino->double_indirect, 2);
    free_pointer_tree(ino->triple_indirect, 3);
    ino->indirect = 0;
    ino->double_indirect = 0;
    ino->triple_indirect = 0;
    ratfs_set_size(ino, 0);
}

static void file_delete(uint32_t f)
{
    struct ratfs_inode ino;
    if (read_inode(f, &ino) < 0)
        return;
    /* The inode first: were its blocks given away while the disk still says
       they are this file's, two files could share them. */
    struct ratfs_inode none;
    memset(&none, 0, sizeof(none));
    if (write_inode(f, &none) < 0)
        return;                         /* all stays used: the checker's work */
    free_file_blocks(&ino);
    set_inode_used(f, 0);               /* return the inode to the bitmap */
    sb.free_inodes++;
}

/* Empty the file but keep it (open(..., O_TRUNC)). */
static int64_t file_truncate(uint32_t f)
{
    struct ratfs_inode ino;
    if (read_inode(f, &ino) < 0)
        return RAT_EIO;
    struct ratfs_inode empty = ino;     /* on disk first, as in file_delete */
    memset(empty.direct, 0, sizeof empty.direct);
    empty.indirect = empty.double_indirect = empty.triple_indirect = 0;
    ratfs_set_size(&empty, 0);
    empty.mtime = now();
    if (write_inode(f, &empty) < 0)
        return RAT_EIO;
    free_file_blocks(&ino);
    return 0;
}

/*
 * Cut a file to `size` bytes, more than 0 and less than it has. The blocks
 * from number `gone` on go back. Up to three pointer blocks lie on the way
 * to that one and are only cut themselves (`at`: which, from[]: their first
 * entry that goes; one with no entry left goes whole); the inode's other
 * trees and direct blocks behind it go whole.
 *
 * As in file_truncate the disk forgets the blocks first, here in one
 * transaction, and only then they are given back. The rest of the last block
 * becomes zeros: a file that grows again relies on them (FS_TRUNCATE).
 */
static int64_t file_cut(uint32_t f, uint64_t size)
{
    struct ratfs_inode ino;
    if (read_inode(f, &ino) < 0)
        return RAT_EIO;
    struct ratfs_inode cut = ino;
    uint64_t gone = (size + bs - 1) / bs;
    uint32_t idx[3], from[3];
    int height[3], at = 0;              /* height 1: its entries are data blocks */

    jbegin();
    if (size % bs) {
        int64_t b = file_block(&ino, size / bs, 0);
        if (b < 0 || (b > 0 && dev_read((uint32_t)b, blk_buf) < 0))
            goto fail;
        if (b > 0) {
            memset(blk_buf + size % bs, 0, bs - size % bs);
            if (dev_write((uint32_t)b, blk_buf) < 0)
                goto fail;
        }
    }

    int level = ratfs_block_path(bs, gone, idx);
    if (level >= 0) {                   /* (else it keeps every block there can be) */
        for (uint32_t i = level ? RATFS_DIRECT : idx[0]; i < RATFS_DIRECT; i++)
            cut.direct[i] = 0;
        for (int l = level + 1; l <= 3; l++)
            *ratfs_tree_root(&cut, l) = 0;
    }
    if (level > 0) {
        int zeros = level;              /* idx[zeros..] are all 0 */
        while (zeros > 0 && idx[zeros - 1] == 0)
            zeros--;
        uint32_t table = *ratfs_tree_root(&cut, level);
        if (zeros == 0)
            *ratfs_tree_root(&cut, level) = 0;      /* its first block goes: all of it */
        for (int k = 0; k < zeros && data_block_ok(table); k++, at++) {
            uint32_t *old = ptr_buf[level - k];
            if (dev_read(table, old) < 0)
                goto fail;
            height[at] = level - k;
            from[at] = idx[k] + (k + 1 < zeros);    /* this entry is cut further down */
            memcpy(blk_buf, old, bs);
            memset(blk_buf + from[at] * sizeof(uint32_t), 0, (ppb - from[at]) * sizeof(uint32_t));
            if (dev_write(table, blk_buf) < 0)
                goto fail;
            table = old[idx[k]];
        }
    }
    ratfs_set_size(&cut, size);
    cut.mtime = now();
    if (write_inode(f, &cut) < 0)
        goto fail;
    if (jcommit() < 0)
        return RAT_EIO;

    /* The lowest first: free_pointer_tree uses the buffers below its own. */
    while (at-- > 0) {
        const uint32_t *old = ptr_buf[height[at]];
        for (uint32_t i = from[at]; i < ppb; i++)
            if (height[at] > 1)
                free_pointer_tree(old[i], height[at] - 1);
            else
                free_block(old[i]);
    }
    for (int l = 1; l <= 3; l++)
        if (!*ratfs_tree_root(&cut, l))
            free_pointer_tree(*ratfs_tree_root(&ino, l), l);
    for (int i = 0; i < RATFS_DIRECT; i++)
        if (!cut.direct[i])
            free_block(ino.direct[i]);
    return 0;
fail:
    jabort();
    return RAT_EIO;
}

/* ------------------------------------------------------------------------ */
/* Inodes                                                                   */
/* ------------------------------------------------------------------------ */

/* Is f an inode in use? The inode bitmap answers without reading any inode
   (inode 0 never is). */
static int inode_used(uint32_t f)
{
    return f > 0 && f < sb.inode_count && inode_bit(f);
}

/* The type of a used inode, or -1 ("none"/unreadable). */
static int inode_type(uint32_t f)
{
    struct ratfs_inode ino;
    if (!inode_used(f) || read_inode(f, &ino) < 0)
        return -1;
    return ino.type;
}

static int is_dir(uint32_t f)      { return inode_type(f) == RATFS_DIR; }
static int is_file(uint32_t f)     { return inode_type(f) == RATFS_FILE; }
static int is_symlink(uint32_t f)  { return inode_type(f) == RATFS_SYMLINK; }

/* The size of a used inode, or -1 if it cannot be read. */
static int64_t inode_size(uint32_t f)
{
    struct ratfs_inode ino;
    if (read_inode(f, &ino) < 0)
        return -1;
    return (int64_t)ratfs_size(&ino);
}

/* Is directory d sticky (/tmp-style: write does not imply delete)? */
static int is_sticky(uint32_t d)
{
    struct ratfs_inode ino;
    return read_inode(d, &ino) == 0 && (ino.mode & RATFS_MODE_STICKY) != 0;
}

/* ------------------------------------------------------------------------ */
/* Permissions                                                              */
/* ------------------------------------------------------------------------ */

/* Who sent the request being handled: from the kernel (accept), so the
   client cannot choose them. */
static uint64_t caller_pid;
static uint32_t caller_uid, caller_gid;

enum { MAY_X = 1, MAY_W = 2, MAY_R = 4 };      /* the bits' values in a mode */

/* May the caller do `want` (MAY_* bits) to inode f? Exactly one class of
   bits counts: the owner's if the caller owns it, else the group's if the
   caller is in its group, else the others'. (So an owner with fewer bits
   than "others" really has fewer: the classes do not add up.) */
static int allowed(uint32_t f, int want)
{
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    struct ratfs_inode ino;
    if (read_inode(f, &ino) < 0)
        return 0;
    unsigned shift = caller_uid == ino.uid ? 6 : caller_gid == ino.gid ? 3 : 0;
    return ((ino.mode >> shift) & want) == want;
}

static int is_owner(uint32_t f)
{
    struct ratfs_inode ino;
    if (caller_uid == RAT_ROOT_UID)
        return 1;
    if (read_inode(f, &ino) < 0)
        return 0;
    return caller_uid == ino.uid;
}

/* A free inode, made into an empty file or directory owned by the caller,
   and written. */
static int64_t alloc_inode(uint16_t type, uint32_t mode)
{
    if (sb.free_inodes == 0)
        return RAT_ENOSPC;              /* no free inode */
    int64_t f = bitmap_find_free(sb.ibitmap_start, 1, sb.inode_count, inode_hint);
    if (f < 0)
        return RAT_ENOSPC;
    uint32_t i = (uint32_t)f;
    if (set_inode_used(i, 1) < 0)
        return RAT_EIO;
    struct ratfs_inode ino;
    memset(&ino, 0, sizeof(ino));
    ino.type = type;
    ino.mode = (uint16_t)mode;
    ino.uid = caller_uid;
    ino.gid = caller_gid;
    ino.mtime = now();
    if (write_inode(i, &ino) < 0) {
        set_inode_used(i, 0);           /* back out the reservation */
        return RAT_EIO;
    }
    sb.free_inodes--;
    inode_hint = i + 1;
    return (int64_t)i;
}

/* ------------------------------------------------------------------------ */
/* Directories                                                              */
/* ------------------------------------------------------------------------ */

#define DIRENT_SIZE ((uint64_t)sizeof(struct ratfs_dirent))

/* One block's worth of entries. file_read fills it via blk_buf, so this is
   a buffer of its own. */
static struct ratfs_dirent dir_buf[MAX_BS / sizeof(struct ratfs_dirent)];

static int streq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

static int names_equal(const char *a, const char *b)
{
    for (int i = 0; i < RATFS_NAME_MAX; i++) {
        if (a[i] != b[i])
            return 0;
        if (!a[i])
            return 1;
    }
    return 1;
}

/* A name a file or directory may get: not empty, not too long, no '/' or
   control characters, not "." or "..". */
static int name_ok(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len >= RATFS_NAME_MAX || streq(name, ".") || streq(name, ".."))
        return 0;
    for (size_t i = 0; i < len; i++)
        if ((unsigned char)name[i] < ' ' || name[i] == '/' || name[i] == 127)
            return 0;                   /* (char is signed: UTF-8 bytes are not < ' ') */
    return 1;
}

/*
 * Walk through the entries of directory d, a block at a time. For each
 * entry, `visit` is called with its index; it returns 1 to stop there.
 * Returns the index it stopped at, RAT_ENOENT if it never stopped, or an
 * error. The entry itself is in dir_buf[index % per_block] at that moment.
 */
typedef int (*dir_visit)(uint64_t index, struct ratfs_dirent *e, const void *arg);

static int64_t dir_walk(uint32_t d, uint64_t first, dir_visit visit, const void *arg)
{
    uint64_t per_block = bs / DIRENT_SIZE;
    int64_t dsize = inode_size(d);
    if (dsize < 0)
        return RAT_EIO;
    uint64_t count = (uint64_t)dsize / DIRENT_SIZE;
    for (uint64_t index = first; index < count; index++) {
        uint64_t slot = index % per_block;
        if (index == first || slot == 0) {
            uint64_t block_first = index - slot;
            int64_t n = file_read(d, block_first * DIRENT_SIZE, (uint8_t *)dir_buf, bs);
            if (n < 0)
                return n;
        }
        struct ratfs_dirent *e = &dir_buf[slot];
        e->name[RATFS_NAME_MAX - 1] = '\0';         /* whatever the disk says */
        if (visit(index, e, arg))
            return (int64_t)index;
    }
    return RAT_ENOENT;
}

static int visit_name(uint64_t index, struct ratfs_dirent *e, const void *name)
{
    (void)index;
    return e->inode && names_equal(e->name, name);
}

static int visit_free(uint64_t index, struct ratfs_dirent *e, const void *arg)
{
    (void)index;
    (void)arg;
    return e->inode == 0;
}

static int visit_listable(uint64_t index, struct ratfs_dirent *e, const void *arg)
{
    (void)arg;
    return index >= 2 && e->inode;          /* not "." and ".." */
}

/* The inode `name` in directory d names; its entry index in *index. */
static int64_t dir_find(uint32_t d, const char *name, uint64_t *index)
{
    int64_t i = dir_walk(d, 0, visit_name, name);
    if (i < 0)
        return i;
    uint32_t f = dir_buf[(uint64_t)i % (bs / DIRENT_SIZE)].inode;
    if (!inode_used(f))
        return RAT_EIO;                     /* an entry pointing nowhere: damage */
    if (index)
        *index = (uint64_t)i;
    return f;
}

static int64_t dir_write_entry(uint32_t d, uint64_t index, uint32_t f, const char *name)
{
    struct ratfs_dirent e;
    memset(&e, 0, sizeof(e));
    e.inode = f;
    memcpy(e.name, name, strlen(name) + 1);
    int64_t n = file_write(d, index * DIRENT_SIZE, (const uint8_t *)&e, DIRENT_SIZE);
    return n == (int64_t)DIRENT_SIZE ? 0 : (n < 0 ? n : RAT_EIO);
}

/* A moved directory's "..". Its contents did not change, so neither does
   its time (as on ext2). */
static int64_t dir_set_parent(uint32_t d, uint32_t parent)
{
    struct ratfs_inode ino;
    if (read_inode(d, &ino) < 0)
        return RAT_EIO;
    uint32_t mtime = ino.mtime;
    int64_t r = dir_write_entry(d, 1, parent, "..");
    if (r < 0)
        return r;
    if (read_inode(d, &ino) < 0)
        return RAT_EIO;
    ino.mtime = mtime;
    return write_inode(d, &ino) < 0 ? RAT_EIO : 0;
}

/* Add an entry: into a free slot, or at the end. */
static int64_t dir_add(uint32_t d, const char *name, uint32_t f)
{
    int64_t index = dir_walk(d, 0, visit_free, NULL);
    if (index == RAT_ENOENT) {
        int64_t dsize = inode_size(d);
        if (dsize < 0)
            return RAT_EIO;
        index = (int64_t)((uint64_t)dsize / DIRENT_SIZE);
    } else if (index < 0)
        return index;
    return dir_write_entry(d, (uint64_t)index, f, name);
}

static int64_t dir_is_empty(uint32_t d)
{
    int64_t i = dir_walk(d, 0, visit_listable, NULL);
    return i == RAT_ENOENT ? 1 : (i < 0 ? i : 0);
}

/* ------------------------------------------------------------------------ */
/* Paths                                                                    */
/* ------------------------------------------------------------------------ */

/*
 * Follow a path from the root, one component at a time. "." stays, ".."
 * is an ordinary entry of every directory, so it needs no special case.
 *
 * With `parent`: stop before the last component and copy it to `last`
 * (for creating and deleting). Returns the inode reached, or an error.
 */
/* Read a symlink's target path into buf (NUL-terminated). */
static int64_t read_symlink(uint32_t f, char *buf, size_t n)
{
    int64_t ssz = inode_size(f);
    if (ssz < 0)
        return RAT_EIO;
    uint64_t sz = (uint64_t)ssz;
    if (sz == 0 || sz >= n)
        return RAT_EINVAL;                                  /* empty or too long */
    int64_t r = file_read(f, 0, (uint8_t *)buf, sz);
    if (r < 0)
        return r;
    buf[r] = '\0';
    return r;
}

#define SYMLOOP_MAX 25          /* how many links one resolution may follow */

/*
 * The full walker. `follow_last` says whether a symbolic link that is the last
 * component is followed (open/stat) or named (lstat/readlink); links in the
 * middle of the path are always followed. A relative target resolves from the
 * directory that holds the link; an absolute one from the root.
 */
static int64_t resolve_ex(const char *path, int parent, char last[RATFS_NAME_MAX],
                          int follow_last)
{
    char work[RATFS_PATH_MAX];
    size_t plen = strlen(path);
    if (plen >= sizeof work)
        return RAT_EINVAL;
    memcpy(work, path, plen + 1);

    uint32_t cur = RATFS_ROOT;
    const char *p = work;
    int loops = 0;

    for (;;) {
        while (*p == '/')
            p++;
        if (!*p)
            return parent ? RAT_EINVAL : (int64_t)cur;      /* "/" has no last part */

        char comp[RATFS_NAME_MAX];
        size_t len = 0;
        while (*p && *p != '/') {
            if (len == RATFS_NAME_MAX - 1)
                return RAT_ENAMETOOLONG;    /* RatFS names: 123 bytes at most */
            comp[len++] = *p++;
        }
        comp[len] = '\0';
        const char *rest = p;
        while (*rest == '/')
            rest++;
        int is_last = (*rest == '\0');

        if (!is_dir(cur))
            return RAT_ENOTDIR;                             /* "file/something" */
        if (parent && is_last) {
            memcpy(last, comp, len + 1);
            return cur;                 /* the caller checks what it needs */
        }
        if (!allowed(cur, MAY_X))
            return RAT_EACCES;          /* may not go through this directory */
        if (streq(comp, ".")) {
            p = rest;
            continue;
        }

        int64_t next = dir_find(cur, comp, NULL);
        if (next < 0)
            return next;

        if (is_symlink((uint32_t)next) && (follow_last || !is_last)) {
            if (++loops > SYMLOOP_MAX)
                return RAT_ELOOP;
            char target[RATFS_PATH_MAX], rebuilt[RATFS_PATH_MAX];
            int64_t tlen = read_symlink((uint32_t)next, target, sizeof target);
            if (tlen < 0)
                return tlen;
            /* rebuilt = target [ "/" rest ]; by hand, with a length check. */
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
            memcpy(work, rebuilt, pos + 1);  /* rebuilt is separate, so this is safe */
            p = work;
            if (target[0] == '/')
                cur = RATFS_ROOT;       /* absolute target: from the root */
            /* a relative target resolves from `cur`, the link's directory */
            continue;
        }

        cur = (uint32_t)next;
        p = rest;
    }
}

static int64_t resolve(const char *path, int parent, char last[RATFS_NAME_MAX])
{
    return resolve_ex(path, parent, last, 1);
}

/* A new file `name` in directory d (the caller has checked w and x). */
static int64_t create_file(uint32_t d, const char *name, uint32_t mode)
{
    /* Inode first, then the entry: a crash in between leaves an orphan
       inode (the checker frees it, or moves it to /lost+found), never an
       entry pointing to a free one. */
    int64_t f = alloc_inode(RATFS_FILE, mode & RATFS_MODE_PERMS);
    if (f < 0)
        return f;
    int64_t r = dir_add(d, name, (uint32_t)f);
    if (r < 0) {
        file_delete((uint32_t)f);           /* give the fresh inode back */
        return r;
    }
    return f;
}

/* FS_OPEN: find the file (or create it), check the permissions for the
   access asked for, and return it; *rights = what the handle may do. */
static int64_t open_path(const char *path, uint32_t flags, uint32_t mode, int *rights)
{
    int want = ((flags & FS_READ_ACCESS) ? MAY_R : 0) | ((flags & FS_WRITE_ACCESS) ? MAY_W : 0);
    *rights = want;

    int64_t f;
    if (flags & FS_CREATE) {
        char name[RATFS_NAME_MAX];
        int64_t d = resolve(path, 1, name);
        if (d < 0)
            return d;
        if (!allowed((uint32_t)d, MAY_X))
            return RAT_EACCES;
        f = dir_find((uint32_t)d, name, NULL);
        if (f == RAT_ENOENT) {
            if (!name_ok(name))
                return RAT_EINVAL;
            if (!allowed((uint32_t)d, MAY_W))
                return RAT_EACCES;
            /* Whoever creates a file may use it as asked, whatever mode it
               gets: open("x", O_CREAT | O_WRONLY, 0444) writes a file
               that will be read-only from then on. */
            return create_file((uint32_t)d, name, mode);
        }
        if (f < 0)
            return f;
        if (flags & FS_EXCL)
            return RAT_EEXIST;
        if (is_symlink((uint32_t)f)) {      /* O_CREAT on an existing link: follow it */
            f = resolve(path, 0, NULL);
            if (f < 0)
                return f;
        }
    } else {
        f = resolve(path, 0, NULL);
        if (f < 0)
            return f;
    }
    if (is_dir((uint32_t)f) && (want & MAY_W))
        return RAT_EISDIR;
    if (!allowed((uint32_t)f, want))
        return RAT_EACCES;
    return f;
}

static int64_t make_dir(const char *path, uint32_t mode)
{
    char name[RATFS_NAME_MAX];
    int64_t d = resolve(path, 1, name);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    int64_t existing = dir_find((uint32_t)d, name, NULL);
    if (existing != RAT_ENOENT)
        return existing < 0 ? existing : RAT_EEXIST;

    int64_t f = alloc_inode(RATFS_DIR, mode & (RATFS_MODE_PERMS | RATFS_MODE_STICKY));
    if (f < 0)
        return f;
    int64_t r = dir_write_entry((uint32_t)f, 0, (uint32_t)f, ".");
    if (r == 0)
        r = dir_write_entry((uint32_t)f, 1, (uint32_t)d, "..");
    if (r == 0)
        r = dir_add((uint32_t)d, name, (uint32_t)f);
    if (r < 0) {
        file_delete((uint32_t)f);           /* its blocks and the inode */
        return r;
    }
    return f;
}

/* FS_MKFIFO: a named pipe at path. An inode with no data: opening it only
   checks the permissions (open_path); the bytes go through ptyd. */
static int64_t make_fifo(const char *path, uint32_t mode)
{
    char name[RATFS_NAME_MAX];
    int64_t d = resolve(path, 1, name);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    int64_t existing = dir_find((uint32_t)d, name, NULL);
    if (existing != RAT_ENOENT)
        return existing < 0 ? existing : RAT_EEXIST;
    int64_t f = alloc_inode(RATFS_FIFO, mode & RATFS_MODE_PERMS);
    if (f < 0)
        return f;
    int64_t r = dir_add((uint32_t)d, name, (uint32_t)f);
    if (r < 0) {
        file_delete((uint32_t)f);
        return r;
    }
    return f;
}

/* FS_SYMLINK: create a symbolic link at linkpath holding the target path. */
static int64_t make_symlink(const char *target, const char *linkpath)
{
    size_t tlen = strlen(target);
    if (tlen == 0 || tlen >= RATFS_PATH_MAX)
        return RAT_EINVAL;

    char name[RATFS_NAME_MAX];
    int64_t d = resolve(linkpath, 1, name);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    int64_t existing = dir_find((uint32_t)d, name, NULL);
    if (existing != RAT_ENOENT)
        return existing < 0 ? existing : RAT_EEXIST;

    int64_t f = alloc_inode(RATFS_SYMLINK, 0777);       /* links: rwx for all */
    if (f < 0)
        return f;
    int64_t w = file_write((uint32_t)f, 0, (const uint8_t *)target, tlen);
    if (w < 0) {
        file_delete((uint32_t)f);
        return w;
    }
    int64_t r = dir_add((uint32_t)d, name, (uint32_t)f);
    if (r < 0) {
        file_delete((uint32_t)f);
        return r;
    }
    return f;
}

/* FS_READLINK: the target of the symlink at path (the final link is not
   followed). Returns the number of bytes written to out. */
static int64_t read_link(const char *path, uint8_t *out, uint64_t *out_len)
{
    int64_t f = resolve_ex(path, 0, NULL, 0);
    if (f < 0)
        return f;
    if (!is_symlink((uint32_t)f))
        return RAT_EINVAL;              /* not a symbolic link */
    int64_t lsz = inode_size((uint32_t)f);
    if (lsz < 0)
        return RAT_EIO;
    uint64_t sz = (uint64_t)lsz;
    if (sz > FS_DATA_MAX)
        sz = FS_DATA_MAX;
    int64_t r = file_read((uint32_t)f, 0, out, sz);
    if (r < 0)
        return r;
    *out_len = (uint64_t)r;
    return r;
}

static void handles_forget(uint32_t f);

static int64_t delete_path(const char *path)
{
    char name[RATFS_NAME_MAX];
    int64_t d = resolve(path, 1, name);
    if (d < 0)
        return d;
    if (!name_ok(name))
        return RAT_EINVAL;
    if (!allowed((uint32_t)d, MAY_W | MAY_X))
        return RAT_EACCES;
    uint64_t index;
    int64_t f = dir_find((uint32_t)d, name, &index);
    if (f < 0)
        return f;
    /* Sticky directory: write permission alone is not enough. Everyone may
       write to /tmp, but not delete each other's files there. */
    if (is_sticky((uint32_t)d) && !is_owner((uint32_t)f) && !is_owner((uint32_t)d))
        return RAT_EPERM;
    if (is_dir((uint32_t)f)) {
        int64_t empty = dir_is_empty((uint32_t)f);
        if (empty <= 0)
            return empty < 0 ? empty : RAT_ENOTEMPTY;
    }

    /* Entry first, then the inode and its blocks: the reverse of creating. */
    int64_t r = dir_write_entry((uint32_t)d, index, 0, "");
    if (r < 0)
        return r;
    handles_forget((uint32_t)f);            /* before the inode can be reused */
    file_delete((uint32_t)f);
    return 0;
}

/* Is `anc` the directory d itself, or one of its ancestors? Walk up the
   "..", chain to the root. (Used to stop a directory moving into its own
   subtree, which would cut it off from the tree.) */
static int64_t is_ancestor(uint32_t anc, uint32_t d)
{
    uint32_t cur = d;
    for (int guard = 0; guard < 4096; guard++) {
        if (cur == anc)
            return 1;
        if (cur == RATFS_ROOT)
            return 0;
        int64_t up = dir_find(cur, "..", NULL);
        if (up < 0)
            return up;
        cur = (uint32_t)up;
    }
    return RAT_EIO;             /* a "." loop: the tree is damaged */
}

/*
 * FS_RENAME: move the entry `from` to the name `to`. If `to` already names
 * a file, or an empty directory, that one is replaced.
 *
 * The replace is the point of the operation. We make the new name point at
 * the source inode with a single directory-entry write (one aligned block),
 * so `to` names the old file right up to that write and the new file right
 * after it -- never a half-written file, even if the power goes between a
 * program's writes. A crash can leave the replaced inode as an orphan
 * (the checker puts it in /lost+found); it can never lose the data under `to`.
 *
 * One residual window: between naming the source under `to` and dropping its
 * old name, the source inode is named twice. A crash there leaves both names
 * pointing at it -- no data is lost, but the checker reports the second name
 * (fsck.ratfs -y removes it). Closing that window needs per-inode link counts
 * or the journal (below).
 *
 * rename needs write + search on both directories, not on the file itself
 * (as POSIX does): a name is a property of the directory that holds it.
 */
static int64_t rename_path(const char *from, const char *to)
{
    char sname[RATFS_NAME_MAX], dname[RATFS_NAME_MAX];
    int64_t sd = resolve(from, 1, sname);
    if (sd < 0)
        return sd;
    if (!name_ok(sname))
        return RAT_EINVAL;                      /* cannot move "/", "." or ".." */
    int64_t dd = resolve(to, 1, dname);
    if (dd < 0)
        return dd;
    if (!name_ok(dname))
        return RAT_EINVAL;

    if (!allowed((uint32_t)sd, MAY_W | MAY_X) || !allowed((uint32_t)dd, MAY_W | MAY_X))
        return RAT_EACCES;

    uint64_t sidx;
    int64_t f = dir_find((uint32_t)sd, sname, &sidx);
    if (f < 0)
        return f;                               /* the source must exist */

    if (sd == dd && names_equal(sname, dname))
        return 0;                               /* same name: nothing to do */

    /* Sticky source (/tmp): only the entry's or the directory's owner, or
       root, may take a name out -- the same rule as deleting. */
    if (is_sticky((uint32_t)sd) && !is_owner((uint32_t)f) && !is_owner((uint32_t)sd))
        return RAT_EPERM;

    int src_dir = is_dir((uint32_t)f);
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

    uint64_t tidx;
    int64_t g = dir_find((uint32_t)dd, dname, &tidx);
    if (g < 0 && g != RAT_ENOENT)
        return g;

    if (g >= 0) {
        if (g == (int64_t)f)
            return 0;                           /* already there under this name */
        /* Replacing: a directory may only replace an empty directory, and a
           file may only replace a file (as POSIX: EISDIR / ENOTDIR). */
        if (is_dir((uint32_t)g)) {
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
    }

    /*
     * The directory-entry changes -- point `to` at the source, repoint a moved
     * directory's "..", then drop the old name -- commit as one journal
     * transaction. A crash either shows all of them or none, so the source is
     * never left named twice (the one window ordering alone could not close).
     * With the journal off this is the old behaviour: the writes go straight to
     * the device and a crash in the window leaves a reclaimable orphan at worst.
     * The replaced inode is freed only after the commit; until then it is an
     * orphan, which the checker puts in /lost+found.
     */
    jbegin();
    int64_t r = (g >= 0) ? dir_write_entry((uint32_t)dd, tidx, (uint32_t)f, dname)
                         : dir_add((uint32_t)dd, dname, (uint32_t)f);
    if (r == 0 && src_dir && sd != dd)
        r = dir_set_parent((uint32_t)f, (uint32_t)dd);
    if (r == 0)
        r = dir_write_entry((uint32_t)sd, sidx, 0, "");
    if (r < 0) {
        jabort();           /* nothing committed; the device is untouched */
        return r;
    }
    if (jcommit() < 0)
        return RAT_EIO;

    /* Nothing points at the replaced inode now: free it and its blocks. */
    if (g >= 0) {
        handles_forget((uint32_t)g);
        file_delete((uint32_t)g);
    }
    return 0;
}

/* FS_CHMOD: only the owner (or root) changes the bits. */
static int64_t change_mode(const char *path, uint32_t mode)
{
    int64_t f = resolve(path, 0, NULL);
    if (f < 0)
        return f;
    if (!is_owner((uint32_t)f))
        return RAT_EPERM;
    struct ratfs_inode ino;
    if (read_inode((uint32_t)f, &ino) < 0)
        return RAT_EIO;
    /* The set-ID bits too (POSIX: an owner who is not root, and not of
       the file's group, may not make it set-group-ID). */
    mode &= RATFS_MODE_PERMS | RATFS_MODE_STICKY | RATFS_MODE_SETUID | RATFS_MODE_SETGID;
    if (caller_uid != RAT_ROOT_UID && caller_gid != ino.gid)
        mode &= ~(uint32_t)RATFS_MODE_SETGID;
    ino.mode = (uint16_t)mode;
    return write_inode((uint32_t)f, &ino) < 0 ? RAT_EIO : f;
}

/* A file someone other than root changes is no longer what its set-ID
   bits vouched for: they go (as on other systems). */
static void drop_setid(uint32_t f)
{
    struct ratfs_inode ino;
    if (caller_uid != RAT_ROOT_UID && read_inode(f, &ino) == 0 &&
        (ino.mode & (RATFS_MODE_SETUID | RATFS_MODE_SETGID))) {
        ino.mode &= (uint16_t)~(RATFS_MODE_SETUID | RATFS_MODE_SETGID);
        write_inode(f, &ino);
    }
}

/* FS_UTIMES. RatFS keeps one time, the modification's; the access time is
   checked like the other and not stored. The owner or root sets any time;
   whoever may write sets both to now. */
static int64_t set_times(uint32_t f, uint64_t atime, uint64_t mtime)
{
    if (!is_owner(f)) {
        if (atime != FS_TIME_NOW || mtime != FS_TIME_NOW)
            return RAT_EPERM;
        if (!allowed(f, MAY_W))
            return RAT_EACCES;
    }
    if (mtime == FS_TIME_OMIT)
        return 0;
    if (mtime != FS_TIME_NOW && mtime > 0xFFFFFFFFu)
        return RAT_EINVAL;                      /* past 2106: 32 bits */
    struct ratfs_inode ino;
    if (read_inode(f, &ino) < 0)
        return RAT_EIO;
    ino.mtime = mtime == FS_TIME_NOW ? now() : (uint32_t)mtime;
    return write_inode(f, &ino) < 0 ? RAT_EIO : 0;
}

/* FS_CHOWN: root may give anything to anyone. An owner may only change the
   group, and only to its own group: giving a file away would let users
   dodge limits and plant files under another name. */
static int64_t change_owner(const char *path, uint32_t uid, uint32_t gid)
{
    int64_t f = resolve(path, 0, NULL);
    if (f < 0)
        return f;
    struct ratfs_inode ino;
    if (read_inode((uint32_t)f, &ino) < 0)
        return RAT_EIO;
    if (caller_uid != RAT_ROOT_UID) {
        if (caller_uid != ino.uid ||
            (uid != FS_KEEP && uid != ino.uid) ||
            (gid != FS_KEEP && gid != caller_gid))
            return RAT_EPERM;
    }
    if (uid != FS_KEEP)
        ino.uid = uid;
    if (gid != FS_KEEP)
        ino.gid = gid;
    if (ino.type == RATFS_FILE)         /* given away: not set-ID any more */
        ino.mode &= (uint16_t)~(RATFS_MODE_SETUID | RATFS_MODE_SETGID);
    return write_inode((uint32_t)f, &ino) < 0 ? RAT_EIO : f;
}

/* ------------------------------------------------------------------------ */
/* Open handles                                                             */
/* ------------------------------------------------------------------------ */

/*
 * A handle is (process, number) -> (inode, rights). Numbers are counted
 * per process, and a request can only name the caller's own: there is no
 * number another process could guess. The permissions are checked once,
 * at FS_OPEN; the handle keeps the rights it was given then, even if the
 * mode changes later (as a POSIX descriptor does).
 */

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

/* A new handle for process `pid`: number `number`, or (0) its lowest free
   number. Returns the number. */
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
    /* One process may not take the whole table from everyone else. */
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
    /* The kernel tells us when the process ends, so its handles do not
       outlive it. (Asking twice for the same process is harmless.) */
    int64_t w = sys_watch(pid);
    if (w < 0)
        return w;
    *slot = (struct handle){ .used = 1, .pid = pid, .uid = caller_uid, .number = number, .inode = inode,
                             .rights = rights };
    return number;
}

/* The caller's handle `number`, which must allow `want`; its inode in *f. */
static int64_t handle_use(uint32_t number, int want, uint32_t *f)
{
    struct handle *h = handle_find(caller_pid, number);
    if (!h || (h->rights & want) != want)
        return RAT_EBADF;   /* not ours, or opened for less (as POSIX: EBADF) */
    if (!h->inode)
        return RAT_ENOENT;  /* deleted since */
    *f = h->inode;
    return 0;
}

/* A file was deleted: its handles go stale, so they cannot reach whatever
   later reuses the inode. */
static void handles_forget(uint32_t f)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].inode == f)
            handles[i].inode = 0;
}

/* A process ended (RAT_MSG_EXITED from the kernel). */
static void handles_drop_process(uint64_t pid)
{
    for (int i = 0; i < MAX_HANDLES; i++)
        if (handles[i].used && handles[i].pid == pid)
            handles[i].used = 0;
}

/* ------------------------------------------------------------------------ */
/* Consistency check                                                        */
/* ------------------------------------------------------------------------ */

/*
 * Scratch for the check (FS_CHECK), sized by the volume and given back
 * afterwards: one byte per inode (how many entries name it) and one bit per
 * block (a file points to it). Anonymous memory comes zeroed.
 */
static uint8_t *inode_refs;
static uint8_t *block_marks;
static uint64_t refs_len, marks_len;

static int scratch_get(void)
{
    refs_len = ((uint64_t)sb.inode_count + 4095) & ~4095ull;
    marks_len = (((uint64_t)sb.block_count + 7) / 8 + 4095) & ~4095ull;
    int64_t a = sys_mmap(0, refs_len);
    int64_t b = a < 0 ? a : sys_mmap(0, marks_len);
    if (b < 0) {
        if (a >= 0)
            sys_munmap((uint64_t)a, refs_len);
        return RAT_ENOSPC;
    }
    inode_refs = (uint8_t *)a;
    block_marks = (uint8_t *)b;
    return 0;
}

static void scratch_put(void)
{
    sys_munmap((uint64_t)inode_refs, refs_len);
    sys_munmap((uint64_t)block_marks, marks_len);
    inode_refs = block_marks = NULL;
}

/* How many of the first `bits` bits of the bitmap at `start` are set. */
static uint64_t bitmap_count(uint32_t start, uint32_t bits)
{
    uint64_t per = (uint64_t)bs * 8, n = 0;
    for (uint64_t first = 0; first < bits; first += per) {
        const uint8_t *p = meta_block(start + (uint32_t)(first / per));
        uint64_t m = bits - first < per ? bits - first : per;
        if (!p) {
            n += m;                         /* unreadable: count it used */
            continue;
        }
        for (uint64_t k = 0; k < m; k++)
            n += (p[k / 8] >> (k % 8)) & 1;
    }
    return n;
}

static int check_bad;

static int visit_count(uint64_t index, struct ratfs_dirent *e, const void *arg)
{
    (void)arg;
    if (index < 2 || !e->inode)
        return 0;                           /* ".", "..", free slots */
    if (!inode_used(e->inode))
        check_bad = 1;                      /* entry pointing to a free inode */
    else if (inode_refs[e->inode] < 255)
        inode_refs[e->inode]++;
    return 0;
}

/* Every block marked used must be pointed to, and every inode but the root
   must be named by exactly one directory entry. */
static void check(struct fs_reply *rp)
{
    uint32_t used, referenced = sb.data_start, inodes_used = 0;   /* metadata blocks */
    if (scratch_get() < 0) {
        rp->status = RAT_ENOSPC;
        return;
    }
    check_bad = 0;
    used = (uint32_t)bitmap_count(sb.bitmap_start, sb.block_count);
    for (uint32_t i = 1; i < sb.inode_count; i++)
        if (inode_used(i)) {
            struct ratfs_inode ino;
            if (read_inode(i, &ino) < 0) {
                check_bad = 1;
                continue;
            }
            inodes_used++;
            referenced += file_blocks_referenced(&ino);
        }

    /* The free counters must match what the bitmaps actually hold (inode 0 is
       reserved, so inode_count - 1 inodes are allocatable). */
    if (sb.free_blocks != sb.block_count - used ||
        sb.free_inodes != sb.inode_count - 1 - inodes_used)
        check_bad = 1;
    for (uint32_t i = 1; i < sb.inode_count; i++)
        if (is_dir(i) && dir_walk(i, 0, visit_count, NULL) != RAT_ENOENT)
            check_bad = 1;                  /* could not read the directory */
    for (uint32_t i = 1; i < sb.inode_count; i++)
        if (inode_used(i) && inode_refs[i] != (i == RATFS_ROOT ? 0 : 1))
            check_bad = 1;                  /* orphan, or named twice */

    scratch_put();
    rp->file = used;
    rp->size = referenced;
    rp->status = used == referenced && !check_bad ? 0 : RAT_EIO;
}

/* ------------------------------------------------------------------------ */
/* Mounting                                                                 */
/* ------------------------------------------------------------------------ */

/* Read and validate the superblock from one 512-byte sector, setting the
   layout globals (bs, spb, ...). 0 on success, RAT_EIO otherwise. */
static int load_superblock(uint64_t sb_sector, uint64_t device_sectors)
{
    /* The block size is in the superblock, so the superblock must be found
       without knowing it: it is always one 512-byte sector. Until we know
       better, a "block" is one sector. */
    bs = RATFS_SECTOR_SIZE;
    spb = 1;
    cache_reset();                          /* (this also makes it ready for use) */
    if (dev_read(sb_sector, blk_buf) < 0)
        return RAT_EIO;
    memcpy(&sb, blk_buf, sizeof(sb));

    if (memcmp(sb.magic, RATFS_MAGIC, 8) != 0)
        return RAT_EIO;
    if (sb.version > RATFS_VERSION) {
        rat_printf("RatFS version %u: a newer LeptOS wrote this volume; this one reads up to "
                   "version %u (boot the newer LeptOS)\n", sb.version, RATFS_VERSION);
        return RAT_EIO;
    }
    if (sb.version < RATFS_OLDEST_VERSION) {
        rat_printf("RatFS version %u: too old for this server (it reads %u to %u): reformat\n",
                   sb.version, RATFS_OLDEST_VERSION, RATFS_VERSION);
        return RAT_EIO;
    }
    if (!ratfs_block_size_ok(sb.block_size))
        return RAT_EIO;

    /* From here on, everything is in filesystem blocks. */
    cache_reset();
    bs = sb.block_size;
    spb = bs / RATFS_SECTOR_SIZE;
    ppb = ratfs_ptrs_per_block(bs);
    ipb = ratfs_inodes_per_block(bs);
    max_file_size = ratfs_max_file_size(bs);

    /* The superblock decides where everything is: check every field (the
       layout rules are shared with the tools: ratfs_geometry_ok). */
    if (!ratfs_geometry_ok(&sb, device_sectors / spb))
        return RAT_EIO;
    if ((uint64_t)sb.journal_blocks * bs > MAX_JOURNAL_BYTES)
        return RAT_EIO;
    return 0;
}

/* A journal block the replay must never write to: the superblock, or the
   journal region itself (its own blocks are not filesystem metadata). */
static int jtarget_ok(uint32_t b)
{
    if (b == 0 || b >= sb.block_count)
        return 0;
    if (sb.journal_blocks && b >= sb.journal_start && b < sb.data_start)
        return 0;
    return 1;
}

static uint8_t jhdr_buf[MAX_BS];

/* If the journal holds a committed transaction (valid magic and checksum),
   redo its block writes and clear the header. A transaction that did not
   finish committing -- no magic, or a checksum that does not match because an
   image write was torn -- is ignored, leaving the filesystem as it was. */
static int journal_stuck;       /* journaled changes are not all at home: no new ones */

static void jreplay(void)
{
    if (!journal_on || sb.journal_blocks == 0)
        return;
    if (dev_read(sb.journal_start, jhdr_buf) < 0)
        return;
    struct ratfs_jhdr *h = (struct ratfs_jhdr *)jhdr_buf;
    if (memcmp(h->magic, RATFS_JRN_MAGIC, 8) != 0)
        return;                                 /* no committed transaction */
    if (h->count == 0 || h->count > RATFS_JRN_MAX || h->count >= sb.journal_blocks)
        return;                                 /* malformed header */

    uint32_t c = ratfs_jcsum_fields(h);
    for (uint32_t i = 0; i < h->count; i++) {
        if (dev_read(sb.journal_start + 1 + i, blk_buf) < 0)
            return;
        c = ratfs_fnv1a(c, blk_buf, bs);
    }
    if (c != h->csum)
        return;                                 /* torn/incomplete: ignore it */

    uint32_t seq = (uint32_t)h->seq;            /* save before clearing jhdr_buf */
    uint32_t applied = 0;
    int bad = 0;
    for (uint32_t i = 0; i < h->count; i++) {
        if (dev_read(sb.journal_start + 1 + i, blk_buf) < 0)
            bad = 1;
        else if (jtarget_ok(h->target[i])) {
            if (dev_write(h->target[i], blk_buf) == 0)
                applied++;
            else
                bad = 1;
        }
    }
    if (bad) {                                   /* the journal has the only good copy: */
        journal_stuck = 1;                       /* it stays, and nothing is changed */
        print("RatFS: the journal could not be replayed whole; "
              "no changes until a mount that can\n");
        return;
    }
    memset(jhdr_buf, 0, bs);                     /* checkpoint: slot is free */
    dev_write(sb.journal_start, jhdr_buf);
    rat_printf("RatFS: journal replayed %u block(s) (seq %u)\n", applied, seq);
}

static uint64_t jseq;           /* commit sequence number within this mount */

/* Open a transaction (nothing happens with the journal off). */
static uint32_t jtx_free_blocks, jtx_free_inodes;
                                        /* the counters at jbegin */

static void jbegin(void)
{
    if (journal_on) {
        jtx_active = 1;
        jtx_count = 0;
        jtx_free_blocks = sb.free_blocks;
        jtx_free_inodes = sb.free_inodes;
    }
}

/* Drop an open transaction without touching the device. Safe only before any
   change the caller cannot undo in RAM -- the callers abort only on a failure
   that happened before they mutated resident state. */
static void jabort(void)
{
    /* An allocation inside the transaction (a directory that grew) changed
       the counters in RAM only: its bitmap block was never written. */
    if (jtx_active) {
        sb.free_blocks = jtx_free_blocks;
        sb.free_inodes = jtx_free_inodes;
    }
    jtx_active = 0;
    jtx_count = 0;
}

/* Commit the open transaction with the §12.2 protocol: images to the journal,
   then the header (the atomic commit point), then the images home, then clear
   the header. With the journal off there is no open transaction and this is a
   no-op (the writes already reached the device). The home-write loop leaves the
   committed header in place on an I/O error, so a later mount can redo it. */
static int jcommit(void)
{
    if (!jtx_active)
        return 0;
    uint32_t n = jtx_count;
    jtx_active = 0;                         /* the writes below go to the device */
    jtx_count = 0;
    if (n == 0)
        return 0;

    struct ratfs_jhdr *h = (struct ratfs_jhdr *)jhdr_buf;
    memset(jhdr_buf, 0, bs);
    memcpy(h->magic, RATFS_JRN_MAGIC, 8);
    h->seq = ++jseq;
    h->count = n;
    for (uint32_t i = 0; i < n; i++)
        h->target[i] = jtx_block[i];
    uint32_t c = ratfs_jcsum_fields(h);
    for (uint32_t i = 0; i < n; i++)
        c = ratfs_fnv1a(c, jtx_image[i], bs);
    h->csum = c;

    for (uint32_t i = 0; i < n; i++)        /* 1. images into the journal */
        if (dev_write_raw(sb.journal_start + 1 + i, jtx_image[i]) < 0)
            return RAT_EIO;
    if (dev_write_raw(sb.journal_start, jhdr_buf) < 0)      /* 3. header = commit */
        return RAT_EIO;
    int bad = 0;
    for (int attempt = 0; attempt < 3; attempt++) {
        bad = 0;
        for (uint32_t i = 0; i < n; i++)    /* 5. images to their home blocks */
            if (dev_write_raw(jtx_block[i], jtx_image[i]) < 0)
                bad = 1;
        if (!bad)
            break;
    }
    if (!bad) {                             /* 7. checkpoint: the slot is free */
        memset(jhdr_buf, 0, bs);
        dev_write_raw(sb.journal_start, jhdr_buf);
    } else {
        /* The header stays committed, so the next mount redoes these
           blocks; a change to any of them from now on would be undone by
           that replay. So: no more changes until a restart. */
        journal_stuck = 1;
        print("RatFS: a journaled change could not be written home; "
              "no more changes until the next mount replays it\n");
    }
    return bad ? RAT_EIO : 0;
}

static int mount(uint64_t device_sectors, int persistent)
{
    int r = load_superblock(0, device_sectors);
    if (r < 0 && device_sectors >= 2 && device_sectors - 1 <= 0xFFFFFFFFu) {
        /* The primary superblock is unreadable. A backup copy lives in the
           device's last sector (diskinit wrote it there); recover from it and
           heal the primary so the next boot finds it directly. */
        if (load_superblock(device_sectors - 1, device_sectors) == 0) {
            print("RatFS: primary superblock bad; recovered from the backup\n");
            memset(blk_buf, 0, bs);
            memcpy(blk_buf, &sb, sizeof(sb));
            dev_write(0, blk_buf);          /* best-effort self-heal */
            r = 0;
        }
    }
    if (r < 0)
        return RAT_EIO;

    if (!is_dir(RATFS_ROOT))
        return RAT_EIO;                     /* no root directory */

    /* Started from an installer disc (it has the RAM drive) on a computer
       with an older LeptOS: to mount its root would raise its RatFS, and
       that LeptOS could not start any more. The disc's own system runs
       from memory instead; upgrading is the System Patcher's work. */
    if (is_root && persistent && sb.version < RATFS_VERSION && sys_lookup("drive") >= 0) {
        rat_printf("fs: the LeptOS on the disk is older (RatFS version %u, this is %u): left alone. "
                   "The disc's \"System Patcher\" entry upgrades it\n", sb.version, RATFS_VERSION);
        return RAT_EIO;
    }

    /* The journal is for the persistent disk; the RAM drive is volatile and
       has nothing to recover, so it never journals even if its image carries
       a (zeroed, unused) region. */
    journal_on = persistent && sb.journal_blocks > 0;
    jreplay();                              /* finish any committed transaction */

    /* No scan, whatever the size: the checker has looked at a volume that
       was not left clean (fsck.ratfs at boot, for the root). One that is
       still not clean is served as it is, with a word in the log. */
    track_state = persistent;
    cache_size(persistent);
    if (persistent && sb.state == RATFS_STATE_IN_USE)
        print("RatFS: the volume was not left clean and has not been checked "
              "(fsck.ratfs -p): its free counts may be off\n");
    else if (persistent && sb.state == RATFS_STATE_ERRORS)
        print("RatFS: a check left errors on the volume: repair it with fsck.ratfs -y\n");

    /* An older volume reads as the current version (ratfs.h): say so on
       it, so an older server does not take what it cannot read -- a big
       file (9), a FIFO (10) -- or change files and leave their old times
       behind (11). The price: older LeptOS versions, GRUB's "(previous)"
       entry after a system update among them, refuse the volume from then
       on. The log says it, once, when it happens. */
    uint32_t was = sb.version;
    int upgrade = was < RATFS_VERSION;
    sb.version = RATFS_VERSION;
    if (track_state)
        sb.mount_count++;
    if ((track_state || upgrade) && write_super() == 0 && upgrade)
        rat_printf("RatFS: WARNING: volume upgraded from version %u to %u: older LeptOS versions "
                   "(and GRUB's \"previous\" entry after an update) can no longer mount it\n",
                   was, RATFS_VERSION);
    block_hint = sb.data_start;
    inode_hint = 1;
    mounted = 1;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Serving requests                                                         */
/* ------------------------------------------------------------------------ */

static uint8_t request_buf[sizeof(struct fs_request) + FS_DATA_MAX];
static uint8_t reply_buf[sizeof(struct fs_reply) + FS_DATA_MAX];

/* The path in a request's data, 0-terminated; NULL if there is none. */
static const char *request_path(const struct fs_request *rq, uint8_t *data, uint64_t data_len)
{
    static char path[FS_PATH_MAX];
    if (rq->length == 0 || rq->length > data_len || rq->length >= FS_PATH_MAX)
        return NULL;
    memcpy(path, data, rq->length);
    path[rq->length] = '\0';
    return path;
}

/* The stat fields of inode f. */
static void describe(struct fs_reply *rp, uint32_t f)
{
    struct ratfs_inode ino;
    if (read_inode(f, &ino) < 0)
        return;
    rp->inode = f;
    rp->size = ratfs_size(&ino);
    rp->type = ino.type;
    rp->mode = ino.mode;
    rp->uid = ino.uid;
    rp->gid = ino.gid;
    rp->nlink = 1;                  /* RatFS: one name per inode, one time */
    rp->atime = rp->mtime = rp->ctime = ino.mtime;
    rp->block_size = bs;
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
    const char *path = NULL;

    if (journal_stuck) {
        switch (rq->op) {
        case FS_WRITE: case FS_APPEND: case FS_TRUNCATE: case FS_DELETE: case FS_MKDIR:
        case FS_CHMOD: case FS_CHOWN: case FS_RENAME: case FS_SYMLINK: case FS_LINK:
        case FS_UTIMES: case FS_MKFIFO:
            rp->status = RAT_EIO;       /* see jcommit */
            return sizeof(*rp);
        case FS_OPEN:
            if (rq->flags & (FS_CREATE | FS_WRITE_ACCESS)) {
                rp->status = RAT_EIO;
                return sizeof(*rp);
            }
        }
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
        int64_t f;
        int rights = 0;
        switch (rq->op) {
        case FS_OPEN:  f = open_path(path, rq->flags, rq->mode, &rights); break;
        case FS_STAT:  f = resolve(path, 0, NULL); break;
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
                f = h;              /* (a file just created stays: it exists) */
            else
                rp->file = (uint32_t)h;
        }
        rp->status = f < 0 ? f : 0;
        if (f > 0 && rq->op != FS_DELETE)
            describe(rp, (uint32_t)f);
        break;
    }
    case FS_RENAME: {
        /* Two paths in the data, no terminators: `from` is rq->length bytes,
           `to` is the rest. */
        if (rq->length == 0 || rq->length >= FS_PATH_MAX || rq->length > data_len) {
            rp->status = RAT_EINVAL;
            break;
        }
        uint64_t to_len = data_len - rq->length;
        if (to_len == 0 || to_len >= FS_PATH_MAX) {
            rp->status = RAT_EINVAL;
            break;
        }
        static char from[FS_PATH_MAX], to[FS_PATH_MAX];
        memcpy(from, data_in, rq->length);
        from[rq->length] = '\0';
        memcpy(to, data_in + rq->length, to_len);
        to[to_len] = '\0';
        rp->status = rename_path(from, to);
        break;
    }
    case FS_SYMLINK: {
        /* Two strings in the data: `target` is rq->length bytes, `linkpath`
           the rest, no terminators. */
        if (rq->length == 0 || rq->length >= FS_PATH_MAX || rq->length > data_len) {
            rp->status = RAT_EINVAL;
            break;
        }
        uint64_t link_len = data_len - rq->length;
        if (link_len == 0 || link_len >= FS_PATH_MAX) {
            rp->status = RAT_EINVAL;
            break;
        }
        static char target[FS_PATH_MAX], linkp[FS_PATH_MAX];
        memcpy(target, data_in, rq->length);
        target[rq->length] = '\0';
        memcpy(linkp, data_in + rq->length, link_len);
        linkp[link_len] = '\0';
        int64_t f = make_symlink(target, linkp);
        rp->status = f < 0 ? f : 0;
        break;
    }
    case FS_READLINK: {
        path = request_path(rq, data_in, data_len);
        if (!path) {
            rp->status = RAT_EINVAL;
            break;
        }
        uint64_t out_len = 0;
        int64_t r = read_link(path, data_out, &out_len);
        rp->status = r;
        if (r >= 0)
            return sizeof(*rp) + out_len;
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
        /* A copy for another process, with the same number and rights: a
           parent passes its open files to a child it has not started yet. */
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
        if (!is_file(f)) {
            rp->status = RAT_EISDIR;
            break;
        }
        uint64_t n = rq->length < FS_DATA_MAX ? rq->length : FS_DATA_MAX;
        rp->status = file_read(f, rq->offset, data_out, n);
        rp->size = (uint64_t)inode_size(f);
        if (rp->status > 0)
            return sizeof(*rp) + (uint64_t)rp->status;
        break;
    }
    case FS_WRITE:
    case FS_APPEND: {
        uint32_t f;
        rp->status = handle_use(rq->file, MAY_W, &f);
        if (rp->status < 0)
            break;
        /* data_len is what the client sent, which may be more than the
           request buffer took in: at most FS_DATA_MAX bytes are here. */
        if (!is_file(f) || rq->length > data_len || rq->length > FS_DATA_MAX) {
            rp->status = is_file(f) ? RAT_EINVAL : RAT_EISDIR;
            break;
        }
        /* An append is one request, so two clients appending at the same
           time cannot overwrite each other: the server does one at a time. */
        uint64_t offset = rq->op == FS_APPEND ? (uint64_t)inode_size(f) : rq->offset;
        drop_setid(f);
        rp->status = file_write(f, offset, data_in, rq->length);
        rp->size = (uint64_t)inode_size(f);
        break;
    }
    case FS_TRUNCATE: {
        uint32_t f;
        rp->status = handle_use(rq->file, MAY_W, &f);
        if (rp->status < 0)
            break;
        if (!is_file(f)) {
            rp->status = RAT_EISDIR;
            break;
        }
        drop_setid(f);
        /* To where it already ends is nothing, and further out is a hole:
           only the size grows (unwritten blocks read as zeros, and the
           bytes past the old end of its last block are the zeros
           alloc_block or file_cut wrote). */
        uint64_t size = (uint64_t)inode_size(f);
        if (rq->offset == 0) {
            rp->status = file_truncate(f);
        } else if (rq->offset < size) {
            rp->status = file_cut(f, rq->offset);
        } else if (rq->offset > max_file_size) {
            rp->status = RAT_ENOSPC;
        } else if (rq->offset > size) {
            struct ratfs_inode ino;
            if (read_inode(f, &ino) < 0) {
                rp->status = RAT_EIO;
                break;
            }
            ratfs_set_size(&ino, rq->offset);
            ino.mtime = now();
            rp->status = write_inode(f, &ino);
        }
        rp->size = (uint64_t)inode_size(f);
        break;
    }
    case FS_LINK:
        rp->status = RAT_EPERM;         /* one name per inode */
        break;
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
            f = !path || data_len < rq->length + sizeof t ? RAT_EINVAL : resolve(path, 0, NULL);
        }
        if (f > 0) {
            memcpy(t, data_in + rq->length, sizeof t);
            f = set_times((uint32_t)f, t[0], t[1]);
        }
        rp->status = f < 0 ? f : 0;
        break;
    }
    case FS_LIST: {
        uint32_t d;
        rp->status = handle_use(rq->file, MAY_R, &d);
        if (rp->status < 0)
            break;
        if (!is_dir(d)) {
            rp->status = RAT_ENOTDIR;
            break;
        }
        int64_t i = dir_walk(d, rq->offset, visit_listable, NULL);
        rp->status = i;
        if (i >= 0) {
            const struct ratfs_dirent *e = &dir_buf[(uint64_t)i % (bs / DIRENT_SIZE)];
            if (!inode_used(e->inode)) {
                rp->status = RAT_EIO;
                break;
            }
            memcpy(rp->name, e->name, RATFS_NAME_MAX);
            describe(rp, e->inode);
        }
        break;
    }
    case FS_CHECK:
        /* One request = nobody else changes anything while we count. */
        check(rp);
        break;
    case FS_STATFS: {
        rp->status = 0;
        rp->file = sb.block_count;
        rp->size = sb.free_blocks;      /* the maintained counter, no scan */
        rp->avail = sb.free_blocks;     /* nothing kept back for root */
        rp->block_size = bs;
        rp->files = sb.inode_count - 1; /* inode 0 is never used */
        rp->files_free = sb.free_inodes;
        rat_snprintf(rp->name, sizeof rp->name, "ratfs %s", served_device);
        break;
    }
    case FS_SHUTDOWN:
        /* disks unmount. Each request is on the disk when it is answered;
           the clean mark (exact counts) is the last thing to write. */
        if (caller_uid != RAT_ROOT_UID)
            rp->status = RAT_EPERM;
        else if (is_root || handles_held_by_others(caller_pid))
            rp->status = RAT_EBUSY;
        else {
            mark_clean();
            if (mount_at[0])
                fs_umount(mount_at);
            stopping = 1;
            rp->status = 0;
        }
        break;
    default:
        rp->status = RAT_EINVAL;
    }
    return sizeof(*rp);
}

/* Look up a block device by name and mount the RatFS on it. Returns 0 on a
   good mount (and leaves `drive` pointing at it), -1 otherwise. */
static int try_device(const char *name, int max_tries, int persistent)
{
    int64_t d = sys_lookup(name);
    for (int tries = 0; d < 0 && tries < max_tries; tries++) {
        sys_sleep(10);
        d = sys_lookup(name);
    }
    if (d < 0)
        return -1;
    drive = (uint64_t)d;
    rat_snprintf(served_device, sizeof served_device, "%s", name);

    /* The only writer from now on (a device whose driver keeps no claims
       answers RAT_EINVAL: then nobody is kept out). */
    if (persistent) {
        struct block_request claim = { .op = BLOCK_CLAIM };
        struct block_reply claimed;
        if (sys_call(drive, &claim, sizeof claim, &claimed, sizeof claimed) >= 0 &&
            claimed.status == RAT_EBUSY) {
            rat_printf("fs: block device '%s' is in use by another process\n", name);
            return -1;
        }
    }

    struct block_request info = { .op = BLOCK_INFO };
    struct block_reply info_reply;
    if (sys_call(drive, &info, sizeof(info), &info_reply, sizeof(info_reply)) < 0)
        return -1;
    int r = mount(info_reply.block_count, persistent);
    if (r != 0 && persistent) {         /* not ours: somebody else may write to it */
        struct block_request release = { .op = BLOCK_RELEASE };
        struct block_reply rr;
        sys_call(drive, &release, sizeof release, &rr, sizeof rr);
    }
    return r;
}

/* The partition library reads the system disk through this. */
static int64_t system_disk = -1;
static int read_system_disk(void *ctx, uint64_t lba, uint32_t count, void *out)
{
    (void)ctx;
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request rq = { .op = BLOCK_READ, .count = count, .first = lba };
    int64_t n = sys_call((uint64_t)system_disk, &rq, sizeof rq, rep, sizeof rep);
    if (n < (int64_t)(sizeof(struct block_reply) + (uint64_t)count * BLOCK_SIZE) ||
        ((struct block_reply *)rep)->status < 0)
        return -1;
    memcpy(out, rep + sizeof(struct block_reply), (size_t)count * BLOCK_SIZE);
    return 0;
}

/* Does the system disk carry a partition table (MBR or GPT) whose entry 1
   is LeptOS's root (MBR type 0x7F, or the LeptOS root type GUID)? */
static int disk_partitioned(void)
{
    int64_t d = sys_lookup("disk");
    for (int tries = 0; d < 0 && tries < 50; tries++) {
        sys_sleep(10);
        d = sys_lookup("disk");
    }
    if (d < 0)
        return 0;
    system_disk = d;
    struct block_request info = { .op = BLOCK_INFO };
    struct block_reply ir;
    if (sys_call((uint64_t)d, &info, sizeof info, &ir, sizeof ir) < (int64_t)sizeof ir || ir.status < 0)
        return 0;
    static struct pt_table t;
    static struct pt_entry e;
    int kind = pt_read(read_system_disk, NULL, ir.block_count, &t);
    return (kind == PT_MBR || kind == PT_GPT) &&
           pt_get(read_system_disk, NULL, &t, 1, &e) == 1 && pt_is_leptos_root(&e, kind);
}

int main(uint64_t arg0, uint64_t arg1)
{
    /* Started with "<device> <name>" (a second fs on a partition), the two
       say which block device to mount and what name to register. Started by
       the kernel with no arguments, mount the system disk and register "fs". */
    uint64_t argc = arg0;
    char **argv = (char **)arg1;
    const char *device = (argc >= 3 && argv) ? argv[1] : NULL;
    const char *regname = (argc >= 3 && argv) ? argv[2] : "fs";
    is_root = !device;

    if (device) {
        if (try_device(device, 200, 1) != 0) {
            rat_printf("fs: no RatFS on block device '%s'\n", device);
            return 2;
        }
        rat_printf("fs: mounted block device '%s' as '%s'\n", device, regname);
    } else if (disk_partitioned() && try_device("disk1", 200, 1) == 0) {
        /* The system's disk (SATA or NVMe) as diskinit lays it out: RatFS
           in partition 1, served as "disk1" by diskpart (the kernel starts
           it). */
        print("fs: mounted the system disk's partition 1\n");
    } else if (try_device("disk", 50, 1) == 0) {
        /* Prefer the persistent disk; fall back to the RAM drive when
           there is no disk (diskinit seeds "disk" from "drive" first). */
        print("fs: mounted the system disk\n");
    } else if (try_device("drive", 200, 0) == 0) {
        print("fs: mounted the RAM drive\n");
    } else {
        print("no block device with a valid RatFS filesystem\n");
        return 2;
    }

    uint32_t used = sb.block_count - sb.free_blocks;   /* no scan: the counters */
    rat_printf("RatFS v%u mounted: %u blocks of %u bytes (%u MiB; %u used, %u free), "
               "%u of %u inodes used, mounted %u times, files up to %lu GiB\n",
               sb.version, sb.block_count, bs,
               (uint32_t)((uint64_t)sb.block_count * bs >> 20), used, sb.free_blocks,
               sb.inode_count - 1 - sb.free_inodes, sb.inode_count, sb.mount_count,
               (unsigned long)(max_file_size >> 30));

    if (sys_register(regname) < 0) {
        rat_printf("cannot register the name '%s'\n", regname);
        return 3;
    }

    /* A RatFS on a partition appears at /mnt/<device> (it has no label or
       UUID): it mounts itself there, now that its name answers. */
    if (device) {
        int64_t r = automount(regname, NULL, 0, NULL, device, mount_at, sizeof mount_at);
        if (r < 0) {
            mount_at[0] = '\0';
            rat_printf("fs: could not mount '%s' under /mnt (%ld)\n", regname, r);
        } else
            rat_printf("fs: '%s' mounted at %s\n", regname, mount_at);
    }

    sys_watch((uint64_t)drive);      /* it ends when a stick is pulled out */
    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_timeout(request_buf, sizeof(request_buf), &len, 1, &uid, &gid,
                                            sb.state == RATFS_STATE_IN_USE ? IDLE_MS : 0);
        if (client == RAT_ETIMEOUT) {
            mark_clean();                   /* idle: everything is on the disk */
            continue;
        }
        if (client == RAT_EMSG) {
            /* Only the kernel's word counts that a process has ended:
               anyone else could "end" a process to close its files. */
            struct rat_message msg;
            if (sys_receive(&msg) >= 0 && msg.sender == RAT_KERNEL_PID &&
                msg.type == RAT_MSG_EXITED) {
                uint64_t pid;
                memcpy(&pid, msg.data, sizeof(pid));
                if (pid == (uint64_t)drive) {    /* the device went (a stick pulled out) */
                    if (mount_at[0])
                        fs_umount(mount_at);
                    rat_printf("fs: the device of '%s' is gone; unmounted\n", regname);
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
            sys_call(drive, &release, sizeof release, &rr, sizeof rr);
            rat_printf("fs: '%s' stopped; '%s' is clean\n", regname, served_device);
            return 0;
        }
    }
}
