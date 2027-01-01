/*
 * Reserved address space: areas of a process whose pages come when they
 * are first touched (SYS_VM, rat/abi.h).
 *
 * mmap maps every page at once: simple, and a program is told at once when
 * there is no memory. Language runtimes and JIT compilers want the
 * opposite: a large run of addresses set aside, with nothing behind it,
 * parts of which they open for use, close and empty again as they go.
 *
 * An area is a range and what the program may do there (RAT_PROT_*, 0:
 * nothing). A page of it that is not in the page tables is zeros: a
 * permitted access makes it (area_fault), from a page fault or from the
 * kernel's own check of a program's buffer (vmm_user_range_ok). A page
 * that is there has its rights in its page table entry, as any other; one
 * without any rights keeps its contents but not PTE_USER.
 *
 * A process's areas are a list, sorted, never overlapping; neighbours with
 * the same rights are joined. Changing it happens with interrupts off.
 *
 * Memory can run out at the first touch, not at the reservation: the
 * program then gets a SIGSEGV, as for any address with nothing there.
 */

#include "process.h"
#include "shm.h"
#include "hvm.h"
#include "vmarea.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../memory/heap.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

#define AREAS_MAX 8192          /* per process: the list is searched one by one */

struct vm_area {
    uint64_t start, end;
    uint64_t prot;
    struct vm_area *next;
};

static uint64_t pte_access(uint64_t prot)
{
    return (prot ? PTE_USER : 0) | (prot & RAT_PROT_WRITE ? PTE_WRITABLE : 0) |
           (prot & RAT_PROT_EXEC ? 0 : PTE_NX);
}

/* The first area that ends after addr (it may start after it too). */
static struct vm_area *at_or_after(struct process *p, uint64_t addr)
{
    struct vm_area *a = p->areas;
    while (a && a->end <= addr)
        a = a->next;
    return a;
}

uint64_t area_overlap_end(struct process *p, uint64_t start, uint64_t end)
{
    struct vm_area *a = at_or_after(p, start);
    return a && a->start < end ? a->end : hvm_overlap_end(p, start, end);
}

uint64_t area_find_gap(struct process *p, uint64_t start, uint64_t size)
{
    for (struct vm_area *a = at_or_after(p, start); a && a->start < start + size; a = a->next)
        start = a->end;
    return start;
}

/* Is every address of [start, end) that has no page in an area? */
static int covered(struct process *p, uint64_t start, uint64_t end)
{
    struct vm_area *a = at_or_after(p, start);
    for (uint64_t v = start; v < end; ) {
        if (a && a->start <= v) {
            v = a->end;
            a = a->next;
            continue;
        }
        uint64_t stop = a && a->start < end ? a->start : end;
        for (; v < stop; v += PAGE_SIZE)
            if (!(vmm_entry_in(p->pml4, v) & PTE_PRESENT))
                return 0;
    }
    return 1;
}

/* Make `at` a border between areas, if it is inside one. 0, or -1 (no
   memory for the second half, or too many). */
static int split(struct process *p, uint64_t at)
{
    struct vm_area *a = at_or_after(p, at);
    if (!a || a->start >= at)
        return 0;
    struct vm_area *b = p->area_count < AREAS_MAX ? kmalloc(sizeof(*b)) : NULL;
    if (!b)
        return -1;
    *b = (struct vm_area){ .start = at, .end = a->end, .prot = a->prot, .next = a->next };
    a->end = at;
    a->next = b;
    p->area_count++;
    return 0;
}

/* Join neighbours with the same rights. */
static void join(struct process *p)
{
    for (struct vm_area *a = p->areas; a && a->next; ) {
        struct vm_area *b = a->next;
        if (a->end == b->start && a->prot == b->prot) {
            a->end = b->end;
            a->next = b->next;
            kfree(b);
            p->area_count--;
        } else {
            a = b;
        }
    }
}

int area_remove(struct process *p, uint64_t start, uint64_t end)
{
    uint64_t flags = irq_save();
    int r = split(p, start) || split(p, end) ? -1 : 0;
    if (r == 0) {
        struct vm_area **link = &p->areas;
        while (*link && (*link)->start < end) {
            struct vm_area *a = *link;
            if (a->start >= start) {
                *link = a->next;
                kfree(a);
                p->area_count--;
            } else {
                link = &a->next;
            }
        }
    } else {
        join(p);
    }
    irq_restore(flags);
    return r;
}

/* The caller made sure nothing overlaps. */
static int add(struct process *p, uint64_t start, uint64_t end, uint64_t prot)
{
    struct vm_area *n = p->area_count < AREAS_MAX ? kmalloc(sizeof(*n)) : NULL;
    if (!n)
        return -1;
    *n = (struct vm_area){ .start = start, .end = end, .prot = prot };
    uint64_t flags = irq_save();
    struct vm_area **link = &p->areas;
    while (*link && (*link)->start < start)
        link = &(*link)->next;
    n->next = *link;
    *link = n;
    p->area_count++;
    join(p);
    irq_restore(flags);
    return 0;
}

int area_fault(uint64_t addr, int write)
{
    struct process *p = process_current();
    if (!p || (!p->areas && !p->hvm))
        return 0;
    uint64_t page = addr & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t flags = irq_save();
    int done = hvm_fault(p, page);
    struct vm_area *a = at_or_after(p, page);
    if (!done && a && a->start <= page && a->prot && (!write || (a->prot & RAT_PROT_WRITE))) {
        if (vmm_entry_in(p->pml4, page) & PTE_PRESENT) {
            done = 1;                   /* another thread was faster */
        } else {
            uint64_t phys = pmm_alloc_page();
            if (phys) {
                memset(phys_to_virt(phys), 0, PAGE_SIZE);
                if (vmm_map_page_in(p->pml4, page, phys, pte_access(a->prot)) == 0)
                    done = 1;
                else
                    pmm_free_page(phys);
            }
        }
    }
    irq_restore(flags);
    return done;
}

int64_t area_protect(struct process *p, uint64_t addr, uint64_t len, uint64_t prot)
{
    uint64_t end = addr + len;
    if (!covered(p, addr, end))
        return RAT_EFAULT;                      /* nothing there */
    /* All pages are checked before any is changed. */
    for (uint64_t v = addr; (v = vmm_next_present(p->pml4, v, end)) < end; v += PAGE_SIZE)
        if (vmm_entry_in(p->pml4, v) & PTE_NOT_OWNED)
            return RAT_EPERM;

    uint64_t flags = irq_save();
    int r = split(p, addr) || split(p, end) ? -1 : 0;
    if (r == 0)
        for (struct vm_area *a = p->areas; a && a->start < end; a = a->next)
            if (a->start >= addr)
                a->prot = prot;
    join(p);
    irq_restore(flags);
    if (r < 0)
        return RAT_ENOSPC;
    for (uint64_t v = addr; (v = vmm_next_present(p->pml4, v, end)) < end; v += PAGE_SIZE)
        vmm_set_access_quiet(p->pml4, v, pte_access(prot));
    vmm_flush_all(p->pml4);
    return 0;
}

int area_fork(struct process *parent, struct process *child)
{
    struct vm_area **link = &child->areas;
    for (struct vm_area *a = parent->areas; a; a = a->next) {
        struct vm_area *n = kmalloc(sizeof(*n));
        if (!n) {
            area_free_all(child);
            return -1;
        }
        *n = *a;
        n->next = NULL;
        *link = n;
        link = &n->next;
        child->area_count++;
    }
    return 0;
}

void area_free_all(struct process *p)
{
    uint64_t flags = irq_save();
    struct vm_area *a = p->areas;
    p->areas = NULL;
    p->area_count = 0;
    irq_restore(flags);
    while (a) {
        struct vm_area *next = a->next;
        kfree(a);
        a = next;
    }
}

/* ---- SYS_VM ------------------------------------------------------------- */

static int64_t reserve(struct process *p, uint64_t addr, uint64_t len, uint64_t arg)
{
    uint64_t prot = arg & ~(uint64_t)RAT_VM_REPLACE;
    if (prot & ~(uint64_t)(RAT_PROT_READ | RAT_PROT_WRITE | RAT_PROT_EXEC))
        return RAT_EINVAL;
    if ((prot & RAT_PROT_WRITE) && (prot & RAT_PROT_EXEC))
        return RAT_EPERM;                       /* W^X */
    int chosen = addr == 0;
    if (chosen) {
        int64_t found = usermem_find_range(p, len);
        if (found < 0)
            return found;
        addr = (uint64_t)found;
    }
    uint64_t end = addr + len;
    if (!usermem_range_ok(addr, len))
        return RAT_EINVAL;
    if (arg & RAT_VM_REPLACE) {
        if (shm_overlaps(p, addr, len))
            return RAT_EPERM;
        for (uint64_t v = addr; (v = vmm_next_present(p->pml4, v, end)) < end; v += PAGE_SIZE)
            if (vmm_entry_in(p->pml4, v) & PTE_NOT_OWNED)
                return RAT_EPERM;
        if (area_remove(p, addr, end))
            return RAT_ENOSPC;
        usermem_unmap_pages(p, addr, end);
    } else if (!chosen && (area_overlap_end(p, addr, end) ||
                           vmm_next_present(p->pml4, addr, end) < end)) {
        return RAT_EEXIST;
    }
    if (add(p, addr, end, prot))
        return RAT_ENOSPC;
    if (chosen)
        p->mmap_next = end + PAGE_SIZE;
    return (int64_t)addr;
}

/* The pages' contents go, the addresses stay: reading gives zeros. */
static int64_t discard(struct process *p, uint64_t addr, uint64_t len)
{
    uint64_t end = addr + len;
    if (shm_overlaps(p, addr, len))
        return RAT_EINVAL;
    if (!covered(p, addr, end))
        return RAT_EFAULT;
    for (uint64_t v = addr; (v = vmm_next_present(p->pml4, v, end)) < end; v += PAGE_SIZE) {
        uint64_t e = vmm_entry_in(p->pml4, v);
        if (e & PTE_NOT_OWNED)
            return RAT_EPERM;
        if (area_overlap_end(p, v, v + PAGE_SIZE)) {
            usermem_unmap_pages(p, v, v + PAGE_SIZE);
            continue;
        }
        /* mmap's own page: nothing would bring it back, so a new one takes
           its place (the old may be shared since a fork). */
        uint64_t phys = pmm_alloc_page();
        if (!phys)
            return RAT_ENOSPC;
        memset(phys_to_virt(phys), 0, PAGE_SIZE);
        uint64_t keep = e & ~(PTE_ADDR_MASK | PTE_COW);
        if (e & PTE_COW)
            keep |= PTE_WRITABLE;
        uint64_t flags = irq_save();
        vmm_map_page_in(p->pml4, v, phys, keep);    /* its table is there */
        irq_restore(flags);
        pmm_free_page(e & PTE_ADDR_MASK);
    }
    return 0;
}

int64_t area_sys_vm(struct process *p, uint64_t op, uint64_t addr, uint64_t len, uint64_t arg)
{
    if (len == 0 || len > RAT_VM_MAX || (addr & (PAGE_SIZE - 1)))
        return RAT_EINVAL;
    len = (len + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    if (op == RAT_VM_RESERVE)
        return reserve(p, addr, len, arg);
    if (!usermem_range_ok(addr, len))
        return RAT_EINVAL;
    if (op == RAT_VM_PROTECT)
        return usermem_protect(p, addr, len, arg);
    if (op == RAT_VM_DISCARD)
        return discard(p, addr, len);
    return RAT_EINVAL;
}
