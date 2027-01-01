/*
 * diskinit - lay out a blank disk, once: the system's RatFS, a boot
 * partition and an ext2 data volume.
 *
 * The real disk ("disk", served by ahcid) starts blank. diskinit gives it
 * a GPT (layout version 3, lib/install's, which the installer and the
 * build's mkbootdisk share), in this order on the disk:
 *
 *   5 (BIOS boot)  LBA 2048, 1 MiB, and
 *   4 (EFI System) 128 MiB: left empty; they are for GRUB, which the
 *                  installer (leptinstall) puts there
 *   3 (Linux)      256 MiB: the boot partition, an empty ext2 labelled
 *                  LEPTBOOT. The installer puts the kernel, the modules
 *                  and grub.cfg there; until then the disk boots only
 *                  from the ISO
 *   1 (LeptOS root) the persistent system root, a RatFS made at the
 *                  partition's size and filled with a copy of the RAM
 *                  drive's files ("drive", the GRUB module served by
 *                  blockd), file by file
 *   2 (Linux)      the rest of the disk: a new ext2 volume labelled "data",
 *                  which ext2fs mounts at /mnt/data
 *
 * How big partition 1 is, is the user's choice: rootsize= on the kernel
 * command line (GRUB), as "10%" of the disk or a size ("4G", "512M"; a bare
 * number is MiB), which the kernel passes on. Without it: 10% of the disk,
 * at least 1 GiB. Never less than the drive's files and 16 MiB to spare;
 * and if partition 2 would get less than 16 MiB, partition 1 takes the
 * whole disk but the boot partitions.
 *
 * The table is written last, after every partition is made: until then the
 * disk still reads as blank and the next boot starts again, so an
 * interrupted layout never leaves half a disk. (The RatFS, too, is only RatFS once its superblock is
 * written, last.) A disk too small for the layout gets the RAM drive's
 * image from sector 0, as before partitions.
 *
 * Only a blank disk is laid out: its first MiB and its end all zeros, and no
 * mark of a filesystem (lib/blkprobe.h). A disk of an earlier
 * layout is kept as it is: version 2 (an MBR, the same partitions 1-3) or
 * RatFS at sector 0 (before partitions, without ext2).
 * Anything else -- someone else's partitions or filesystem -- is left
 * alone, and the system runs from the RAM drive.
 *
 * It runs before fs (the kernel waits for it).
 */

#include "rat.h"
#include "wallclock.h"
#include "ext2/ext2fmt.h"
#include "ratfs/ratfs_lib.h"
#include "install/install.h"
#include "blkprobe.h"
#include <rat/block.h>
#include <rat/ratfs.h>
#include <rat/rtc.h>

#define CHUNK BLOCK_MAX_PER_REQUEST     /* blocks per request (8 = 4 KiB) */
#define P1_SPARE (16 * INST_MIB)        /* room beyond the drive's files, at least */

static uint64_t dst;                    /* the disk */

static int dev_info(uint64_t dev, uint64_t *count)
{
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0)
        return -1;
    *count = rp.block_count;
    return 0;
}

static int dev_read(uint64_t dev, uint64_t first, uint32_t n, void *buf)
{
    struct block_request rq = { .op = BLOCK_READ, .count = n, .first = first };
    static uint8_t rep[sizeof(struct block_reply) + CHUNK * BLOCK_SIZE];
    if (sys_call(dev, &rq, sizeof rq, rep, sizeof rep) < 0)
        return -1;
    struct block_reply *rp = (struct block_reply *)rep;
    if (rp->status < 0)
        return -1;
    memcpy(buf, rp + 1, (uint64_t)n * BLOCK_SIZE);
    return 0;
}

static int dev_write(uint64_t dev, uint64_t first, uint32_t n, const void *buf);

/* The disk for lib/parttable (through lib/install). */
static int disk_read(void *ctx, uint64_t first, uint32_t n, void *buf)
{
    (void)ctx;
    return dev_read(dst, first, n, buf);
}

static int disk_write(void *ctx, uint64_t first, uint32_t n, void *buf)
{
    (void)ctx;
    return dev_write(dst, first, n, buf);
}

static int dev_write(uint64_t dev, uint64_t first, uint32_t n, const void *buf)
{
    static uint8_t req[sizeof(struct block_request) + CHUNK * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    rq->op = BLOCK_WRITE;
    rq->count = n;
    rq->first = first;
    memcpy(rq + 1, buf, (uint64_t)n * BLOCK_SIZE);
    struct block_reply rp;
    if (sys_call(dev, req, sizeof(*rq) + (uint64_t)n * BLOCK_SIZE, &rp, sizeof rp) < 0)
        return -1;
    return rp.status < 0 ? -1 : 0;
}

/* Look a service up, waiting a little for it to appear. */
static int64_t find(const char *name, int tries)
{
    int64_t d = sys_lookup(name);
    for (int t = 0; d < 0 && t < tries; t++) {
        sys_sleep(10);
        d = sys_lookup(name);
    }
    return d;
}

static uint8_t buf[CHUNK * BLOCK_SIZE];

/* Copy the RAM image to the disk at sector `base`. The first chunk holds
   the RatFS superblock (the magic), so it goes last. */
static int seed(uint64_t src, uint64_t src_blocks, uint64_t base)
{
    uint32_t head = src_blocks < CHUNK ? (uint32_t)src_blocks : CHUNK;
    for (uint64_t b = head; b < src_blocks; b += CHUNK) {
        uint32_t n = (src_blocks - b) < CHUNK ? (uint32_t)(src_blocks - b) : CHUNK;
        if (dev_read(src, b, n, buf) || dev_write(dst, base + b, n, buf)) {
            rat_printf("diskinit: copy failed at block %lu\n", b);
            return -1;
        }
    }
    if (dev_read(src, 0, head, buf) || dev_write(dst, base, head, buf)) {
        print("diskinit: copy failed writing the superblock\n");
        return -1;
    }
    return 0;
}

/* A copy of the RatFS superblock in the filesystem's device's last sector,
   where fs looks if sector 0 goes bad. Refreshed every boot. */
static void backup_superblock(uint64_t base, uint64_t sectors)
{
    /* Only a good primary is copied: a damaged one must not overwrite the
       backup a checker would repair it from. */
    if (dev_read(dst, base, 1, buf) == 0 && ratfs_super_ok((const struct ratfs_super *)buf, sectors)) {
        if (dev_write(dst, base + sectors - 1, 1, buf) == 0)
            rat_printf("diskinit: backup superblock at sector %lu\n", base + sectors - 1);
        else
            print("diskinit: could not write the backup superblock\n");
    }
}

/* ext2fmt writes through this, relative to the partition being made. */
static uint64_t ext2_lba;

static int ext2_write(void *ctx, uint64_t offset, const void *data, uint32_t len)
{
    (void)ctx;
    return dev_write(dst, ext2_lba + offset / BLOCK_SIZE, len / BLOCK_SIZE, data);
}

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

/* Seconds since 1970 from the RTC (as UTC), or 0 without one. */
static uint32_t wall_time(void)
{
    int64_t rtc = find("rtc", 50);
    struct rtc_time t;
    if (rtc < 0 || sys_call((uint64_t)rtc, "t", 1, &t, sizeof t) != (int64_t)sizeof t ||
        t.year < 1970 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31)
        return 0;
    return (uint32_t)(days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 +
                      t.minute * 60 + t.second);
}

/* An ext2 at lba: the data volume (5% kept for root) or the boot partition. */
static int format_ext2(int n, uint64_t lba, uint64_t sectors, const char *label, int reserved)
{
    ext2_lba = lba;
    struct ext2fmt_dev d = { .ctx = NULL, .bytes = sectors * BLOCK_SIZE, .write = ext2_write };
    struct ext2fmt_opts o = { .block_size = 0, .bytes_per_inode = 0,
                              .reserved_percent = (uint32_t)reserved, .now = wall_time() };
    for (int i = 0; label[i] && i < (int)sizeof o.label - 1; i++)
        o.label[i] = label[i];
    sys_getrandom(o.uuid, sizeof o.uuid);
    o.uuid[6] = (uint8_t)((o.uuid[6] & 0x0F) | 0x40);      /* version 4: random */
    o.uuid[8] = (uint8_t)((o.uuid[8] & 0x3F) | 0x80);      /* RFC 4122 variant */
    sys_getrandom(o.hash_seed, sizeof o.hash_seed);
    struct ext2fmt_result r;
    int e = ext2fmt_format(&d, &o, &r);
    if (e < 0) {
        rat_printf("diskinit: formatting partition %d failed (%d)\n", n, e);
        return -1;
    }
    rat_printf("diskinit: partition %d: ext2 '%s', %u blocks of %u bytes (%u free), "
               "%u inodes, %u groups\n", n, label, r.blocks, r.block_size, r.free_blocks,
               r.inodes, r.groups);
    return 0;
}

/*
 * Partition 1: a RatFS at the partition's size, filled with the RAM drive's
 * files. Both are reached through the RatFS library (src/user/lib/ratfs):
 * the drive is read, partition 1 built.
 */
static uint64_t src_dev, p1_lba;
static struct ratfs_vol drive;          /* the RAM drive, read */
static struct ratfs_build root;         /* partition 1, built */
static uint8_t copy_buf[32768];

static int drive_read(void *ctx, uint64_t sector, uint32_t n, void *b)
{
    (void)ctx;
    return dev_read(src_dev, sector, n, b);
}

static int drive_write(void *ctx, uint64_t sector, uint32_t n, const void *b)
{
    (void)ctx; (void)sector; (void)n; (void)b;
    return -1;                          /* only read */
}

static int p1_read(void *ctx, uint64_t sector, uint32_t n, void *b)
{
    (void)ctx;
    return dev_read(dst, p1_lba + sector, n, b);
}

static int p1_write(void *ctx, uint64_t sector, uint32_t n, const void *b)
{
    (void)ctx;
    return dev_write(dst, p1_lba + sector, n, b);
}

/* Make partition 1's RatFS (all but its last sector, which holds the backup
   superblock) and copy the drive into it. 0 or negative. */
static int make_root(uint64_t sectors)
{
    static struct ratfs_dev d_src, d_p1;
    d_src = (struct ratfs_dev){ NULL, 0, drive_read, drive_write };
    dev_info(src_dev, &d_src.sectors);
    if (ratfs_open(&drive, &d_src) < 0) {
        print("diskinit: the RAM drive is not RatFS\n");
        return -1;
    }
    d_p1 = (struct ratfs_dev){ NULL, sectors, p1_read, p1_write };
    struct ratfs_fmt_opts o = {
        .block_size = drive.bs,
        .journal_blocks = drive.sb.journal_blocks ? RATFS_JOURNAL_BLOCKS : 0,
        .blocks = (sectors - 1) / (drive.bs / BLOCK_SIZE),
        .mtime = (uint32_t)wall_seconds(),
    };
    int r = ratfs_fmt_begin(&root, &d_p1, &o);
    if (r < 0) {
        rat_printf("diskinit: cannot format partition 1 (%d)\n", r);
        return r;
    }
    r = ratfs_fmt_copy_tree(&root, &drive, copy_buf, sizeof copy_buf);
    if (r < 0) {
        rat_printf("diskinit: copying the drive failed (%d) after %u files\n", r, root.files);
        return r;
    }
    r = ratfs_fmt_finish(&root);
    if (r < 0) {
        rat_printf("diskinit: finishing partition 1 failed (%d)\n", r);
        return r;
    }
    const struct ratfs_super *sb = &root.v.sb;
    rat_printf("diskinit: partition 1: RatFS, %u blocks of %u bytes (%u free), %u inodes; "
               "%u files and %u directories copied from the drive\n", sb->block_count,
               sb->block_size, sb->free_blocks, sb->inode_count, root.files, root.dirs);
    return 0;
}

/* The drive's contents in sectors: its used blocks. */
static uint64_t drive_used_sectors(uint64_t src)
{
    if (dev_read(src, 0, 1, buf) < 0)
        return 0;
    struct ratfs_super sb;
    memcpy(&sb, buf, sizeof sb);
    if (memcmp(sb.magic, RATFS_MAGIC, 8) != 0 || !ratfs_block_size_ok(sb.block_size))
        return 0;
    return (uint64_t)(sb.block_count - sb.free_blocks) * (sb.block_size / BLOCK_SIZE);
}

int main(uint64_t root_mib, uint64_t root_pct)
{
    int64_t d = find("disk", 200);
    if (d < 0) {
        print("diskinit: no 'disk' device; nothing to do\n");
        return 0;                       /* no disk: the RAM drive stays */
    }
    dst = (uint64_t)d;
    uint64_t src_blocks, dst_blocks;
    if (dev_info(dst, &dst_blocks)) {
        print("diskinit: BLOCK_INFO failed\n");
        return 1;
    }
    static uint8_t mbr[BLOCK_SIZE];
    if (dev_read(dst, 0, 1, mbr)) {
        print("diskinit: cannot read the disk\n");
        return 1;
    }

    /* The layout before partitions: RatFS from sector 0. */
    if (memcmp(mbr, RATFS_MAGIC, 8) == 0) {
        rat_printf("diskinit: 'disk' holds RatFS from sector 0 (%lu blocks, no partitions); "
                   "keeping it\n", dst_blocks);
        backup_superblock(0, dst_blocks);
        return 0;
    }

    /* Ours, partitioned: RatFS in partition 1. */
    struct inst_layout have;
    uint32_t have_sig;
    int version = inst_read_layout(disk_read, NULL, dst_blocks, &have, &have_sig);
    if (version < 0) {
        print("diskinit: cannot read the disk's partition table\n");
        return 1;
    }
    if (version > 0) {
        rat_printf("diskinit: 'disk' is partitioned (%s): RatFS at LBA %lu%s%s; keeping it\n",
                   version == 3 ? "GPT" : "MBR", have.p1_lba,
                   have.p2 ? ", ext2 in partition 2" : "", have.boot ? ", a boot partition" : "");
        if (have.p1 && have.p1_lba + have.p1 <= dst_blocks)
            backup_superblock(have.p1_lba, have.p1);
        return 0;
    }

    if (blk_blank(disk_read, NULL, dst_blocks) != 1) {
        const char *fs = blk_known(disk_read, NULL, dst_blocks);
        rat_printf("diskinit: 'disk' holds something else (%s); leaving it alone\n",
                   fs ? fs : "not blank, no RatFS");
        return 0;
    }

    /* Blank: it is seeded from the RAM drive. An installed system has none
       (its disk is never blank), so only now is it looked for. */
    int64_t src = find("drive", 200);
    if (src < 0 || dev_info((uint64_t)src, &src_blocks)) {
        print("diskinit: the disk is blank, and there is no 'drive' to seed it from\n");
        return 1;
    }

    /* Blank. The sizes (lib/install): partition 1 as rootsize= says
       (the kernel passes it on), else 10% of the disk but at least 1 GiB;
       at least what the drive holds and some room. Then the boot
       partition, then data in the rest. */
    src_dev = (uint64_t)src;
    uint64_t need = drive_used_sectors((uint64_t)src) + P1_SPARE;
    struct inst_layout l;
    if (inst_plan_gpt(dst_blocks, need, root_mib, root_pct, &l) < 0 ||
        (l.flat && dst_blocks < src_blocks)) {
        rat_printf("diskinit: disk too small (%lu < %lu blocks)\n", dst_blocks, src_blocks);
        return 1;
    }
    if (l.flat) {
        /* Too small for the layout: RatFS from sector 0, as before. */
        rat_printf("diskinit: seeding 'disk' from 'drive' (%lu blocks), no partitions: the "
                   "disk is small\n", src_blocks);
        if (seed((uint64_t)src, src_blocks, 0) < 0)
            return 1;
        backup_superblock(0, dst_blocks);
        return 0;
    }

    rat_printf("diskinit: laying out the blank disk (GPT): partition 1 RatFS (%lu MiB%s), "
               "partitions 5, 4 and 3 %s, partition 2 %s\n", (unsigned long)(l.p1 / INST_MIB),
               !l.p2 ? ", the rest of the disk" :
               root_mib || root_pct ? ", as rootsize= says" : ", the default: 10%, at least 1 GiB",
               l.boot ? "for booting (BIOS boot, EFI, LEPTBOOT)" : "none (no room)",
               l.p2 ? "ext2 'data' (the rest)" : "none (no room left)");
    p1_lba = l.p1_lba;
    if (make_root(l.p1) < 0)
        return 1;
    backup_superblock(l.p1_lba, l.p1);
    if (l.boot && format_ext2(3, l.boot_lba, l.boot, INST_BOOT_LABEL, 0) < 0)
        l.boot = 0;                     /* the system still gets its root */
    if (l.p2 && format_ext2(2, l.p2_lba, l.p2, "data", 5) < 0)
        l.p2 = 0;

    memset(mbr, 0, sizeof mbr);
    uint32_t signature = 0;
    while (!signature)                  /* 0 would read as "no signature" */
        sys_getrandom(&signature, sizeof signature);
    uint8_t random[96];                 /* the GUIDs */
    sys_getrandom(random, sizeof random);
    if (inst_gpt_table(&l, dst_blocks, signature, random, disk_write, NULL, mbr) < 0 ||
        dev_write(dst, 0, 1, mbr)) {
        print("diskinit: could not write the partition table\n");
        return 1;
    }
    print("diskinit: done; the disk is partitioned\n");
    return 0;
}
