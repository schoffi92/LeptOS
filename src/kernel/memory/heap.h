#pragma once

#include <stddef.h>
#include <stdint.h>

/* Kernel heap: small allocations of any size, 16-byte aligned. */

#define HEAP_BASE     ((uint64_t)0xFFFF900000000000)
#define HEAP_MAX_SIZE ((uint64_t)1 << 30)           /* 1 GiB of address space */

void *kmalloc(size_t size);   /* NULL if size is 0 or memory is exhausted */
void *kzalloc(size_t size);   /* kmalloc + zero fill */
void  kfree(void *ptr);       /* NULL is ignored; panics on double free */

struct kheap_stats {
    uint64_t heap_bytes;      /* mapped heap size */
    uint64_t used_bytes;      /* payload bytes in used blocks */
    uint64_t free_bytes;      /* payload bytes in free blocks */
    uint64_t blocks;          /* number of blocks, used + free */
};

struct kheap_stats kheap_get_stats(void);
