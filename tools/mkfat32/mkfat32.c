/*
 * mkfat32 - make a FAT32 image holding some files, with lib/fat32 (the code
 * the installer writes the EFI System Partition with). Runs on the build
 * host.
 *
 *   mkfat32 <out.img> <size-MiB> [-L label] [-i volume-id] <path>=<file> ...
 *
 * path is where the file goes on the volume, in 8.3 names:
 *   mkfat32 esp.img 128 -L LEPTESP EFI/BOOT/BOOTX64.EFI=build/BOOTX64.EFI
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fat32.h"

#define SECTOR 512
#define MAXF   FAT32_MAX_NODES

static void die(const char *m)
{
    fprintf(stderr, "mkfat32: %s\n", m);
    exit(1);
}

static uint8_t *img;
static uint64_t img_sectors;

static int img_write(void *ctx, uint64_t lba, uint32_t count, const void *buf)
{
    (void)ctx;
    if (lba + count > img_sectors)
        return -1;
    memcpy(img + lba * SECTOR, buf, (size_t)count * SECTOR);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3)
        die("usage: mkfat32 <out.img> <size-MiB> [-L label] [-i volume-id] <path>=<file> ...");
    unsigned long mib = strtoul(argv[2], NULL, 10);
    if (mib < 1 || mib > 1024 * 1024)
        die("the size is in MiB");
    const char *label = NULL;
    uint32_t volid = 0x4C455054;            /* "LEPT" */
    struct fat32_file files[MAXF];
    int n = 0;

    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "-L") && i + 1 < argc) {
            label = argv[++i];
            continue;
        }
        if (!strcmp(argv[i], "-i") && i + 1 < argc) {
            volid = (uint32_t)strtoul(argv[++i], NULL, 16);
            continue;
        }
        char *eq = strchr(argv[i], '=');
        if (!eq || n == MAXF)
            die("a file is <path>=<file> (at most 32)");
        *eq = '\0';
        FILE *f = fopen(eq + 1, "rb");
        if (!f)
            die("cannot open a file");
        fseek(f, 0, SEEK_END);
        long size = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t *d = malloc(size > 0 ? (size_t)size : 1);
        if (!d || (size > 0 && fread(d, 1, (size_t)size, f) != (size_t)size))
            die("cannot read a file");
        fclose(f);
        files[n].path = argv[i];
        files[n].data = d;
        files[n].size = (uint64_t)size;
        n++;
    }

    img_sectors = (uint64_t)mib * 2048;
    img = calloc(img_sectors, SECTOR);
    if (!img)
        die("out of memory");
    int r = fat32_format(img_write, NULL, img_sectors, 0, label, volid, files, n);
    static const char *const why[] = { "", "a write failed", "the size does not suit FAT32 (33 MiB at least)",
                                       "a name is not 8.3", "too many files", "the files do not fit" };
    if (r < 0)
        die(why[-r < 6 ? -r : 1]);

    FILE *o = fopen(argv[1], "wb");
    if (!o || fwrite(img, 1, (size_t)img_sectors * SECTOR, o) != (size_t)img_sectors * SECTOR)
        die("cannot write the image");
    fclose(o);
    fprintf(stderr, "mkfat32: %s: %lu MiB FAT32, %d file(s)\n", argv[1], mib, n);
    return 0;
}
