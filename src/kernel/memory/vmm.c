#include "vmm.h"
#include "pmm.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../hardware/smp.h"
#include "../process/process.h"
#include "../process/vmarea.h"

/*
 * x86-64 4-level paging: a virtual address is split into
 *
 *   bits 47..39  PML4 index  (each entry covers 512 GiB)
 *   bits 38..30  PDPT index  (1 GiB)
 *   bits 29..21  PD index    (2 MiB)  <- a HUGE entry here maps 2 MiB directly
 *   bits 20..12  PT index    (4 KiB)
 *   bits 11..0   offset in the page
 *
 * Each table is one 4 KiB page of 512 64-bit entries. Bits 63..48 of the
 * address must copy bit 47 ("canonical" addresses), which is why the upper
 * half starts at 0xFFFF800000000000.
 *
 * Address spaces: every process has its own PML4. Entries 0..255 (the lower
 * half) are its own; entries 256..511 (the kernel half) are copied from the
 * kernel's PML4 and so point to the very same PDPTs. A kernel mapping made
 * anywhere below those PDPTs is therefore visible in every address space.
 */

#define KERNEL_HALF_FIRST 256   /* first PML4 entry of the kernel half */

uint64_t vmm_phys_offset;               /* see vmm.h */

static uint64_t kernel_pml4;            /* physical address of the kernel's PML4 */
static int nx_enabled;
static int pat_wc;                  /* PAT entry 1 is write-combining */

/* Section bounds from linker.ld (each is 4 KiB aligned). */
extern char text_start[], text_end[];
extern char rodata_start[], rodata_end[];
extern char data_start[], kernel_end[];
extern char boot_stack_guard[];         /* asm/start.asm */

static inline unsigned table_index(uint64_t virt, int level)
{
    /* level 4 = PML4, 3 = PDPT, 2 = PD, 1 = PT */
    return (virt >> (12 + 9 * (level - 1))) & 511;
}

static uint64_t *table_at(uint64_t entry)
{
    return phys_to_virt(entry & PTE_ADDR_MASK);
}

/*
 * A page for a new page table, zeroed; 0 when memory is gone. Running out
 * is not a kernel error: get_entry then gives NULL and vmm_map_page_in -1,
 * and the caller (mmap, shared memory, DMA, the stack, ELF loading, spawn)
 * undoes what it did and answers RAT_ENOSPC. Tables made on the way down
 * before that stay: empty, they are freed with the address space.
 */
static uint64_t new_table(void)
{
    uint64_t page = pmm_alloc_page();
    if (!page) {
        return 0;
        //panic("vmm: out of memory for page tables");
    }
    memset(phys_to_virt(page), 0, PAGE_SIZE);
    return page;
}

/*
 * Walk down from a PML4 to the table at target_level and return a pointer
 * to the entry for virt there. Missing tables are created when create is
 * set; otherwise the walk returns NULL.
 * Intermediate entries get PRESENT | WRITABLE and no NX: the CPU combines
 * the permissions of all levels, so the final entry decides.
 * The same goes for USER: ring 3 may only use a page if *every* level on
 * the way down allows it, so mapping a user page sets USER on the
 * intermediate entries too.
 */
static uint64_t *get_entry(uint64_t pml4, uint64_t virt, int target_level,
                           int create, int user)
{
    uint64_t *table = phys_to_virt(pml4);

    for (int level = 4; level > target_level; level--) {
        uint64_t *e = &table[table_index(virt, level)];
        if (!(*e & PTE_PRESENT)) {
            if (!create)
                return NULL;
            uint64_t new_table_result = new_table();
            if (new_table_result == 0)
                return NULL;
            *e = new_table_result | PTE_PRESENT | PTE_WRITABLE;
        }
        else if (*e & PTE_HUGE)
            panic("vmm: address is already covered by a huge page");
        if (user)
            *e |= PTE_USER;
        table = table_at(*e);
    }
    return &table[table_index(virt, target_level)];
}

static uint64_t fix_flags(uint64_t flags)
{
    /* Without EFER.NXE, bit 63 is reserved: setting it causes page faults. */
    return nx_enabled ? flags : flags & ~PTE_NX;
}

/* A changed or removed entry: this processor's TLB may hold the old one,
   and so may the others' that have this address space loaded (all of them,
   for the kernel half): smp_flush. invlpg on a space that is not loaded
   does nothing; loading CR3 flushes. */
static void flush_page(uint64_t pml4, uint64_t virt)
{
    invlpg(virt);
    smp_flush(pml4, virt);
}

void vmm_flush_all(uint64_t pml4)
{
    write_cr3(read_cr3());
    smp_flush(pml4, SMP_FLUSH_ALL);
}

int vmm_map_page_in(uint64_t pml4, uint64_t virt, uint64_t phys, uint64_t flags)
{
    uint64_t *e = get_entry(pml4, virt, 1, 1, (flags & PTE_USER) != 0);
    if (e == NULL)
        return -1;
    uint64_t old = *e;
    *e = (phys & PTE_ADDR_MASK) | fix_flags(flags) | PTE_PRESENT;
    if (old & PTE_PRESENT)
        flush_page(pml4, virt);     /* the CPUs may have cached the old entry */
    return 0;
}

int vmm_map_page(uint64_t virt, uint64_t phys, uint64_t flags)
{
    return vmm_map_page_in(kernel_pml4, virt, phys, flags);
}

static void map_2mib(uint64_t virt, uint64_t phys, uint64_t flags)
{
    uint64_t *e = get_entry(kernel_pml4, virt, 2, 1, 0);
    if (!e)
        panic("vmm: out of memory for the kernel's page tables");   /* at boot */
    *e = (phys & PTE_ADDR_MASK) | fix_flags(flags) | PTE_PRESENT | PTE_HUGE;
}

static void map_1gib(uint64_t virt, uint64_t phys, uint64_t flags)
{
    uint64_t *e = get_entry(kernel_pml4, virt, 3, 1, 0);
    if (!e)
        panic("vmm: out of memory for the kernel's page tables");   /* at boot */
    *e = (phys & PTE_ADDR_MASK) | fix_flags(flags) | PTE_PRESENT | PTE_HUGE;
}

/* The direct map of RAM above 4 GiB: [start, end), page aligned, with the
   biggest pages that fit (1 GiB if the CPU has them, then 2 MiB, then
   4 KiB at the ragged ends), so device memory next to it stays unmapped. */
static uint64_t direct_high_bytes;

static void map_direct_range(uint64_t start, uint64_t end, int gib_pages)
{
    const uint64_t flags = PTE_WRITABLE | PTE_NX;
    const uint64_t gib = 1ull << 30, mib2 = 2ull << 20;
    uint64_t p = start;
    while (p < end) {
        if (gib_pages && !(p & (gib - 1)) && end - p >= gib) {
            map_1gib(DIRECT_MAP_BASE + p, p, flags);
            p += gib;
        } else if (!(p & (mib2 - 1)) && end - p >= mib2) {
            map_2mib(DIRECT_MAP_BASE + p, p, flags);
            p += mib2;
        } else {
            if (vmm_map_page(DIRECT_MAP_BASE + p, p, flags))
                panic("vmm: out of memory for the kernel's page tables");   /* at boot */
            p += PAGE_SIZE;
        }
    }
    direct_high_bytes += end - start;
}

int vmm_in_direct_map(uint64_t phys)
{
    return phys < DIRECT_MAP_LOW || pmm_is_ram(phys);
}

void *vmm_map_mmio(uint64_t phys, uint64_t size)
{
    static uint64_t next = KMMIO_BASE;
    uint64_t first = phys & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t bytes = (phys + size - first + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if (!size || bytes > KMMIO_BASE + KMMIO_SIZE - next)
        return 0;
    uint64_t virt = next;
    for (uint64_t off = 0; off < bytes; off += PAGE_SIZE)
        if (vmm_map_page(virt + off, first + off, PTE_WRITABLE | PTE_NX | PTE_PCD))
            return 0;                   /* (the pages mapped so far stay unused) */
    next += bytes;
    return (void *)(virt + (phys - first));
}

void vmm_unmap_page(uint64_t virt)
{
    uint64_t *e = get_entry(kernel_pml4, virt, 1, 0, 0);
    if (!e)
        return;
    *e = 0;
    flush_page(kernel_pml4, virt);
}

uint64_t vmm_unmap_quiet(uint64_t pml4, uint64_t virt)
{
    uint64_t *e = get_entry(pml4, virt, 1, 0, 0);
    if (!e || !(*e & PTE_PRESENT))
        return 0;
    uint64_t old = *e;
    *e = 0;
    return old;
}

uint64_t vmm_unmap_page_in(uint64_t pml4, uint64_t virt)
{
    uint64_t old = vmm_unmap_quiet(pml4, virt);
    if (old)
        flush_page(pml4, virt);
    return old;
}

/* The tables of the lowest level only: one of the next covers 1 GiB. */
void vmm_trim_tables(uint64_t pml4, uint64_t start, uint64_t end)
{
    const uint64_t reach = (uint64_t)1 << 21;       /* what a table covers */
    uint64_t empty[64], at = 0, v = start & ~(reach - 1);
    if (end > USER_SPACE_END)
        panic("vmm: trimming the kernel's page tables");
    while (v < end) {
        unsigned n = 0;
        while (v < end && n < 64) {
            uint64_t *table = phys_to_virt(pml4), *e = NULL;
            int level = 4;
            for (; level >= 2; level--) {
                e = &table[table_index(v, level)];
                if (!(*e & PTE_PRESENT) || (*e & PTE_HUGE))
                    break;
                table = table_at(*e);
            }
            if (level >= 2) {                       /* no table here: past the hole */
                uint64_t span = (uint64_t)1 << (12 + 9 * (level - 1));
                v = (v & ~(span - 1)) + span;
                continue;
            }
            int i = 0;
            while (i < 512 && !table[i])
                i++;
            if (i == 512) {
                empty[n++] = *e & PTE_ADDR_MASK;
                *e = 0;
                at = v;
            }
            v += reach;
        }
        if (n == 0)
            return;
        /* The processors remember the way to a table as well. invlpg makes
           them forget all ways, whatever its address. Only then is it free. */
        if (n == 1)
            flush_page(pml4, at);
        else
            vmm_flush_all(pml4);
        while (n)
            pmm_free_page(empty[--n]);
    }
}

uint64_t vmm_next_present(uint64_t pml4, uint64_t virt, uint64_t end)
{
    while (virt < end) {
        uint64_t *table = phys_to_virt(pml4);
        int level = 4;
        uint64_t e = table[table_index(virt, level)];
        while ((e & PTE_PRESENT) && level > 1) {
            table = table_at(e);
            e = table[table_index(virt, --level)];
        }
        if (e & PTE_PRESENT)
            return virt;
        if (level == 1) {       /* the rest of this table, without walking down again */
            for (int i = table_index(virt, 1) + 1; i < 512; i++)
                if (table[i] & PTE_PRESENT) {
                    virt = (virt & ~(((uint64_t)1 << 21) - 1)) + ((uint64_t)i << 12);
                    return virt < end ? virt : end;
                }
            level = 2;          /* it is empty from here on */
        }
        uint64_t span = (uint64_t)1 << (12 + 9 * (level - 1));  /* nothing in all of this */
        virt = (virt & ~(span - 1)) + span;
    }
    return end;
}

uint64_t vmm_entry_in(uint64_t pml4, uint64_t virt)
{
    uint64_t *e = get_entry(pml4, virt, 1, 0, 0);
    return e ? *e : 0;
}

void vmm_set_access_quiet(uint64_t pml4, uint64_t virt, uint64_t writable_nx)
{
    uint64_t *e = get_entry(pml4, virt, 1, 0, 0);
    if (!e || !(*e & PTE_PRESENT))
        return;
    uint64_t access = PTE_USER | PTE_WRITABLE | PTE_COW | (vmm_nx_enabled() ? PTE_NX : 0);
    /* Writable, but shared with another address space: copy-on-write. */
    if ((writable_nx & PTE_WRITABLE) && !(*e & PTE_NOT_OWNED) &&
        ((*e & PTE_COW) || pmm_page_refs(*e & PTE_ADDR_MASK) > 1))
        writable_nx = (writable_nx & ~PTE_WRITABLE) | PTE_COW;
    else
        writable_nx &= ~PTE_COW;
    *e = (*e & ~access) | (writable_nx & access);
}

void vmm_set_access_in(uint64_t pml4, uint64_t virt, uint64_t writable_nx)
{
    vmm_set_access_quiet(pml4, virt, writable_nx);
    flush_page(pml4, virt);
}

/* ------------------------------------------------------------------------ */
/* fork: copy-on-write                                                      */
/* ------------------------------------------------------------------------ */

/* One page table entry of the parent, for the child: shared pages are
   mapped again as they are; owned ones get one more user, and writable
   ones turn copy-on-write in the parent too. A page whose count cannot
   grow is copied instead. 0, or -1 when memory ran out. */
static int clone_entry(uint64_t *parent, uint64_t *child)
{
    uint64_t e = *parent;
    if (e & PTE_NOT_OWNED) {
        *child = e;
        return 0;
    }
    uint64_t frame = e & PTE_ADDR_MASK;
    if (pmm_share_page(frame) == 0) {
        if (e & (PTE_WRITABLE | PTE_COW))
            e = (e & ~PTE_WRITABLE) | PTE_COW;
        *parent = *child = e;
        return 0;
    }
    uint64_t copy = pmm_alloc_page();
    if (!copy)
        return -1;
    memcpy(phys_to_virt(copy), phys_to_virt(frame), PAGE_SIZE);
    *child = (e & ~PTE_ADDR_MASK) | copy;
    return 0;
}

/* Copy table `src` (at `level`) of the parent into the new `dst`. */
static int clone_table(uint64_t *src, uint64_t *dst, int level, int first, int last)
{
    for (int i = first; i < last; i++) {
        uint64_t e = src[i];
        if (!(e & PTE_PRESENT))
            continue;
        if (level == 1) {
            if (clone_entry(&src[i], &dst[i]))
                return -1;
            continue;
        }
        if (e & PTE_HUGE)
            panic("vmm: a huge page in a user address space");
        uint64_t table = new_table();
        if (!table)
            return -1;
        dst[i] = table | (e & ~PTE_ADDR_MASK);
        if (clone_table(table_at(e), phys_to_virt(table), level - 1, 0, 512))
            return -1;
    }
    return 0;
}

uint64_t vmm_clone_address_space(uint64_t pml4)
{
    uint64_t child = vmm_create_address_space();
    if (!child)
        return 0;
    if (clone_table(phys_to_virt(pml4), phys_to_virt(child), 4, 0, KERNEL_HALF_FIRST)) {
        vmm_destroy_address_space(child);   /* gives back what it took */
        return 0;
    }
    return child;
}

/*
 * The copy-on-write fault: a write reached page `virt` of address space
 * `pml4`. It comes from three places: a page fault in a program (it wrote),
 * a page fault in the kernel (a system call wrote to the program's memory),
 * and the kernel's own checks before it writes to a program's memory
 * (vmm_user_range_ok, and ipc.c writing a reply into another process).
 * Interrupts are off, so nobody else changes the tables meanwhile.
 *
 * A present entry marked PTE_COW is a copy-on-write page; anything else
 * is a real fault (0). If nobody else uses the frame any more (the other
 * side wrote first, or ended), the entry just becomes writable again.
 * Otherwise the writer gets a copy: a new frame with the same bytes and
 * the entry's other bits (USER, NX, PRESENT), and this space's reference
 * to the old frame is given back. Out of memory: 0, and the program gets
 * its fault. The CPUs may still hold the old read-only entry: flushed,
 * and only then is the old frame given back.
 *
 * Two threads on two processors writing the page at once both fault; the
 * second finds the page writable already: nothing to do but try again (1).
 */
int vmm_cow_fault(uint64_t pml4, uint64_t virt)
{

    uint64_t* e = get_entry(pml4, virt, 1, 0, 0);
    const uint64_t done = PTE_PRESENT | PTE_WRITABLE | PTE_USER;
    if (e && (*e & done) == done) {
        invlpg(virt);
        return 1;
    }
    if (e == NULL || !(*e & PTE_PRESENT) || !(*e & PTE_COW)) {
        return 0;
    }

    uint64_t frame = *e & PTE_ADDR_MASK;
    if (frame == 0)
        return 0;

    if (pmm_page_refs(frame) == 1) {
        // reset PTE_COW flag
        *e = (*e & ~PTE_COW) |  PTE_WRITABLE;
    } else {
        uint64_t frame_copy = pmm_alloc_page();

        // Out of memory ?
        if (frame_copy == 0)
            return 0;

        memcpy(phys_to_virt(frame_copy), phys_to_virt(frame), PAGE_SIZE);
        *e = (*e & ~(PTE_ADDR_MASK | PTE_COW)) | frame_copy | PTE_WRITABLE;
        flush_page(pml4, virt);
        pmm_free_page(frame);
        return 1;
    }

    flush_page(pml4, virt);
    return 1;
}

uint64_t vmm_translate_in(uint64_t pml4, uint64_t virt)
{
    uint64_t *table = phys_to_virt(pml4);

    for (int level = 4; level >= 1; level--) {
        uint64_t e = table[table_index(virt, level)];
        if (!(e & PTE_PRESENT))
            return VMM_NOT_MAPPED;
        if (level == 1 || (e & PTE_HUGE)) {
            uint64_t offset_mask = ((uint64_t)1 << (12 + 9 * (level - 1))) - 1;
            return (e & PTE_ADDR_MASK & ~offset_mask) | (virt & offset_mask);
        }
        table = table_at(e);
    }
    return VMM_NOT_MAPPED;
}

uint64_t vmm_translate(uint64_t virt)
{
    return vmm_translate_in(kernel_pml4, virt);
}

/* ------------------------------------------------------------------------ */
/* Address spaces                                                           */
/* ------------------------------------------------------------------------ */

uint64_t vmm_kernel_address_space(void)
{
    return kernel_pml4;
}

uint64_t vmm_create_address_space(void)
{
    uint64_t pml4 = new_table();            /* lower half: empty */
    if (!pml4)
        return 0;                           /* out of memory */
    uint64_t *dst = phys_to_virt(pml4);
    uint64_t *src = phys_to_virt(kernel_pml4);

    /* Kernel half: share the kernel's PDPTs. */
    for (int i = KERNEL_HALF_FIRST; i < 512; i++)
        dst[i] = src[i];
    return pml4;
}

/* Free a table, everything below it, and (at the PT level) the pages
   themselves, except pages marked PTE_NOT_OWNED. */
static void free_table(uint64_t table_phys, int level)
{
    uint64_t *t = phys_to_virt(table_phys);
    for (int i = 0; i < 512; i++) {
        uint64_t e = t[i];
        if (!(e & PTE_PRESENT))
            continue;
        if (level == 1) {
            if (!(e & PTE_NOT_OWNED))
                pmm_free_page(e & PTE_ADDR_MASK);
        }
        else
            free_table(e & PTE_ADDR_MASK, level - 1);
    }
    pmm_free_page(table_phys);
}

void vmm_destroy_address_space(uint64_t pml4)
{
    if ((read_cr3() & PTE_ADDR_MASK) == pml4)
        panic("vmm: destroying the address space that is in use");

    uint64_t *t = phys_to_virt(pml4);
    for (int i = 0; i < KERNEL_HALF_FIRST; i++)     /* never the shared half */
        if (t[i] & PTE_PRESENT)
            free_table(t[i] & PTE_ADDR_MASK, 3);
    pmm_free_page(pml4);
}

void vmm_switch_address_space(uint64_t pml4)
{
    /* Loading CR3 flushes the TLB: skip it when nothing changes. Each
       processor notes which one it has (smp_flush asks only those). */
    this_cpu()->pml4 = pml4;
    if ((read_cr3() & PTE_ADDR_MASK) != pml4)
        write_cr3(pml4);
}

/* ------------------------------------------------------------------------ */
/* Checking user pointers                                                   */
/* ------------------------------------------------------------------------ */

/* Can ring 3 access this page in the current address space? Every level
   must be present and allow user access (and writing, if asked): exactly
   the check the CPU makes. */
static int user_page_ok(uint64_t virt, int write)
{
    uint64_t *table = phys_to_virt(read_cr3() & PTE_ADDR_MASK);

    for (int level = 4; level >= 1; level--) {
        uint64_t e = table[table_index(virt, level)];
        if (!(e & PTE_PRESENT) || !(e & PTE_USER))
            return 0;
        /* The kernel is about to write to a copy-on-write page: give the
           program its own copy first, as its own write would have. */
        if (write && level == 1 && (e & PTE_COW) && !(e & PTE_WRITABLE)) {
            uint64_t flags = irq_save();
            int ok = vmm_cow_fault(read_cr3() & PTE_ADDR_MASK, virt);
            irq_restore(flags);
            return ok;
        }
        if (write && !(e & PTE_WRITABLE))
            return 0;
        if (level == 1 || (e & PTE_HUGE))
            return 1;
        table = table_at(e);
    }
    return 0;
}

static int range_ok(uint64_t addr, uint64_t len, int write, int grow)
{
    if (len == 0)
        return 1;
    uint64_t end = addr + len;          /* exclusive */
    if (end < addr || end > USER_SPACE_END)
        return 0;                       /* wraps around, or reaches the kernel half */

    for (uint64_t page = addr & ~(PAGE_SIZE - 1); page < end; page += PAGE_SIZE)
        if (!user_page_ok(page, write) &&
            !(grow && (process_grow_stack(page) || area_fault(page, write)) &&
              user_page_ok(page, write)))
            return 0;
    return 1;
}

/* A buffer a system call was given may lie in a part of the stack, or of
   reserved address space, the program has not touched yet: it is made as
   a touch would. */
int vmm_user_range_ok(uint64_t addr, uint64_t len, int write)
{
    return range_ok(addr, len, write, 1);
}

int vmm_user_range_ok_nogrow(uint64_t addr, uint64_t len, int write)
{
    return range_ok(addr, len, write, 0);
}

/* ------------------------------------------------------------------------ */
/* Kernel page tables                                                       */
/* ------------------------------------------------------------------------ */

static void map_range(char *start, char *end, uint64_t flags)
{
    /* Higher-half address -> the physical page GRUB loaded it into. */
    for (uint64_t a = (uint64_t)start; a < (uint64_t)end; a += PAGE_SIZE)
        if (vmm_map_page(a, kernel_image_phys(a), flags))
            panic("vmm: out of memory for the kernel's page tables");   /* at boot */
}

uint64_t vmm_wc_flags(void)
{
    return pat_wc ? PTE_PWT : 0;
}

void vmm_init(void)
{
    /* NX support: CPUID leaf 0x80000001, EDX bit 20. */
    uint32_t a, b, c, d;
    cpuid(0x80000001, &a, &b, &c, &d);
    if (d & (1u << 20)) {
        wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_NXE);
        nx_enabled = 1;
    }

    /* PAT (CPUID 1, EDX bit 16): the power-on table is WB WT UC- UC, twice.
       Entry 1 (a page with PWT set, PCD and PAT clear) becomes WC; nothing
       else uses PWT. Caches are written back first, as Intel asks when the
       table changes. */
    cpuid(1, &a, &b, &c, &d);
    if (d & (1u << 16)) {
        uint64_t pat = rdmsr(MSR_PAT);
        pat = (pat & ~((uint64_t)0xFF << 8)) | ((uint64_t)0x01 << 8);   /* 1 = WC */
        __asm__ volatile("wbinvd" ::: "memory");
        wrmsr(MSR_PAT, pat);
        pat_wc = 1;
    }

    /* Tables are built while start.asm's identity map is still active, so
       vmm_phys_offset is 0 and physical addresses work as pointers. */
    kernel_pml4 = new_table();

    /* 0. Create every PDPT of the kernel half now (256 tables, 1 MiB).
          Address spaces copy these 256 PML4 entries when they are created;
          a PDPT added later would only exist in the kernel's own PML4,
          and kernel memory mapped under it would be missing everywhere else. */
    uint64_t *pml4 = phys_to_virt(kernel_pml4);
    for (int i = KERNEL_HALF_FIRST; i < 512; i++)
        pml4[i] = new_table() | PTE_PRESENT | PTE_WRITABLE;

    /* 1. Direct map: all physical memory below 4 GiB, read/write, never
          executable; then the RAM above it. The page tables come from
          below 4 GiB (pmm_allow_high is not called yet): only those can
          be written through start.asm's identity map. */
    for (uint64_t phys = 0; phys < DIRECT_MAP_LOW; phys += 2 << 20)
        map_2mib(DIRECT_MAP_BASE + phys, phys, PTE_WRITABLE | PTE_NX);
    cpuid(0x80000001, &a, &b, &c, &d);
    int gib_pages = (d >> 26) & 1;      /* 1 GiB pages (pdpe1gb) */
    uint64_t start, end;
    for (int i = 0; pmm_range(i, &start, &end); i++) {
        start = (start + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
        end &= ~(PAGE_SIZE - 1);
        if (start < DIRECT_MAP_LOW)
            start = DIRECT_MAP_LOW;
        if (end > start)
            map_direct_range(start, end, gib_pages);
    }

    /* 2. Kernel image at its higher-half link address, 4 KiB pages,
          per-section rights: code can run but not be written, data can be
          written but not run ("W^X"). The lower half stays completely
          empty: it is for user programs, and a null pointer dereference
          page-faults. (The .boot section is not mapped: it ran once.) */
    map_range(text_start, text_end, 0);                     /* r-x */
    map_range(rodata_start, rodata_end, PTE_NX);            /* r-- */
    map_range(data_start, kernel_end, PTE_WRITABLE | PTE_NX); /* rw- */

    /* The page below the boot stack (start.asm) stays unmapped: a stack
       overflow then hits a page fault instead of corrupting .bss. */
    vmm_unmap_page((uint64_t)boot_stack_guard);

    /* 3. Without CR0.WP, ring 0 ignores the writable bit entirely. */
    write_cr0(read_cr0() | CR0_WP);

    /* 4. Switch. The code running right now is in the kernel image, which
          is mapped at the same address in both tables, so execution simply
          continues. From here on physical memory is reached via the
          direct map. */
    write_cr3(kernel_pml4);
    this_cpu()->pml4 = kernel_pml4;
    vmm_phys_offset = DIRECT_MAP_BASE;

    /* 5. Every page of RAM can be reached now: the PMM may hand out the
          ones above 4 GiB. */
    pmm_allow_high();
    if (direct_high_bytes)
        kprintf("VMM: direct map: 4 GiB, and %lu MiB of RAM above it (%s pages)\n",
                direct_high_bytes >> 20, gib_pages ? "1 GiB" : "2 MiB");
}

void vmm_cpu_init(void)
{
    /* NX and WP came on in the trampoline (it had to: the kernel's pages
       use NX). PAT is per core: the same table as CPU 0's. */
    if (pat_wc) {
        uint64_t pat = rdmsr(MSR_PAT);
        pat = (pat & ~((uint64_t)0xFF << 8)) | ((uint64_t)0x01 << 8);
        __asm__ volatile("wbinvd" ::: "memory");
        wrmsr(MSR_PAT, pat);
    }
}

int vmm_nx_enabled(void)
{
    return nx_enabled;
}
