#pragma once

/*
 * ext2 on disk (revision 1, "dynamic"): the structures and numbers that
 * the formatter (ext2fmt.c, also built into the host tool mkext2) and the
 * ext2 server (programs/ext2fs) share. Everything on disk is little-endian,
 * as x86-64 is, so the structures are read and written as they are.
 *
 * A volume is a row of blocks (1, 2 or 4 KiB) cut into block groups of
 * 8 x block_size blocks each (one bitmap block's worth of bits):
 *
 *   [boot 1 KiB][superblock 1 KiB] ...               bytes 0..2047
 *   group g:  [superblock copy][group descriptors]   only in groups 0, 1
 *                                                    and powers of 3, 5, 7
 *                                                    (sparse_super)
 *             [block bitmap][inode bitmap][inode table][data blocks ...]
 *
 * With 1 KiB blocks the superblock is block 1 and groups start there
 * (s_first_data_block = 1); with bigger blocks it sits inside block 0.
 *
 * A file is an inode: mode, owner, size, times, link count, and 15 block
 * pointers: 12 to data blocks, then one single, one double and one triple
 * indirect block (blocks full of block numbers). A 0 pointer is a hole,
 * read as zeros. A directory is a file of variable-length entries (struct
 * ext2_dirent), each of rec_len bytes, never crossing a block; a deleted
 * entry's space joins the entry before it.
 *
 * Inode numbers start at 1; 1-10 are reserved (2 is the root directory),
 * and the first ordinary one is s_first_ino (11: mke2fs and we put
 * lost+found there). Block and inode n of a group are bit n of its bitmap.
 */

#include <stdint.h>

#define EXT2_MAGIC          0xEF53
#define EXT2_SUPER_OFFSET   1024        /* bytes from the start of the volume */
#define EXT2_SUPER_SIZE     1024
#define EXT2_ROOT_INO       2
#define EXT2_GOOD_OLD_FIRST_INO 11
#define EXT2_GOOD_OLD_INODE_SIZE 128
#define EXT2_NDIR_BLOCKS    12          /* direct pointers in an inode */
#define EXT2_IND_BLOCK      12
#define EXT2_DIND_BLOCK     13
#define EXT2_TIND_BLOCK     14
#define EXT2_N_BLOCKS       15
#define EXT2_NAME_LEN       255
#define EXT2_MIN_BLOCK_SIZE 1024
#define EXT2_MAX_BLOCK_SIZE 4096        /* ours: one block request is 4 KiB */
#define EXT2_LINK_MAX       32000       /* what Linux allows per inode */

/* s_state */
#define EXT2_VALID_FS       1           /* unmounted cleanly / nothing pending */
#define EXT2_ERROR_FS       2

/* s_errors: what to do on an error found while mounted */
#define EXT2_ERRORS_CONTINUE 1

/* s_rev_level */
#define EXT2_DYNAMIC_REV    1

/* s_creator_os */
#define EXT2_OS_LINUX       0

/* Features. A COMPAT one may be ignored; an RO_COMPAT one may be ignored by
   a reader but not a writer; an INCOMPAT one must be understood. */
#define EXT2_FEATURE_COMPAT_DIR_PREALLOC  0x0001
#define EXT2_FEATURE_COMPAT_IMAGIC_INODES 0x0002
#define EXT3_FEATURE_COMPAT_HAS_JOURNAL   0x0004
#define EXT2_FEATURE_COMPAT_EXT_ATTR      0x0008
#define EXT2_FEATURE_COMPAT_RESIZE_INODE  0x0010
#define EXT2_FEATURE_COMPAT_DIR_INDEX     0x0020

#define EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER 0x0001
#define EXT2_FEATURE_RO_COMPAT_LARGE_FILE   0x0002
#define EXT2_FEATURE_RO_COMPAT_BTREE_DIR    0x0004

#define EXT2_FEATURE_INCOMPAT_COMPRESSION 0x0001
#define EXT2_FEATURE_INCOMPAT_FILETYPE    0x0002
#define EXT3_FEATURE_INCOMPAT_RECOVER     0x0004    /* a journal to replay */
#define EXT3_FEATURE_INCOMPAT_JOURNAL_DEV 0x0008
#define EXT2_FEATURE_INCOMPAT_META_BG     0x0010
#define EXT4_FEATURE_INCOMPAT_EXTENTS     0x0040
#define EXT4_FEATURE_INCOMPAT_64BIT       0x0080

/* What we understand (programs/ext2fs). Anything else INCOMPAT: not
   mounted; anything else RO_COMPAT: mounted read-only. */
#define EXT2_INCOMPAT_SUPPORTED  EXT2_FEATURE_INCOMPAT_FILETYPE
#define EXT2_RO_COMPAT_SUPPORTED (EXT2_FEATURE_RO_COMPAT_SPARSE_SUPER | \
                                  EXT2_FEATURE_RO_COMPAT_LARGE_FILE)

/* i_mode: the type in the top bits, then setuid/setgid/sticky and rwx */
#define EXT2_S_IFMT   0xF000
#define EXT2_S_IFSOCK 0xC000
#define EXT2_S_IFLNK  0xA000
#define EXT2_S_IFREG  0x8000
#define EXT2_S_IFBLK  0x6000
#define EXT2_S_IFDIR  0x4000
#define EXT2_S_IFCHR  0x2000
#define EXT2_S_IFIFO  0x1000

/* i_flags we look at */
#define EXT2_INDEX_FL     0x00001000    /* htree directory (dir_index) */
#define EXT4_EXTENTS_FL   0x00080000

/* ext2_dirent.file_type (with the filetype feature) */
#define EXT2_FT_UNKNOWN  0
#define EXT2_FT_REG_FILE 1
#define EXT2_FT_DIR      2
#define EXT2_FT_CHRDEV   3
#define EXT2_FT_BLKDEV   4
#define EXT2_FT_FIFO     5
#define EXT2_FT_SOCK     6
#define EXT2_FT_SYMLINK  7

struct ext2_super {
    uint32_t s_inodes_count;
    uint32_t s_blocks_count;
    uint32_t s_r_blocks_count;          /* kept for root */
    uint32_t s_free_blocks_count;
    uint32_t s_free_inodes_count;
    uint32_t s_first_data_block;        /* 1 with 1 KiB blocks, else 0 */
    uint32_t s_log_block_size;          /* block size = 1024 << this */
    uint32_t s_log_frag_size;           /* = s_log_block_size */
    uint32_t s_blocks_per_group;
    uint32_t s_frags_per_group;
    uint32_t s_inodes_per_group;
    uint32_t s_mtime;                   /* last mounted */
    uint32_t s_wtime;                   /* last written */
    uint16_t s_mnt_count;
    int16_t  s_max_mnt_count;           /* -1: no check by count */
    uint16_t s_magic;
    uint16_t s_state;
    uint16_t s_errors;
    uint16_t s_minor_rev_level;
    uint32_t s_lastcheck;
    uint32_t s_checkinterval;
    uint32_t s_creator_os;
    uint32_t s_rev_level;
    uint16_t s_def_resuid;
    uint16_t s_def_resgid;
    /* EXT2_DYNAMIC_REV */
    uint32_t s_first_ino;
    uint16_t s_inode_size;
    uint16_t s_block_group_nr;          /* which group this copy is in */
    uint32_t s_feature_compat;
    uint32_t s_feature_incompat;
    uint32_t s_feature_ro_compat;
    uint8_t  s_uuid[16];
    char     s_volume_name[16];         /* the label; not 0-terminated if full */
    char     s_last_mounted[64];
    uint32_t s_algorithm_usage_bitmap;
    uint8_t  s_prealloc_blocks;
    uint8_t  s_prealloc_dir_blocks;
    uint16_t s_reserved_gdt_blocks;     /* resize_inode */
    /* ext3 */
    uint8_t  s_journal_uuid[16];
    uint32_t s_journal_inum;
    uint32_t s_journal_dev;
    uint32_t s_last_orphan;
    uint32_t s_hash_seed[4];            /* dir_index */
    uint8_t  s_def_hash_version;
    uint8_t  s_jnl_backup_type;
    uint16_t s_desc_size;               /* 64bit only */
    uint32_t s_default_mount_opts;
    uint32_t s_first_meta_bg;
    uint32_t s_mkfs_time;
    uint32_t s_jnl_blocks[17];
    uint8_t  s_rest[1024 - 0x150];      /* ext4 fields we leave at 0 */
};
_Static_assert(sizeof(struct ext2_super) == 1024, "the superblock is 1 KiB");

struct ext2_group_desc {
    uint32_t bg_block_bitmap;           /* block numbers */
    uint32_t bg_inode_bitmap;
    uint32_t bg_inode_table;
    uint16_t bg_free_blocks_count;
    uint16_t bg_free_inodes_count;
    uint16_t bg_used_dirs_count;
    uint16_t bg_flags;
    uint32_t bg_reserved[3];
};
_Static_assert(sizeof(struct ext2_group_desc) == 32, "a group descriptor is 32 bytes");

struct ext2_inode {
    uint16_t i_mode;
    uint16_t i_uid;                     /* low 16 bits (the rest in osd2) */
    uint32_t i_size;                    /* low 32 bits */
    uint32_t i_atime;
    uint32_t i_ctime;
    uint32_t i_mtime;
    uint32_t i_dtime;                   /* when it was deleted; 0 in use */
    uint16_t i_gid;
    uint16_t i_links_count;
    uint32_t i_blocks;                  /* in 512-byte units, indirect blocks too */
    uint32_t i_flags;
    uint32_t i_osd1;
    uint32_t i_block[EXT2_N_BLOCKS];    /* a symlink of < 60 bytes: its target */
    uint32_t i_generation;
    uint32_t i_file_acl;
    uint32_t i_size_high;               /* files: high 32 bits (large_file) */
    uint32_t i_faddr;
    uint8_t  i_frag, i_fsize;
    uint16_t i_pad1;
    uint16_t i_uid_high;
    uint16_t i_gid_high;
    uint32_t i_reserved2;
};
_Static_assert(sizeof(struct ext2_inode) == 128, "the classic inode is 128 bytes");

struct ext2_dirent {
    uint32_t inode;                     /* 0: an unused entry */
    uint16_t rec_len;                   /* to the next entry (a multiple of 4) */
    uint8_t  name_len;
    uint8_t  file_type;                 /* EXT2_FT_* (filetype feature) */
    char     name[];                    /* name_len bytes, no 0 */
};

/* The space an entry with a name of n bytes needs. */
static inline uint32_t ext2_dirent_size(uint32_t name_len)
{
    return (8 + name_len + 3) & ~3u;
}

/* Does group g hold a copy of the superblock (sparse_super)? Groups 0 and
   1, and the powers of 3, 5 and 7. */
static inline int ext2_group_has_super(uint32_t g)
{
    if (g <= 1)
        return 1;
    static const uint32_t bases[3] = { 3, 5, 7 };
    for (int i = 0; i < 3; i++) {
        uint64_t p = bases[i];
        while (p < g)
            p *= bases[i];
        if (p == g)
            return 1;
    }
    return 0;
}
