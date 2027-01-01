/*
 * mkratfs - build a RatFS drive image.
 *
 *   mkratfs [-b block_size] [-i inodes] [-j] <image> <size in bytes> [item ...]
 *
 * Creates an empty filesystem of the given size, with blocks of 512, 2048
 * or 4096 bytes (default 4096), and puts the items into it:
 *
 *   file                    into the root, under the file's base name
 *   path[:attrs]=file       to `path` (directories on the way are created,
 *                           e.g. bin/hello:0755=build/hello)
 *   path/[:attrs]           a directory, e.g. tmp/:1777
 *   path@target             a symbolic link at `path` to `target`, stored
 *                           as given (relative: from the link's directory),
 *                           e.g. lib/libz.so.1@libz.so.1.4.0. Owned by
 *                           root, mode 0777, as the server makes them.
 *                           (`@`, not `->`: the items pass through a shell.)
 *
 * attrs = mode[:uid[:gid]], the mode in octal. Without them, everything
 * belongs to root (uid 0, gid 0); files get 0644, directories 0755.
 *
 * Everything gets one modification time, SOURCE_DATE_EPOCH from the
 * environment (seconds since 1970; without it, none): the same files make
 * the same image, whenever and wherever it is built.
 *
 * -i sets the number of inodes (default: one per 16 KiB, at least 256);
 * -j reserves a metadata journal. The filesystem is laid out by the same
 * code diskinit and mkfs.ratfs use on LeptOS (src/user/lib/ratfs/).
 * Runs on the build machine, not on LeptOS: ordinary hosted C.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include "ratfs_lib.h"

/* For messages: the longest name, as text (RATFS_NAME_MAX less the 0). */
#define NAME_CHARS "123"
_Static_assert(RATFS_NAME_MAX == 124, "update NAME_CHARS");

static struct ratfs_build b;
static int fd;

static void die(const char *msg, const char *arg)
{
    fprintf(stderr, "mkratfs: %s%s%s\n", msg, arg ? ": " : "", arg ? arg : "");
    exit(1);
}

static int img_read(void *ctx, uint64_t sector, uint32_t count, void *buf)
{
    (void)ctx;
    size_t n = (size_t)count * RATFS_SECTOR_SIZE;
    return pread(fd, buf, n, (off_t)(sector * RATFS_SECTOR_SIZE)) == (ssize_t)n ? 0 : -1;
}

static int img_write(void *ctx, uint64_t sector, uint32_t count, const void *buf)
{
    (void)ctx;
    size_t n = (size_t)count * RATFS_SECTOR_SIZE;
    return pwrite(fd, buf, n, (off_t)(sector * RATFS_SECTOR_SIZE)) == (ssize_t)n ? 0 : -1;
}

static void check(int64_t r, const char *what, const char *arg)
{
    if (r >= 0)
        return;
    die(r == RATFS_E_NOSPC ? "image is full (blocks or inodes)" :
        r == RATFS_E_INVAL ? "bad name (1 to " NAME_CHARS " characters, no '/')" :
        r == RATFS_E_IO    ? "cannot write the image" : what, arg);
}

/* "mode[:uid[:gid]]". */
static void parse_attrs(const char *attrs, const char *arg, uint32_t *mode, uint32_t *uid, uint32_t *gid)
{
    char *end;
    unsigned long m = strtoul(attrs, &end, 8);
    if (end == attrs || m > (RATFS_MODE_PERMS | RATFS_MODE_STICKY))
        die("bad mode (octal, at most 1777)", arg);
    *mode = (uint32_t)m;
    if (*end == ':') {
        *uid = (uint32_t)strtoul(end + 1, &end, 10);
        if (*end == ':')
            *gid = (uint32_t)strtoul(end + 1, &end, 10);
    }
    if (*end)
        die("bad attributes (mode[:uid[:gid]])", arg);
}

static int is_dir(uint32_t n)
{
    struct ratfs_inode ino;
    return ratfs_inode_get(&b.v, n, &ino) == 0 && ino.type == RATFS_DIR;
}

/* The directory `name` inside d, created if it does not exist yet. */
static uint32_t subdir(uint32_t d, const char *name)
{
    int64_t n = ratfs_fmt_lookup(&b, d, name);
    check(n, "cannot read a directory", name);
    if (n > 0) {
        if (!is_dir((uint32_t)n))
            die("not a directory", name);
        return (uint32_t)n;
    }
    n = ratfs_fmt_mkdir(&b, d, name, 0755, 0, 0);
    check(n, "cannot make the directory", name);
    printf("mkratfs: directory %s\n", name);
    return (uint32_t)n;
}

/* "path/[:attrs]": a directory (and the ones on the way). */
static void add_dir(const char *arg)
{
    char path[RATFS_PATH_MAX];
    snprintf(path, sizeof(path), "%s", arg);
    char *attrs = strchr(path, ':');
    if (attrs)
        *attrs++ = '\0';
    uint32_t d = RATFS_ROOT;
    char *save = NULL;
    for (char *part = strtok_r(path, "/", &save); part; part = strtok_r(NULL, "/", &save))
        d = subdir(d, part);
    if (d == RATFS_ROOT)
        die("empty directory path", arg);
    if (attrs) {
        uint32_t mode = 0755, uid = 0, gid = 0;
        parse_attrs(attrs, arg, &mode, &uid, &gid);
        check(ratfs_fmt_attrs(&b, d, mode, uid, gid), "cannot set attributes", arg);
    }
}

/* Walk the directories of `path` (cut up in place), creating them, up to
   its last part: returns the directory it goes in, and the name in *name
   (which must still be free). */
static uint32_t parent_of(char *path, char **name, const char *arg)
{
    uint32_t d = RATFS_ROOT;
    char *save = NULL, *part = strtok_r(path, "/", &save);
    *name = NULL;
    while (part) {
        char *next = strtok_r(NULL, "/", &save);
        if (!next) {
            *name = part;
            break;
        }
        d = subdir(d, part);
        part = next;
    }
    if (!*name)
        die("empty path", arg);
    int64_t taken = ratfs_fmt_lookup(&b, d, *name);
    check(taken, "cannot read a directory", arg);
    if (taken)
        die("name used twice", *name);
    return d;
}

/* "path@target": a symbolic link. Its data is the target path, without a
   terminating 0, as the server's FS_SYMLINK stores it. */
static void add_link(const char *arg)
{
    const char *at = strchr(arg, '@');
    const char *target = at + 1;
    char path[RATFS_PATH_MAX];
    if ((size_t)(at - arg) >= sizeof(path))
        die("path too long", arg);
    size_t tl = strlen(target);
    if (tl == 0 || tl >= RATFS_PATH_MAX)
        die("bad link target", arg);
    memcpy(path, arg, (size_t)(at - arg));
    path[at - arg] = '\0';

    char shown[RATFS_PATH_MAX];
    strcpy(shown, path);
    char *name;
    uint32_t d = parent_of(path, &name, arg);
    check(ratfs_fmt_create(&b, d, name, RATFS_SYMLINK, 0777, 0, 0), "cannot add", arg);
    check(ratfs_fmt_append(&b, target, tl), "cannot add", arg);
    printf("mkratfs: added /%s -> %s\n", shown, target);
}

/* "path[:attrs]=file" or "file". */
static void add_file(const char *arg)
{
    const char *eq = strchr(arg, '=');
    const char *host = eq ? eq + 1 : arg;
    char path[RATFS_PATH_MAX];
    char *attrs = NULL;
    if (eq) {
        if ((size_t)(eq - arg) >= sizeof(path))
            die("path too long", arg);
        memcpy(path, arg, (size_t)(eq - arg));
        path[eq - arg] = '\0';
        attrs = strchr(path, ':');
        if (attrs)
            *attrs++ = '\0';
    } else {
        const char *base = strrchr(arg, '/');
        snprintf(path, sizeof(path), "%s", base ? base + 1 : arg);
    }
    uint32_t mode = 0644, uid = 0, gid = 0;
    if (attrs)
        parse_attrs(attrs, arg, &mode, &uid, &gid);

    FILE *f = fopen(host, "rb");
    if (!f)
        die("cannot open", host);

    char shown[RATFS_PATH_MAX];
    strcpy(shown, path);
    char *name;
    uint32_t d = parent_of(path, &name, arg);
    check(ratfs_fmt_create(&b, d, name, RATFS_FILE, mode, uid, gid), "cannot add", arg);
    static char buf[65536];
    size_t n, total = 0;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0) {
        int64_t r = ratfs_fmt_append(&b, buf, n);
        if (r == RATFS_E_NOSPC && (uint64_t)total + n > ratfs_max_file_size(b.v.bs))
            die("file too big for RatFS with this block size", host);
        check(r, "cannot add", arg);
        total += n;
    }
    if (ferror(f))
        die("cannot read", host);
    fclose(f);
    printf("mkratfs: added /%s (%zu bytes)\n", shown, total);
}

int main(int argc, char **argv)
{
    int arg = 1;
    struct ratfs_fmt_opts o = { .block_size = 4096 };
    const char *epoch = getenv("SOURCE_DATE_EPOCH");
    if (epoch)
        o.mtime = (uint32_t)strtoul(epoch, NULL, 10);
    while (arg < argc && argv[arg][0] == '-') {
        if (!strcmp(argv[arg], "-b") && arg + 1 < argc) {
            o.block_size = (uint32_t)atol(argv[arg + 1]);
            arg += 2;
        } else if (!strcmp(argv[arg], "-i") && arg + 1 < argc) {
            long n = atol(argv[arg + 1]);
            if (n < 16)
                die("inodes: at least 16", NULL);
            o.inodes = (uint32_t)n;
            arg += 2;
        } else if (!strcmp(argv[arg], "-j")) {
            o.journal_blocks = RATFS_JOURNAL_BLOCKS;    /* reserve a journal */
            arg += 1;
        } else {
            break;
        }
    }
    if (!ratfs_block_size_ok(o.block_size))
        die("block size must be 512, 2048 or 4096", NULL);
    if (argc - arg < 2)
        die("usage: mkratfs [-b 512|2048|4096] [-i inodes] [-j] <image> <size in bytes> [[path=]file ...]", NULL);
    const char *out_name = argv[arg];
    long long size = atoll(argv[arg + 1]);
    if (size < 64 * 1024 || size % o.block_size)
        die("size must be at least 64 KiB and a multiple of the block size", NULL);

    fd = open(out_name, O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || ftruncate(fd, (off_t)size) != 0)
        die("cannot create", out_name);
    struct ratfs_dev dev = { NULL, (uint64_t)size / RATFS_SECTOR_SIZE, img_read, img_write };
    check(ratfs_fmt_begin(&b, &dev, &o), "cannot format", out_name);

    for (int i = arg + 2; i < argc; i++) {
        const char *colon = strchr(argv[i], ':');
        size_t path_len = colon ? (size_t)(colon - argv[i]) : strlen(argv[i]);
        if (!strchr(argv[i], '=') && strchr(argv[i], '@'))
            add_link(argv[i]);
        else if (!strchr(argv[i], '=') && path_len && argv[i][path_len - 1] == '/')
            add_dir(argv[i]);
        else
            add_file(argv[i]);
    }
    check(ratfs_fmt_finish(&b), "cannot finish", out_name);
    if (close(fd) != 0)
        die("cannot write", out_name);

    const struct ratfs_super *sb = &b.v.sb;
    printf("mkratfs: %s: RatFS v%u, %u blocks of %u bytes, %u of %u inodes used "
           "(%u free), %u directories, %u blocks used (%u free), journal %u blocks, "
           "files up to %llu MiB\n",
           out_name, RATFS_VERSION, sb->block_count, sb->block_size, b.next_inode - 1,
           sb->inode_count, sb->free_inodes, b.dirs, b.next_block, sb->free_blocks,
           sb->journal_blocks, (unsigned long long)(ratfs_max_file_size(sb->block_size) >> 20));
    return 0;
}
