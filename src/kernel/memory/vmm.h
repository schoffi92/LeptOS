#pragma once

#include <stdint.h>

/* Virtual memory manager: the kernel's 4-level page tables. */

/* Page table entry bits (Intel SDM Vol. 3A, 4.5) */
#define PTE_PRESENT  ((uint64_t)1 << 0)
#define PTE_WRITABLE ((uint64_t)1 << 1)
#define PTE_USER     ((uint64_t)1 << 2)
#define PTE_PWT      ((uint64_t)1 << 3)    /* write-through caching */
#define PTE_PCD      ((uint64_t)1 << 4)    /* cache disable (for MMIO) */
#define PTE_HUGE     ((uint64_t)1 << 7)    /* in a PD entry: 2 MiB page */
/* Bits 9..11 are ignored by the CPU and free for the OS. We use bit 9 for
   "this page is not owned by the address space" (a GRUB module or device
   memory granted to a driver): destroying the address space must not
   hand such a page back to the PMM. */
#define PTE_NOT_OWNED ((uint64_t)1 << 9)
/* Bit 10: copy-on-write. The program may write to this page, but the page
   is shared with another address space (fork), so it is mapped read-only:
   the first write faults, and vmm_cow_fault gives the writer its own copy
   (or, if nobody else uses the page any more, simply lets it write). */
#define PTE_COW      ((uint64_t)1 << 10)
#define PTE_NX       ((uint64_t)1 << 63)   /* no-execute (needs EFER.NXE) */
#define PTE_ADDR_MASK ((uint64_t)0x000FFFFFFFFFF000)

/* Physical memory is mapped here (the "direct map"): everything below
   4 GiB (RAM and device memory alike, as start.asm's identity map did),
   and the RAM above it (the PMM's usable ranges, not device memory). */
#define DIRECT_MAP_BASE ((uint64_t)0xFFFF800000000000)
#define DIRECT_MAP_LOW  ((uint64_t)4 << 30)

/* Is phys in the direct map? */
int vmm_in_direct_map(uint64_t phys);

/* A boot framebuffer above 4 GiB (beyond the direct map) is mapped here,
   write-combining, once the kernel's page tables are in place. */
#define FB_MAP_BASE ((uint64_t)0xFFFFA00000000000)

/* The kernel image runs at KERNEL_VMA + its link address (linker.ld);
   GRUB may have loaded it kernel_phys_offset bytes higher than linked
   (asm/start.asm: a multiple of 2 MiB, usually 0). */
#define KERNEL_VMA ((uint64_t)0xFFFFFFFF80000000)
extern uint64_t kernel_phys_offset;

/* The physical address of something in the kernel image (code, data). */
static inline uint64_t kernel_image_phys(uint64_t virt)
{
    return virt - KERNEL_VMA + kernel_phys_offset;
}

#define VMM_NOT_MAPPED (~(uint64_t)0)

/* The lower half of the address space (canonical addresses below this) is
   where user programs live; the upper half belongs to the kernel. */
/* The last page of the lower half is never mapped. A system call in its last
   two bytes would return to 0x800000000000, not an address at all to the
   processor, and iretq then faults in the kernel. */
#define USER_SPACE_END ((uint64_t)0x00007FFFFFFFF000)

/* 0 until vmm_init switches page tables (start.asm's identity map is in use),
   DIRECT_MAP_BASE afterwards. */
extern uint64_t vmm_phys_offset;

/* Turn a physical address into a pointer the kernel can dereference. */
static inline void *phys_to_virt(uint64_t phys)
{
    return (void *)(phys + vmm_phys_offset);
}

void vmm_init(void);
int vmm_nx_enabled(void);
/* Another core: the per-core settings vmm_init made on CPU 0 (smp.c). */
void vmm_cpu_init(void);

/* The page flags for video memory (a framebuffer, a graphics card's
   prefetchable BAR): write-combining, if the CPU has PAT (vmm_init points
   PAT entry 1, chosen by PWT, at WC); otherwise none, i.e. write-back. WC
   lets writes go out in bursts without being cached: cached writes to a
   framebuffer can sit in the cache and reach the screen late. */
uint64_t vmm_wc_flags(void);

/* Kernel mappings. They live in the shared kernel half, so they are visible
   in every address space. */
int vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags);   /* -1: out of memory */
void vmm_unmap_page(uint64_t virt);
uint64_t vmm_translate(uint64_t virt);   /* VMM_NOT_MAPPED if not mapped */

/* Device registers the kernel itself touches (the local APIC, a device's
   MSI-X table): mapped cache-disabled at KMMIO_BASE and up, for good. It
   shares FB_MAP_BASE's PML4 slot, which exists before the first process is
   made, so every address space sees these pages. Returns the address of
   `phys` (need not be page-aligned), or 0 when the area is used up. */
#define KMMIO_BASE ((uint64_t)0xFFFFA04000000000)
#define KMMIO_SIZE ((uint64_t)1 << 30)
void *vmm_map_mmio(uint64_t phys, uint64_t size);

/* Address spaces, identified by the physical address of their PML4 (the
   value that goes into CR3). */
uint64_t vmm_kernel_address_space(void);
uint64_t vmm_create_address_space(void);          /* empty lower half */
void vmm_destroy_address_space(uint64_t pml4);    /* frees the lower half */
void vmm_switch_address_space(uint64_t pml4);

/* After changing many entries of pml4 at once (fork's copy-on-write): every
   processor that has it loaded drops all its cached translations. */
void vmm_flush_all(uint64_t pml4);
/* 0, or -1 when a page table was needed and there was no memory for it
   (then nothing changed). */
int vmm_map_page_in(uint64_t pml4, uint64_t virt, uint64_t phys, uint64_t flags);
uint64_t vmm_translate_in(uint64_t pml4, uint64_t virt);
/* Remove one page; returns the old page table entry (0 if none). */
uint64_t vmm_unmap_page_in(uint64_t pml4, uint64_t virt);
/* The first page in [virt, end) that is mapped; end if none is. Skips empty
   tables, so a large empty range costs little. */
uint64_t vmm_next_present(uint64_t pml4, uint64_t virt, uint64_t end);
/* The raw page table entry for virt (0 if none), and a way to replace its
   permission bits (PTE_USER, PTE_WRITABLE, PTE_NX) keeping the page and other bits.
   Writable on a page that is shared (copy-on-write) becomes PTE_COW. */
uint64_t vmm_entry_in(uint64_t pml4, uint64_t virt);

/* As vmm_unmap_page_in and vmm_set_access_in, but the processors may still
   use the old entry: for many pages at once. The caller calls vmm_flush_all
   after them, before it frees a page or lets go of the kernel lock. */
uint64_t vmm_unmap_quiet(uint64_t pml4, uint64_t virt);
/* After unmapping [start, end) of a user address space: page tables that are
   empty now are freed. A program that maps and unmaps for days, each time at
   new addresses (usermem_find_range), would otherwise keep 4 KiB of them for
   every 2 MiB it went over: the display server, for every window there was. */
void vmm_trim_tables(uint64_t pml4, uint64_t start, uint64_t end);
void vmm_set_access_quiet(uint64_t pml4, uint64_t virt, uint64_t writable_nx);
void vmm_set_access_in(uint64_t pml4, uint64_t virt, uint64_t writable_nx);

/* fork: a new address space with the same user pages. Pages the space owns
   are shared, copy-on-write where they are writable (in both spaces: flush
   the TLB of `pml4` afterwards if it is loaded); pages it does not own
   (PTE_NOT_OWNED: shared memory) are simply mapped again. 0 when memory
   ran out (then nothing is left over, but some of `pml4`'s pages may have
   become copy-on-write: harmless, the first write makes them writable). */
uint64_t vmm_clone_address_space(uint64_t pml4);

/* A write reached a page of `pml4` at `virt`: if it is a copy-on-write
   page, make it the writer's own and writable. 1 when it was one and is
   writable now; 0 when it is not copy-on-write (a real fault) or there was
   no memory for the copy. Interrupts must be off. */
int vmm_cow_fault(uint64_t pml4, uint64_t virt);

/* May user code read (or write) every byte of [addr, addr + len) in the
   current address space? System calls must check every pointer they get
   from a program. */
int vmm_user_range_ok_nogrow(uint64_t addr, uint64_t len, int write);   /* as it is now */
int vmm_user_range_ok(uint64_t addr, uint64_t len, int write);
