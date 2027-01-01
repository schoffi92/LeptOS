#pragma once

/*
 * blkprobe - what is on a block device before something writes over it: for
 * the formatters, diskinit, the installer and lib/disks. Header only, so
 * native and POSIX programs both have it as it is.
 *
 * "Not known" is never "empty": a disk is blank only if blk_blank says so.
 */

#include "rat.h"
#include "fs.h"
#include <rat/block.h>
#include <rat/ratfs.h>

/* Read `count` (at most 8) sectors from `lba`: 0, or negative. */
typedef int (*blk_read_fn)(void *ctx, uint64_t lba, uint32_t count, void *out);

#define BLK_START 2048          /* sectors looked at in blk_blank: 1 MiB, */
#define BLK_END   40            /* and at the end (a GPT's backup is 33) */

static inline int blk_is(const uint8_t *at, const char *magic, uint64_t n)
{
    return memcmp(at, magic, n) == 0;
}

/* The filesystem (or other owner) whose mark is on the volume, one short
   word: "ratfs", "ext2" (3 and 4 too), "exfat", "fat", "iso9660" -- which
   LeptOS mounts -- or "ntfs", "bitlock", "luks", "xfs", "btrfs", "f2fs",
   "hfs+", "lvm", "raid", "swap". NULL: none of them (or unreadable). */
static inline const char *blk_known(blk_read_fn rd, void *ctx, uint64_t sectors)
{
    static uint8_t s[8 * BLOCK_SIZE];
    if (sectors < 8 || rd(ctx, 0, 8, s) < 0)
        return 0;
    if (blk_is(s, RATFS_MAGIC, 8))
        return "ratfs";
    if (s[1024 + 56] == 0x53 && s[1024 + 57] == 0xEF)
        return "ext2";
    if (blk_is(s + 3, "NTFS    ", 8))
        return "ntfs";
    if (blk_is(s + 3, "-FVE-FS-", 8))
        return "bitlock";
    if (blk_is(s, "LUKS\xBA\xBE", 6))
        return "luks";
    if (blk_is(s, "XFSB", 4))
        return "xfs";
    if (blk_is(s + 1024, "\x10\x20\xF5\xF2", 4))
        return "f2fs";
    if (blk_is(s + 1024, "H+", 2) || blk_is(s + 1024, "HX", 2) || blk_is(s + 1024, "BD", 2))
        return "hfs+";
    if (blk_is(s + 4086, "SWAPSPACE2", 10) || blk_is(s + 4086, "SWAP-SPACE", 10))
        return "swap";
    for (int i = 0; i < 4; i++)
        if (blk_is(s + i * BLOCK_SIZE, "LABELONE", 8))
            return "lvm";
    if (blk_is(s, "\xFC\x4E\x2B\xA9", 4))
        return "raid";
    if (s[510] == 0x55 && s[511] == 0xAA) {
        if (blk_is(s + 3, "EXFAT   ", 8))
            return "exfat";
        if ((s[0] == 0xEB || s[0] == 0xE9) && (blk_is(s + 54, "FAT", 3) || blk_is(s + 82, "FAT", 3)))
            return "fat";
    }
    if (sectors > 8 && rd(ctx, 8, 1, s) == 0 && blk_is(s, "\xFC\x4E\x2B\xA9", 4))
        return "raid";
    if (sectors >= 68 && rd(ctx, 64, 4, s) == 0 && s[0] == 1 && blk_is(s + 1, "CD001", 5))
        return "iso9660";
    if (sectors > 128 && rd(ctx, 128, 1, s) == 0 && blk_is(s + 64, "_BHRfS_M", 8))
        return "btrfs";
    return 0;
}

/* Has it a partition table, or a GPT whose protective MBR is gone? (A FAT
   boot sector ends as an MBR does: ask blk_known first.) */
static inline int blk_partitioned(blk_read_fn rd, void *ctx, uint64_t sectors)
{
    static uint8_t s[BLOCK_SIZE];
    if (sectors < 2)
        return 0;
    if (rd(ctx, 0, 1, s) == 0 && s[510] == 0x55 && s[511] == 0xAA)
        return 1;
    return (rd(ctx, 1, 1, s) == 0 && blk_is(s, "EFI PART", 8)) ||
           (rd(ctx, sectors - 1, 1, s) == 0 && blk_is(s, "EFI PART", 8));
}

/* Are its first `n` and its last BLK_END sectors all zero? 1 yes, 0 no, -1
   if they cannot be read. */
static inline int blk_zero(blk_read_fn rd, void *ctx, uint64_t sectors, uint64_t n)
{
    static uint8_t s[8 * BLOCK_SIZE];
    uint64_t end = sectors > BLK_END ? sectors - BLK_END : 0;
    for (uint64_t at = 0; at < sectors; ) {
        if (at >= n && at < end)
            at = end;
        uint32_t k = sectors - at < 8 ? (uint32_t)(sectors - at) : 8;
        if (rd(ctx, at, k, s) < 0)
            return -1;
        for (uint32_t i = 0; i < k * BLOCK_SIZE; i++)
            if (s[i])
                return 0;
        at += k;
    }
    return 1;
}

/* Nothing on it as far as anyone can tell: a new disk, or a wiped one. */
static inline int blk_blank(blk_read_fn rd, void *ctx, uint64_t sectors)
{
    return blk_known(rd, ctx, sectors) ? 0 : blk_zero(rd, ctx, sectors, BLK_START);
}

/* Is `device` the disk `disk`, or a partition of it ("sata1p2"; "disk2" of
   "disk", "part2" of "parts")? */
static inline int blk_part_of(const char *device, const char *disk)
{
    const char *d = device, *k = disk;
    while (*k && *d == *k) {
        d++;
        k++;
    }
    if (!*k)
        return !*d || (strcmp(disk, "disk") == 0 ? *d >= '0' && *d <= '9'
                                                 : *d == 'p' && d[1] >= '0' && d[1] <= '9');
    return strcmp(disk, "parts") == 0 && !k[1] && *k == 's' && *d >= '0' && *d <= '9';
}

/* A mounted volume of `disk` (or `disk` itself), or NULL. The system disk
   has two names: its volumes are found under either. */
static inline const struct mount_entry *blk_mounted(const char *disk)
{
    static struct mount_entry m[MOUNT_MAX];
    int64_t n = fs_mount_list(m, MOUNT_MAX), sys = sys_lookup("disk");
    int is_sys = sys >= 0 && sys_lookup(disk) == sys;
    for (int64_t i = 0; i < n && i < MOUNT_MAX; i++) {
        struct fs_statfs st;
        if (fs_statfs(m[i].at, &st) >= 0 && st.device[0] &&
            (blk_part_of(st.device, disk) || (is_sys && blk_part_of(st.device, "disk"))))
            return &m[i];
    }
    return 0;
}
