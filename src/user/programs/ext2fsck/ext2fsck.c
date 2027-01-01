/*
 * fsck.ext2 - check the ext2 on a block device, and repair it.
 *
 *   fsck.ext2 [-n | -p | -y] [-f] <device>       e.g. fsck.ext2 -fn disk2
 *
 *   -n   report only (the default); nothing is written
 *   -p   fix what an interrupted server leaves behind (leaked blocks,
 *        counts, link counts, orphans); leave the rest
 *   -y   fix everything
 *   -f   check even if the volume says it is clean
 *
 * The exit code is e2fsck's: 0 clean, 1 fixed, 4 problems left (the volume
 * is marked as having errors), 8 not checked. The checker itself is
 * lib/ext2/ext2fsck.c, the same code as the build's tools/ext2fsck. To
 * repair, fsck.ext2 claims the device (BLOCK_CLAIM): a device a running
 * ext2fs serves is refused. -n needs no claim.
 *
 * At boot, launch.list runs it with -p on the system disk's ext2 partition
 * ("disk2") before ext2fs serves it. A machine without that partition has
 * nothing to check: a "disk..." device that is not there now never will
 * be (the kernel started its diskparts first), and -p says so and ends
 * with 0. Other devices are waited for, as mkfs.ext2 does. Installed as
 * /sbin/fsck.ext2.
 */

#include "rat.h"
#include "cmdout.h"
#include "ext2/ext2fsck.h"
#include <rat/block.h>
#include <rat/rtc.h>

static uint64_t dev;
static const char *dev_name;

static int dev_read(void *ctx, uint64_t offset, void *buf, uint32_t len)
{
    (void)ctx;
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    uint32_t n = len / BLOCK_SIZE;
    struct block_request rq = { .op = BLOCK_READ, .count = n, .first = offset / BLOCK_SIZE };
    if (n < 1 || n > BLOCK_MAX_PER_REQUEST || len % BLOCK_SIZE || offset % BLOCK_SIZE)
        return -1;
    int64_t got = sys_call(dev, &rq, sizeof rq, rep, sizeof rep);
    if (got < (int64_t)(sizeof(struct block_reply) + len) || ((struct block_reply *)rep)->status < 0)
        return -1;
    memcpy(buf, rep + sizeof(struct block_reply), len);
    return 0;
}

static int dev_write(void *ctx, uint64_t offset, const void *data, uint32_t len)
{
    (void)ctx;
    static uint8_t req[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    struct block_reply rp;
    uint32_t n = len / BLOCK_SIZE;
    if (n < 1 || n > BLOCK_MAX_PER_REQUEST || len % BLOCK_SIZE || offset % BLOCK_SIZE)
        return -1;
    rq->op = BLOCK_WRITE;
    rq->count = n;
    rq->first = offset / BLOCK_SIZE;
    memcpy(req + sizeof *rq, data, len);
    if (sys_call(dev, req, sizeof *rq + len, &rp, sizeof rp) < 0 || rp.status < 0)
        return -1;
    return 0;
}

static void say(void *ctx, const char *line)
{
    (void)ctx;
    rat_printf("fsck.ext2: %s: %s\n", dev_name, line);
}

static void *alloc(uint64_t bytes)
{
    int64_t a = sys_mmap(0, (bytes + 4095) & ~4095ull);      /* zeroed */
    return a < 0 ? NULL : (void *)a;
}

static void release(void *p, uint64_t bytes)
{
    sys_munmap((uint64_t)p, (bytes + 4095) & ~4095ull);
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
    int64_t rtc = sys_lookup("rtc");
    struct rtc_time t;
    if (rtc < 0 || sys_call((uint64_t)rtc, "t", 1, &t, sizeof t) != (int64_t)sizeof t ||
        t.year < 1970 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31)
        return 0;
    return (uint32_t)(days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 +
                      t.minute * 60 + t.second);
}

static int usage(void)
{
    print("usage: fsck.ext2 [-n | -p | -y] [-f] <device>\n");
    return EXT2FSCK_EXIT_ERROR;
}

int main(uint64_t arg0, uint64_t arg1)
{
    cmd_output(0);
    char **argv = (char **)arg1;
    struct ext2fsck_opts o = { .mode = EXT2FSCK_CHECK, .say = say, .alloc = alloc, .release = release };
    if (!argv)
        return usage();
    uint64_t i = 1;
    for (; i < arg0 && argv[i][0] == '-'; i++)
        for (const char *f = argv[i] + 1; *f; f++) {
            if (*f == 'n')
                o.mode = EXT2FSCK_CHECK;
            else if (*f == 'p')
                o.mode = EXT2FSCK_PREEN;
            else if (*f == 'y')
                o.mode = EXT2FSCK_YES;
            else if (*f == 'f')
                o.force = 1;
            else
                return usage();
        }
    if (i + 1 != arg0)
        return usage();
    dev_name = argv[i];

    /* The system disk's partitions are there from the start, or never. */
    int tries = memcmp(dev_name, "disk", 4) == 0 ? 1 : 200;
    int64_t d = sys_lookup(dev_name);
    for (int k = 1; d < 0 && k < tries; k++) {
        sys_sleep(10);
        d = sys_lookup(dev_name);
    }
    if (d < 0) {
        rat_printf("fsck.ext2: no block device '%s'%s\n", dev_name,
                   o.mode == EXT2FSCK_PREEN ? ": nothing to check" : "");
        return o.mode == EXT2FSCK_PREEN ? EXT2FSCK_EXIT_CLEAN : EXT2FSCK_EXIT_ERROR;
    }
    dev = (uint64_t)d;
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        rat_printf("fsck.ext2: %s: cannot read the device\n", dev_name);
        return EXT2FSCK_EXIT_ERROR;
    }
    uint64_t bytes = rp.block_count * BLOCK_SIZE;
    /* To repair, be the device's only writer (until we end). */
    if (o.mode != EXT2FSCK_CHECK) {
        rq.op = BLOCK_CLAIM;
        if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status == RAT_EBUSY) {
            rat_printf("fsck.ext2: %s is in use (a filesystem serves it): only -n can check it\n",
                       dev_name);
            return EXT2FSCK_EXIT_ERROR;
        }
    }
    o.now = wall_time();
    struct ext2fsck_dev edev = { NULL, bytes, dev_read, dev_write };
    struct ext2fsck_stats st;
    int code = ext2fsck(&edev, &o, &st);
    if (code == EXT2FSCK_EXIT_ERROR)
        return code;
    if (st.skipped) {                       /* from the superblock: nothing was counted */
        rat_printf("fsck.ext2: %s: clean, %u/%u inodes, %u/%u blocks\n", dev_name,
                   st.inodes_used, st.inode_count, st.blocks_used, st.block_count);
        return code;
    }
    rat_printf("fsck.ext2: %s: %u/%u inodes (%u files, %u directories, %u links), %u/%u blocks%s\n",
               dev_name, st.inodes_used, st.inode_count, st.files, st.dirs, st.symlinks,
               st.blocks_used, st.block_count,
               code == EXT2FSCK_EXIT_FIXED ? "; repaired" :
               code == EXT2FSCK_EXIT_LEFT ? "; PROBLEMS LEFT (fsck.ext2 -y)" : "");
    return code;
}
