/*
 * hvm.c: virtual machines of user programs (SYS_HVM, rat/hvm.h).
 *
 * A process can have one guest. Its memory is mapped twice: in the
 * program, at an address the kernel chose, and in the guest, at the
 * guest-physical address the program asked for. The guest's side is a set
 * of page tables of its own (the "nested" ones: the processor sends every
 * address the guest uses through them), and those are also the only record
 * of which pages the guest has:
 *
 *   - a page comes, zeroed, when the program or the guest first touches
 *     it. A guest given 2 GiB that uses 200 MiB costs 200 MiB;
 *   - the nested tables own the pages. The program's entries are
 *     PTE_NOT_OWNED, so its munmap, mprotect and end leave them alone;
 *   - what is not in a region is not memory: the guest touching it stops,
 *     and the program is told (a device's registers, for example).
 *
 * Who may have a guest is not the kernel's to know (it is a group in
 * /etc/group): root's virtd grants a process one, with the most memory it
 * and all guests together may have (/etc/virt.conf). Memory is counted when
 * it is given, not when it is touched, so that a guest does not find its
 * memory gone halfway.
 */

#include "hvm.h"
#include "process.h"
#include "shm.h"
#include "vmarea.h"
#include "sched.h"
#include "signal.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../hardware/smp.h"
#include "../hardware/virt.h"
#include "../memory/heap.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

#include <rat/hvm.h>

struct region {
    uint64_t guest, size;       /* guest-physical */
    uint64_t address;           /* in the program */
    uint64_t flags;             /* RAT_HVM_MEM_* */
};

struct hvm_cpu {
    struct vcpu *vcpu;
    struct task *runner;        /* the thread in RAT_HVM_RUN, or NULL */
    int kick;                   /* its RUN is to return */
};

struct hvm {
    uint64_t npt;               /* the nested page tables' root (physical) */
    struct region regions[RAT_HVM_MEMORY_MAX];
    int region_count;
    uint64_t pages, pages_max;  /* given to it, and the most it may have */
    uint64_t all_max;           /* the most all guests may have, with it */
    struct hvm_cpu cpus[RAT_HVM_CPU_MAX];
    int cpu_count;
};

static uint64_t given_pages;    /* to all guests, touched or not */

/* ---- Nested page tables --------------------------------------------------- */

/* A zeroed page, 0 without memory. */
static uint64_t new_page(void)
{
    uint64_t page = pmm_alloc_page();
    if (page)
        memset(phys_to_virt(page), 0, PAGE_SIZE);
    return page;
}

/* The last-level entry for a guest-physical address; make: with the tables
   on the way to it. NULL: not there, or no memory. The entries are those
   of ordinary page tables, and AMD's processors walk them as a user access,
   so every one has PTE_USER. (To Intel's the same bit means "run".) */
static uint64_t *npt_entry(struct hvm *h, uint64_t guest, int make)
{
    uint64_t *table = phys_to_virt(h->npt);
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t *e = &table[(guest >> shift) & 511];
        if (!(*e & PTE_PRESENT)) {
            uint64_t page = make ? new_page() : 0;
            if (!page)
                return NULL;
            *e = page | PTE_PRESENT | PTE_WRITABLE | PTE_USER;
        }
        table = phys_to_virt(*e & PTE_ADDR_MASK);
    }
    return &table[(guest >> 12) & 511];
}

/* The page behind a guest-physical address inside region r, made now if
   nobody touched it before; 0 without memory. */
static uint64_t guest_page(struct hvm *h, const struct region *r, uint64_t guest)
{
    uint64_t *e = npt_entry(h, guest, 1);
    if (!e)
        return 0;
    if (!(*e & PTE_PRESENT)) {
        uint64_t page = new_page();
        if (!page)
            return 0;
        *e = page | PTE_PRESENT | PTE_USER | virt->page_bits |
             (r->flags & RAT_HVM_MEM_READONLY ? 0 : PTE_WRITABLE);
    }
    return *e & PTE_ADDR_MASK;
}

/* Free a table and all under it: level 1 entries are the guest's pages. */
static void free_table(uint64_t phys, int level)
{
    uint64_t *table = phys_to_virt(phys);
    for (int i = 0; i < 512; i++) {
        if (!(table[i] & PTE_PRESENT))
            continue;
        if (level > 1)
            free_table(table[i] & PTE_ADDR_MASK, level - 1);
        else
            pmm_free_page(table[i] & PTE_ADDR_MASK);
    }
    pmm_free_page(phys);
}

/* ---- The program's side ---------------------------------------------------- */

int hvm_fault(struct process *p, uint64_t addr)
{
    struct hvm *h = p->hvm;
    for (int i = 0; h && i < h->region_count; i++) {
        const struct region *r = &h->regions[i];
        if (addr < r->address || addr - r->address >= r->size)
            continue;
        uint64_t offset = (addr - r->address) & ~(PAGE_SIZE - 1);
        if (vmm_entry_in(p->pml4, r->address + offset) & PTE_PRESENT)
            return 1;                   /* another thread was faster */
        uint64_t page = guest_page(h, r, r->guest + offset);
        return page && vmm_map_page_in(p->pml4, r->address + offset, page,
                                       PTE_USER | PTE_WRITABLE | PTE_NX | PTE_NOT_OWNED) == 0;
    }
    return 0;
}

uint64_t hvm_overlap_end(struct process *p, uint64_t start, uint64_t end)
{
    struct hvm *h = p->hvm;
    for (int i = 0; h && i < h->region_count; i++) {
        const struct region *r = &h->regions[i];
        if (start < r->address + r->size && r->address < end)
            return r->address + r->size;
    }
    return 0;
}

static void unmap_from(const struct hvm *h, uint64_t pml4)
{
    for (int i = 0; i < h->region_count; i++) {
        uint64_t end = h->regions[i].address + h->regions[i].size;
        for (uint64_t v = h->regions[i].address; (v = vmm_next_present(pml4, v, end)) < end;
             v += PAGE_SIZE)
            vmm_unmap_quiet(pml4, v);   /* (the pages are the guest's: freed later) */
    }
    vmm_flush_all(pml4);
}

void hvm_fork(struct process *parent, uint64_t child_pml4)
{
    if (parent->hvm)
        unmap_from(parent->hvm, child_pml4);
}

/* ---- Making and ending one ------------------------------------------------- */

void hvm_process_exit(struct process *p)
{
    p->hvm_grant = 0;                   /* (exec: another program must ask itself) */
    struct hvm *h = p->hvm;
    if (!h)
        return;
    p->hvm = NULL;
    for (int i = 0; i < h->cpu_count; i++)
        virt->free(h->cpus[i].vcpu);     /* (nobody runs it: its threads ended) */
    given_pages -= h->pages;
    free_table(h->npt, 4);
    kfree(h);
}

static int64_t grant(struct process *self, uint64_t user_grant)
{
    struct rat_hvm_grant g;
    if (self->uid != RAT_ROOT_UID)
        return RAT_EPERM;
    if (!vmm_user_range_ok(user_grant, sizeof g, 0))
        return RAT_EFAULT;
    memcpy(&g, (const void *)user_grant, sizeof g);
    struct process *p = process_find(g.pid);
    if (!p)
        return RAT_ENOPROC;
    uint64_t most = pmm_usable_page_count() / 10 * 9;
    p->hvm_grant = g.guest_max / PAGE_SIZE < most ? g.guest_max / PAGE_SIZE : most;
    p->hvm_grant_all = g.all_max / PAGE_SIZE < most ? g.all_max / PAGE_SIZE : most;
    return 0;
}

static int64_t create(struct process *self)
{
    if (!virt)
        return RAT_ENXIO;
    if (self->hvm)
        return RAT_EEXIST;
    if (!self->hvm_grant)
        return RAT_EPERM;
    struct hvm *h = kzalloc(sizeof(*h));
    if (h)
        h->npt = new_page();
    if (!h || !h->npt) {
        kfree(h);
        return RAT_ENOSPC;
    }
    h->pages_max = self->hvm_grant;
    h->all_max = self->hvm_grant_all;
    self->hvm_grant = 0;
    self->hvm = h;
    return 0;
}

static int64_t destroy(struct process *self)
{
    for (int i = 0; i < self->hvm->cpu_count; i++)
        if (self->hvm->cpus[i].runner)
            return RAT_EBUSY;
    unmap_from(self->hvm, self->pml4);  /* other threads may look at it now */
    hvm_process_exit(self);
    return 0;
}

static int64_t add_memory(struct process *self, uint64_t user_memory)
{
    struct hvm *h = self->hvm;
    struct rat_hvm_memory m;
    if (!vmm_user_range_ok(user_memory, sizeof m, 1))
        return RAT_EFAULT;
    memcpy(&m, (const void *)user_memory, sizeof m);
    if (!m.size || ((m.guest | m.size) & (PAGE_SIZE - 1)) || (m.flags & ~(uint64_t)RAT_HVM_MEM_READONLY) ||
        m.guest >= RAT_HVM_GUEST_END || m.size > RAT_HVM_GUEST_END - m.guest)
        return RAT_EINVAL;
    if (h->region_count == RAT_HVM_MEMORY_MAX)
        return RAT_EFULL;
    for (int i = 0; i < h->region_count; i++) {
        const struct region *r = &h->regions[i];
        if (m.guest < r->guest + r->size && r->guest < m.guest + m.size)
            return RAT_EEXIST;
    }
    uint64_t pages = m.size / PAGE_SIZE;        /* (at most 2^28: no overflow) */
    if (h->pages + pages > h->pages_max || given_pages + pages > h->all_max)
        return RAT_ENOSPC;
    int64_t address = usermem_find_range(self, m.size);
    if (address < 0)
        return address;

    h->regions[h->region_count++] = (struct region){
        .guest = m.guest, .size = m.size, .address = (uint64_t)address, .flags = m.flags };
    h->pages += pages;
    given_pages += pages;
    self->mmap_next = (uint64_t)address + m.size + PAGE_SIZE;
    m.address = (uint64_t)address;
    memcpy((void *)user_memory, &m, sizeof m);
    return 0;
}

/* ---- Its processors --------------------------------------------------------- */

static int64_t add_cpu(struct process *self)
{
    struct hvm *h = self->hvm;
    if (h->cpu_count == RAT_HVM_CPU_MAX)
        return RAT_EFULL;
    struct vcpu *v = virt->create(h->npt);
    if (!v)
        return RAT_ENOSPC;
    h->cpus[h->cpu_count].vcpu = v;
    return h->cpu_count++;
}

static int64_t get_state(struct hvm_cpu *c, uint64_t user_state)
{
    struct rat_hvm_state s;
    if (!vmm_user_range_ok(user_state, sizeof s, 1))
        return RAT_EFAULT;
    virt->get_state(c->vcpu, &s);
    memcpy((void *)user_state, &s, sizeof s);
    return 0;
}

static int64_t set_state(struct hvm_cpu *c, uint64_t user_state)
{
    struct rat_hvm_state s;
    if (!vmm_user_range_ok(user_state, sizeof s, 0))
        return RAT_EFAULT;
    memcpy(&s, (const void *)user_state, sizeof s);
    virt->set_state(c->vcpu, &s);
    return 0;
}

static int64_t kick(struct hvm_cpu *c)
{
    c->kick = 1;
    if (c->runner && c->runner->state == TASK_RUNNING && c->runner != task_current())
        smp_resched(c->runner->cpu);    /* out of the guest, to look */
    return 0;
}

/* The guest touched an address without a nested entry, or without that
   right. 1: it has its page now, 0: the program must see to it. */
static int guest_fault(struct hvm *h, struct rat_hvm_run *r)
{
    for (int i = 0; i < h->region_count; i++) {
        const struct region *m = &h->regions[i];
        if (r->address < m->guest || r->address - m->guest >= m->size)
            continue;
        if ((r->access & RAT_HVM_ACCESS_WRITE) && (m->flags & RAT_HVM_MEM_READONLY))
            break;
        if (guest_page(h, m, r->address & ~(PAGE_SIZE - 1)))
            return 1;
        r->exit = RAT_HVM_EXIT_NO_MEMORY;
        return 0;
    }
    r->exit = RAT_HVM_EXIT_MEMORY;
    return 0;
}

/* The calling thread runs the guest's processor, until something is for the
   program. The big kernel lock is let go while the guest runs (virt->run);
   what may happen meanwhile: the process adds memory or processors, or
   ends (its threads are told, `kill`, and waited for before anything of
   the guest goes). DESTROY waits for nobody: it is refused. */
static int64_t run(struct process *self, struct hvm_cpu *c, uint64_t user_run)
{
    struct rat_hvm_run r;
    struct hvm *h = self->hvm;
    struct task *me = task_current();
    if (!vmm_user_range_ok(user_run, sizeof r, 1))
        return RAT_EFAULT;
    memcpy(&r, (const void *)user_run, sizeof r);

    c->runner = me;
    for (;;) {
        /* A signal, or the end: handled on the way back to user mode. */
        if (me->kill || self->stopped || c->kick || signal_deliverable(me)) {
            c->kick = 0;
            r.exit = RAT_HVM_EXIT_INTERRUPTED;
            break;
        }
        enum vcpu_stop stop = virt->run(c->vcpu, &r);
        /* What stopped the guest for us (the tick, a device) comes in here,
           and another task gets its turn if one is due: this thread may go
           on on another processor. */
        __asm__ volatile("sti; nop; cli" : : : "memory");
        if (stop == VCPU_EXIT || (stop == VCPU_FAULT && !guest_fault(h, &r)))
            break;
    }
    c->runner = NULL;

    if (!vmm_user_range_ok(user_run, sizeof r, 1))      /* it may be gone by now */
        return RAT_EFAULT;
    memcpy((void *)user_run, &r, sizeof r);
    return 0;
}

/* Interrupts are off for the whole system call (but in run), and the big
   kernel lock is held: no other thread changes the guest meanwhile. */
int64_t hvm_sys(struct process *self, uint64_t op, uint64_t a, uint64_t b)
{
    if (op == RAT_HVM_INFO)
        return virt_info(a, b);
    if (op == RAT_HVM_CREATE)
        return create(self);
    if (op == RAT_HVM_GRANT)
        return grant(self, a);
    if (op > RAT_HVM_KICK)
        return RAT_EINVAL;
    if (!self->hvm)
        return RAT_ENOENT;
    switch (op) {
    case RAT_HVM_DESTROY:
        return destroy(self);
    case RAT_HVM_MEMORY:
        return add_memory(self, a);
    case RAT_HVM_CPU_ADD:
        return add_cpu(self);
    }

    if (a >= (uint64_t)self->hvm->cpu_count)
        return RAT_ENOENT;
    struct hvm_cpu *cpu = &self->hvm->cpus[a];
    if (op == RAT_HVM_KICK)
        return kick(cpu);
    if (cpu->runner)
        return RAT_EBUSY;
    switch (op) {
    case RAT_HVM_GET_STATE:
        return get_state(cpu, b);
    case RAT_HVM_SET_STATE:
        return set_state(cpu, b);
    case RAT_HVM_RUN:
        return run(self, cpu, b);
    }
    return RAT_EINVAL;
}
