#pragma once

/*
 * disks - the disks, their partitions, and what is mounted where; making,
 * deleting, formatting, mounting and unmounting partitions. Used by the
 * disks command and the Disks window (Settings), POSIX programs both.
 *
 * Disks are the block devices of whole drives: "disk" (the system disk,
 * SATA or NVMe: one of the others under that name too), "sata0" to
 * "sata7" and "nvme0" to "nvme3" (each disk its own driver, numbered in
 * the order the kernel found them), and "parts" (the boot image's test
 * disk). Their partitions are served as block devices of their own by
 * diskpart (one process per partition), named
 *
 *   disk<n>     on "disk"           (disk1: the root, disk2: /mnt/data)
 *   part<n>     on "parts"
 *   <disk>p<n>  on any other        (sata0p1, nvme0p3, part4p1)
 *
 * Reading a disk takes root (the drivers serve their sectors to root
 * only), so for anyone else a disk shows only its size, with the volumes
 * that are mounted (their servers say where they are: FS_STATFS).
 *
 * A change needs root and leaves alone what the system stands on: the
 * root partition, an EFI system or BIOS boot partition, the installer's
 * boot partition (ext2 labelled LEPTBOOT), and anything that
 * is mounted or claimed (a filesystem server or checker is using it).
 * Functions return 0 or more on success, -1 with disks_why() saying why.
 */

#include <stddef.h>
#include <stdint.h>

#define DISKS_MAX       32      /* sata0-7, nvme0-3, parts, usb0-7, cd0-7... */
#define DISKS_PARTS_MAX 16      /* listed per disk */
#define DISKS_VOLS_MAX  16
#define DISKS_NAME      16      /* a block device's or server's name (RAT_NAME_MAX) */
#define DISKS_AT        64      /* a mount point */

/* A partition, or (in `vols`) a mounted volume. */
struct disks_part {
    int n;                      /* its entry in the table, from 1; 0 in vols, and
                                   for a filesystem on a whole disk (device =
                                   the disk) */
    uint64_t first, count;      /* sectors on the disk (512 bytes) */
    uint64_t bytes;             /* its size */
    char device[DISKS_NAME];    /* the block device that serves it */
    int served;                 /* a diskpart answers that name */
    char type[8];               /* the table's word: root, esp, bios, data, other;
                                   boot for the installer's LEPTBOOT */
    char fs[12];                /* found on it: ratfs, ext2, ntfs, ...
                                   (lib/blkprobe.h); "extended" for an MBR's
                                   extended partition; "unknown"; or "" */
    char label[20];             /* ext2's label, or "" */
    char uuid[37];              /* the partition's own: GPT's unique GUID; MBR the
                                   disk's signature and n, "1a2b3c4d-01"; or "" */
    int system;                 /* the system stands on it: never changed */
    int in_use;                 /* claimed by a filesystem server or a checker */
    char at[DISKS_AT];          /* where it is mounted, or "" */
    char server[DISKS_NAME];    /* the server mounted there */
    uint64_t free_bytes;        /* mounted: free space (statfs) */
};

struct disks_disk {
    char name[DISKS_NAME];      /* disk, sata0, nvme0, parts, ... */
    uint64_t sectors;
    int readable;               /* 0: not root, only the size is known */
    int table;                  /* PT_NONE, PT_MBR, PT_GPT (lib/parttable) */
    int system;                 /* "disk": the one the system runs from */
    int nparts;
    struct disks_part parts[DISKS_PARTS_MAX];
    uint64_t free_first, free_count;    /* the biggest free space, aligned */
    int slot_free;              /* the table has an empty entry left */
};

struct disks_list {
    int n;
    struct disks_disk d[DISKS_MAX];
    int nvols;                  /* every volume mounted from a block device */
    struct disks_part vols[DISKS_VOLS_MAX];
};

/* Why the last call failed: English, one line. */
const char *disks_why(void);

/* The disks, as much as this process may read. */
int disks_scan(struct disks_list *out);
/* One disk by its name (any block device holding a partition table). */
int disks_read(const char *name, struct disks_disk *out);

/* A new partition on `disk`: `bytes` big, or all of the biggest free space
   with 0. A disk with no table gets a GPT first. fs "ext2" or "ratfs"
   formats it and mounts it (the label is ext2's only); NULL or "" leaves
   it empty. The partition's device name goes to dev, the mount point (if
   any) to at. Returns its number. */
int disks_new(const char *disk, uint64_t bytes, const char *fs, const char *label,
              char *dev, size_t dev_n, char *at, size_t at_n);
/* Delete partition n of `disk` (its diskpart ends first). */
int disks_delete(const char *disk, int n);
/* Put an empty filesystem on partition `dev`: everything on it is lost. */
int disks_format(const char *dev, const char *fs, const char *label);
/* Is this fs one LeptOS mounts? */
int disks_can_mount(const char *fs);
/* Check and mount partition `dev` under /mnt; the mount point to at. */
int disks_mount(const char *dev, char *at, size_t at_n);
/* Stop the server mounted at `dir`, which leaves its volume clean. */
int disks_unmount(const char *dir);

/* A USB stick or drive, safe to pull out: every volume on it unmounted,
   then the device writes out its cache and stops (BLOCK_EJECT). Root. */
int disks_eject(const char *disk);

/* Read `count` sectors (at most 8) of the block device `dev`, a disk or a
   partition, from sector `first`. Root. */
int disks_sectors(const char *dev, uint64_t first, uint32_t count, void *out);

/* "1.5 GiB", "300 MiB", "512 KiB" into out. */
void disks_size_text(uint64_t bytes, char *out, size_t n);
/* "100M", "2G", "512K", "4096" (bytes) -> bytes; 0 if it is not a size. */
uint64_t disks_parse_size(const char *s);
