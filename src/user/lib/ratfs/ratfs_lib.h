#pragma once

/*
 * RatFS outside the server: reading a volume, and building a new one.
 *
 * Plain C with no library underneath (memcpy/memset/memcmp/strlen only), so
 * the same files are built into the host tools (mkratfs), into native
 * LeptOS programs (diskinit) and into POSIX ones. The device is reached
 * through callbacks in 512-byte sectors; everything else is filesystem
 * blocks.
 *
 *   ratfs_rd.c    open a volume (the backup superblock if the primary is
 *                 bad), inodes, the block map, file data, directories
 *   ratfs_fmt.c   format a device and fill it: directories, files and
 *                 links, laid out one after another (mkratfs, diskinit)
 *   ratfsck.c     check a volume and repair it (fsck.ratfs, tools/ratfsck)
 *
 * Format: src/include/rat/ratfs.h and docs/ratfs_spec.md.
 */

#include <stddef.h>
#include <stdint.h>
#include <rat/ratfs.h>

/* Errors (all negative). */
#define RATFS_E_FORMAT  (-1)        /* not RatFS, or a superblock that does not add up */
#define RATFS_E_IO      (-2)        /* the device failed */
#define RATFS_E_NOSPC   (-3)        /* out of blocks or inodes */
#define RATFS_E_INVAL   (-4)        /* a bad argument, a damaged structure */
#define RATFS_E_EXIST   (-5)        /* the name is taken */

struct ratfs_dev {
    void *ctx;
    uint64_t sectors;               /* the device's size in 512-byte sectors */
    /* Read or write `count` sectors (1 to 8) at `sector`: 0, else negative. */
    int (*read)(void *ctx, uint64_t sector, uint32_t count, void *buf);
    int (*write)(void *ctx, uint64_t sector, uint32_t count, const void *buf);
};

/* Blocks a builder holds before writing them (directory, pointer and inode
   blocks; file data goes straight to the device). */
#define RATFS_CACHE_BLOCKS 16

struct ratfs_cache {
    struct {
        uint32_t block;
        int valid, dirty;
        uint64_t used;              /* last use, for eviction */
        uint8_t data[RATFS_MAX_BLOCK_SIZE];
    } e[RATFS_CACHE_BLOCKS];
    uint64_t tick;
};

/* An open volume. Holds its own scratch blocks: keep it in static storage. */
struct ratfs_vol {
    const struct ratfs_dev *dev;
    struct ratfs_super sb;
    uint32_t bs;                    /* block size */
    uint32_t spb;                   /* sectors per block */
    uint32_t ppb;                   /* block numbers per pointer block */
    uint32_t ipb;                   /* inodes per block */
    int from_backup;                /* sector 0 was bad: sb is the backup's */
    struct ratfs_cache *cache;      /* a builder's (reads see its writes); NULL: none */
    uint8_t ibuf[RATFS_MAX_BLOCK_SIZE];     /* inode blocks */
    uint8_t pbuf[3][RATFS_MAX_BLOCK_SIZE];  /* pointer blocks, one per level */
    uint8_t dbuf[RATFS_MAX_BLOCK_SIZE];     /* directory and file data */
};

/* ---- ratfs_rd.c ---- */

/* Open the volume on dev: the superblock at sector 0, or, if that one is
   bad, the backup copy in the device's last sector (from_backup is then
   set; nothing is written). 0, or RATFS_E_FORMAT / RATFS_E_IO. */
int ratfs_open(struct ratfs_vol *v, const struct ratfs_dev *dev);

/* Check a superblock against a device of `sectors` sectors: magic,
   version, block size and geometry. 1 if good. */
int ratfs_super_ok(const struct ratfs_super *sb, uint64_t sectors);

int ratfs_block_read(struct ratfs_vol *v, uint32_t block, void *buf);
int ratfs_block_write(struct ratfs_vol *v, uint32_t block, const void *buf);

/* Inode n (1 .. inode_count - 1). */
int ratfs_inode_get(struct ratfs_vol *v, uint32_t n, struct ratfs_inode *out);
int ratfs_inode_put(struct ratfs_vol *v, uint32_t n, const struct ratfs_inode *in);

/* Is b a block a file may point to (the data area)? */
int ratfs_data_block(const struct ratfs_vol *v, uint32_t b);

/* The device block holding block `index` of a file: 0 for a hole, or
   negative (RATFS_E_INVAL for a pointer outside the data area). */
int64_t ratfs_bmap(struct ratfs_vol *v, const struct ratfs_inode *ino, uint64_t index);

/* Read up to len bytes at offset: the count (0 at the end), or negative. */
int64_t ratfs_file_read(struct ratfs_vol *v, const struct ratfs_inode *ino,
                        uint64_t offset, void *buf, uint64_t len);

/* Call fn for every used entry of directory `dir` ("." and ".." included),
   with its index (entry number). fn returns 0 to go on; anything else stops
   the walk and is returned. 0 at the end, or negative. */
typedef int (*ratfs_dir_fn)(void *arg, uint64_t index, const struct ratfs_dirent *e);
int ratfs_dir_each(struct ratfs_vol *v, uint32_t dir, ratfs_dir_fn fn, void *arg);

/* The inode `name` names in directory dir: > 0, 0 if none, or negative. */
int64_t ratfs_lookup(struct ratfs_vol *v, uint32_t dir, const char *name);

/* ---- ratfs_fmt.c ---- */

struct ratfs_fmt_opts {
    uint32_t block_size;            /* 512, 2048 or 4096; 0: 4096 */
    uint32_t inodes;                /* 0: one per 16 KiB, 256 to 1048576 */
    uint32_t journal_blocks;        /* 0: no journal; RATFS_JOURNAL_BLOCKS */
    uint64_t blocks;                /* the filesystem's size in blocks; 0: the whole
                                       device (diskinit leaves the last block out:
                                       the backup superblock goes there) */
    uint32_t mtime;                 /* the time of everything made (ratfs.h); 0: none */
};

/* A volume being built. Big (its cache): keep it in static storage. */
struct ratfs_build {
    struct ratfs_vol v;
    struct ratfs_cache cache;
    uint32_t next_block;            /* blocks are handed out one after another */
    uint32_t next_inode;
    uint32_t mtime;                 /* new inodes get it (ratfs_fmt_opts) */
    uint32_t dirs;                  /* counts, for the caller to print */
    uint32_t files;
    /* The file being written (ratfs_fmt_create .. ratfs_fmt_close). */
    uint32_t cur;                   /* its inode; 0: none */
    struct ratfs_inode cur_ino;
    uint64_t cur_blocks;            /* data blocks it has */
    uint32_t tail_len;              /* bytes waiting in tail */
    uint8_t tail[RATFS_MAX_BLOCK_SIZE];
};

/* Lay an empty filesystem (the root directory, inode 1) onto dev. Nothing
   is final until ratfs_fmt_finish writes the superblock, last. */
int ratfs_fmt_begin(struct ratfs_build *b, const struct ratfs_dev *dev,
                    const struct ratfs_fmt_opts *opts);

/* A new directory `name` in directory `parent`: its inode, or negative.
   The caller makes sure the name is free (ratfs_fmt_lookup). */
int64_t ratfs_fmt_mkdir(struct ratfs_build *b, uint32_t parent, const char *name,
                        uint32_t mode, uint32_t uid, uint32_t gid);

/* A new file (RATFS_FILE) or symbolic link (RATFS_SYMLINK) `name` in
   `parent`; its data follows through ratfs_fmt_append, and ratfs_fmt_close
   ends it (the next call does that by itself). Its inode, or negative. */
int64_t ratfs_fmt_create(struct ratfs_build *b, uint32_t parent, const char *name,
                         uint16_t type, uint32_t mode, uint32_t uid, uint32_t gid);
int ratfs_fmt_append(struct ratfs_build *b, const void *data, uint64_t len);
int ratfs_fmt_close(struct ratfs_build *b);

/* Change a made inode's mode and owner (mkratfs sets them after the fact). */
int ratfs_fmt_attrs(struct ratfs_build *b, uint32_t n, uint32_t mode, uint32_t uid, uint32_t gid);

/* Change a made inode's modification time. */
int ratfs_fmt_time(struct ratfs_build *b, uint32_t n, uint32_t mtime);

/* ratfs_lookup on the volume being built. */
int64_t ratfs_fmt_lookup(struct ratfs_build *b, uint32_t dir, const char *name);

/* Write the bitmaps, the counts and, last, the superblock. 0 or negative. */
int ratfs_fmt_finish(struct ratfs_build *b);

/* Copy everything in volume src (directories, files, links, with modes,
   owners and times; the root's attributes too) into the volume being built, using
   buf[0..buf_len) for the data. The files copied, or negative. */
int ratfs_fmt_copy_tree(struct ratfs_build *b, struct ratfs_vol *src, void *buf,
                        uint64_t buf_len);

/* The same, leaving out the files or directories of src whose inodes are
   skip[0..nskip) (0 entries are ignored): leptinstall writes its own
   /var/lib/pkg/registry and /etc/machine-id in their place. */
int ratfs_fmt_copy_tree_skip(struct ratfs_build *b, struct ratfs_vol *src, void *buf,
                             uint64_t buf_len, const uint32_t *skip, int nskip);

/* ---- ratfsck.c ---- */

/* How much a check may change (docs/fsck.md). */
enum ratfsck_mode {
    RATFSCK_CHECK,      /* -n: report only; nothing is written */
    RATFSCK_PREEN,      /* -p: fix what an interrupted server leaves behind,
                           report the rest and leave it (the boot check) */
    RATFSCK_YES,        /* -y: fix everything */
};

/* The kinds of problem, each counted (struct ratfsck_stats). Those marked
   "safe" are what a server stopped mid-change can leave: -p fixes them. */
enum ratfsck_kind {
    RATFSCK_SUPER,      /* the primary superblock is damaged: the backup's is used */
    RATFSCK_JOURNAL,    /* safe: a finished transaction waits in the journal */
    RATFSCK_BADTYPE,    /* an inode of a type the format does not have */
    RATFSCK_ROOT,       /* the root inode is not a directory */
    RATFSCK_BADPTR,     /* a block pointer outside the data area */
    RATFSCK_PASTEND,    /* safe: blocks past the end of a file */
    RATFSCK_DUP,        /* a block two files (or two places) claim */
    RATFSCK_BADSIZE,    /* a size the format does not allow */
    RATFSCK_DOTS,       /* a directory's "." or ".." is wrong */
    RATFSCK_BADNAME,    /* an entry whose name is not a name */
    RATFSCK_DANGLING,   /* safe: an entry naming a free inode */
    RATFSCK_TWICE,      /* a second name for a file or directory */
    RATFSCK_ORPHAN,     /* safe: an inode no directory reaches */
    RATFSCK_BITMAP,     /* safe: block bitmap bits (counted in blocks) */
    RATFSCK_IBITMAP,    /* safe: inode bitmap bits (counted in inodes) */
    RATFSCK_COUNTS,     /* safe: the superblock's free counts */
    RATFSCK_BACKUP,     /* safe: the backup superblock is missing or out of date */
    RATFSCK_KINDS
};

/* Exit codes, as e2fsck's. */
#define RATFSCK_EXIT_CLEAN  0       /* nothing wrong (or clean and skipped) */
#define RATFSCK_EXIT_FIXED  1       /* problems found and all fixed */
#define RATFSCK_EXIT_LEFT   4       /* problems left as they are */
#define RATFSCK_EXIT_ERROR  8       /* could not check: no RatFS, a read error, ... */

struct ratfsck_opts {
    enum ratfsck_mode mode;
    int force;                      /* check a volume that says it is clean */
    uint64_t now;                   /* seconds since 1970, for last_check; 0: unknown */
    /* One line of the report, without the newline. NULL: say nothing. */
    void (*say)(void *ctx, const char *line);
    void *say_ctx;
    /* Zeroed memory for the checker's maps (about inode_count * 5 +
       block_count / 4 bytes), and giving it back. */
    void *(*alloc)(uint64_t bytes);
    void (*release)(void *p, uint64_t bytes);
};

struct ratfsck_stats {
    int skipped;                    /* clean, so not checked (no -f) */
    uint32_t problems, fixed, left; /* problems found; fixed; left as they are */
    uint32_t count[RATFSCK_KINDS];  /* found, by kind */
    uint32_t files, dirs, symlinks;
    uint32_t blocks_used, block_count, inodes_used, inode_count;
};

/* Check the volume on dev and repair it as opts->mode allows. The result
   is an exit code (RATFSCK_EXIT_*); *st says what was found. Keeps its
   state in static storage: one check at a time. */
int ratfsck(const struct ratfs_dev *dev, const struct ratfsck_opts *opts,
            struct ratfsck_stats *st);

/* The kind's name, for reports ("leaked blocks", ...). */
const char *ratfsck_kind_name(enum ratfsck_kind k);
