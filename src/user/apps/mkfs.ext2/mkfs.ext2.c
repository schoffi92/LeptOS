/*
 * mkfs.ext2 - put an empty ext2 filesystem on a block device.
 *
 *   mkfs.ext2 [-f] [-b block_size] [-L label] [-i bytes_per_inode] <device>
 *
 * <device> is a block device's service name: disk2 (partition 2 of the
 * SATA disk), part2, ... (ls /dev does not list them: they are services,
 * not files). Root only. A device that holds a filesystem or a partition
 * table is refused unless -f is given: formatting destroys what is there.
 * One in use (mounted, or with a partition that is) is always refused.
 *
 * The formatter is the one the build's mkext2 and diskinit use
 * (lib/ext2/ext2fmt.c); docs/ext2.md.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/random.h>

#include "rat.h"
#include <rat/block.h>

#include "ext2/ext2.h"
#include "ext2/ext2fmt.h"
#include "blkprobe.h"

static int64_t dev;

static int probe_read(void *ctx, uint64_t first, uint32_t n, void *buf)
{
    (void)ctx;
    struct block_request rq = { .op = BLOCK_READ, .count = n, .first = first };
    static uint8_t rep[sizeof(struct block_reply) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    if (sys_call((uint64_t)dev, &rq, sizeof rq, rep, sizeof rep) < 0)
        return -1;
    struct block_reply *rp = (struct block_reply *)rep;
    if (rp->status < 0)
        return -1;
    memcpy(buf, rp + 1, (size_t)n * BLOCK_SIZE);
    return 0;
}

/* The formatter's write callback: offset and length are whole sectors,
   at most 4 KiB (one block request). */
static int dev_write(void *ctx, uint64_t offset, const void *data, uint32_t len)
{
    (void)ctx;
    static uint8_t req[sizeof(struct block_request) + BLOCK_MAX_PER_REQUEST * BLOCK_SIZE];
    struct block_request *rq = (struct block_request *)req;
    if (len % BLOCK_SIZE || offset % BLOCK_SIZE || len > BLOCK_MAX_PER_REQUEST * BLOCK_SIZE)
        return -1;
    rq->op = BLOCK_WRITE;
    rq->count = len / BLOCK_SIZE;
    rq->first = offset / BLOCK_SIZE;
    memcpy(rq + 1, data, len);
    struct block_reply rp;
    if (sys_call((uint64_t)dev, req, sizeof(*rq) + len, &rp, sizeof rp) < 0)
        return -1;
    return rp.status < 0 ? -1 : 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: mkfs.ext2 [-f] [-b block_size] [-L label] [-i bytes_per_inode] <device>\n");
    exit(2);
}

int main(int argc, char **argv)
{
    struct ext2fmt_opts o;
    memset(&o, 0, sizeof o);
    o.reserved_percent = 5;
    int force = 0, c;
    while ((c = getopt(argc, argv, "fb:L:i:")) != -1) {
        switch (c) {
        case 'f': force = 1; break;
        case 'b': o.block_size = (uint32_t)strtoul(optarg, NULL, 0); break;
        case 'i': o.bytes_per_inode = (uint32_t)strtoul(optarg, NULL, 0); break;
        case 'L':
            if (strlen(optarg) > 16) {
                fprintf(stderr, "mkfs.ext2: a label has 16 bytes at most\n");
                return 2;
            }
            strncpy(o.label, optarg, sizeof o.label);
            break;
        default: usage();
        }
    }
    if (argc - optind != 1)
        usage();
    const char *name = argv[optind];
    if (getuid() != 0) {
        fprintf(stderr, "mkfs.ext2: only root may format a device\n");
        return 1;
    }
    dev = sys_lookup(name);
    for (int i = 0; i < 200 && dev < 0; i++) {      /* a device just starting up */
        sys_sleep(10);
        dev = sys_lookup(name);
    }
    if (dev < 0) {
        fprintf(stderr, "mkfs.ext2: no block device '%s'\n", name);
        return 1;
    }
    struct block_request rq = { .op = BLOCK_INFO };
    struct block_reply rp;
    if (sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        fprintf(stderr, "mkfs.ext2: '%s' does not answer as a block device\n", name);
        return 1;
    }
    uint64_t bytes = rp.block_count * BLOCK_SIZE;

    /* Nobody else writes to it meanwhile (a filesystem's server holds its
       claim); given back when we end. */
    rq.op = BLOCK_CLAIM;
    if (sys_call((uint64_t)dev, &rq, sizeof rq, &rp, sizeof rp) >= 0 && rp.status == RAT_EBUSY) {
        fprintf(stderr, "mkfs.ext2: '%s' is in use (mounted, or being checked)\n", name);
        return 1;
    }
    const struct mount_entry *m = blk_mounted(name);
    if (m) {
        fprintf(stderr, "mkfs.ext2: '%s' is in use: a volume of it is mounted at %s\n", name, m->at);
        return 1;
    }
    const char *found = blk_known(probe_read, NULL, bytes / BLOCK_SIZE);
    if (!found && blk_partitioned(probe_read, NULL, bytes / BLOCK_SIZE))
        found = "a partition table";
    if (found && !force) {
        fprintf(stderr, "mkfs.ext2: '%s' holds %s; -f formats it anyway (all on it is lost)\n",
                name, found);
        return 1;
    }

    o.now = (uint32_t)time(NULL);
    if (getrandom(o.uuid, sizeof o.uuid, 0) != sizeof o.uuid ||
        getrandom(o.hash_seed, sizeof o.hash_seed, 0) != sizeof o.hash_seed) {
        fprintf(stderr, "mkfs.ext2: no random bytes\n");
        return 1;
    }
    o.uuid[6] = (uint8_t)((o.uuid[6] & 0x0F) | 0x40);  /* a version 4 UUID */
    o.uuid[8] = (uint8_t)((o.uuid[8] & 0x3F) | 0x80);

    struct ext2fmt_dev d = { .ctx = NULL, .bytes = bytes, .write = dev_write };
    struct ext2fmt_result res;
    int r = ext2fmt_format(&d, &o, &res);
    if (r < 0) {
        fprintf(stderr, "mkfs.ext2: %s\n", r == -1 ? "the device is too small, or an option is wrong"
                                                   : "a write failed: the device is not usable now");
        return 1;
    }
    printf("mkfs.ext2: %s: %u blocks of %u bytes in %u groups, %u inodes, %u blocks free\n",
           name, res.blocks, res.block_size, res.groups, res.inodes, res.free_blocks);
    return 0;
}
