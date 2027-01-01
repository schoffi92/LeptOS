/*
 * ratfsck - check (and repair) a RatFS image on this machine, with the
 * checker LeptOS's fsck.ratfs uses (src/user/lib/ratfs/ratfsck.c).
 *
 *   ratfsck [-n | -p | -y] [-f] <image>[:<partition>]
 *
 *   -n   report only (the default); the image is opened read-only
 *   -p   fix what an interrupted server leaves behind, leave the rest
 *   -y   fix everything
 *   -f   check even if the volume says it is clean
 *
 * <image>:<n> checks primary partition n (1-4) of an MBR disk image, such
 * as a virtual disk converted to raw. The exit code is e2fsck's: 0 clean,
 * 1 fixed, 4 problems left, 8 not checked. The build runs ratfsck -fn on
 * every RatFS image it makes and stops on anything but 0.
 */

#define _FILE_OFFSET_BITS 64
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ratfs_lib.h"

static int fd;
static uint64_t start;                  /* the volume's first sector in the file */

static int dev_read(void *ctx, uint64_t sector, uint32_t count, void *buf)
{
    (void)ctx;
    size_t len = (size_t)count * RATFS_SECTOR_SIZE;
    return pread(fd, buf, len, (off_t)((start + sector) * RATFS_SECTOR_SIZE)) == (ssize_t)len ? 0 : -1;
}

static int dev_write(void *ctx, uint64_t sector, uint32_t count, const void *buf)
{
    (void)ctx;
    size_t len = (size_t)count * RATFS_SECTOR_SIZE;
    return pwrite(fd, buf, len, (off_t)((start + sector) * RATFS_SECTOR_SIZE)) == (ssize_t)len ? 0 : -1;
}

static void say(void *ctx, const char *line)
{
    printf("%s: %s\n", (const char *)ctx, line);
}

static void *alloc(uint64_t bytes)
{
    return calloc(1, bytes);
}

static void release(void *p, uint64_t bytes)
{
    (void)bytes;
    free(p);
}

static int usage(void)
{
    fprintf(stderr, "usage: ratfsck [-n | -p | -y] [-f] <image>[:<partition>]\n");
    return 8;
}

int main(int argc, char **argv)
{
    struct ratfsck_opts o = { .mode = RATFSCK_CHECK, .say = say, .alloc = alloc, .release = release };
    int i = 1;
    for (; i < argc && argv[i][0] == '-'; i++)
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
    if (i + 1 != argc)
        return usage();

    char path[4096];
    snprintf(path, sizeof path, "%s", argv[i]);
    int part = 0;
    char *colon = strrchr(path, ':');
    if (colon && colon[1] >= '1' && colon[1] <= '4' && !colon[2]) {
        part = colon[1] - '0';
        *colon = '\0';
    }
    fd = open(path, o.mode == RATFSCK_CHECK ? O_RDONLY : O_RDWR);
    struct stat stt;
    if (fd < 0 || fstat(fd, &stt) < 0) {
        perror(path);
        return 8;
    }
    uint64_t sectors = (uint64_t)stt.st_size / RATFS_SECTOR_SIZE;
    if (part) {
        uint8_t mbr[512];
        if (pread(fd, mbr, sizeof mbr, 0) != (ssize_t)sizeof mbr || mbr[510] != 0x55 || mbr[511] != 0xAA) {
            fprintf(stderr, "%s: no MBR\n", path);
            return 8;
        }
        const uint8_t *e = mbr + 446 + (part - 1) * 16;
        start = (uint64_t)e[8] | (uint64_t)e[9] << 8 | (uint64_t)e[10] << 16 | (uint64_t)e[11] << 24;
        uint64_t n = (uint64_t)e[12] | (uint64_t)e[13] << 8 | (uint64_t)e[14] << 16 | (uint64_t)e[15] << 24;
        if (!e[4] || !n || start + n > sectors) {
            fprintf(stderr, "%s: no partition %d\n", path, part);
            return 8;
        }
        sectors = n;
    }
    o.now = (uint64_t)time(NULL);
    o.say_ctx = argv[i];
    struct ratfs_dev dev = { NULL, sectors, dev_read, dev_write };
    struct ratfsck_stats st;
    int code = ratfsck(&dev, &o, &st);
    if (code == RATFSCK_EXIT_ERROR)
        return code;
    if (st.skipped)                         /* from the superblock: nothing was counted */
        printf("%s: clean, %u/%u inodes, %u/%u blocks\n", argv[i], st.inodes_used, st.inode_count,
               st.blocks_used, st.block_count);
    else
        printf("%s: %u/%u inodes (%u files, %u directories, %u links), %u/%u blocks%s\n", argv[i],
               st.inodes_used, st.inode_count, st.files, st.dirs, st.symlinks, st.blocks_used,
               st.block_count,
               code == RATFSCK_EXIT_FIXED ? "; repaired" : code == RATFSCK_EXIT_LEFT ? "; PROBLEMS LEFT" : "");
    if (close(fd) < 0) {
        perror(path);
        return 8;
    }
    return code;
}
