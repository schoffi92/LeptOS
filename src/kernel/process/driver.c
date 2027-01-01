#include "driver.h"
#include "process.h"
#include "ipc.h"
#include "../kernel.h"
#include "../hardware/cpu.h"
#include "../hardware/gdt.h"
#include "../hardware/irq.h"
#include "../hardware/pci.h"
#include "../hardware/pic.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"

/* The drivers that handle each IRQ line (it may be shared), and which of
   them have not yet acked the interrupt in progress. */
#define DRIVER_IRQ_SHARERS 4

struct irq_line {
    struct process *owner[DRIVER_IRQ_SHARERS];
    uint8_t owners;             /* how many slots are used */
    uint8_t pending;            /* bit i: owner[i] has not acked yet */
    uint8_t again;              /* an MSI came while pending: tell them again */
};

static struct irq_line irq_lines[IRQ_COUNT];

/* ------------------------------------------------------------------------ */
/* I/O ports                                                                */
/* ------------------------------------------------------------------------ */

int driver_grant_ports(struct process *p, uint16_t first, uint16_t count)
{
    if (p->io_range_count == DRIVER_MAX_PORT_RANGES)
        return RAT_EFULL;
    p->io_ranges[p->io_range_count].first = first;
    p->io_ranges[p->io_range_count].count = count;
    p->io_range_count++;
    p->is_driver = 1;
    return 0;
}

/*
 * There is one TSS (one CPU), so its I/O bitmap must always describe the
 * process that is running. On every switch: close the old process's ports,
 * open the new one's. Most processes have no ports, so this usually does
 * nothing at all.
 */
void driver_switch_io(struct process *from, struct process *to)
{
    if (from == to)
        return;
    if (from)
        for (int i = 0; i < from->io_range_count; i++)
            tss_set_io_ports(from->io_ranges[i].first, from->io_ranges[i].count, 0);
    if (to)
        for (int i = 0; i < to->io_range_count; i++)
            tss_set_io_ports(to->io_ranges[i].first, to->io_ranges[i].count, 1);
}

/* ------------------------------------------------------------------------ */
/* Memory                                                                   */
/* ------------------------------------------------------------------------ */

/* Map a physical range into a process's address space with the given page
   flags. Whole pages only: a page is the smallest thing paging can hand out.
   (GRUB puts every module at a page boundary, and the next module at the next
   one, so rounding the size up exposes only unused slack.) */
static int grant_pages(struct process *p, uint64_t phys, uint64_t size,
                       uint64_t virt, uint64_t flags)
{
    if ((phys | virt) & (PAGE_SIZE - 1))
        return RAT_EINVAL;
    uint64_t pages = (size + PAGE_SIZE - 1) / PAGE_SIZE;
    uint64_t end = virt + pages * PAGE_SIZE;
    if (pages == 0 || end < virt || end > USER_SPACE_END || virt < PAGE_SIZE)
        return RAT_EINVAL;

    /* Never over something already there (the program's own pages would
       be lost: nothing frees a page no entry points to). */
    for (uint64_t i = 0; i < pages; i++)
        if (vmm_translate_in(p->pml4, virt + i * PAGE_SIZE) != VMM_NOT_MAPPED)
            return RAT_EEXIST;
    for (uint64_t i = 0; i < pages; i++)
        if (vmm_map_page_in(p->pml4, virt + i * PAGE_SIZE, phys + i * PAGE_SIZE, flags))
            return RAT_ENOSPC;          /* (at boot: the caller gives up on it) */
    p->is_driver = 1;
    return 0;
}

int driver_grant_memory(struct process *p, uint64_t phys, uint64_t size,
                        uint64_t virt, int writable)
{
    uint64_t flags = PTE_USER | PTE_NX | PTE_NOT_OWNED;
    if (writable)
        flags |= PTE_WRITABLE;
    return grant_pages(p, phys, size, virt, flags);
}

int driver_grant_video(struct process *p, uint64_t phys, uint64_t size, uint64_t virt)
{
    uint64_t flags = PTE_USER | PTE_NX | PTE_NOT_OWNED | PTE_WRITABLE | vmm_wc_flags();
    return grant_pages(p, phys, size, virt, flags);
}

int driver_grant_mmio(struct process *p, uint64_t phys, uint64_t size,
                      uint64_t virt)
{
    /* Device registers, not RAM: the pages must be cache-disabled (PCD), so
       a write reaches the device and a read sees its current state instead
       of a stale cached copy. Always writable; drivers both read and poke. */
    uint64_t flags = PTE_USER | PTE_NX | PTE_NOT_OWNED | PTE_WRITABLE | PTE_PCD;
    return grant_pages(p, phys, size, virt, flags);
}

/* ------------------------------------------------------------------------ */
/* IRQ forwarding                                                           */
/* ------------------------------------------------------------------------ */

/*
 * The kernel's whole part in handling a driver's IRQ. It runs in interrupt
 * context, so it must be short and must never block:
 *   1. mask the IRQ at the PIC, so it cannot fire again before the drivers
 *      have dealt with their devices (a device may still be signalling);
 *   2. post a message to every driver that owns the line (this wakes them
 *      if they wait in receive);
 *   3. return: irq_dispatch then sends the EOI to the PIC.
 * Each driver talks to its device and then calls irq_ack.
 *
 * PCI interrupt lines are shared: several devices may be wired to one IRQ
 * (in VirtualBox the SATA and HD Audio controllers both use IRQ 11), and
 * the CPU cannot tell which of them raised it. So every owner is told, and
 * each checks its own device's status register. The line is level-triggered:
 * it stays asserted while ANY device on it still wants attention, so it may
 * only be unmasked once EVERY owner has handled its device and acked --
 * unmasking earlier would fire again at once, an endless interrupt storm.
 *
 * An MSI (IRQ 16 and up) is different: a message, not a wire, one device's
 * alone. It cannot storm, so nothing is masked; but while the driver has
 * not acked the last one, a new one is only noted (`again`), and the ack
 * passes it on. So a driver never has more than one notice waiting, and no
 * interrupt is lost.
 */
static void tell_owners(struct irq_line *line, uint8_t irq)
{
    for (int i = 0; i < DRIVER_IRQ_SHARERS; i++) {
        struct process *p = line->owner[i];
        if (p && ipc_send_from_kernel(p, RAT_MSG_IRQ, &irq, 1) == 0)
            line->pending |= (uint8_t)(1 << i);
        /* (Mailbox full: that driver will not ack, so do not wait for it.) */
    }
}

static void forward_irq(struct interrupt_frame *frame)
{
    uint8_t irq = (uint8_t)(frame->vector - PIC_IRQ_BASE);
    struct irq_line *line = &irq_lines[irq];
    if (!line->owners)
        return;

    if (irq >= IRQ_MSI_FIRST) {
        if (line->pending)
            line->again = 1;
        else
            tell_owners(line, irq);
        return;
    }

    pic_mask(irq);
    tell_owners(line, irq);
    if (!line->pending)
        pic_unmask(irq);        /* nobody could be told: never leave it masked */
}

static int owner_slot(const struct irq_line *line, const struct process *p)
{
    for (int i = 0; i < DRIVER_IRQ_SHARERS; i++)
        if (line->owner[i] == p)
            return i;
    return -1;
}

int driver_grant_irq(struct process *p, uint8_t irq)
{
    if (irq >= IRQ_COUNT || irq == 0 || irq == 2)
        return RAT_EINVAL;      /* the timer and the cascade line stay with the kernel */
    if (irq >= IRQ_MSI_FIRST && !irq_is_msi(irq))
        return RAT_EINVAL;      /* an MSI number nobody set up (pci_irq_setup) */

    uint64_t flags = irq_save();
    struct irq_line *line = &irq_lines[irq];
    if (owner_slot(line, p) >= 0) {
        irq_restore(flags);
        return RAT_EEXIST;
    }
    int slot = owner_slot(line, NULL);      /* a free slot */
    if (slot < 0) {
        irq_restore(flags);
        return RAT_EFULL;
    }
    line->owner[slot] = p;
    if (line->owners++ == 0)
        irq_register(irq, forward_irq);     /* the first owner: also unmasks a PIC line */
    irq_add_name(irq, p->name);             /* /proc/interrupts */
    irq_restore(flags);
    p->is_driver = 1;
    return 0;
}

int64_t driver_irq_ack(struct process *p, uint64_t irq)
{
    if (irq >= IRQ_COUNT)
        return RAT_EPERM;
    uint64_t flags = irq_save();
    struct irq_line *line = &irq_lines[irq];
    int slot = owner_slot(line, p);
    if (slot < 0) {
        irq_restore(flags);
        return RAT_EPERM;       /* only an owner may ack */
    }
    line->pending &= (uint8_t)~(1 << slot);
    if (!line->pending) {
        if (irq < IRQ_MSI_FIRST) {
            pic_unmask((uint8_t)irq);   /* the last one done: the line may fire again */
        } else if (line->again) {
            line->again = 0;            /* an MSI came meanwhile: pass it on now */
            tell_owners(line, (uint8_t)irq);
        }
    }
    irq_restore(flags);
    return 0;
}

int driver_grant_pci(struct process *p, uint8_t bus, uint8_t dev, uint8_t fn)
{
    if (p->pci_count == DRIVER_MAX_PCI)
        return RAT_EFULL;
    p->pci[p->pci_count++] = (struct driver_pci){ bus, dev, fn };
    p->is_driver = 1;
    return 0;
}

/*
 * When a driver ends, its devices are stopped.
 *
 * There is no IOMMU: a device with bus mastering on writes wherever it was
 * told, into physical memory, with no page tables in the way. A driver
 * tells its device the addresses of its DMA pages (a NIC's receive ring, a
 * sound card's buffers). When the driver ends, those pages are freed and
 * handed out again -- to the kernel heap, page tables, another program --
 * but the device does not know: the next packet is written into whatever
 * they hold now. And a device still raising its interrupt on a shared
 * line keeps firing with nobody to quiet it.
 *
 * So each of its PCI functions gets, in the command register (config
 * offset 0x04, the low 16 bits of that dword), bit 2 Bus Master Enable
 * cleared -- no more DMA, and so no MSI either, which is a DMA write --
 * and bit 10 Interrupt Disable set: no legacy interrupt. The high 16 bits
 * are the status register, cleared by writing 1s: they are written as 0,
 * so nothing else changes. The log line is what drvtest looks for. It
 * runs from process_teardown, before the scheduler frees the pages.
 *
 * Several drivers may hold one function: the ahcids of a SATA controller,
 * one per disk. While another of them lives, the function goes on, or
 * every disk on it would stop with the first driver that ends. The one
 * that ended may have left its port running, so its DMA pages are never
 * handed out again: they are taken out of its address space and lost. (A
 * driver that ends by itself stops its port first; but it may crash.)
 */
struct pci_holder {
    struct driver_pci at;
    int held;
};

static void find_holder(struct process *p, void *ctx)
{
    struct pci_holder *h = ctx;
    for (int i = 0; i < p->pci_count && i < DRIVER_MAX_PCI; i++)
        if (p->pci[i].bus == h->at.bus && p->pci[i].dev == h->at.dev && p->pci[i].fn == h->at.fn)
            h->held = 1;
}

#define USER_HALF_END ((uint64_t)1 << 47)

static void keep_dma_pages(struct process *p)
{
    uint64_t lost = 0;
    for (uint64_t v = 0; (v = vmm_next_present(p->pml4, v, USER_HALF_END)) < USER_HALF_END;
         v += PAGE_SIZE) {
        uint64_t e = vmm_entry_in(p->pml4, v);
        if ((e & PTE_PCD) && !(e & PTE_NOT_OWNED)) {
            vmm_unmap_quiet(p->pml4, v);
            lost++;
        }
    }
    if (lost)
        kprintf("driver '%s' (pid %lu): its %lu DMA pages are not used again\n", p->name,
                (unsigned long)p->pid, (unsigned long)lost);
}

static void stop_devices(struct process *p)
{
    /* The devices granted, pci_count of them (00:00.0 is a device too). */
    for (int i = 0; i < p->pci_count && i < DRIVER_MAX_PCI; i++) {
        uint8_t bus = p->pci[i].bus;
        uint8_t dev = p->pci[i].dev;
        uint8_t fn  = p->pci[i].fn;

        /* (p itself is out of the process table by now) */
        struct pci_holder h = { p->pci[i], 0 };
        process_for_each(find_holder, &h);
        if (h.held) {
            kprintf("driver '%s' (pid %lu) ended: PCI %02x:%02x.%x goes on, another driver has it\n",
                    p->name, (unsigned long)p->pid, bus, dev, fn);
            keep_dma_pages(p);
            continue;
        }

        uint32_t val = pci_config_read32(bus, dev, fn, 0x04) & 0xffff;

        val &= ~(1u << 2);
        val |= (1u << 10);
    
        pci_config_write32(bus, dev, fn, 0x04, val);


        kprintf("driver '%s' (pid %lu) ended: PCI %02x:%02x.%x stopped\n",
                    p->name, (unsigned long)p->pid, bus, dev, fn);
    }
}

void driver_process_exit(struct process *p)
{
    stop_devices(p);
    uint64_t flags = irq_save();
    for (int irq = 0; irq < IRQ_COUNT; irq++) {
        struct irq_line *line = &irq_lines[irq];
        int slot = owner_slot(line, p);
        if (slot < 0)
            continue;
        line->owner[slot] = NULL;
        line->pending &= (uint8_t)~(1 << slot);
        line->owners--;
        if (irq >= IRQ_MSI_FIRST) {
            if (!line->owners)
                line->again = 0;
            continue;                   /* (the device keeps its MSI number) */
        }
        if (!line->owners)
            pic_mask((uint8_t)irq);     /* nobody left to service the devices */
        else if (!line->pending)
            pic_unmask((uint8_t)irq);   /* do not leave the others waiting for us */
    }
    irq_restore(flags);
}
