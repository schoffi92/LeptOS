#pragma once

/*
 * The ext2 checker: checks an ext2 volume (what ext2.h describes, and what
 * programs/ext2fs serves) and repairs it, in e2fsck's passes, modes and
 * exit codes. Plain C with no library underneath, like the formatter next
 * to it (ext2fmt.c): the same file is built into the host tool ext2fsck
 * and into /sbin/fsck.ext2. The device is reached through callbacks, and
 * the caller lends the memory the checker's maps need.
 *
 * A volume needing features it does not know is not checked (INCOMPAT:
 * an ext3 journal waiting to be replayed, ext4's extents, ...) or only
 * read (RO_COMPAT). docs/fsck.md.
 */

#include <stdint.h>

struct ext2fsck_dev {
    void *ctx;
    uint64_t bytes;                     /* the device's size */
    /* Read or write len bytes (a multiple of 512, at most 4096) at byte
       `offset` (a multiple of 512); 0, or negative on failure. */
    int (*read)(void *ctx, uint64_t offset, void *buf, uint32_t len);
    int (*write)(void *ctx, uint64_t offset, const void *data, uint32_t len);
};

enum ext2fsck_mode {
    EXT2FSCK_CHECK,     /* -n: report only; nothing is written */
    EXT2FSCK_PREEN,     /* -p: fix what an interrupted server leaves behind,
                           report the rest and leave it (the boot check) */
    EXT2FSCK_YES,       /* -y: fix everything */
};

/* The kinds of problem, each counted (struct ext2fsck_stats). Those marked
   "safe" are what a server stopped mid-change can leave: -p fixes them. */
enum ext2fsck_kind {
    EXT2FSCK_SUPER,     /* the primary superblock or descriptors are damaged:
                           the backup in group 1 is used */
    EXT2FSCK_BADINODE,  /* an inode of no type, with flags ext2 lacks, or a
                           directory without blocks: cleared */
    EXT2FSCK_DTIME,     /* safe: an inode in use has a deletion time */
    EXT2FSCK_ROOT,      /* the root inode is not a directory */
    EXT2FSCK_BADPTR,    /* a block pointer outside the volume, or onto its
                           metadata; a bad extended-attribute block */
    EXT2FSCK_DUP,       /* a block two files (or two places) claim */
    EXT2FSCK_IBLOCKS,   /* safe: i_blocks does not count the inode's blocks */
    EXT2FSCK_BADSIZE,   /* safe: a size that does not cover the blocks */
    EXT2FSCK_DIRENT,    /* a broken directory entry (rec_len, name_len) */
    EXT2FSCK_BADNAME,   /* an entry whose name is not a name */
    EXT2FSCK_DOTS,      /* a directory's "." or ".." is wrong */
    EXT2FSCK_FILETYPE,  /* safe: an entry's file type byte is wrong */
    EXT2FSCK_DANGLING,  /* safe: an entry naming a free inode */
    EXT2FSCK_DIRLINK,   /* a second name for a directory */
    EXT2FSCK_ORPHAN,    /* safe: an inode no directory names */
    EXT2FSCK_LINKS,     /* safe: a link count */
    EXT2FSCK_XATTR,     /* safe: an extended-attribute block's reference count */
    EXT2FSCK_BITMAP,    /* safe: block bitmap bits (counted in blocks) */
    EXT2FSCK_IBITMAP,   /* safe: inode bitmap bits (counted in inodes) */
    EXT2FSCK_GROUPS,    /* safe: a group descriptor's counts */
    EXT2FSCK_COUNTS,    /* safe: the superblock's free counts */
    EXT2FSCK_KINDS
};

/* Exit codes, as e2fsck's. */
#define EXT2FSCK_EXIT_CLEAN  0      /* nothing wrong (or clean and skipped) */
#define EXT2FSCK_EXIT_FIXED  1      /* problems found and all fixed */
#define EXT2FSCK_EXIT_LEFT   4      /* problems left as they are */
#define EXT2FSCK_EXIT_ERROR  8      /* could not check: no ext2, a read error, ... */

struct ext2fsck_opts {
    enum ext2fsck_mode mode;
    int force;                      /* check a volume that says it is clean */
    uint32_t now;                   /* seconds since 1970, for s_lastcheck; 0: unknown */
    /* One line of the report, without the newline. NULL: say nothing. */
    void (*say)(void *ctx, const char *line);
    void *say_ctx;
    /* Zeroed memory for the checker's maps (about inode_count * 7 +
       block_count / 4 bytes), and giving it back. */
    void *(*alloc)(uint64_t bytes);
    void (*release)(void *p, uint64_t bytes);
};

struct ext2fsck_stats {
    int skipped;                    /* clean, so not checked (no -f) */
    uint32_t problems, fixed, left; /* problems found; fixed; left as they are */
    uint32_t count[EXT2FSCK_KINDS]; /* found, by kind */
    uint32_t files, dirs, symlinks;
    uint32_t blocks_used, block_count, inodes_used, inode_count;
};

/* Check the volume on dev and repair it as opts->mode allows. The result
   is an exit code (EXT2FSCK_EXIT_*); *st says what was found. Keeps its
   state in static storage: one check at a time. */
int ext2fsck(const struct ext2fsck_dev *dev, const struct ext2fsck_opts *opts,
             struct ext2fsck_stats *st);

/* The kind's name, for reports. */
const char *ext2fsck_kind_name(enum ext2fsck_kind k);
