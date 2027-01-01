/*
 * mkfs.ratfs - make an empty RatFS on a block device.
 *
 *   mkfs.ratfs [-f] [-b <block size>] [-i <inodes>] [-j] <device>
 *
 *   -b   512, 2048 or 4096 bytes (the default)
 *   -i   how many inodes (default: one per 16 KiB)
 *   -j   reserve a metadata journal
 *   -f   even if the device holds a filesystem or a partition table now
 *
 * Everything but the device's last block is the filesystem; the last
 * sector holds a backup of the superblock, which fs and fsck.ratfs fall
 * back on if the first is damaged. The formatter is lib/ratfs/ratfs_fmt.c,
 * the one mkratfs and diskinit use. The device is claimed first
 * (BLOCK_CLAIM): one a filesystem server is using is refused.
 */

#include "rat.h"
#include "cmdout.h"
#include "wallclock.h"
#include "ratfs/ratfs_lib.h"
#include "blkprobe.h"
#include <rat/block.h>

static uint64_t dev;

static int dev_read(void *ctx, uint64_t sector, uint32_t n, void *buf)
{
    (void)ctx;
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request rq = { .op = BLOCK_READ, .count = n, .first = sector };
    if (n < 1 || n > BLOCK_MAX_PER_REQUEST)
        return -1;
    int64_t got = sys_call(dev, &rq, sizeof rq, rep, sizeof rep);
    if (got < (int64_t)(sizeof(struct block_reply) + (uint64_t)n * BLOCK_SIZE) ||
        ((struct block_reply *)rep)->status < 0)
        return -1;
    memcpy(buf, rep + sizeof(struct block_reply), (uint64_t)n * BLOCK_SIZE);
    return 0;
}

static int dev_write(void *ctx, uint64_t sector, uint32_t n, const void *buf)
{
    (void)ctx;
    static uint8_t req[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    struct block_reply rp;
    if (n < 1 || n > BLOCK_MAX_PER_REQUEST)
        return -1;
    rq->op = BLOCK_WRITE;
    rq->count = n;
    rq->first = sector;
    memcpy(req + sizeof *rq, buf, (uint64_t)n * BLOCK_SIZE);
    if (sys_call(dev, req, sizeof *rq + (uint64_t)n * BLOCK_SIZE, &rp, sizeof rp) < 0 || rp.status < 0)
        return -1;
    return 0;
}

static int number(const char *s, uint32_t *out)
{
    uint64_t n = 0;
    if (!*s)
        return -1;
    for (; *s; s++) {
        if (*s < '0' || *s > '9' || n > 0xFFFFFFFFull / 10)
            return -1;
        n = n * 10 + (uint64_t)(*s - '0');
    }
    if (n > 0xFFFFFFFFull)
        return -1;
    *out = (uint32_t)n;
    return 0;
}

static int usage(void)
{
    print("usage: mkfs.ratfs [-f] [-b 512|2048|4096] [-i <inodes>] [-j] <device>\n");
    return 1;
}

static struct ratfs_build b;

int main(uint64_t argc, uint64_t arg1)
{
    cmd_output(0);
    char **argv = (char **)arg1;
    struct ratfs_fmt_opts o = { .mtime = (uint32_t)wall_seconds() };
    uint64_t i = 1;
    int force = 0;
    if (!argv)
        return usage();
    for (; i < argc && argv[i][0] == '-'; i++) {
        if (strcmp(argv[i], "-j") == 0) {
            o.journal_blocks = RATFS_JOURNAL_BLOCKS;
        } else if (strcmp(argv[i], "-f") == 0) {
            force = 1;
        } else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
            if (number(argv[++i], &o.block_size) < 0 || !ratfs_block_size_ok(o.block_size))
                return usage();
        } else if (strcmp(argv[i], "-i") == 0 && i + 1 < argc) {
            if (number(argv[++i], &o.inodes) < 0)
                return usage();
        } else {
            return usage();
        }
    }
    if (i + 1 != argc)
        return usage();
    const char *name = argv[i];

    int64_t d = sys_lookup(name);
    if (d < 0) {
        rat_printf("mkfs.ratfs: no block device '%s'\n", name);
        return 2;
    }
    dev = (uint64_t)d;
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        rat_printf("mkfs.ratfs: %s: cannot read the device\n", name);
        return 2;
    }
    uint64_t sectors = rp.block_count;
    rq.op = BLOCK_CLAIM;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status == RAT_EBUSY) {
        rat_printf("mkfs.ratfs: %s is in use (a filesystem serves it)\n", name);
        return 3;
    }

    const struct mount_entry *m = blk_mounted(name);
    if (m) {
        rat_printf("mkfs.ratfs: %s is in use: a volume of it is mounted at %s\n", name, m->at);
        return 3;
    }
    const char *now = blk_known(dev_read, NULL, sectors);
    if (!now && blk_partitioned(dev_read, NULL, sectors))
        now = "a partition table";
    if (now && !force) {
        rat_printf("mkfs.ratfs: %s holds %s; -f formats it anyway (all on it is lost)\n", name, now);
        return 3;
    }

    /* The last block stays out: the backup superblock's sector is in it. */
    uint32_t bs = o.block_size ? o.block_size : 4096;
    uint64_t spb = bs / RATFS_SECTOR_SIZE;
    o.blocks = (sectors - 1) / spb;
    if (o.blocks > 0xFFFFFFFFull)
        o.blocks = 0xFFFFFFFFull;
    struct ratfs_dev rdev = { NULL, sectors, dev_read, dev_write };
    int r = ratfs_fmt_begin(&b, &rdev, &o);
    if (r == 0)
        r = ratfs_fmt_finish(&b);
    if (r < 0) {
        rat_printf("mkfs.ratfs: %s: %s\n", name,
                   r == RATFS_E_IO ? "the device failed" :
                   r == RATFS_E_NOSPC ? "too small for a RatFS" : "cannot format it");
        return 4;
    }
    static uint8_t sector[RATFS_SECTOR_SIZE];
    if (dev_read(NULL, 0, 1, sector) < 0 || dev_write(NULL, sectors - 1, 1, sector) < 0) {
        rat_printf("mkfs.ratfs: %s: could not write the backup superblock\n", name);
        return 4;
    }
    const struct ratfs_super *sb = &b.v.sb;
    rat_printf("mkfs.ratfs: %s: %u blocks of %u bytes, %u inodes%s\n", name, sb->block_count,
               sb->block_size, sb->inode_count, sb->journal_blocks ? ", a journal" : "");
    return 0;
}
