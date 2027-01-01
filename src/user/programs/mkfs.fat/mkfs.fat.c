/*
 * mkfs.fat - make an empty FAT or exFAT volume on a block device.
 *
 *   mkfs.fat [-t fat|fat32|exfat] [-L LABEL] [-f] DEVICE
 *
 *   -t fat     FAT12, FAT16 or FAT32, whichever suits the size (the default)
 *   -t fat32   FAT32 (at least about 33 MiB)
 *   -t exfat   exFAT: files over 4 GiB, big cards
 *   -L LABEL   the volume's label, at most 11 characters (the folder in
 *              /mnt it is mounted at)
 *   -f         even if the device holds a filesystem or a partition table now
 *
 * The volume fills the device, with no partition table inside it (the
 * device is normally a partition: usb0p1). FatFs's f_mkfs does the work
 * (third_party/fatfs). Root only (block devices are root's); the device
 * is claimed while it is written, so nothing mounted can be under it.
 *
 * Exit status: 0, 1 on an error, 2 on wrong usage.
 */

#include "rat.h"
#include "cmdout.h"
#include "ff.h"
#include "diskio.h"
#include "fatfs_io.h"
#include "blkprobe.h"
#include <rat/block.h>

static uint8_t work[64 * 1024];

static int usage(void)
{
    print("usage: mkfs.fat [-t fat|fat32|exfat] [-L LABEL] [-f] DEVICE\n");
    return 2;
}

/* The device by 512-byte sectors, for lib/blkprobe.h. */
static int probe_read(void *ctx, uint64_t first, uint32_t n, void *buf)
{
    (void)ctx;
    return disk_read(0, buf, (LBA_t)first, n) == RES_OK ? 0 : -1;
}

/* What was on the device loses its marks: f_mkfs writes a boot sector, but
   an ext2 superblock at 1 KiB, btrfs's at 64 KiB or a GPT's backup at the
   end would stay, and be found before the FAT. */
static int wipe(uint64_t sectors)
{
    static const uint8_t none[8 * BLOCK_SIZE];
    for (uint64_t at = 0; at < sectors; ) {
        if (at >= 136 && sectors > BLK_END && at < sectors - BLK_END)
            at = sectors - BLK_END;
        uint32_t n = sectors - at < 8 ? (uint32_t)(sectors - at) : 8;
        if (disk_write(0, none, (LBA_t)at, n) != RES_OK)
            return -1;
        at += n;
    }
    return 0;
}

int main(uint64_t arg0, uint64_t arg1)
{
    cmd_output(0);
    char **argv = (char **)arg1;
    int argc = (int)arg0, force = 0;
    const char *type = "fat", *label = NULL, *device = NULL;
    for (int i = 1; argv && i < argc; i++) {
        if (!strcmp(argv[i], "-f"))
            force = 1;
        else if (!strcmp(argv[i], "-t") && i + 1 < argc)
            type = argv[++i];
        else if (!strcmp(argv[i], "-L") && i + 1 < argc)
            label = argv[++i];
        else if (argv[i][0] == '-' || device)
            return usage();
        else
            device = argv[i];
    }
    if (!device)
        return usage();
    MKFS_PARM opt = { .n_fat = 2, .align = 0, .n_root = 0, .au_size = 0 };
    if (!strcmp(type, "fat"))
        opt.fmt = FM_FAT | FM_FAT32 | FM_SFD;
    else if (!strcmp(type, "fat32"))
        opt.fmt = FM_FAT32 | FM_SFD;
    else if (!strcmp(type, "exfat"))
        opt.fmt = FM_EXFAT | FM_SFD;
    else
        return usage();
    if (label && strlen(label) > 11) {
        print("mkfs.fat: a label is at most 11 characters\n");
        return 1;
    }

    int r = fatfs_dev_open(device, 0);
    if (r < 0) {
        rat_printf("mkfs.fat: no block device '%s'\n", device);
        return 1;
    }
    r = fatfs_dev_claim(0);
    if (r == RAT_EBUSY || r == RAT_EPERM) {
        rat_printf("mkfs.fat: '%s' %s\n", device,
                   r == RAT_EBUSY ? "is in use (mounted, or being checked)" : ": only root may");
        return 1;
    }
    const struct mount_entry *m = blk_mounted(device);
    if (m) {
        rat_printf("mkfs.fat: '%s' is in use: a volume of it is mounted at %s\n", device, m->at);
        return 1;
    }
    /* The device's own blocks, not the sectors an old volume has. */
    disk_initialize(0);
    fatfs_sector_size(512);
    uint64_t sectors = fatfs_dev_blocks();
    const char *now = blk_known(probe_read, NULL, sectors);
    if (!now && blk_partitioned(probe_read, NULL, sectors))
        now = "a partition table";
    if (now && !force) {
        rat_printf("mkfs.fat: '%s' holds %s; -f to make a new volume over it\n", device, now);
        return 1;
    }
    if (wipe(sectors) < 0) {
        rat_printf("mkfs.fat: cannot write to '%s'\n", device);
        return 1;
    }
    fatfs_sector_size(512);
    FRESULT f = f_mkfs("", &opt, work, sizeof work);
    if (f != FR_OK) {
        rat_printf("mkfs.fat: FatFs could not make the volume (error %d%s)\n", f,
                   f == FR_MKFS_ABORTED ? ": too small or too big for that type" : "");
        return 1;
    }
    static FATFS fs;
    f = f_mount(&fs, "", 1);
    if (f == FR_OK && label)
        f = f_setlabel(label);
    if (f != FR_OK) {
        rat_printf("mkfs.fat: the new volume does not mount (error %d)\n", f);
        return 1;
    }
    DWORD free_clusters = 0;
    FATFS *p;
    f_getfree("", &free_clusters, &p);
    static const char *const kinds[] = { "?", "FAT12", "FAT16", "FAT32", "exFAT" };
    rat_printf("mkfs.fat: %s on '%s'%s%s: %u clusters of %u bytes\n",
               kinds[fs.fs_type <= 4 ? fs.fs_type : 0], device, label ? ", label " : "",
               label ? label : "", fs.n_fatent - 2, (uint32_t)fs.csize * fs.ssize);
    f_unmount("");
    fatfs_dev_claim(1);
    return 0;
}
