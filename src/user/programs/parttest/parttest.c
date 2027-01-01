/*
 * parttest - a boot self-test for partd, which serves GRUB's in-memory disk
 * image as the block device "parts".
 *
 * It reads the MBR from sector 0 and, through the partition table, the
 * first sector of partition 1 (a RatFS: its superblock is there) and the
 * superblock of partition 2 (an ext2: 1 KiB into the partition, magic
 * 0xEF53 at byte 56). That shows the image arrived whole and partd reads
 * any sector of it. Serving the partitions themselves is diskpart's job.
 */

#include "rat.h"
#include <rat/block.h>
#include <rat/ratfs.h>

static int64_t dev = -1;
static uint8_t buf[sizeof(struct block_reply) + BLOCK_SIZE];

/* Sector `first` of "parts"; NULL if it cannot be read. */
static const uint8_t *sector(uint64_t first)
{
    struct block_request rr = { .op = BLOCK_READ, .count = 1, .first = first };
    if (sys_call((uint64_t)dev, &rr, sizeof(rr), buf, sizeof(buf)) < 0)
        return NULL;
    struct block_reply *rp = (struct block_reply *)buf;
    return rp->status < 0 ? NULL : (const uint8_t *)(rp + 1);
}

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

int main(uint64_t arg0, uint64_t arg1)
{
    (void)arg0;
    (void)arg1;

    for (int i = 0; i < 300 && dev < 0; i++) {
        dev = sys_lookup("parts");
        if (dev < 0)
            sys_sleep(10);
    }
    if (dev < 0) {
        print("parttest: block device 'parts' not found\n");
        return 1;
    }

    struct block_request info = { .op = BLOCK_INFO };
    struct block_reply ir;
    if (sys_call((uint64_t)dev, &info, sizeof(info), &ir, sizeof(ir)) < 0 || ir.status < 0) {
        print("parttest: BLOCK_INFO failed\n");
        return 2;
    }

    const uint8_t *mbr = sector(0);
    if (!mbr || mbr[510] != 0x55 || mbr[511] != 0xAA) {
        print("parttest: sector 0 is not an MBR\n");
        return 3;
    }
    uint8_t type1 = mbr[446 + 4], type2 = mbr[446 + 16 + 4];
    uint32_t lba1 = le32(mbr + 446 + 8), lba2 = le32(mbr + 446 + 16 + 8);

    const uint8_t *s = sector(lba1);
    if (type1 != 0x7F || !s || memcmp(s, RATFS_MAGIC, sizeof(RATFS_MAGIC)) != 0) {
        print("parttest: partition 1 is not a RatFS (type 7f, superblock in sector 0)\n");
        return 4;
    }
    s = sector(lba2 + 2);
    if (type2 != 0x83 || !s || s[56] != 0x53 || s[57] != 0xEF) {
        print("parttest: partition 2 is not an ext2 (type 83, magic at byte 1080)\n");
        return 5;
    }

    rat_printf("parttest: 'parts' is %lu sectors: an MBR, a RatFS at LBA %u, an ext2 at "
               "LBA %u\n", ir.block_count, lba1, lba2);
    return 0;
}
