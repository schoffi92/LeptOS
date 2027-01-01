#pragma once

#include <stdint.h>

/*
 * Driver framework: what a user-space driver may touch.
 *
 * The kernel keeps the hardware rights here (which process may use which
 * I/O ports and IRQs), but the driving itself happens in the driver
 * process. Only kernel_main grants them, when it starts a driver: no
 * system call hands out hardware, and a driver's children get none.
 */

struct process;

#define DRIVER_MAX_PORT_RANGES 4
#define DRIVER_MAX_PCI 2

/* A PCI device a driver was given (its function's address). */
struct driver_pci {
    uint8_t bus, dev, fn;
};

struct io_port_range {
    uint16_t first;
    uint16_t count;
};

/* Before process_start: let p use ports [first, first + count). */
int driver_grant_ports(struct process *p, uint16_t first, uint16_t count);

/* Before process_start: forward IRQ `irq` to p as RAT_MSG_IRQ messages. A
   PIC line (0..15) may be shared by up to 4 drivers: each is told, and it is
   unmasked when all have acked. An MSI (16..31, from pci_irq_setup) is never
   masked: one that comes before the ack is passed on by the ack. */
int driver_grant_irq(struct process *p, uint8_t irq);

/* Before process_start: map the physical memory [phys, phys + size) into
   p at user address `virt` (never executable). The pages stay owned by
   whoever owned them before (a GRUB module, a device), not by p. */
int driver_grant_memory(struct process *p, uint64_t phys, uint64_t size,
                        uint64_t virt, int writable);

/* Before process_start: like driver_grant_memory (writable), but for video
   memory -- a framebuffer, a card's prefetchable BAR: write-combining
   (vmm_wc_flags). */
int driver_grant_video(struct process *p, uint64_t phys, uint64_t size, uint64_t virt);

/* Before process_start: like driver_grant_memory, but for device registers
   (MMIO): the pages are cache-disabled and always writable. */
int driver_grant_mmio(struct process *p, uint64_t phys, uint64_t size,
                      uint64_t virt);

/* Before process_start: p drives the PCI device at bus:dev.fn (with bus
   mastering on, so it may DMA). When p ends, the device is stopped first:
   no more DMA into pages that are freed and handed out again. */
int driver_grant_pci(struct process *p, uint8_t bus, uint8_t dev, uint8_t fn);

/* Scheduler: switching from one process to another (either may be NULL). */
void driver_switch_io(struct process *from, struct process *to);

/* System call irq_ack: p has handled its IRQ, unmask it. */
int64_t driver_irq_ack(struct process *p, uint64_t irq);

/* p is exiting: give back its IRQs. */
void driver_process_exit(struct process *p);
