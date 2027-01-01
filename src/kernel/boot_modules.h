#pragma once

#include <stdint.h>

/* Files GRUB loaded next to the kernel ("module2 <file> <name>" in grub.cfg).
   They stay in the physical memory GRUB put them in; the PMM keeps those
   pages reserved. */

struct boot_module {
    char name[32];              /* the text after the file name in grub.cfg */
    uint64_t phys_start;
    uint64_t phys_end;          /* exclusive */
};

void boot_module_add(const char *name, uint64_t phys_start, uint64_t phys_end);
const struct boot_module *boot_module_find(const char *name);

/* The module's contents, through the direct map. */
const uint8_t *boot_module_data(const struct boot_module *m);
uint64_t boot_module_size(const struct boot_module *m);

/* Module i in grub.cfg's order (0, 1, ...), or NULL past the last. */
const struct boot_module *boot_module_at(uint64_t i);

/* The kernel command line (main.c keeps it). */
const char *boot_command_line(void);
