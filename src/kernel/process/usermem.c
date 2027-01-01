/*
 * Anonymous memory for user programs: mmap and munmap.
 *
 * This is all a C library's malloc needs from the kernel: zeroed,
 * read/write (never executable) pages at an address of the program's
 * choosing (sbrk keeps its heap contiguous that way) or of the kernel's.
 */

#include "process.h"
#include "sched.h"
#include "../kernel.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"
#include "shm.h"
#include "vmarea.h"

int usermem_range_ok(uint64_t addr, uint64_t size)
{
    return addr >= PAGE_SIZE && !(addr & (PAGE_SIZE - 1)) &&
           addr + size > addr && addr + size <= USER_SPACE_END;
}

/* Undo the first `pages` pages of a failed mmap. */
static void unmap_pages(struct process *self, uint64_t addr, uint64_t pages)
{
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t old = vmm_unmap_page_in(self->pml4, addr + i * PAGE_SIZE);
        if ((old & PTE_PRESENT) && !(old & PTE_NOT_OWNED))
            pmm_free_page(old & PTE_ADDR_MASK);
    }
}

void usermem_unmap_pages(struct process *p, uint64_t start, uint64_t end)
{
    if (end - start == PAGE_SIZE) {
        unmap_pages(p, start, 1);
        vmm_trim_tables(p->pml4, start, end);
        return;
    }
    /* Telling the other processors costs an interrupt and a wait each time:
       once for so many pages, and only then are they freed. */
    uint64_t old[64], v = start;
    do {
        unsigned n = 0;
        for (; n < 64 && (v = vmm_next_present(p->pml4, v, end)) < end; v += PAGE_SIZE)
            old[n++] = vmm_unmap_quiet(p->pml4, v);
        if (n == 0)
            break;
        vmm_flush_all(p->pml4);
        for (unsigned i = 0; i < n; i++)
            if (!(old[i] & PTE_NOT_OWNED))
                pmm_free_page(old[i] & PTE_ADDR_MASK);
    } while (v < end);
    vmm_trim_tables(p->pml4, start, end);
}

/* The kernel's choices stay below the area the stack may grow into, and a
   page more. */
#define MMAP_END (USER_STACK_TOP - USER_STACK_MAX - PAGE_SIZE)

/*
 * A program may map pages anywhere itself (mmap with an address), also
 * exactly at mmap_next. Mapping there anyway (vmm_map_page_in replaces an
 * entry without asking) lost the program's page for good -- nothing frees
 * a page no entry points to -- and a read-only shared page put over a
 * writable one made the kernel's own write to it fault. So: look first.
 *
 * Each page of the run and of the guard page after it must be free, and
 * not reserved (vmarea.c). On a taken page the search starts again just
 * past it: each step moves on by at least a page, and the end is MMAP_END,
 * so it always stops. Past the end it looks once more from the beginning:
 * a program that reserves terabytes and gives them back gets there.
 */
int64_t usermem_find_range(struct process *p, uint64_t size)
{
    uint64_t addr = p->mmap_next;
    int again = addr > RAT_MMAP_BASE;
    for (;;) {
        addr = area_find_gap(p, addr, size + PAGE_SIZE);
        uint64_t end = addr + size + PAGE_SIZE;
        if (end > MMAP_END) {
            if (!again)
                return RAT_ENOSPC;          /* no free run left below the stack */
            again = 0;
            addr = RAT_MMAP_BASE;
            continue;
        }
        uint64_t past = area_overlap_end(p, addr, end);
        if (!past) {
            uint64_t taken = vmm_next_present(p->pml4, addr, end);
            if (taken == end)
                return (int64_t)addr;       /* all free: here */
            past = taken + PAGE_SIZE;
        }
        addr = past;                        /* try again past what is there */
    }
}

/* Where `size` bytes go: at addr, or (0) where the kernel likes. */
static int64_t place(struct process *self, uint64_t addr, uint64_t size)
{
    /* The kernel's choice: one after another, with an unmapped page in
       between so running off the end of one region faults. */
    if (addr == 0)
        return usermem_find_range(self, size);
    if (!usermem_range_ok(addr, size))
        return RAT_EINVAL;
    /* Never replace something that is already there (code, stack, ...). */
    if (area_overlap_end(self, addr, addr + size) ||
        vmm_next_present(self->pml4, addr, addr + size) < addr + size)
        return RAT_EEXIST;
    return (int64_t)addr;
}

/* The next of the task's zeroed pages. Each holds the address of the one
   after it in its first bytes, until it is taken. */
static uint64_t take_zeroed(struct task *t)
{
    uint64_t phys = t->zeroed;
    uint64_t *page = phys_to_virt(phys);
    t->zeroed = page[0];
    page[0] = 0;
    return phys;
}

void usermem_free_zeroed(struct task *t)
{
    while (t->zeroed)
        pmm_free_page(take_zeroed(t));
}

/* Zeroing takes long (256 MiB: tens of milliseconds, with interrupts off),
   and sound does not wait: after so many pages the others get a turn. */
#define ZERO_PAGES 16

int64_t usermem_mmap(struct process *self, uint64_t addr, uint64_t len)
{
    if (len == 0 || len > RAT_MMAP_MAX)
        return RAT_EINVAL;
    uint64_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t size = pages * PAGE_SIZE;
    int64_t at = place(self, addr, size);
    if (at < 0)
        return at;

    /* First all the pages, zeroed: never leak old data. They hang on the
       task, so they are freed if it is ended in a pause. */
    struct task *me = task_current();
    for (uint64_t i = 0; i < pages; i++) {
        if (i && i % ZERO_PAGES == 0)
            sched_pause();
        uint64_t phys = me->kill ? 0 : pmm_alloc_page();
        if (!phys) {
            usermem_free_zeroed(me);
            return RAT_ENOSPC;
        }
        uint64_t *page = phys_to_virt(phys);
        memset(page, 0, PAGE_SIZE);
        page[0] = me->zeroed;
        me->zeroed = phys;
    }

    /* Then into the address space, without a pause. Another thread may have
       mapped something in the last one: look again. */
    if (pages > ZERO_PAGES)
        at = place(self, addr, size);
    if (at < 0) {
        usermem_free_zeroed(me);
        return at;
    }
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t phys = take_zeroed(me);
        if (vmm_map_page_in(self->pml4, (uint64_t)at + i * PAGE_SIZE, phys,
                            PTE_USER | PTE_WRITABLE | PTE_NX)) {
            pmm_free_page(phys);
            usermem_free_zeroed(me);
            unmap_pages(self, (uint64_t)at, i);
            return RAT_ENOSPC;
        }
    }
    if (addr == 0)
        self->mmap_next = (uint64_t)at + size + PAGE_SIZE;  /* only once it worked */
    return at;
}

/*
 * mprotect: the permissions of the caller's own pages. The dynamic loader
 * needs it: it copies a library's code into fresh (read/write) pages, fixes
 * up the addresses in it, and only then makes the code executable and
 * read-only.
 *
 * W^X: a page is never writable and executable at once, so a bug that lets
 * an attacker write into memory cannot put code there and run it.
 *
 * Only pages the process owns: shared memory is mapped with the rights its
 * owner granted (a read-only grant must stay read-only), and memory granted
 * to drivers (PTE_NOT_OWNED: device registers, boot modules) is the
 * kernel's to describe. All pages are checked before any is changed, so a
 * refused call changes nothing.
 */
int64_t usermem_mprotect(struct process *self, uint64_t addr, uint64_t len, uint64_t prot)
{
    /* prot 0 (no access) is SYS_VM's: here it used to be taken, and leave
       the pages readable. */
    if (len == 0 || prot == 0 || (prot & ~(uint64_t)(RAT_PROT_READ | RAT_PROT_WRITE | RAT_PROT_EXEC)))
        return RAT_EINVAL;
    if ((prot & RAT_PROT_WRITE) && (prot & RAT_PROT_EXEC))
        return RAT_EPERM;                       /* W^X */
    uint64_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!usermem_range_ok(addr, pages * PAGE_SIZE))
        return RAT_EINVAL;
    return usermem_protect(self, addr, pages * PAGE_SIZE, prot);
}

int64_t usermem_protect(struct process *self, uint64_t addr, uint64_t len, uint64_t prot)
{
    if (prot & ~(uint64_t)(RAT_PROT_READ | RAT_PROT_WRITE | RAT_PROT_EXEC))
        return RAT_EINVAL;
    if ((prot & RAT_PROT_WRITE) && (prot & RAT_PROT_EXEC))
        return RAT_EPERM;
    if (shm_overlaps(self, addr, len))
        return RAT_EPERM;
    return area_protect(self, addr, len, prot);
}

/* Physically-contiguous, cache-disabled memory for a driver to share with a
   device. Unlike mmap it also reports the physical address (which the device
   needs) and guarantees contiguity (a device walks physical memory with no
   page tables). The pages are owned by the process, so they are freed when it
   ends, or with munmap on the returned address. */
int64_t usermem_dma_alloc(struct process *self, uint64_t user_result)
{
    if (!self->is_driver)
        return RAT_EPERM;               /* only hardware drivers may do DMA */
    if (!vmm_user_range_ok(user_result, sizeof(struct rat_dma), 1))
        return RAT_EFAULT;

    struct rat_dma d;
    memcpy(&d, (void *)user_result, sizeof d);
    if (d.size == 0 || d.size > RAT_DMA_MAX)
        return RAT_EINVAL;
    uint64_t pages = (d.size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t size = pages * PAGE_SIZE;

    int64_t found = usermem_find_range(self, size);
    if (found < 0)
        return found;
    uint64_t addr = (uint64_t)found;

    uint64_t phys = (d.flags & RAT_DMA_ISA)
                  ? pmm_alloc_contig_within(pages, 16ull << 20, 64ull << 10)
                  : pmm_alloc_dma(pages);
    if (!phys)
        return RAT_ENOSPC;              /* no contiguous run that large */

    for (uint64_t i = 0; i < pages; i++)
        memset(phys_to_virt(phys + i * PAGE_SIZE), 0, PAGE_SIZE);  /* never old data */
    for (uint64_t i = 0; i < pages; i++)
        if (vmm_map_page_in(self->pml4, addr + i * PAGE_SIZE, phys + i * PAGE_SIZE,
                            PTE_USER | PTE_WRITABLE | PTE_NX | PTE_PCD)) {
            unmap_pages(self, addr, i);             /* frees those pages... */
            for (uint64_t j = i; j < pages; j++)    /* ...and these the rest */
                pmm_free_page(phys + j * PAGE_SIZE);
            return RAT_ENOSPC;
        }
    self->mmap_next = addr + size + PAGE_SIZE;  /* gap before the next region */

    d.size = size;
    d.vaddr = addr;
    d.paddr = phys;
    memcpy((void *)user_result, &d, sizeof d);
    return 0;
}

int64_t usermem_munmap(struct process *self, uint64_t addr, uint64_t len)
{
    if (len == 0)
        return RAT_EINVAL;
    uint64_t pages = (len + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!usermem_range_ok(addr, pages * PAGE_SIZE))
        return RAT_EINVAL;
    /* Shared memory counts its mappings: it must go through shm_unmap. */
    if (shm_overlaps(self, addr, pages * PAGE_SIZE))
        return RAT_EINVAL;
    /* Pages that are not mapped are skipped; pages the process does not own
       (driver memory grants) are unmapped but not freed. */
    if (area_remove(self, addr, addr + pages * PAGE_SIZE))
        return RAT_ENOSPC;              /* no memory to split a reservation */
    usermem_unmap_pages(self, addr, addr + pages * PAGE_SIZE);
    return 0;
}
