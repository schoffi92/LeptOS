#include "pmm.h"
#include "vmm.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "heap.h"

/*
 * Bitmap allocator: one bit per 4 KiB page, 1 = used, 0 = free.
 *
 * The bitmap covers every page up to the end of the highest usable range
 * the firmware reports (1 bit per page: 32 KiB per GiB of address space).
 * It is not in .bss: pmm_init puts it in usable RAM below 4 GiB, where
 * start.asm's identity map reaches it, and reaches it through phys_to_virt
 * from then on (the direct map, once vmm_init has switched).
 *
 * Three zones, by what can reach them:
 *   ISA    below 16 MiB: the old ISA DMA controller (Sound Blaster 16);
 *   DMA32  16 MiB to 4 GiB: devices that take only 32-bit addresses, and
 *          the page tables vmm_init builds while only start.asm's identity
 *          map exists;
 *   high   4 GiB and up: everything else.
 * Ordinary pages come from the highest zone that has one, so the lower
 * zones are left for those who need them. DMA buffers (pmm_alloc_dma) stay
 * below 4 GiB: a driver may give their address to a 32-bit device.
 */
#define LOW_MEMORY_END (1ull << 20)     /* BIOS data, VGA memory, ROMs */
#define ISA_END        (16ull << 20)
#define DMA32_END      (4ull << 30)

#define ISA_WORDS   (ISA_END / PAGE_SIZE / 64)
#define DMA32_WORDS (DMA32_END / PAGE_SIZE / 64)

static uint64_t bitmap_phys;            /* where the bitmap is */
static uint64_t bitmap_words;           /* its size, in 64-bit words */
static uint64_t max_phys;               /* the end of what it covers */
static uint64_t usable_pages;           /* pages GRUB reported as usable */
static uint64_t free_pages;             /* pages currently free */
static uint64_t search_words;           /* words that can contain free pages */
static uint64_t next_high, next_dma32;  /* where the next search starts, per zone */
static int high_allowed;                /* vmm_init is done: pages above 4 GiB may go out */

/* The usable RAM ranges (for the direct map), below and above 4 GiB. */
#define RANGES_MAX 64
static struct { uint64_t start, end; } ranges[RANGES_MAX];
static int nranges;

/* Linker script symbols: the physical memory the kernel image occupies
   (including the .boot section), as linked: add kernel_phys_offset. */
extern char kernel_phys_start[], kernel_phys_end[];

static inline uint64_t *bitmap(void)
{
    return phys_to_virt(bitmap_phys);
}

static inline int page_is_used(uint64_t page)
{
    return (bitmap()[page / 64] >> (page % 64)) & 1;
}

static void page_set_used(uint64_t page)
{
    if (!page_is_used(page)) {
        bitmap()[page / 64] |= 1ull << (page % 64);
        free_pages--;
    }
}

static void page_set_free(uint64_t page)
{
    if (page_is_used(page)) {
        bitmap()[page / 64] &= ~(1ull << (page % 64));
        free_pages++;
    }
}

/* Free only whole pages inside [start, end): round inward. */
static uint64_t free_range(uint64_t start, uint64_t end)
{
    if (end > max_phys)
        end = max_phys;
    uint64_t first = (start + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t last = end / PAGE_SIZE;            /* exclusive */
    uint64_t count = 0;

    for (uint64_t p = first; p < last; p++) {
        if (page_is_used(p))
            count++;
        page_set_free(p);
    }
    if (last > first && (last + 63) / 64 > search_words)
        search_words = (last + 63) / 64;
    return count;
}

/* Reserve every page touched by [start, end): round outward. */
static void reserve_range(uint64_t start, uint64_t end)
{
    if (end > max_phys)
        end = max_phys;
    for (uint64_t p = start / PAGE_SIZE; p < (end + PAGE_SIZE - 1) / PAGE_SIZE; p++)
        page_set_used(p);
}

/* What must not be overwritten while the bitmap is being placed: the low
   1 MiB, the kernel, the boot information, the modules. */
static int overlaps_boot_data(const struct mb2_info *mbi, uint64_t start, uint64_t end)
{
    uint64_t image_start = (uint64_t)kernel_phys_start + kernel_phys_offset;
    uint64_t image_end = (uint64_t)kernel_phys_end + kernel_phys_offset;
    if (start < LOW_MEMORY_END)
        return 1;
    if (start < image_end && end > image_start)
        return 1;
    if (start < (uint64_t)mbi + mbi->total_size && end > (uint64_t)mbi)
        return 1;
    mb2_for_each_tag(tag, mbi) {
        if (tag->type == MB2_TAG_MODULE) {
            const struct mb2_tag_module *m = (const void *)tag;
            if (start < m->mod_end && end > m->mod_start)
                return 1;
        }
    }
    return 0;
}

/* A place for `bytes` of bitmap: page aligned, in usable RAM below 4 GiB,
   clear of the boot data. Tried at the start of each usable range and
   just after each piece of boot data. 0 if there is none. */
static uint64_t place_bitmap(const struct mb2_info *mbi, uint64_t bytes)
{
    uint64_t candidates[2 + RANGES_MAX + 64];
    int n = 0;
    candidates[n++] = (uint64_t)kernel_phys_end + kernel_phys_offset;
    candidates[n++] = (uint64_t)mbi + mbi->total_size;
    for (int i = 0; i < nranges; i++)
        candidates[n++] = ranges[i].start;
    mb2_for_each_tag(tag, mbi) {
        if (tag->type == MB2_TAG_MODULE && n < (int)(sizeof candidates / sizeof candidates[0])) {
            const struct mb2_tag_module *m = (const void *)tag;
            candidates[n++] = m->mod_end;
        }
    }
    for (int c = 0; c < n; c++) {
        uint64_t start = (candidates[c] + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        uint64_t end = start + bytes;
        if (end > DMA32_END || overlaps_boot_data(mbi, start, end))
            continue;
        for (int i = 0; i < nranges; i++)
            if (start >= ranges[i].start && end <= ranges[i].end)
                return start;
    }
    return 0;
}

void pmm_init(const struct mb2_info *mbi)
{
    /* 1. The usable ranges, and how far up they go. */
    mb2_for_each_tag(tag, mbi) {
        if (tag->type != MB2_TAG_MMAP)
            continue;
        const struct mb2_tag_mmap *mmap = (const void *)tag;
        mb2_for_each_mmap_entry(e, mmap) {
            if (e->type != MB2_MMAP_USABLE || e->len == 0)
                continue;
            if (nranges == RANGES_MAX) {
                kprintf("PMM: more than %d usable ranges; the rest is not used\n", RANGES_MAX);
                break;
            }
            ranges[nranges].start = e->addr;
            ranges[nranges].end = e->addr + e->len;
            if (ranges[nranges].end > max_phys)
                max_phys = ranges[nranges].end;
            nranges++;
        }
    }
    if (nranges == 0)
        panic("pmm: no usable memory in the Multiboot2 memory map");
    max_phys &= ~(PAGE_SIZE - 1);

    /* 2. The bitmap: every page starts used, so memory the map does not
          mention (holes, device memory) is never handed out. */
    bitmap_words = (max_phys / PAGE_SIZE + 63) / 64;
    uint64_t bytes = (bitmap_words * 8 + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    bitmap_phys = place_bitmap(mbi, bytes);
    if (!bitmap_phys)
        panic("pmm: no room below 4 GiB for the page bitmap");
    for (uint64_t i = 0; i < bitmap_words; i++)
        bitmap()[i] = ~0ull;
    free_pages = 0;

    /* 3. Free what the firmware says is usable RAM. */
    for (int i = 0; i < nranges; i++)
        usable_pages += free_range(ranges[i].start, ranges[i].end);

    /* 4. Take back what is already in use inside usable RAM. */
    uint64_t image_start = (uint64_t)kernel_phys_start + kernel_phys_offset;
    uint64_t image_end = (uint64_t)kernel_phys_end + kernel_phys_offset;
    reserve_range(0, LOW_MEMORY_END);
    reserve_range(image_start, image_end);
    reserve_range((uint64_t)mbi, (uint64_t)mbi + mbi->total_size);
    reserve_range(bitmap_phys, bitmap_phys + bytes);
    mb2_for_each_tag(tag, mbi) {
        if (tag->type == MB2_TAG_MODULE) {
            const struct mb2_tag_module *m = (const void *)tag;
            reserve_range(m->mod_start, m->mod_end);
        }
    }
    next_high = DMA32_WORDS;
    next_dma32 = ISA_WORDS;

    uint64_t high = 0;
    for (int i = 0; i < nranges; i++)
        if (ranges[i].end > DMA32_END)
            high += ranges[i].end - (ranges[i].start > DMA32_END ? ranges[i].start : DMA32_END);
    kprintf("PMM: %lu MiB usable (%lu MiB above 4 GiB), %lu MiB free (kernel at physical %lx-%lx%s)\n",
            usable_pages * PAGE_SIZE >> 20, high >> 20, free_pages * PAGE_SIZE >> 20,
            image_start, image_end, kernel_phys_offset ? ", moved by the boot loader" : "");
}

int pmm_claim(uint64_t phys, uint64_t pages)
{
    uint64_t first = phys / PAGE_SIZE;
    if (phys % PAGE_SIZE || (first + pages) * PAGE_SIZE > max_phys)
        return -1;
    for (uint64_t p = first; p < first + pages; p++)
        if (page_is_used(p))
            return -1;
    for (uint64_t p = first; p < first + pages; p++)
        page_set_used(p);
    return 0;
}

void pmm_allow_high(void)
{
    high_allowed = 1;
}

int pmm_range(int i, uint64_t *start, uint64_t *end)
{
    if (i < 0 || i >= nranges)
        return 0;
    *start = ranges[i].start;
    *end = ranges[i].end;
    return 1;
}

int pmm_is_ram(uint64_t phys)
{
    for (int i = 0; i < nranges; i++)
        if (phys >= ranges[i].start && phys < ranges[i].end)
            return 1;
    return 0;
}

/* Scan bitmap words [from, to) starting at `start`, wrapping inside the
   range. Returns the page number, or -1 if all are used. */
static int64_t scan_words(uint64_t from, uint64_t to, uint64_t start)
{
    if (to > search_words)
        to = search_words;
    if (from >= to)
        return -1;
    if (start < from || start >= to)
        start = from;
    uint64_t *bm = bitmap();
    /* Scan 64 pages at a time: a word of all ones is completely used. */
    for (uint64_t i = 0; i < to - from; i++) {
        uint64_t w = from + (start - from + i) % (to - from);
        if (bm[w] != ~0ull) {
            /* Count trailing zeros of the inverted word = index of the
               first 0 bit (one tzcnt/bsf instruction). */
            return (int64_t)(w * 64 + (uint64_t)__builtin_ctzll(~bm[w]));
        }
    }
    return -1;
}

static uint64_t alloc_page_unlocked(void)
{
    if (free_pages == 0)
        return 0;

    int64_t page = -1;
    if (high_allowed) {
        page = scan_words(DMA32_WORDS, search_words, next_high);   /* high zone first */
        if (page >= 0)
            next_high = (uint64_t)page / 64;
    }
    if (page < 0) {
        page = scan_words(ISA_WORDS, DMA32_WORDS, next_dma32);     /* then DMA32 */
        if (page >= 0)
            next_dma32 = (uint64_t)page / 64;
    }
    if (page < 0)
        page = scan_words(0, ISA_WORDS, 0);                        /* then the ISA zone */
    if (page < 0)
        return 0;
    page_set_used((uint64_t)page);
    return (uint64_t)page * PAGE_SIZE;
}

/*
 * Shared pages (copy-on-write after fork): how many *more* address spaces
 * use a page, besides the first. Almost every page has one user, so the
 * counts live in a two-level table filled in on demand: a directory (from
 * the kernel heap, at the first share) with one entry per 2048 pages, each
 * pointing at a page of 2048 16-bit counts, allocated the first time one
 * of its pages is shared. Memory that is never shared costs nothing. The
 * count pages are never given back: they are few (one per 8 MiB of RAM
 * that ever was shared).
 */
#define SHARE_PER_LEAF (PAGE_SIZE / sizeof(uint16_t))   /* 2048 */
#define SHARE_MAX      0xFFFF

static uint16_t **share_dir;
static uint64_t share_dir_len;

/* The count of page `page`; NULL when it has none (one user). */
static uint16_t *share_count(uint64_t page)
{
    if (!share_dir || page / SHARE_PER_LEAF >= share_dir_len)
        return NULL;
    uint16_t *leaf = share_dir[page / SHARE_PER_LEAF];
    return leaf ? &leaf[page % SHARE_PER_LEAF] : NULL;
}

static void free_page_unlocked(uint64_t phys_addr)
{
    if (phys_addr & (PAGE_SIZE - 1))
        panic("pmm_free_page: address is not page-aligned");
    if (phys_addr < LOW_MEMORY_END || phys_addr >= max_phys)
        panic("pmm_free_page: address outside allocatable memory");

    uint64_t page = phys_addr / PAGE_SIZE;
    if (!page_is_used(page))
        panic("pmm_free_page: double free");
    uint16_t *shared = share_count(page);
    if (shared && *shared) {
        (*shared)--;                    /* someone else still uses it */
        return;
    }

    page_set_free(page);
    /* Reuse low addresses of each zone first. */
    uint64_t w = page / 64;
    if (w >= DMA32_WORDS) {
        if (w < next_high)
            next_high = w;
    } else if (w >= ISA_WORDS && w < next_dma32)
        next_dma32 = w;
}

/* The bitmap is shared by all tasks: a task switch in the middle of a
   search could hand the same page to two tasks. */
uint64_t pmm_alloc_page(void)
{
    uint64_t flags = irq_save();
    uint64_t page = alloc_page_unlocked();
    irq_restore(flags);
    return page;
}

void pmm_free_page(uint64_t phys_addr)
{
    uint64_t flags = irq_save();
    free_page_unlocked(phys_addr);
    irq_restore(flags);
}

int pmm_share_page(uint64_t phys_addr)
{
    uint64_t page = phys_addr / PAGE_SIZE;
    if (phys_addr >= max_phys)
        return -1;
    if (!share_dir) {                   /* the first fork: the directory */
        uint64_t len = (max_phys / PAGE_SIZE + SHARE_PER_LEAF - 1) / SHARE_PER_LEAF;
        uint16_t **dir = kzalloc(len * sizeof(*dir));
        if (!dir)
            return -1;
        uint64_t flags = irq_save();
        if (share_dir)
            kfree(dir);                 /* (someone was quicker) */
        else
            share_dir = dir, share_dir_len = len;
        irq_restore(flags);
    }
    uint16_t **slot = &share_dir[page / SHARE_PER_LEAF];
    if (!*slot) {
        uint64_t leaf = pmm_alloc_page();
        if (!leaf)
            return -1;
        memset(phys_to_virt(leaf), 0, PAGE_SIZE);
        uint64_t flags = irq_save();
        if (*slot)
            free_page_unlocked(leaf);
        else
            *slot = phys_to_virt(leaf);
        irq_restore(flags);
    }
    uint64_t flags = irq_save();
    uint16_t *count = &(*slot)[page % SHARE_PER_LEAF];
    int ok = page_is_used(page) && *count < SHARE_MAX;
    if (ok)
        (*count)++;
    irq_restore(flags);
    return ok ? 0 : -1;
}

uint64_t pmm_page_refs(uint64_t phys_addr)
{
    uint64_t flags = irq_save();
    uint16_t *count = share_count(phys_addr / PAGE_SIZE);
    uint64_t refs = 1 + (count ? *count : 0);
    irq_restore(flags);
    return refs;
}

/* A run of `pages` physically-contiguous free pages, returned as the physical
   address of the first (0 if no such run is free). For DMA: a device walks
   physical memory itself, with no page tables to stitch scattered frames
   together. Free the run one page at a time with pmm_free_page. */
static uint64_t contig_search(uint64_t first_page, uint64_t pages, uint64_t below,
                              uint64_t boundary);

uint64_t pmm_alloc_dma(uint64_t pages)
{
    /* Below 4 GiB, and above the ISA zone first. */
    uint64_t phys = contig_search(ISA_END / PAGE_SIZE, pages, DMA32_END, 0);
    return phys ? phys : contig_search(LOW_MEMORY_END / PAGE_SIZE, pages, DMA32_END, 0);
}

uint64_t pmm_alloc_contig_within(uint64_t pages, uint64_t below, uint64_t boundary)
{
    return contig_search(LOW_MEMORY_END / PAGE_SIZE, pages, below, boundary);
}

static uint64_t contig_search(uint64_t first_page, uint64_t pages, uint64_t below,
                              uint64_t boundary)
{
    if (pages == 0)
        return 0;
    uint64_t flags = irq_save();
    if (free_pages < pages) {
        irq_restore(flags);
        return 0;
    }
    uint64_t total = search_words * 64;
    if (below && below / PAGE_SIZE < total)
        total = below / PAGE_SIZE;
    uint64_t block = boundary / PAGE_SIZE;      /* pages per aligned block (0 = no rule) */
    uint64_t run = 0, start = 0;
    for (uint64_t pg = first_page; pg < total; pg++) {
        if (page_is_used(pg)) {
            run = 0;
            continue;
        }
        if (block && run > 0 && pg % block == 0)
            run = 0;                /* a run may not cross into the next block */
        if (run == 0)
            start = pg;
        if (++run == pages) {
            for (uint64_t i = 0; i < pages; i++)
                page_set_used(start + i);
            irq_restore(flags);
            return start * PAGE_SIZE;
        }
    }
    irq_restore(flags);
    return 0;
}

uint64_t pmm_free_page_count(void)
{
    return free_pages;
}

uint64_t pmm_usable_page_count(void)
{
    return usable_pages;
}
