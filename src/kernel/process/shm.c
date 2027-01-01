/*
 * Shared memory: one set of physical pages, mapped into several processes.
 *
 * The pages belong to the shm object, not to any address space: they are
 * mapped with PTE_NOT_OWNED, so neither munmap nor the end of a process
 * frees them. The object counts its mappings and frees the pages when the
 * last one is gone.
 *
 * Access: an object's id is just a number, anyone could guess it. What
 * decides is the grant list: only the creator may map an object until it
 * grants another process the right to (optionally read-only).
 */

#include "shm.h"
#include "process.h"
#include "hvm.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../memory/heap.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

#define SHM_MAX_GRANTS 8

struct shm {
    uint64_t id;
    uint64_t pages;
    uint64_t *phys;             /* the pages' physical addresses */
    int refs;                   /* number of mappings */
    uint64_t owner;             /* pid of the creator */
    struct {
        uint64_t pid;           /* 0 = free slot */
        int read_only;
    } grants[SHM_MAX_GRANTS];
    struct shm *next;
};

static struct shm *objects;
static uint64_t next_id = 1;

static struct shm *find(uint64_t id)
{
    for (struct shm *s = objects; s; s = s->next)
        if (s->id == id)
            return s;
    return NULL;
}

static void free_object(struct shm *s)
{
    for (struct shm **link = &objects; *link; link = &(*link)->next) {
        if (*link == s) {
            *link = s->next;
            break;
        }
    }
    for (uint64_t i = 0; i < s->pages; i++)
        if (s->phys[i])
            pmm_free_page(s->phys[i]);
    kfree(s->phys);
    kfree(s);
}

static void release(struct shm *s)
{
    if (--s->refs == 0)
        free_object(s);
}

/* Map all of s into p, in p's mmap area; returns the address. exec: to run
   code from (then read_only is set too). */
static int64_t map_into(struct process *p, struct shm *s, int read_only, int exec)
{
    struct shm_mapping *slot = NULL;
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS && !slot; i++)
        if (!p->shm_maps[i].object)
            slot = &p->shm_maps[i];
    if (!slot)
        return RAT_EFULL;

    uint64_t size = s->pages * PAGE_SIZE;
    int64_t found = usermem_find_range(p, size);
    if (found < 0)
        return found;
    uint64_t addr = (uint64_t)found;

    uint64_t flags = PTE_USER | PTE_NOT_OWNED | (exec ? 0 : PTE_NX);
    if (!read_only)
        flags |= PTE_WRITABLE;
    for (uint64_t i = 0; i < s->pages; i++)
        if (vmm_map_page_in(p->pml4, addr + i * PAGE_SIZE, s->phys[i], flags)) {
            while (i--)                 /* not ours: unmapped, never freed */
                vmm_unmap_page_in(p->pml4, addr + i * PAGE_SIZE);
            return RAT_ENOSPC;
        }

    p->mmap_next = addr + size + PAGE_SIZE;   /* an unmapped page between regions */
    slot->object = s;
    slot->address = addr;
    slot->read_only = read_only;
    s->refs++;
    return (int64_t)addr;
}

int64_t shm_create(struct process *p, uint64_t size, uint64_t user_result)
{
    if (!vmm_user_range_ok(user_result, sizeof(struct rat_shm), 1))
        return RAT_EFAULT;
    if (size == 0 || size > RAT_SHM_MAX)
        return RAT_EINVAL;
    uint64_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;

    struct shm *s = kzalloc(sizeof(*s));
    uint64_t *phys = s ? kzalloc(pages * sizeof(uint64_t)) : NULL;
    if (!s || !phys) {
        kfree(s);
        return RAT_ENOSPC;
    }
    s->phys = phys;
    s->pages = pages;
    for (uint64_t i = 0; i < pages; i++) {
        s->phys[i] = pmm_alloc_page();
        if (!s->phys[i]) {
            free_object(s);             /* not linked yet: just frees */
            return RAT_ENOSPC;
        }
        memset(phys_to_virt(s->phys[i]), 0, PAGE_SIZE);    /* never old data */
    }

    uint64_t flags = irq_save();
    s->id = next_id++;
    s->owner = p->pid;
    s->next = objects;
    objects = s;
    int64_t addr = map_into(p, s, 0, 0);
    if (addr < 0)
        free_object(s);                 /* no mapping, no object */
    irq_restore(flags);
    if (addr < 0)
        return addr;

    struct rat_shm result = { .id = s->id, .address = (uint64_t)addr,
                              .size = pages * PAGE_SIZE };
    memcpy((void *)user_result, &result, sizeof(result));
    return 0;
}

int64_t shm_grant(struct process *p, uint64_t user_grant)
{
    if (!vmm_user_range_ok(user_grant, sizeof(struct rat_shm_grant), 0))
        return RAT_EFAULT;
    struct rat_shm_grant g;
    memcpy(&g, (const void *)user_grant, sizeof(g));

    uint64_t flags = irq_save();
    struct shm *s = find(g.id);
    int64_t result = RAT_ENOENT;
    if (s && s->owner != p->pid) {
        result = RAT_EPERM;             /* only the creator hands out access */
    } else if (s) {
        result = RAT_EFULL;
        for (int i = 0; i < SHM_MAX_GRANTS; i++) {
            if (s->grants[i].pid == g.pid || !s->grants[i].pid) {
                s->grants[i].pid = g.pid;
                s->grants[i].read_only = g.read_only != 0;
                result = 0;
                break;
            }
        }
    }
    irq_restore(flags);
    return result;
}

int64_t shm_map(struct process *p, uint64_t id, uint64_t user_result)
{
    /* Optional: where to report id, address and size. A server mapping a
       buffer a client gave it must check the size before trusting it. */
    if (user_result && !vmm_user_range_ok(user_result, sizeof(struct rat_shm), 1))
        return RAT_EFAULT;
    /* RAT_SHM_WRITABLE: the caller will write, so a read-only grant is refused. */
    int need_write = (id & RAT_SHM_WRITABLE) != 0;
    int exec = (id & RAT_SHM_EXEC) != 0;
    id &= ~(RAT_SHM_WRITABLE | RAT_SHM_EXEC);
    if (exec && need_write)
        return RAT_EPERM;               /* W^X */

    uint64_t flags = irq_save();
    struct shm *s = find(id);
    int64_t result = RAT_ENOENT;
    uint64_t size = 0;
    if (s) {
        int allowed = s->owner == p->pid, read_only = 0;
        for (int i = 0; i < SHM_MAX_GRANTS && !allowed; i++) {
            if (s->grants[i].pid == p->pid) {
                allowed = 1;
                read_only = s->grants[i].read_only;
            }
        }
        if (exec) {                     /* only our own object's code */
            allowed = s->owner == p->pid;
            read_only = 1;
        }
        result = allowed && !(need_write && read_only) ? map_into(p, s, read_only, exec)
                                                       : RAT_EPERM;
        size = s->pages * PAGE_SIZE;
    }
    irq_restore(flags);

    if (result >= 0 && user_result) {
        struct rat_shm info = { .id = id, .address = (uint64_t)result, .size = size };
        memcpy((void *)user_result, &info, sizeof(info));
    }
    return result;
}

int64_t shm_unmap(struct process *p, uint64_t address)
{
    uint64_t flags = irq_save();
    int64_t result = RAT_EINVAL;
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS; i++) {
        struct shm_mapping *m = &p->shm_maps[i];
        if (m->object && m->address == address) {
            for (uint64_t j = 0; j < m->object->pages; j++)
                vmm_unmap_page_in(p->pml4, address + j * PAGE_SIZE);  /* not freed */
            vmm_trim_tables(p->pml4, address, address + m->object->pages * PAGE_SIZE);
            release(m->object);
            m->object = NULL;
            result = 0;
            break;
        }
    }
    irq_restore(flags);
    return result;
}

int shm_overlaps(struct process *p, uint64_t addr, uint64_t len)
{
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS; i++) {
        struct shm_mapping *m = &p->shm_maps[i];
        if (m->object) {
            uint64_t end = m->address + m->object->pages * PAGE_SIZE;
            if (addr < end && m->address < addr + len)
                return 1;
        }
    }
    return hvm_overlap_end(p, addr, addr + len) != 0;   /* its own call, too */
}

struct shm *shm_hold(struct process *p, uint64_t id)
{
    uint64_t flags = irq_save();
    struct shm *s = find(id);
    if (s && s->owner == p->pid)
        s->refs++;                      /* counted as a mapping would be */
    else
        s = NULL;
    irq_restore(flags);
    return s;
}

void shm_drop(struct shm *s)
{
    uint64_t flags = irq_save();
    release(s);
    irq_restore(flags);
}

int shm_read_only_view(struct process *p, struct shm *s, uint64_t addr, uint64_t len)
{
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS; i++) {
        struct shm_mapping *m = &p->shm_maps[i];
        if (m->object == s && m->read_only && addr == m->address &&
            len <= s->pages * PAGE_SIZE)
            return 1;
    }
    return 0;
}

void shm_process_exit(struct process *p)
{
    uint64_t flags = irq_save();
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS; i++) {
        if (p->shm_maps[i].object) {
            release(p->shm_maps[i].object);
            p->shm_maps[i].object = NULL;
        }
    }
    irq_restore(flags);
}

void shm_fork(struct process *parent, struct process *child)
{
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS; i++) {
        child->shm_maps[i] = parent->shm_maps[i];
        if (child->shm_maps[i].object)
            child->shm_maps[i].object->refs++;
    }
}

int64_t shm_exec_keep(struct process *p, struct process *to, uint64_t address)
{
    uint64_t flags = irq_save();
    struct shm_mapping *m = NULL, *slot = NULL;
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS; i++)
        if (p->shm_maps[i].object && p->shm_maps[i].address == address)
            m = &p->shm_maps[i];
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS; i++)
        if (to->shm_maps[i].object && to->shm_maps[i].address == address) {
            irq_restore(flags);
            return 0;                   /* listed twice: kept once */
        }
    for (int i = 0; i < PROCESS_MAX_SHM_MAPS && !slot; i++)
        if (!to->shm_maps[i].object)
            slot = &to->shm_maps[i];
    int64_t result = !m ? RAT_EINVAL : !slot ? RAT_EFULL : 0;
    if (result == 0) {
        struct shm *s = m->object;
        uint64_t pte = PTE_USER | PTE_NX | PTE_NOT_OWNED | (m->read_only ? 0 : PTE_WRITABLE);
        for (uint64_t i = 0; i < s->pages && result == 0; i++)
            if (vmm_map_page_in(to->pml4, address + i * PAGE_SIZE, s->phys[i], pte)) {
                while (i--)             /* not ours: unmapped, never freed */
                    vmm_unmap_page_in(to->pml4, address + i * PAGE_SIZE);
                result = RAT_ENOSPC;
            }
        if (result == 0) {
            *slot = *m;
            s->refs++;
        }
    }
    irq_restore(flags);
    return result;
}
