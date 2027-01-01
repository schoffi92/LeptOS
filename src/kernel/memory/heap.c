#include "heap.h"
#include "pmm.h"
#include "vmm.h"
#include "../kernel.h"
#include "../hardware/cpu.h"

/*
 * The heap is one virtually contiguous range [HEAP_BASE, heap_end), backed by
 * physical pages from the PMM that are mapped one by one as it grows.
 * It is cut into blocks that tile it without gaps:
 *
 *   | header | payload ...... | header | payload .. | header | payload ... |
 *
 * The headers form a doubly linked list in address order, so a block's
 * list neighbours are also its memory neighbours: that makes merging free
 * blocks a matter of checking prev and next.
 */

#define HEAP_MAGIC_USED 0x55534544u    /* "USED" */
#define HEAP_MAGIC_FREE 0x46524545u    /* "FREE" */
#define HEAP_ALIGN      16
#define HEAP_GROW_MIN   (16 * 1024)     /* grow by at least 16 KiB at once */
#define HEAP_MIN_SPLIT  16              /* smallest payload worth splitting off */
#define HEAP_POISON     0xDD            /* fills freed memory */

struct heap_block {
    uint64_t size;              /* payload bytes, a multiple of HEAP_ALIGN */
    uint32_t magic;             /* HEAP_MAGIC_USED or HEAP_MAGIC_FREE */
    uint32_t reserved;
    struct heap_block *prev;    /* previous block in memory */
    struct heap_block *next;    /* next block in memory */
};

/* 32 bytes keeps every payload 16-byte aligned. */
_Static_assert(sizeof(struct heap_block) == 32, "heap header must be 32 bytes");

static struct heap_block *first_block;
static struct heap_block *last_block;
static uint64_t heap_end = HEAP_BASE;

static inline uint64_t align_up(uint64_t v, uint64_t a)
{
    return (v + a - 1) & ~(a - 1);
}

static inline void *payload_of(struct heap_block *b)
{
    return b + 1;
}

/* Map more pages at the end of the heap; at least `bytes` new bytes.
   Returns 0 when out of physical memory or address space. */
static int heap_grow(uint64_t bytes)
{
    uint64_t grow = align_up(bytes < HEAP_GROW_MIN ? HEAP_GROW_MIN : bytes, PAGE_SIZE);
    if (heap_end - HEAP_BASE + grow > HEAP_MAX_SIZE)
        return 0;

    uint64_t old_end = heap_end;
    for (uint64_t off = 0; off < grow; off += PAGE_SIZE) {
        uint64_t phys = pmm_alloc_page();
        if (!phys)
            break;      /* out of memory: the heap just grows less */
        if (vmm_map_page(heap_end, phys, PTE_WRITABLE | PTE_NX)) {
            pmm_free_page(phys);
            break;
        }
        heap_end += PAGE_SIZE;
    }
    uint64_t added = heap_end - old_end;
    if (!added)
        return 0;
    /* What was mapped becomes a free block even if it is less than asked
       for (it used to be lost): kmalloc searches again, and grows again,
       which then fails at once if nothing is left. */

    if (last_block && last_block->magic == HEAP_MAGIC_FREE) {
        /* The new memory directly follows a free block: just extend it. */
        last_block->size += added;
    } else {
        struct heap_block *b = (struct heap_block *)old_end;
        b->size = added - sizeof(struct heap_block);
        b->magic = HEAP_MAGIC_FREE;
        b->prev = last_block;
        b->next = NULL;
        if (last_block)
            last_block->next = b;
        else
            first_block = b;
        last_block = b;
    }
    return 1;
}

/* Cut block b after `size` payload bytes if the rest can hold another block. */
static void split_block(struct heap_block *b, uint64_t size)
{
    if (b->size < size + sizeof(struct heap_block) + HEAP_MIN_SPLIT)
        return;

    struct heap_block *rest = (struct heap_block *)((uint8_t *)payload_of(b) + size);
    rest->size = b->size - size - sizeof(struct heap_block);
    rest->magic = HEAP_MAGIC_FREE;
    rest->prev = b;
    rest->next = b->next;
    if (b->next)
        b->next->prev = rest;
    else
        last_block = rest;

    b->next = rest;
    b->size = size;
}

/* Absorb b->next into b (both must be free). */
static void merge_with_next(struct heap_block *b)
{
    struct heap_block *n = b->next;
    b->size += sizeof(struct heap_block) + n->size;
    b->next = n->next;
    if (n->next)
        n->next->prev = b;
    else
        last_block = b;
    n->magic = 0;   /* a stale pointer to n must not look like a valid block */
}

static void *kmalloc_unlocked(size_t size)
{
    if (size == 0 || size > HEAP_MAX_SIZE)
        return NULL;                    /* (a huge size would wrap align_up) */
    uint64_t need = align_up(size, HEAP_ALIGN);

    for (;;) {
        /* First fit: the first free block that is big enough. */
        for (struct heap_block *b = first_block; b; b = b->next) {
            if (b->magic == HEAP_MAGIC_FREE && b->size >= need) {
                split_block(b, need);
                b->magic = HEAP_MAGIC_USED;
                return payload_of(b);
            }
        }
        /* Nothing fits: map more memory and search again. */
        if (!heap_grow(need + sizeof(struct heap_block)))
            return NULL;
    }
}

void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    if (p)
        memset(p, 0, size);
    return p;
}

static void kfree_unlocked(void *ptr)
{
    if (!ptr)
        return;

    uint64_t addr = (uint64_t)ptr;
    if (addr < HEAP_BASE + sizeof(struct heap_block) || addr >= heap_end ||
        (addr & (HEAP_ALIGN - 1)))
        panic("kfree: pointer is not from the kernel heap");

    struct heap_block *b = (struct heap_block *)ptr - 1;
    if (b->magic == HEAP_MAGIC_FREE)
        panic("kfree: double free");
    if (b->magic != HEAP_MAGIC_USED)
        panic("kfree: corrupted heap block or invalid pointer");

    /* Poison: code that keeps using freed memory reads 0xDDDD... and
       fails visibly instead of seeing plausible old data. */
    memset(ptr, HEAP_POISON, b->size);
    b->magic = HEAP_MAGIC_FREE;

    if (b->next && b->next->magic == HEAP_MAGIC_FREE)
        merge_with_next(b);
    if (b->prev && b->prev->magic == HEAP_MAGIC_FREE)
        merge_with_next(b->prev);
}

/* The block list is shared by all tasks: a task switch halfway through a
   split or merge would leave it broken for the next task to trip over. */
void *kmalloc(size_t size)
{
    uint64_t flags = irq_save();
    void *p = kmalloc_unlocked(size);
    irq_restore(flags);
    return p;
}

void kfree(void *ptr)
{
    uint64_t flags = irq_save();
    kfree_unlocked(ptr);
    irq_restore(flags);
}

struct kheap_stats kheap_get_stats(void)
{
    struct kheap_stats s = { .heap_bytes = heap_end - HEAP_BASE };
    for (struct heap_block *b = first_block; b; b = b->next) {
        if (b->magic == HEAP_MAGIC_USED)
            s.used_bytes += b->size;
        else
            s.free_bytes += b->size;
        s.blocks++;
    }
    return s;
}
