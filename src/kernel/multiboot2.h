#pragma once

/* Multiboot2 boot information, as GRUB hands it to kernel_main.
   Spec: https://www.gnu.org/software/grub/manual/multiboot2/ */

#include <stdint.h>

#define MB2_BOOT_MAGIC 0x36D76289u

enum {
    MB2_TAG_END = 0,
    MB2_TAG_CMDLINE = 1,
    MB2_TAG_BOOTLOADER = 2,
    MB2_TAG_MODULE = 3,
    MB2_TAG_BASIC_MEMINFO = 4,
    MB2_TAG_MMAP = 6,
    MB2_TAG_FRAMEBUFFER = 8,
    MB2_TAG_ACPI_OLD = 14,      /* a copy of the ACPI 1.0 RSDP */
    MB2_TAG_ACPI_NEW = 15,      /* a copy of the ACPI 2.0+ RSDP */
    MB2_TAG_EFI32 = 11,         /* the UEFI system table: booted by UEFI */
    MB2_TAG_EFI64 = 12,
};

/* Memory map entry types */
enum {
    MB2_MMAP_USABLE = 1,
    MB2_MMAP_RESERVED = 2,
    MB2_MMAP_ACPI_RECLAIMABLE = 3,
    MB2_MMAP_ACPI_NVS = 4,
    MB2_MMAP_BAD = 5,
};

struct mb2_info {
    uint32_t total_size;
    uint32_t reserved;
} __attribute__((packed));

struct mb2_tag {
    uint32_t type;
    uint32_t size;
} __attribute__((packed));

struct mb2_tag_string {
    uint32_t type;
    uint32_t size;
    char string[];
} __attribute__((packed));

struct mb2_tag_module {
    uint32_t type;
    uint32_t size;
    uint32_t mod_start;
    uint32_t mod_end;
    char cmdline[];
} __attribute__((packed));

struct mb2_tag_basic_meminfo {
    uint32_t type;
    uint32_t size;
    uint32_t mem_lower;
    uint32_t mem_upper;
} __attribute__((packed));

struct mb2_mmap_entry {
    uint64_t addr;
    uint64_t len;
    uint32_t type;
    uint32_t reserved;
} __attribute__((packed));

struct mb2_tag_mmap {
    uint32_t type;
    uint32_t size;
    uint32_t entry_size;
    uint32_t entry_version;
    struct mb2_mmap_entry entries[];
} __attribute__((packed));

/* The framebuffer GRUB set up (if the kernel asked for one). */
enum {
    MB2_FB_INDEXED = 0,     /* palette colours */
    MB2_FB_RGB = 1,         /* direct colour: the field positions below apply */
    MB2_FB_TEXT = 2,        /* still VGA text mode */
};

struct mb2_tag_framebuffer {
    uint32_t type;
    uint32_t size;
    uint64_t addr;          /* physical address of the first pixel */
    uint32_t pitch;         /* bytes from one line to the next (>= width * bpp/8) */
    uint32_t width;
    uint32_t height;
    uint8_t bpp;            /* bits per pixel */
    uint8_t fb_type;        /* MB2_FB_* */
    uint16_t reserved;
    /* MB2_FB_RGB: where each colour sits inside a pixel */
    uint8_t red_pos, red_size;
    uint8_t green_pos, green_size;
    uint8_t blue_pos, blue_size;
} __attribute__((packed));

/* Tags follow the 8-byte header, each padded to 8 bytes; an END tag closes the list. */
static inline const struct mb2_tag *mb2_first_tag(const struct mb2_info *mbi)
{
    return (const struct mb2_tag *)((const uint8_t *)mbi + 8);
}

static inline const struct mb2_tag *mb2_next_tag(const struct mb2_tag *tag)
{
    return (const struct mb2_tag *)((const uint8_t *)tag + ((tag->size + 7) & ~7u));
}

/* A tag that lies wholly inside the boot information (total_size) and is at
   least a tag header: the walk stops at the first that is not, as at END. */
static inline int mb2_tag_ok(const struct mb2_info *mbi, const struct mb2_tag *tag)
{
    uint64_t off = (uint64_t)((const uint8_t *)tag - (const uint8_t *)mbi);
    return off + sizeof(struct mb2_tag) <= mbi->total_size && tag->size >= sizeof(struct mb2_tag) &&
           off + tag->size <= mbi->total_size;
}

#define mb2_for_each_tag(tag, mbi) \
    for (const struct mb2_tag *tag = mb2_first_tag(mbi); \
         mb2_tag_ok(mbi, tag) && tag->type != MB2_TAG_END; tag = mb2_next_tag(tag))

/* Memory map entries have a size given by the tag (entry_size), which may be
   larger than struct mb2_mmap_entry in future versions (never smaller: 0
   would never move on). Only whole entries inside the tag. */
#define mb2_for_each_mmap_entry(entry, mmap) \
    for (const struct mb2_mmap_entry *entry = (mmap)->entries; \
         (mmap)->entry_size >= sizeof(struct mb2_mmap_entry) && \
         (const uint8_t *)entry + sizeof(struct mb2_mmap_entry) <= (const uint8_t *)(mmap) + (mmap)->size; \
         entry = (const struct mb2_mmap_entry *)((const uint8_t *)entry + (mmap)->entry_size))
