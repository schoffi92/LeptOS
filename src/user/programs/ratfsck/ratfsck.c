/*
 * fsck.ratfs - check the RatFS on a block device, and repair it.
 *
 *   fsck.ratfs [-n | -p | -y] [-f] <device>      e.g. fsck.ratfs -fn disk1
 *
 *   -n   report only (the default); nothing is written
 *   -p   fix what an interrupted server leaves behind (leaked blocks,
 *        orphans, counts, a waiting journal transaction); leave the rest
 *   -y   fix everything
 *   -f   check even if the volume says it is clean
 *
 * The exit code is e2fsck's: 0 clean, 1 fixed, 4 problems left (the volume
 * is marked as having errors), 8 not checked. The checker itself is
 * lib/ratfs/ratfsck.c, the same code as the build's tools/ratfsck. To
 * repair, fsck.ratfs claims the device (BLOCK_CLAIM): a device a running
 * fs serves is refused, since repairing under a live server would undo its
 * writes and it ours. -n needs no claim.
 *
 * At boot (the kernel starts it, with no command line, after diskpart and
 * before fs) it checks the root in -p mode: partition 1 of the system disk
 * ("disk1"), or the whole disk laid out the old way. A clean volume takes
 * one line; no disk, nothing at all. Installed as /sbin/fsck.ratfs.
 */

#include "rat.h"
#include "cmdout.h"
#include "ratfs/ratfs_lib.h"
#include "parttable/parttable.h"
#include <rat/block.h>
#include <rat/rtc.h>

static uint64_t dev;
static const char *dev_name;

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

static void say(void *ctx, const char *line)
{
    (void)ctx;
    rat_printf("fsck.ratfs: %s: %s\n", dev_name, line);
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
static uint64_t wall_time(void)
{
    int64_t rtc = sys_lookup("rtc");
    struct rtc_time t;
    if (rtc < 0 || sys_call((uint64_t)rtc, "t", 1, &t, sizeof t) != (int64_t)sizeof t ||
        t.year < 1970 || t.month < 1 || t.month > 12 || t.day < 1 || t.day > 31)
        return 0;
    return (uint64_t)(days_from_civil(t.year, t.month, t.day) * 86400 + t.hour * 3600 +
                      t.minute * 60 + t.second);
}

static int64_t find(const char *name, int tries)
{
    int64_t d = sys_lookup(name);
    for (int i = 1; d < 0 && i < tries; i++) {
        sys_sleep(10);
        d = sys_lookup(name);
    }
    return d;
}

static int read_for_table(void *ctx, uint64_t lba, uint32_t count, void *out)
{
    return dev_read(ctx, lba, count, out) < 0 ? -1 : 0;
}

/* The root's device at boot: "disk1" when the system disk has a partition
   table (MBR or GPT) whose entry 1 is LeptOS's root, else the whole disk;
   NULL: no disk. */
static const char *boot_device(void)
{
    int64_t d = find("disk", 1);        /* ahcid registers before the kernel starts us */
    if (d < 0)
        return NULL;
    dev = (uint64_t)d;
    struct block_request info = { .op = BLOCK_INFO };
    struct block_reply ir;
    if (sys_call(dev, &info, sizeof info, &ir, sizeof ir) < (int64_t)sizeof ir || ir.status < 0)
        return NULL;
    static struct pt_table t;
    static struct pt_entry e;
    int kind = pt_read(read_for_table, NULL, ir.block_count, &t);
    if (kind == -1)
        return NULL;
    if ((kind == PT_MBR || kind == PT_GPT) &&
        pt_get(read_for_table, NULL, &t, 1, &e) == 1 && pt_is_leptos_root(&e, kind))
        return "disk1";
    return "disk";
}

static int usage(void)
{
    print("usage: fsck.ratfs [-n | -p | -y] [-f] <device>\n");
    return RATFSCK_EXIT_ERROR;
}

int main(uint64_t arg0, uint64_t arg1)
{
    cmd_output(0);
    char **argv = (char **)arg1;
    int boot = argv == NULL;
    struct ratfsck_opts o = { .mode = RATFSCK_CHECK, .say = say, .alloc = alloc, .release = release };

    if (boot) {
        o.mode = RATFSCK_PREEN;
        dev_name = boot_device();
        if (!dev_name)
            return 0;                       /* no disk: nothing to check */
    } else {
        uint64_t i = 1;
        for (; i < arg0 && argv[i][0] == '-'; i++)
            for (const char *f = argv[i] + 1; *f; f++) {
                if (*f == 'n')
                    o.mode = RATFSCK_CHECK;
                else if (*f == 'p')
                    o.mode = RATFSCK_PREEN;
                else if (*f == 'y')
                    o.mode = RATFSCK_YES;
                else if (*f == 'f')
                    o.force = 1;
                else
                    return usage();
            }
        if (i + 1 != arg0)
            return usage();
        dev_name = argv[i];
    }

    int64_t d = find(dev_name, boot ? 200 : 1);
    if (d < 0) {
        rat_printf("fsck.ratfs: no block device '%s'\n", dev_name);
        return RATFSCK_EXIT_ERROR;
    }
    dev = (uint64_t)d;
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        rat_printf("fsck.ratfs: %s: cannot read the device\n", dev_name);
        return RATFSCK_EXIT_ERROR;
    }
    uint64_t sectors = rp.block_count;

    /* To repair, be the device's only writer (until we end). */
    if (o.mode != RATFSCK_CHECK) {
        rq.op = BLOCK_CLAIM;
        if (sys_call(dev, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status == RAT_EBUSY) {
            rat_printf("fsck.ratfs: %s is in use (a filesystem serves it): only -n can check it\n",
                       dev_name);
            return RATFSCK_EXIT_ERROR;
        }
    }

    o.now = wall_time();
    struct ratfs_dev rdev = { NULL, sectors, dev_read, dev_write };
    static struct ratfs_vol probe;
    if (boot && ratfs_open(&probe, &rdev) < 0)
        return 0;                           /* the disk holds no RatFS: not ours */
    struct ratfsck_stats st;
    int code = ratfsck(&rdev, &o, &st);
    if (code == RATFSCK_EXIT_ERROR)
        return code;
    if (st.skipped) {                       /* from the superblock: nothing was counted */
        rat_printf("fsck.ratfs: %s: clean, %u/%u inodes, %u/%u blocks\n", dev_name,
                   st.inodes_used, st.inode_count, st.blocks_used, st.block_count);
        return code;
    }
    rat_printf("fsck.ratfs: %s: %u/%u inodes (%u files, %u directories, %u links), %u/%u blocks%s\n",
               dev_name, st.inodes_used, st.inode_count, st.files,
               st.dirs, st.symlinks, st.blocks_used, st.block_count,
               code == RATFSCK_EXIT_FIXED ? "; repaired" :
               code == RATFSCK_EXIT_LEFT ? "; PROBLEMS LEFT (fsck.ratfs -y)" : "");
    return code;
}
