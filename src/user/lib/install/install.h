#pragma once

/*
 * install - the disk layout LeptOS boots from, and GRUB on it.
 *
 * Plain C with no library underneath (memcpy/memset only), like the RatFS
 * and ext2 libraries, so the same file is built into diskinit (a blank
 * disk's layout), into the installer (/sbin/leptinstall) and into the
 * build's tools/mkbootdisk. Everything is in 512-byte sectors.
 *
 * The layout (version 2):
 *
 *   sector 0        the MBR: GRUB's boot code (bytes 0-439), the disk's
 *                   signature (440-443), the partition table, 0x55AA
 *   sectors 1-2047  GRUB's core.img (it reads the boot partition)
 *   partition 1     type 0x7F, LBA 2048: the RatFS root
 *   partition 3     type 0x83, active, right after partition 1: the boot
 *                   partition, ext2 labelled LEPTBOOT, 256 MiB: /boot/kernel,
 *                   /boot/<module> and /boot/grub/grub.cfg
 *   partition 2     type 0x83, the rest: ext2 "data", at /mnt/data
 *
 * Partition 1 keeps number 1 and partition 2 number 2 (fs and ext2fs look
 * for them there); the boot partition is entry 3. Disks from before the
 * boot partition (version 1) have no room for one.
 *
 * The layout (version 3, GPT; what new disks get): it boots with UEFI and
 * with a BIOS alike, and has no 2 TiB limit.
 *
 *   sector 0        the protective MBR: GRUB's boot code (0-439), the
 *                   disk's signature (440-443: root= still finds the disk
 *                   by it), one entry of type 0xEE, 0x55AA
 *   sectors 1-33    the GPT (its backup is in the last 33 sectors)
 *   entry 5         BIOS boot, LBA 2048, 1 MiB: GRUB's core.img (for a BIOS)
 *   entry 4         the EFI System Partition, 128 MiB, FAT32:
 *                   EFI/BOOT/BOOTX64.EFI (GRUB for UEFI)
 *   entry 3         LEPTBOOT, ext2, 256 MiB: as in version 2
 *   entry 1         the RatFS root (LeptOS's own type GUID)
 *   entry 2         ext2 "data", the rest
 *
 * The entry numbers keep version 2's meaning; the order on the disk is
 * 5, 4, 3, 1, 2. Both GRUBs read the same LEPTBOOT partition.
 */

#include <stddef.h>
#include <stdint.h>

#include "parttable/parttable.h"

#define INST_MIB          2048ull           /* sectors */
#define INST_P1_LBA       2048ull           /* 1 MiB in, as partitioning tools do */
#define INST_BOOT_SECTORS (256 * INST_MIB)  /* the boot partition */
#define INST_BOOT_LABEL   "LEPTBOOT"
#define INST_P2_MIN       (16 * INST_MIB)   /* an ext2 of less than 16 MiB: not worth it */
#define INST_GAP_SECTORS  (INST_P1_LBA - 1) /* what core.img may take: sectors 1-2047 */
#define INST_BIOS_SECTORS (1 * INST_MIB)    /* v3: the BIOS boot partition */
#define INST_ESP_SECTORS  (128 * INST_MIB)  /* v3: the EFI System Partition */
#define INST_ESP_LABEL    "LEPTESP"
/* v3: where the root starts when the boot partitions are there */
#define INST_V3_ROOT_LBA  (INST_P1_LBA + INST_BIOS_SECTORS + INST_ESP_SECTORS + INST_BOOT_SECTORS)

/* Partition types. */
#define INST_TYPE_RATFS 0x7F
#define INST_TYPE_LINUX 0x83

/* Where everything goes. A size of 0: no such partition. */
struct inst_layout {
    int flat;                   /* too small for partitions: RatFS from sector 0 */
    int gpt;                    /* version 3 */
    uint64_t p1_lba, p1;        /* the root */
    uint64_t boot_lba, boot;    /* the boot partition (entry 3) */
    uint64_t p2_lba, p2;        /* data */
    uint64_t esp_lba, esp;      /* v3: the EFI System Partition (entry 4) */
    uint64_t bios_lba, bios;    /* v3: the BIOS boot partition (entry 5) */
};

/*
 * Plan a disk of `disk` sectors whose root must hold `need` sectors (the
 * files and room to spare). The root's size is root_mib MiB, or root_pct %
 * of the disk, or (both 0) 10% but at least 1 GiB; never less than need,
 * rounded to whole MiB. If the boot partition and 16 MiB of data do not
 * fit after it, the root takes what is left after the boot partition; if
 * not even the boot partition fits, there is none (the disk is not
 * bootable) and the root takes the rest. 0, or -1 if the disk cannot hold
 * the root at all.
 */
int inst_plan(uint64_t disk, uint64_t need, uint64_t root_mib, uint64_t root_pct,
              struct inst_layout *l);

/*
 * Version 3: plan a GPT disk the same way. The boot partitions (BIOS boot,
 * ESP, LEPTBOOT) come first; then the root, sized as inst_plan sizes it but
 * never past the disk (on a small disk it takes what is left, and there is
 * no data partition); then data. If the boot partitions and the root do not
 * fit together, there are no boot partitions (not bootable; the root starts
 * at 1 MiB). l->gpt is set unless the disk is too small for partitions at
 * all (l->flat). 0, or -1 if the disk cannot hold the root.
 */
int inst_plan_gpt(uint64_t disk, uint64_t need, uint64_t root_mib, uint64_t root_pct,
                  struct inst_layout *l);

/*
 * Version 3: write the GPT of layout l through `write` (sectors 1-33 and
 * the last 33), and put the protective MBR's table and the signature into
 * mbr (boot code untouched) for the caller to write last. random: 96 random
 * bytes for the disk's GUID and the partitions'. 0, or -1.
 */
int inst_gpt_table(const struct inst_layout *l, uint64_t disk, uint32_t signature,
                   const uint8_t random[96], pt_io_fn write, void *ctx, uint8_t mbr[512]);

/*
 * What a disk holds, from its partition table: 2 (version 2, MBR), 3
 * (version 3, GPT) -- both with *l filled in and *signature -- or 0 (not
 * LeptOS's: blank, foreign, or no table), or -1 on a read error. A version
 * 1 disk reads as 2 with no boot partition.
 */
int inst_read_layout(pt_io_fn read, void *ctx, uint64_t disk, struct inst_layout *l,
                     uint32_t *signature);

/* The partition table of layout l into mbr (entries, 0x55AA) and the
   signature into bytes 440-443. The boot code (bytes 0-439) is left as it
   is. */
void inst_mbr_table(const struct inst_layout *l, uint32_t signature, uint8_t mbr[512]);

/* Read back what an MBR holds: 1 if it is LeptOS's (partition 1 RatFS),
   with *l filled in from the table (boot = 0 on a version 1 disk). */
int inst_mbr_parse(const uint8_t mbr[512], struct inst_layout *l);

uint32_t inst_mbr_signature(const uint8_t mbr[512]);

/*
 * GRUB (i386-pc, BIOS). boot_img is GRUB's boot.img (512 bytes), core_img
 * the core.img the build makes (grub-mkimage, with the early config that
 * finds the LEPTBOOT partition by its label).
 *
 * core.img goes at core_lba: sector 1 on an MBR disk (the gap before
 * partition 1), the BIOS boot partition's first sector on a GPT disk.
 *
 * inst_grub_mbr puts boot.img's code into mbr[0..440), as grub-bios-setup
 * does for a hard disk: the BIOS parameter block area (3..0x5a) is kept,
 * core.img's first sector is core_lba, the boot drive is the one the BIOS
 * says, and the "is it a floppy?" jump becomes no-ops.
 *
 * inst_grub_core checks core.img (its size: at most `room` sectors; its
 * blocklist) and sets the blocklist in its first sector: the rest starts at
 * core_lba + 1, `sectors` - 1 of them. Both return 0 or -1 (not GRUB's).
 */
int inst_grub_mbr(uint8_t mbr[512], const uint8_t boot_img[512], uint64_t core_lba);
int inst_grub_core(uint8_t *core_img, uint64_t bytes, uint64_t core_lba, uint64_t room);

/* How many sectors core.img takes (rounded up). */
uint64_t inst_core_sectors(uint64_t bytes);

/*
 * The boot partition's grub.cfg: load /boot/kernel with root=<signature>
 * and every module in names[0..n) (as /boot/<name>, named <name>), in that
 * order. names[i] are the boot module names as the running system has them,
 * "kernel" among them: the kernel's file is loaded twice, as the kernel and
 * as a module, so the installed system can install itself again. If
 * "drive" (the RAM drive) is among them, a second entry starts the same
 * system from it with root=ram; leptinstall leaves the drive out, so its
 * disks have no such entry (an image from make disk has). The text,
 * 0-terminated, into out[0..size); its length, or -1 if it did not fit.
 */
int64_t inst_grub_cfg(char *out, uint64_t size, const char (*names)[32], int n,
                      uint32_t signature);

/*
 * The versioned boot partition (what leptinstall and lpatch write): each
 * version of LeptOS in a directory of its own, /boot/<version>/, holding
 * its kernel, its modules (named as the kernel names them) and "modules",
 * their names in order, one a line (written last: a directory without it
 * is not complete). grub.cfg has an entry for each version kept, newest
 * first (the default): "LeptOS 2027.2", then "LeptOS 2027.1 (previous)".
 * A disk from before keeps its files straight in /boot (the flat layout,
 * inst_grub_cfg) until its first patch with boot modules.
 */
struct inst_boot_entry {
    const char *title;              /* "LeptOS 2027.2" */
    const char *dir;                /* "/boot/2027.2" */
    const char (*names)[32];        /* the modules, in order ("kernel" among them) */
    int n;
};

/* grub.cfg for entries e[0..n) (e[0] the default), root=<signature>. The
   text, 0-terminated, into out[0..size); its length, or -1. */
int64_t inst_grub_cfg_versions(char *out, uint64_t size, const struct inst_boot_entry *e, int n,
                               uint32_t signature);
