#pragma once

/*
 * The ext2 formatter: lays an empty ext2 filesystem (revision 1, features
 * filetype, sparse_super and large_file) onto a device of `bytes` bytes.
 * It is plain C with no library underneath: the same file is built into
 * the host tool mkext2, into /bin/mkfs.ext2, and into diskinit (which
 * formats the data partition of a new disk). The device is reached through
 * the write callback; the caller supplies what the formatter cannot get by
 * itself: the time, and random bytes for the UUID and hash seed.
 *
 * Result: a root directory (inode 2) and lost+found (inode 11), both owned
 * by root; every count exact, so e2fsck -f finds nothing to say.
 */

#include <stdint.h>

struct ext2fmt_dev {
    void *ctx;
    uint64_t bytes;                     /* the device's size */
    /* Write len bytes (a multiple of 512, at most 4096) at byte `offset`
       (a multiple of 512); 0, or negative on failure. */
    int (*write)(void *ctx, uint64_t offset, const void *data, uint32_t len);
};

struct ext2fmt_opts {
    uint32_t block_size;                /* 1024, 2048 or 4096; 0: chosen by size */
    uint32_t bytes_per_inode;           /* 0: chosen by size */
    uint32_t reserved_percent;          /* blocks kept for root (mke2fs: 5) */
    char label[16];                     /* volume name; "" for none */
    uint8_t uuid[16];                   /* random: the volume's identity */
    uint32_t hash_seed[4];              /* random */
    uint32_t now;                       /* seconds since 1970 */
};

/* What was made, for the caller to print. */
struct ext2fmt_result {
    uint32_t block_size;
    uint32_t blocks;
    uint32_t free_blocks;
    uint32_t inodes;
    uint32_t groups;
};

/* Format. Returns 0, or a negative number: -1 the device is too small (it
   needs 64 blocks at least) or an option is wrong, -2 a write failed. */
int ext2fmt_format(const struct ext2fmt_dev *dev, const struct ext2fmt_opts *opts,
                   struct ext2fmt_result *out);
