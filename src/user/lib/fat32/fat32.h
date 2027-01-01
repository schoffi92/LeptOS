#pragma once

/*
 * fat32 - make a FAT32 volume holding a given set of files, in one go.
 *
 * UEFI firmware reads only FAT, so the EFI System Partition (ESP) must be
 * FAT; this is all LeptOS needs of it: the installer writes the whole ESP
 * afresh (it is LeptOS's own) with EFI/BOOT/BOOTX64.EFI in it. There is no
 * FAT filesystem server: nothing in LeptOS reads FAT volumes.
 *
 * Plain C with no library underneath (memcpy/memset), built into LeptOS
 * programs and host tools alike; the volume is written through a callback
 * in 512-byte sectors, at most FAT32_IO_MAX per call.
 *
 * The layout: 32 reserved sectors (the boot sector at 0, FSInfo at 1, their
 * copies at 6 and 7), two FATs, then the data area from cluster 2: the root
 * directory, the other directories, then each file in consecutive clusters.
 * Clusters are 512 bytes to 4 KiB, the largest that still gives the 65525
 * clusters FAT32 needs, so the volume must be about 33 MiB at least.
 * Names are 8.3, upper case (EFI/BOOT/BOOTX64.EFI). Everything gets the
 * same time stamp, 2027-01-01 00:00, so a build is reproducible.
 */

#include <stddef.h>
#include <stdint.h>

#define FAT32_IO_MAX    8           /* sectors per callback call */
#define FAT32_MAX_NODES 32          /* files and directories together */

typedef int (*fat32_io_fn)(void *ctx, uint64_t lba, uint32_t count, const void *buf);

struct fat32_file {
    const char *path;               /* "EFI/BOOT/BOOTX64.EFI": the directories are made */
    const void *data;
    uint64_t size;
};

/*
 * Format `sectors` sectors as FAT32 holding `files`. hidden: the volume's
 * first sector on its disk (the BPB records it; 0 is fine for an image).
 * label: up to 11 characters, or NULL for "NO NAME". Returns 0, or:
 *   -1 a write failed          -2 the size does not suit FAT32
 *   -3 a name is not 8.3       -4 too many files, or a directory too full
 *   -5 the files do not fit
 */
int fat32_format(fat32_io_fn write, void *ctx, uint64_t sectors, uint32_t hidden,
                 const char *label, uint32_t volume_id,
                 const struct fat32_file *files, int nfiles);
