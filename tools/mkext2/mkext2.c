/*
 * mkext2 - make an ext2 image on the build machine, with the formatter
 * LeptOS itself uses (src/user/lib/ext2/ext2fmt.c), and put files in it.
 *
 *   mkext2 [-b block_size] [-L label] [-i bytes_per_inode] image size [item ...]
 *
 * size in bytes, or with K or M after it. The image file is created (or
 * cut) to that size and formatted. The items are mkratfs's:
 *
 *   path[:attrs]=file       a file at `path` with `file`'s contents
 *                           (directories on the way are made)
 *   path/[:attrs]           a directory
 *   path@target             a symbolic link to `target`, stored as given
 *
 * attrs = mode[:uid[:gid]], the mode in octal; without them root owns it,
 * files are 0644, directories 0755.
 *
 * The files are written by a small allocator of its own, here on the host
 * with the whole image in memory: blocks are taken in order, from the
 * first free one. (The ext2 server on LeptOS has its own, which keeps a
 * file's blocks near its inode.) It is for the build's test volumes;
 * e2fsck -f finds the result clean.
 */

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/random.h>
#include <sys/stat.h>

#include "ext2.h"
#include "ext2fmt.h"

static int file_write(void *ctx, uint64_t offset, const void *data, uint32_t len)
{
    int fd = *(int *)ctx;
    return pwrite(fd, data, len, (off_t)offset) == (ssize_t)len ? 0 : -1;
}

static void die(const char *what, const char *detail)
{
    fprintf(stderr, "mkext2: %s%s%s\n", what, detail ? ": " : "", detail ? detail : "");
    exit(1);
}

/* ------------------------------------------------------------------------ */
/* The image in memory                                                      */
/* ------------------------------------------------------------------------ */

static uint8_t *img;
static uint64_t img_size;
static struct ext2_super *sb;
static struct ext2_group_desc *gd;
static uint32_t bs, groups, now;

static uint8_t *block(uint32_t b)
{
    if ((uint64_t)(b + 1) * bs > img_size)
        die("a block past the end of the image", NULL);
    return img + (uint64_t)b * bs;
}

static struct ext2_inode *inode(uint32_t ino)
{
    uint32_t g = (ino - 1) / sb->s_inodes_per_group, i = (ino - 1) % sb->s_inodes_per_group;
    return (struct ext2_inode *)(block(gd[g].bg_inode_table) + (uint64_t)i * sb->s_inode_size);
}

static int bit(uint8_t *map, uint32_t i)  { return map[i / 8] >> (i % 8) & 1; }
static void set(uint8_t *map, uint32_t i) { map[i / 8] |= (uint8_t)(1u << (i % 8)); }

static uint32_t alloc_block(void)
{
    for (uint32_t g = 0; g < groups; g++) {
        if (!gd[g].bg_free_blocks_count)
            continue;
        uint8_t *map = block(gd[g].bg_block_bitmap);
        for (uint32_t i = 0; i < sb->s_blocks_per_group; i++)
            if (!bit(map, i)) {
                set(map, i);
                gd[g].bg_free_blocks_count--;
                sb->s_free_blocks_count--;
                uint32_t b = sb->s_first_data_block + g * sb->s_blocks_per_group + i;
                memset(block(b), 0, bs);
                return b;
            }
    }
    die("the image is full", NULL);
    return 0;
}

static uint32_t alloc_inode(int is_dir)
{
    for (uint32_t g = 0; g < groups; g++) {
        if (!gd[g].bg_free_inodes_count)
            continue;
        uint8_t *map = block(gd[g].bg_inode_bitmap);
        for (uint32_t i = 0; i < sb->s_inodes_per_group; i++)
            if (!bit(map, i)) {
                set(map, i);
                gd[g].bg_free_inodes_count--;
                sb->s_free_inodes_count--;
                if (is_dir)
                    gd[g].bg_used_dirs_count++;
                uint32_t ino = g * sb->s_inodes_per_group + i + 1;
                memset(inode(ino), 0, sb->s_inode_size);
                return ino;
            }
    }
    die("no free inode left", NULL);
    return 0;
}

static void new_inode(uint32_t ino, uint16_t mode, uint32_t uid, uint32_t gid)
{
    struct ext2_inode *in = inode(ino);
    in->i_mode = mode;
    in->i_uid = (uint16_t)uid;
    in->i_uid_high = (uint16_t)(uid >> 16);
    in->i_gid = (uint16_t)gid;
    in->i_gid_high = (uint16_t)(gid >> 16);
    in->i_atime = in->i_ctime = in->i_mtime = now;
    in->i_links_count = 1;
}

/* Block n of a file: its number, allocating it (and any indirect block on
   the way) when `make` is set. Single and double indirect: enough here. */
static uint32_t file_block(uint32_t ino, uint32_t n, int make)
{
    struct ext2_inode *in = inode(ino);
    uint32_t ppb = bs / 4;
    uint32_t *slot;
    if (n < EXT2_NDIR_BLOCKS) {
        slot = &in->i_block[n];
    } else {
        n -= EXT2_NDIR_BLOCKS;
        uint32_t *top;
        uint32_t idx[2];
        int depth;
        if (n < ppb) {
            top = &in->i_block[EXT2_IND_BLOCK];
            idx[0] = n;
            depth = 1;
        } else if ((n -= ppb) < ppb * ppb) {
            top = &in->i_block[EXT2_DIND_BLOCK];
            idx[0] = n / ppb;
            idx[1] = n % ppb;
            depth = 2;
        } else {
            die("a file too big for this tool (triple indirect)", NULL);
            return 0;
        }
        slot = top;
        for (int d = 0; d < depth; d++) {
            if (!*slot) {
                if (!make)
                    return 0;
                *slot = alloc_block();
                in->i_blocks += bs / 512;
            }
            slot = (uint32_t *)block(*slot) + idx[d];
        }
    }
    if (!*slot && make) {
        *slot = alloc_block();
        in->i_blocks += bs / 512;
    }
    return *slot;
}

static void append(uint32_t ino, const void *data, uint64_t len)
{
    struct ext2_inode *in = inode(ino);
    uint64_t size = in->i_size | (uint64_t)in->i_size_high << 32;
    const uint8_t *p = data;
    while (len) {
        uint32_t off = (uint32_t)(size % bs);
        uint32_t n = bs - off < len ? bs - off : (uint32_t)len;
        memcpy(block(file_block(ino, (uint32_t)(size / bs), 1)) + off, p, n);
        p += n;
        len -= n;
        size += n;
    }
    in->i_size = (uint32_t)size;
    if ((in->i_mode & EXT2_S_IFMT) == EXT2_S_IFREG)
        in->i_size_high = (uint32_t)(size >> 32);
}

/* ------------------------------------------------------------------------ */
/* Directories                                                              */
/* ------------------------------------------------------------------------ */

static uint32_t lookup(uint32_t dir, const char *name, size_t len)
{
    struct ext2_inode *in = inode(dir);
    for (uint32_t b = 0; b * bs < in->i_size; b++) {
        uint8_t *p = block(file_block(dir, b, 0));
        for (uint32_t off = 0; off < bs; ) {
            struct ext2_dirent *e = (struct ext2_dirent *)(p + off);
            if (e->inode && e->name_len == len && !memcmp(e->name, name, len))
                return e->inode;
            off += e->rec_len;
        }
    }
    return 0;
}

static void dir_add(uint32_t dir, const char *name, size_t len, uint32_t ino, uint8_t type)
{
    uint32_t need = ext2_dirent_size((uint32_t)len);
    struct ext2_inode *in = inode(dir);
    struct ext2_dirent *slot = NULL;
    for (uint32_t b = 0; !slot && b * bs < in->i_size; b++) {
        uint8_t *p = block(file_block(dir, b, 0));
        for (uint32_t off = 0; off < bs; ) {
            struct ext2_dirent *e = (struct ext2_dirent *)(p + off);
            uint32_t used = e->inode ? ext2_dirent_size(e->name_len) : 0;
            if (e->rec_len - used >= need) {
                if (used) {             /* split: the new entry takes the slack */
                    struct ext2_dirent *n = (struct ext2_dirent *)((uint8_t *)e + used);
                    n->rec_len = (uint16_t)(e->rec_len - used);
                    e->rec_len = (uint16_t)used;
                    e = n;
                }
                slot = e;
                break;
            }
            off += e->rec_len;
        }
    }
    if (!slot) {                        /* a new block at the end */
        uint32_t b = in->i_size / bs;
        slot = (struct ext2_dirent *)block(file_block(dir, b, 1));
        slot->rec_len = (uint16_t)bs;
        in->i_size += bs;
    }
    slot->inode = ino;
    slot->name_len = (uint8_t)len;
    slot->file_type = type;
    memcpy(slot->name, name, len);
}

static uint32_t make_dir(uint32_t parent, const char *name, size_t len, uint32_t mode,
                         uint32_t uid, uint32_t gid)
{
    uint32_t ino = alloc_inode(1);
    new_inode(ino, (uint16_t)(EXT2_S_IFDIR | mode), uid, gid);
    struct ext2_inode *in = inode(ino);
    in->i_links_count = 2;              /* its name, and its own "." */
    uint8_t *p = block(file_block(ino, 0, 1));
    in->i_size = bs;
    struct ext2_dirent *e = (struct ext2_dirent *)p;
    e->inode = ino; e->rec_len = 12; e->name_len = 1; e->file_type = EXT2_FT_DIR;
    e->name[0] = '.';
    e = (struct ext2_dirent *)(p + 12);
    e->inode = parent; e->rec_len = (uint16_t)(bs - 12); e->name_len = 2;
    e->file_type = EXT2_FT_DIR;
    memcpy(e->name, "..", 2);
    inode(parent)->i_links_count++;     /* the new ".." */
    dir_add(parent, name, len, ino, EXT2_FT_DIR);
    return ino;
}

/* The directory that holds `path`'s last part, making the ones on the way;
   *last points at that part. */
static uint32_t parent_of(char *path, char **last)
{
    uint32_t dir = EXT2_ROOT_INO;
    char *p = path;
    for (;;) {
        while (*p == '/')
            p++;
        char *slash = strchr(p, '/');
        if (!slash || !slash[1]) {
            if (slash)
                *slash = '\0';
            *last = p;
            return dir;
        }
        size_t len = (size_t)(slash - p);
        uint32_t next = lookup(dir, p, len);
        if (!next)
            next = make_dir(dir, p, len, 0755, 0, 0);
        else if ((inode(next)->i_mode & EXT2_S_IFMT) != EXT2_S_IFDIR)
            die("not a directory on the way", path);
        dir = next;
        p = slash + 1;
    }
}

/* ------------------------------------------------------------------------ */
/* Items                                                                    */
/* ------------------------------------------------------------------------ */

static void attrs(const char *s, uint32_t *mode, uint32_t *uid, uint32_t *gid)
{
    if (!s || !*s)
        return;
    char *end;
    *mode = (uint32_t)strtoul(s, &end, 8);
    if (*end == ':') {
        *uid = (uint32_t)strtoul(end + 1, &end, 10);
        if (*end == ':')
            *gid = (uint32_t)strtoul(end + 1, &end, 10);
    }
}

static void add_item(const char *item)
{
    char path[1024];
    if (strlen(item) >= sizeof path)
        die("item too long", item);
    strcpy(path, item);
    uint32_t uid = 0, gid = 0;

    char *at = strchr(path, '@');
    char *eq = strchr(path, '=');
    if (at && (!eq || at < eq)) {       /* path@target */
        *at = '\0';
        const char *target = at + 1;
        char *name;
        uint32_t dir = parent_of(path, &name);
        if (!*name || lookup(dir, name, strlen(name)))
            die("a link without a name, or the name is taken", item);
        uint32_t ino = alloc_inode(0);
        new_inode(ino, EXT2_S_IFLNK | 0777, 0, 0);
        size_t tl = strlen(target);
        if (tl < sizeof inode(ino)->i_block) {
            memcpy(inode(ino)->i_block, target, tl);    /* a fast link */
            inode(ino)->i_size = (uint32_t)tl;
        } else {
            append(ino, target, tl);
        }
        dir_add(dir, name, strlen(name), ino, EXT2_FT_SYMLINK);
        return;
    }

    if (eq) {                           /* path[:attrs]=file */
        *eq = '\0';
        const char *src = eq + 1;
        char *colon = strchr(path, ':');
        uint32_t mode = 0644;
        if (colon) {
            *colon = '\0';
            attrs(colon + 1, &mode, &uid, &gid);
        }
        char *name;
        uint32_t dir = parent_of(path, &name);
        if (!*name || lookup(dir, name, strlen(name)))
            die("a file without a name, or the name is taken", item);
        if (strlen(name) > EXT2_NAME_LEN)
            die("a name longer than 255 bytes", name);
        FILE *f = fopen(src, "rb");
        if (!f)
            die(src, strerror(errno));
        uint32_t ino = alloc_inode(0);
        new_inode(ino, (uint16_t)(EXT2_S_IFREG | (mode & 07777)), uid, gid);
        static uint8_t buf[65536];
        size_t n;
        while ((n = fread(buf, 1, sizeof buf, f)) > 0)
            append(ino, buf, n);
        fclose(f);
        dir_add(dir, name, strlen(name), ino, EXT2_FT_REG_FILE);
        return;
    }

    /* path/[:attrs] */
    char *colon = strchr(path, ':');
    uint32_t mode = 0755;
    if (colon) {
        *colon = '\0';
        attrs(colon + 1, &mode, &uid, &gid);
    }
    size_t len = strlen(path);
    if (!len || path[len - 1] != '/')
        die("not an item (path[:attrs]=file, path/[:attrs] or path@target)", item);
    char *name;
    uint32_t dir = parent_of(path, &name);
    uint32_t have = lookup(dir, name, strlen(name));
    if (have) {                         /* made on the way already: set its attrs */
        struct ext2_inode *in = inode(have);
        in->i_mode = (uint16_t)(EXT2_S_IFDIR | (mode & 07777));
        in->i_uid = (uint16_t)uid; in->i_uid_high = (uint16_t)(uid >> 16);
        in->i_gid = (uint16_t)gid; in->i_gid_high = (uint16_t)(gid >> 16);
    } else {
        make_dir(dir, name, strlen(name), mode & 07777, uid, gid);
    }
}

/* ------------------------------------------------------------------------ */

static void usage(void)
{
    fprintf(stderr, "usage: mkext2 [-b block_size] [-L label] [-i bytes_per_inode] "
                    "image size[K|M] [item ...]\n");
    exit(2);
}

int main(int argc, char **argv)
{
    struct ext2fmt_opts o;
    memset(&o, 0, sizeof o);
    o.reserved_percent = 5;
    int c;
    while ((c = getopt(argc, argv, "b:L:i:")) != -1) {
        switch (c) {
        case 'b': o.block_size = (uint32_t)strtoul(optarg, NULL, 0); break;
        case 'i': o.bytes_per_inode = (uint32_t)strtoul(optarg, NULL, 0); break;
        case 'L':
            if (strlen(optarg) > 16)
                die("a label has 16 bytes at most", optarg);
            strncpy(o.label, optarg, sizeof o.label);
            break;
        default: usage();
        }
    }
    if (argc - optind < 2)
        usage();
    const char *image = argv[optind];
    char *end;
    uint64_t size = strtoull(argv[optind + 1], &end, 0);
    if (*end == 'K' || *end == 'k')
        size <<= 10;
    else if (*end == 'M' || *end == 'm')
        size <<= 20;
    else if (*end)
        usage();

    /* SOURCE_DATE_EPOCH fixes the time; the UUID is random, as a volume's
       identity should be. */
    const char *sde = getenv("SOURCE_DATE_EPOCH");
    o.now = now = sde ? (uint32_t)strtoul(sde, NULL, 10) : (uint32_t)time(NULL);
    if (getrandom(o.uuid, sizeof o.uuid, 0) != sizeof o.uuid ||
        getrandom(o.hash_seed, sizeof o.hash_seed, 0) != sizeof o.hash_seed)
        die("getrandom", strerror(errno));
    o.uuid[6] = (uint8_t)((o.uuid[6] & 0x0F) | 0x40);  /* a version 4 UUID */
    o.uuid[8] = (uint8_t)((o.uuid[8] & 0x3F) | 0x80);

    int fd = open(image, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0)
        die(image, strerror(errno));
    struct ext2fmt_dev dev = { .ctx = &fd, .bytes = size, .write = file_write };
    struct ext2fmt_result res;
    int r = ext2fmt_format(&dev, &o, &res);
    if (r < 0)
        die(image, r == -1 ? "too small, or a bad option" : "write failed");

    if (argc - optind > 2) {
        img_size = size;
        img = malloc(size);
        if (!img || pread(fd, img, size, 0) != (ssize_t)size)
            die(image, "cannot read it back");
        sb = (struct ext2_super *)(img + EXT2_SUPER_OFFSET);
        bs = 1024u << sb->s_log_block_size;
        groups = res.groups;
        gd = (struct ext2_group_desc *)block(sb->s_first_data_block + 1);
        for (int i = optind + 2; i < argc; i++)
            add_item(argv[i]);
        /* The backup copies of the superblock and the descriptors keep the
           counts of a fresh volume; e2fsck reads the primary ones. */
        if (pwrite(fd, img, size, 0) != (ssize_t)size)
            die(image, "write failed");
        res.free_blocks = sb->s_free_blocks_count;
    }
    close(fd);
    printf("mkext2: %s: %u blocks of %u bytes in %u groups, %u inodes, %u blocks free\n",
           image, res.blocks, res.block_size, res.groups, res.inodes, res.free_blocks);
    return 0;
}
