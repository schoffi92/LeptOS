#pragma once

#include <stdint.h>

/*
 * The FatFs glue (diskio.c): the block device FatFs reads and writes, and
 * the clock. A program serves one volume, so there is one device.
 */

/* Find block device `device` (waiting up to wait_ms for its name) and ask
   its size. 0, or a negative RAT_E* code. */
int fatfs_dev_open(const char *device, int wait_ms);
/* Claim the device as its only writer (release: give it back). 0, or
   RAT_EBUSY when another process has it. */
int fatfs_dev_claim(int release);

/* The process serving the device (to watch: it ends when a stick is pulled
   out), or -1. */
int64_t fatfs_dev_pid(void);
uint64_t fatfs_dev_blocks(void);        /* its size, in 512-byte blocks */
/* Before f_mkfs: the sector size to format with (disk_initialize would
   take an old volume's). */
void fatfs_sector_size(uint32_t size);

int64_t fatfs_now(void);                /* seconds since 1970, UTC */
/* FAT's local date (high 16 bits) and time (low 16) for a moment, and back. */
uint32_t fatfs_time_pack(int64_t utc);
int64_t fatfs_time_unix(uint16_t date, uint16_t time);
