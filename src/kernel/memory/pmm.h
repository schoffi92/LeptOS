#pragma once

#include <stdint.h>
#include "../multiboot2.h"

/* Physical memory manager: hands out 4 KiB physical page frames. */

#define PAGE_SIZE ((uint64_t)4096)

/* Build the free-page bitmap from GRUB's memory map. */
void pmm_init(const struct mb2_info *mbi);

/* Returns the physical address of a free page, or 0 when memory is full.
   (0 is never a valid result: the first 1 MiB is always reserved.)
   The page content is NOT cleared. */
uint64_t pmm_alloc_page(void);

/* Return a page obtained from pmm_alloc_page. Panics on a double free.
   A shared page (pmm_share_page) only loses a reference: it is free once
   the last one is given back. */
void pmm_free_page(uint64_t phys_addr);

/* Copy-on-write (fork): one more address space uses this page. 0, or -1
   when the count cannot grow (no memory for the counts, or 65536 users):
   then the caller copies the page instead. */
int pmm_share_page(uint64_t phys_addr);

/* How many address spaces use the page: 1 for one that is not shared. */
uint64_t pmm_page_refs(uint64_t phys_addr);

/* Allocate `pages` physically-contiguous page frames for DMA, below 4 GiB
   (a device may take only 32-bit addresses). Returns the physical address
   of the first, or 0 if no contiguous run is free. Free each page with
   pmm_free_page. */
uint64_t pmm_alloc_dma(uint64_t pages);

/* Like pmm_alloc_contig, but the run must end below physical address
   `below` and stay inside one `boundary`-aligned block (0 = no such rule).
   For the ISA DMA controller: below 16 MiB, within one 64 KiB block. */
uint64_t pmm_alloc_contig_within(uint64_t pages, uint64_t below, uint64_t boundary);

/* vmm_init has built the direct map: pages above 4 GiB may be handed out
   (until then only start.asm's identity map, 0..4 GiB, reaches pages). */
void pmm_allow_high(void);

/* Take these pages out of circulation for good, if every one is free:
   0, else -1 (and nothing taken). For a fixed place (the crash record). */
int pmm_claim(uint64_t phys, uint64_t pages);

/* Usable RAM range i (from 0) as [start, end): 0 when there is no such
   range. For the direct map. */
int pmm_range(int i, uint64_t *start, uint64_t *end);

/* Is phys in usable RAM (so in the direct map)? */
int pmm_is_ram(uint64_t phys);

uint64_t pmm_free_page_count(void);
uint64_t pmm_usable_page_count(void);
