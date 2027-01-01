#pragma once

#include <stdint.h>

/*
 * The small part of PCI the kernel needs: enough to find a controller and
 * learn where its registers live, so it can hand them to the user-space
 * driver at launch. The driving itself stays in the driver; the kernel
 * only does what must happen before the driver runs.
 */

/* One Base Address Register, decoded. A device has up to six. */
enum pci_bar_kind {
    PCI_BAR_NONE = 0,           /* unused slot (or the upper half of a 64-bit BAR) */
    PCI_BAR_IO,                 /* registers in I/O port space: in/out */
    PCI_BAR_MEM,                /* registers in memory space: MMIO */
};

struct pci_bar {
    uint8_t  kind;              /* enum pci_bar_kind */
    uint8_t  is64;              /* a 64-bit memory BAR (it used the next slot too) */
    uint8_t  prefetch;          /* memory that acts like RAM (a framebuffer), not registers */
    uint64_t base;              /* first port, or physical address */
    uint64_t size;              /* bytes (ports, for I/O) the device decodes */
};

struct pci_device {
    uint8_t  bus, dev, fn;      /* where it sits on the bus */
    uint16_t vendor, device;    /* who made it / which part */
    uint8_t  class_code, subclass, prog_if;
    uint8_t  irq;               /* legacy interrupt line (0xFF = none) */
    struct pci_bar bar[6];
};

/* Pass as prog_if to pci_find_class to accept any programming interface. */
#define PCI_ANY 0xFFFF

/* Class codes the kernel looks for. */
#define PCI_CLASS_STORAGE        0x01
#define PCI_SUBCLASS_SATA        0x06
#define PCI_PROGIF_AHCI          0x01
#define PCI_SUBCLASS_NVM         0x08    /* non-volatile memory controller */
#define PCI_PROGIF_NVME          0x02
#define PCI_CLASS_SERIAL_BUS     0x0C
#define PCI_SUBCLASS_USB         0x03
#define PCI_PROGIF_XHCI          0x30   /* USB 3 (xHCI) */
#define PCI_CLASS_MULTIMEDIA     0x04
#define PCI_SUBCLASS_AUDIO       0x01   /* AC'97 and older audio */
#define PCI_SUBCLASS_HDA         0x03   /* Intel High Definition Audio */
#define PCI_CLASS_NETWORK        0x02
#define PCI_SUBCLASS_ETHERNET    0x00
#define PCI_CLASS_DISPLAY        0x03
#define PCI_CLASS_SYSTEM         0x08   /* base system peripherals */
#define PCI_SUBCLASS_SYSTEM_OTHER 0x80  /* e.g. VirtualBox's VMMDev */
#define PCI_SUBCLASS_VGA         0x00   /* a VGA-compatible graphics card */

/* Bits for pci_enable. */
#define PCI_ENABLE_IO     (1 << 0)      /* respond to I/O-space BARs */
#define PCI_ENABLE_MEMORY (1 << 1)      /* respond to memory-space BARs */
#define PCI_ENABLE_MASTER (1 << 2)      /* allow the device to do DMA */

uint32_t pci_config_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset);
void     pci_config_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset,
                            uint32_t value);

/* Find the first device with this class and subclass (and prog_if, unless
   PCI_ANY), decode its BARs and fill *out. Returns 0 if found, -1 if not.
   Finding changes nothing on the device; call pci_enable to turn it on. */
int pci_find_class(uint8_t class_code, uint8_t subclass, uint16_t prog_if,
                   struct pci_device *out);

/* The same, for the n-th such device (0: the first). */
int pci_find_class_nth(uint8_t class_code, uint8_t subclass, uint16_t prog_if, int n,
                       struct pci_device *out);

/* The n-th PCI function of all (bridges too), in bus order: 0, or -1 past
   the last. For hwreport. */
int pci_function_nth(int n, uint8_t *bus, uint8_t *dev, uint8_t *fn);

/* Turn on the given PCI_ENABLE_* bits in the device's command register. */
void pci_enable(const struct pci_device *d, uint32_t what);

/* The config-space offset of capability `id` (0 if the device has none). */
#define PCI_CAP_MSI   0x05
#define PCI_CAP_MSIX  0x11
uint8_t pci_find_cap(const struct pci_device *d, uint8_t id);

/*
 * Choose how the device interrupts, and set d->irq to the number its driver
 * is given (hardware/irq.h):
 *   PCI_IRQ_MSIX / PCI_IRQ_MSI  an MSI number 16..31; the device's legacy
 *                               line (INTx) is switched off;
 *   PCI_IRQ_LINE                its legacy PIC line, 1..15 (it has no MSI);
 *   PCI_IRQ_POLL                nothing usable (d->irq = PCI_IRQ_NONE): the
 *                               driver must poll.
 * MSI-X entry 0 is preferred, then MSI, then the line. A UEFI firmware may
 * not route the legacy lines at all (it expects an APIC-aware system), so a
 * line is only a guess there. Call after pci_enable (MSI-X sits in a BAR).
 */
#define PCI_IRQ_NONE 0xFF
enum { PCI_IRQ_POLL, PCI_IRQ_LINE, PCI_IRQ_MSI, PCI_IRQ_MSIX };
int pci_irq_setup(struct pci_device *d);
const char *pci_irq_kind_name(int kind);

/* "nomsi" on the command line: never use MSI (if a PC's MSI misbehaves). */
void pci_set_msi_allowed(int allowed);

/* For the AHCI launch code: the n-th AHCI controller (0: the first), with
   memory space and bus mastering turned on. */
struct pci_ahci {
    uint8_t  bus, dev, fn;
    uint16_t vendor, device;
    uint64_t abar;              /* physical base of the HBA registers (BAR5) */
    uint64_t abar_size;         /* bytes BAR5 decodes */
    uint8_t  irq;
};
int pci_find_ahci(int n, struct pci_ahci *out);
