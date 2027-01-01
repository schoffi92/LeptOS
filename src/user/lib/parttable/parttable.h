#pragma once

/*
 * parttable - read and write a disk's partition table: MBR or GPT.
 *
 * Plain C with no library underneath (memcpy/memset only), like the RatFS,
 * ext2 and install libraries: the same file is built into LeptOS programs
 * (diskpart, fs, fsck.ratfs, the installer) and into host tools (mkpart,
 * mkbootdisk). The disk is reached through callbacks, in 512-byte sectors,
 * at most PT_IO_MAX of them per call.
 *
 * MBR: sector 0, four primary entries with 32-bit sector numbers (so a disk
 * is used up to 2 TiB).
 *
 * GPT (the UEFI partition table): sector 0 holds a "protective" MBR with one
 * entry of type 0xEE covering the disk, so old tools see it as taken. Sector
 * 1 is the GPT header, sectors 2-33 an array of 128 entries of 128 bytes:
 * each a partition type GUID, a unique GUID, 64-bit first and last sectors,
 * attributes and a UTF-16 name. A copy of the array and of the header (the
 * backup) sits at the disk's end. Both header and array carry a CRC-32, so
 * a damaged primary is noticed; then the backup is read instead.
 *
 * Partitions are numbered from 1 in both: MBR entry n, GPT array entry n.
 */

#include <stddef.h>
#include <stdint.h>

#define PT_SECTOR  512
#define PT_IO_MAX  8                /* sectors per callback call */

/* Read or write `count` (1..PT_IO_MAX) sectors at `lba`. 0, or < 0 on error. */
typedef int (*pt_io_fn)(void *ctx, uint64_t lba, uint32_t count, void *buf);

enum { PT_NONE = 0, PT_MBR = 1, PT_GPT = 2 };

/* A GUID as it is stored on disk (the first three fields little-endian). */
typedef struct { uint8_t b[16]; } pt_guid;

/* Partition type GUIDs (on-disk byte order). */
extern const pt_guid PT_GUID_LEPTOS_ROOT;   /* 4e39068f-71c6-49fd-8b80-aedb4b108939: ours */
extern const pt_guid PT_GUID_LINUX_FS;      /* 0fc63daf-8483-4772-8e79-3d69d8477de4: ext2 */
extern const pt_guid PT_GUID_MS_BASIC;     /* ebd0a0a2-b9e5-4433-87c0-68b6b72699c7: FAT, exFAT */
extern const pt_guid PT_GUID_ESP;           /* c12a7328-f81f-11d2-ba4b-00a0c93ec93b */
extern const pt_guid PT_GUID_BIOS_BOOT;     /* 21686148-6449-6e6f-744e-656564454649 */

int pt_guid_eq(const pt_guid *a, const pt_guid *b);
int pt_guid_zero(const pt_guid *g);
/* "xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx" into out (37 bytes). */
void pt_guid_text(const pt_guid *g, char out[37]);

/* What pt_read found. */
struct pt_table {
    int kind;                   /* PT_NONE, PT_MBR or PT_GPT */
    uint64_t disk_sectors;
    uint32_t signature;         /* the MBR's bytes 440-443 (also kept under GPT) */
    int entries;                /* entry slots: 4 for MBR, the array's count for GPT */
    /* GPT only: */
    int from_backup;            /* the primary was bad; these come from the backup */
    pt_guid disk_guid;
    uint64_t array_lba;         /* the entry array that was read */
    uint32_t entry_size;
    uint64_t first_usable, last_usable;
};

struct pt_entry {
    uint64_t first;             /* first sector */
    uint64_t count;             /* sectors */
    uint8_t mbr_type;           /* MBR: the type byte; GPT: 0 */
    uint8_t active;             /* MBR: the boot flag */
    pt_guid type;               /* GPT: the type GUID; MBR: zero */
    pt_guid unique;             /* GPT: this partition's own GUID */
    uint64_t attributes;
    char name[37];              /* GPT: the name, ASCII ('?' for the rest) */
};

/*
 * Read the table of a disk of `disk_sectors` sectors. Returns PT_MBR or
 * PT_GPT (with *t filled), PT_NONE when sector 0 has no 0x55AA or is a
 * FAT, exFAT or NTFS boot sector (a filesystem on the whole disk), or < 0:
 *   -1  a read failed
 *   -2  a GPT whose primary and backup are both damaged
 * A protective MBR (an entry of type 0xEE) means GPT.
 */
int pt_read(pt_io_fn read, void *ctx, uint64_t disk_sectors, struct pt_table *t);

/* Entry n (1..t->entries). 1 if it is in use, 0 if empty, < 0 on a read
   error or a bad n. The entry must lie inside the disk to count as used. */
int pt_get(pt_io_fn read, void *ctx, const struct pt_table *t, int n, struct pt_entry *e);

/* Is entry 1 LeptOS's root (MBR type 0x7F, or the LeptOS root GUID)? */
int pt_is_leptos_root(const struct pt_entry *e, int kind);

/* --- writing a GPT ---------------------------------------------------- */

#define PT_GPT_ENTRIES       128
#define PT_GPT_ARRAY_SECTORS 32     /* 128 entries x 128 bytes */
#define PT_GPT_FIRST_USABLE  34     /* after MBR, header and array */

/* One partition to write. Entry number = its index in the array + 1; a
   zero type leaves that number empty. */
struct pt_new {
    pt_guid type;
    pt_guid unique;
    uint64_t first, count;
    uint64_t attributes;
    const char *name;           /* ASCII, up to 36 characters */
};

/*
 * Write a GPT for a disk of `disk_sectors` with `n` (<= 128) entries: the
 * backup array and header at the end first, then the primary array and
 * header (sectors 1-33). Sector 0 is not written: the protective MBR's
 * table goes into mbr[446..512) (one 0xEE entry; bytes 0-445, the boot code
 * and signature, are left as they are), for the caller to write last, so a
 * disk is never seen half-done. Partitions must lie in [34, disk - 34).
 * 0, -1 on a write error, -2 on a bad layout.
 */
int pt_gpt_write(pt_io_fn write, void *ctx, uint64_t disk_sectors, const pt_guid *disk_guid,
                 const struct pt_new *parts, int n, uint8_t mbr[512]);

/* CRC-32 (IEEE 802.3, as GPT, zip and PNG use). Start with crc = 0. */
uint32_t pt_crc32(uint32_t crc, const void *data, size_t len);
