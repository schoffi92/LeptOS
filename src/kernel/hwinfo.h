#pragma once

#include <stdint.h>

/* SYS_HWINFO (rat/hwinfo.h): the kernel's facts about the machine. */

/* SYS_IRQINFO (rat/cpuinfo.h): the index-th interrupt in use. */
int64_t irqinfo(uint64_t index, uint64_t buffer);

/* SYS_CPUINFO (rat/cpuinfo.h): processor `index` into the user's buffer;
   0, RAT_ENOENT past the last, RAT_EFAULT on a bad pointer. */
int64_t cpuinfo(uint64_t index, uint64_t buffer);

/* parse_multiboot tells what only the boot information says. */
void hwinfo_note_mem(uint64_t start, uint64_t length, uint32_t type);
void hwinfo_note_bootloader(const char *name);
void hwinfo_note_uefi(void);

/* The system call (root checked by the caller). */
int64_t hwinfo(uint64_t kind, uint64_t index, uint64_t buffer, uint64_t length);
