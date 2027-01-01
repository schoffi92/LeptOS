#include "kstack.h"
#include "pmm.h"
#include "vmm.h"
#include "../hardware/cpu.h"

/* Slot i: KSTACK_BASE + i * KSTACK_SLOT. Its first page is the guard (never
   mapped); the stack is mapped right above it. */
static uint64_t used[KSTACK_SLOTS / 64];

uint8_t *kstack_alloc(uint64_t size)
{
    uint64_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    if (!pages || (pages + 1) * PAGE_SIZE > KSTACK_SLOT)
        return 0;

    uint64_t flags = irq_save();
    int slot = -1;
    for (int i = 0; i < KSTACK_SLOTS && slot < 0; i++)
        if (!(used[i / 64] & (1ull << (i % 64)))) {
            used[i / 64] |= 1ull << (i % 64);
            slot = i;
        }
    irq_restore(flags);
    if (slot < 0)
        return 0;

    uint64_t stack = KSTACK_BASE + (uint64_t)slot * KSTACK_SLOT + PAGE_SIZE;
    for (uint64_t i = 0; i < pages; i++) {
        uint64_t phys = pmm_alloc_page();
        if (!phys || vmm_map_page(stack + i * PAGE_SIZE, phys, PTE_WRITABLE | PTE_NX)) {
            if (phys)
                pmm_free_page(phys);
            kstack_free((uint8_t *)stack, i * PAGE_SIZE);   /* what was mapped, and the slot */
            return 0;
        }
    }
    return (uint8_t *)stack;
}

void kstack_free(uint8_t *stack, uint64_t size)
{
    uint64_t base = (uint64_t)stack;
    for (uint64_t off = 0; off < size; off += PAGE_SIZE) {
        uint64_t phys = vmm_translate(base + off);
        vmm_unmap_page(base + off);
        if (phys != VMM_NOT_MAPPED)
            pmm_free_page(phys & ~(uint64_t)(PAGE_SIZE - 1));
    }
    int slot = (int)((base - PAGE_SIZE - KSTACK_BASE) / KSTACK_SLOT);
    uint64_t flags = irq_save();
    used[slot / 64] &= ~(1ull << (slot % 64));
    irq_restore(flags);
}

int kstack_is_guard(uint64_t addr)
{
    if (addr < KSTACK_BASE || addr >= KSTACK_BASE + (uint64_t)KSTACK_SLOTS * KSTACK_SLOT)
        return 0;
    return (addr - KSTACK_BASE) % KSTACK_SLOT < PAGE_SIZE;
}
