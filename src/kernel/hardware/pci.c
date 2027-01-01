#include "pci.h"
#include "io.h"
#include "irq.h"
#include "lapic.h"
#include "../kernel.h"
#include "../memory/vmm.h"

/* PCI configuration mechanism #1: write a 32-bit address to one port, then
   read or write the selected word through the other. */
#define PCI_CONFIG_ADDRESS 0xCF8
#define PCI_CONFIG_DATA    0xCFC

/* Configuration-space byte offsets. */
#define PCI_OFF_ID       0x00   /* vendor (low 16), device (high 16) */
#define PCI_OFF_COMMAND  0x04   /* command (low 16), status (high 16) */
#define PCI_OFF_CLASS    0x08   /* revision, prog-if, subclass, class */
#define PCI_OFF_HEADER   0x0C   /* ..., header type (byte 2) */
#define PCI_OFF_BAR0     0x10   /* six BARs, 4 bytes apart */
#define PCI_OFF_INTR     0x3C   /* interrupt line (byte 0), pin (byte 1) */

/* Command-register bits. */
#define PCI_CMD_IO       (1 << 0)
#define PCI_CMD_MEMORY   (1 << 1)
#define PCI_CMD_MASTER   (1 << 2)
#define PCI_CMD_INTX_OFF (1 << 10)
#define PCI_STATUS_CAPS  (1u << (16 + 4))   /* in the COMMAND dword: a capability list */
#define PCI_OFF_CAPS     0x34

static uint32_t config_address(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset)
{
    return (uint32_t)0x80000000          /* bit 31: enable */
         | ((uint32_t)bus << 16)
         | ((uint32_t)dev << 11)
         | ((uint32_t)fn  << 8)
         | (offset & 0xFC);
}

uint32_t pci_config_read32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset)
{
    outl(PCI_CONFIG_ADDRESS, config_address(bus, dev, fn, offset));
    return inl(PCI_CONFIG_DATA);
}

void pci_config_write32(uint8_t bus, uint8_t dev, uint8_t fn, uint8_t offset,
                        uint32_t value)
{
    outl(PCI_CONFIG_ADDRESS, config_address(bus, dev, fn, offset));
    outl(PCI_CONFIG_DATA, value);
}

/*
 * Decode the six BARs. The low bits of a BAR say what it is:
 *   bit 0 = 1          -> I/O space; the base is bits 31..2
 *   bit 0 = 0          -> memory; bits 2..1 = 00 (32-bit) or 10 (64-bit,
 *                         the next BAR holds the upper 32 bits)
 * The size is found by the classic probe: write all ones, read back. The
 * device keeps the address bits it cannot change at zero, so the value
 * read back, with the flag bits masked off, is ~(size - 1). Then the
 * original value is written back. Decoding is switched off meanwhile, so
 * the device never answers at the bogus all-ones address.
 */
static void decode_bars(struct pci_device *d)
{
    uint8_t b = d->bus, v = d->dev, f = d->fn;
    uint32_t cmd = pci_config_read32(b, v, f, PCI_OFF_COMMAND);
    pci_config_write32(b, v, f, PCI_OFF_COMMAND,
                       cmd & ~(uint32_t)(PCI_CMD_IO | PCI_CMD_MEMORY));

    for (int i = 0; i < 6; i++) {
        struct pci_bar *bar = &d->bar[i];
        bar->kind = PCI_BAR_NONE;
        bar->is64 = 0;
        bar->prefetch = 0;
        bar->base = bar->size = 0;

        uint8_t off = (uint8_t)(PCI_OFF_BAR0 + 4 * i);
        uint32_t orig = pci_config_read32(b, v, f, off);
        pci_config_write32(b, v, f, off, 0xFFFFFFFF);
        uint32_t probe = pci_config_read32(b, v, f, off);
        pci_config_write32(b, v, f, off, orig);

        if (orig & 1) {                             /* I/O */
            uint32_t mask = probe & 0xFFFFFFFC;
            if (!mask)
                continue;
            mask |= 0xFFFF0000;     /* I/O space is 16-bit; the high half may read 0 */
            bar->kind = PCI_BAR_IO;
            bar->base = orig & 0xFFFC;
            bar->size = (uint32_t)(~mask + 1);
            continue;
        }

        uint64_t base = orig & 0xFFFFFFF0;
        uint64_t mask = (uint64_t)(probe & 0xFFFFFFF0) | 0xFFFFFFFF00000000ull;
        int is64 = ((orig >> 1) & 3) == 2;
        if (is64 && i < 5) {                        /* upper half in the next BAR */
            uint8_t hi_off = (uint8_t)(off + 4);
            uint32_t hi = pci_config_read32(b, v, f, hi_off);
            pci_config_write32(b, v, f, hi_off, 0xFFFFFFFF);
            uint32_t hi_probe = pci_config_read32(b, v, f, hi_off);
            pci_config_write32(b, v, f, hi_off, hi);
            base |= (uint64_t)hi << 32;
            mask = (mask & 0xFFFFFFFF) | ((uint64_t)hi_probe << 32);
        }
        if (!(probe & 0xFFFFFFF0) && !is64)
            continue;                               /* unimplemented BAR */

        bar->kind = PCI_BAR_MEM;
        bar->is64 = (uint8_t)is64;
        bar->prefetch = (uint8_t)((orig >> 3) & 1);
        bar->base = base;
        bar->size = ~mask + 1;
        if (is64)
            i++;                                    /* skip the upper half */
    }

    pci_config_write32(b, v, f, PCI_OFF_COMMAND, cmd);   /* decoding back as it was */
}

int pci_find_class(uint8_t class_code, uint8_t subclass, uint16_t prog_if,
                   struct pci_device *out)
{
    return pci_find_class_nth(class_code, subclass, prog_if, 0, out);
}

int pci_function_nth(int n, uint8_t *bus_out, uint8_t *dev_out, uint8_t *fn_out)
{
    for (uint16_t bus = 0; bus < 256; bus++) {
        for (uint8_t dev = 0; dev < 32; dev++) {
            uint8_t functions = 1;
            for (uint8_t fn = 0; fn < functions; fn++) {
                uint32_t id = pci_config_read32((uint8_t)bus, dev, fn, PCI_OFF_ID);
                if ((id & 0xFFFF) == 0xFFFF)
                    continue;
                uint32_t header = pci_config_read32((uint8_t)bus, dev, fn, PCI_OFF_HEADER);
                if (fn == 0 && ((header >> 16) & 0x80))
                    functions = 8;
                if (n-- > 0)
                    continue;
                *bus_out = (uint8_t)bus;
                *dev_out = dev;
                *fn_out = fn;
                return 0;
            }
        }
    }
    return -1;
}

int pci_find_class_nth(uint8_t class_code, uint8_t subclass, uint16_t prog_if, int n,
                       struct pci_device *out)
{
    for (uint16_t bus = 0; bus < 256; bus++) {
        for (uint8_t dev = 0; dev < 32; dev++) {
            uint8_t functions = 1;      /* at least function 0 */
            for (uint8_t fn = 0; fn < functions; fn++) {
                uint32_t id = pci_config_read32((uint8_t)bus, dev, fn, PCI_OFF_ID);
                if ((id & 0xFFFF) == 0xFFFF)
                    continue;           /* no function in this slot */

                /* A multifunction device (header-type bit 7) may have more. */
                uint32_t header = pci_config_read32((uint8_t)bus, dev, fn, PCI_OFF_HEADER);
                if (fn == 0 && ((header >> 16) & 0x80))
                    functions = 8;
                if (((header >> 16) & 0x7F) != 0)
                    continue;           /* only ordinary devices (not bridges) have 6 BARs */

                uint32_t cls = pci_config_read32((uint8_t)bus, dev, fn, PCI_OFF_CLASS);
                uint8_t c = (cls >> 24) & 0xFF, s = (cls >> 16) & 0xFF, p = (cls >> 8) & 0xFF;
                if (c != class_code || s != subclass)
                    continue;
                if (prog_if != PCI_ANY && p != prog_if)
                    continue;
                if (n-- > 0)
                    continue;           /* an earlier one: the caller wants a later */

                uint32_t intr = pci_config_read32((uint8_t)bus, dev, fn, PCI_OFF_INTR);
                out->bus = (uint8_t)bus;
                out->dev = dev;
                out->fn = fn;
                out->vendor = id & 0xFFFF;
                out->device = id >> 16;
                out->class_code = c;
                out->subclass = s;
                out->prog_if = p;
                out->irq = intr & 0xFF;
                decode_bars(out);
                return 0;
            }
        }
    }
    return -1;
}

void pci_enable(const struct pci_device *d, uint32_t what)
{
    uint32_t cmd = pci_config_read32(d->bus, d->dev, d->fn, PCI_OFF_COMMAND);
    if (what & PCI_ENABLE_IO)     cmd |= PCI_CMD_IO;
    if (what & PCI_ENABLE_MEMORY) cmd |= PCI_CMD_MEMORY;
    if (what & PCI_ENABLE_MASTER) cmd |= PCI_CMD_MASTER;
    pci_config_write32(d->bus, d->dev, d->fn, PCI_OFF_COMMAND, cmd);
}

int pci_find_ahci(int n, struct pci_ahci *out)
{
    struct pci_device d;
    if (pci_find_class_nth(PCI_CLASS_STORAGE, PCI_SUBCLASS_SATA, PCI_PROGIF_AHCI, n, &d) < 0)
        return -1;
    pci_enable(&d, PCI_ENABLE_MEMORY | PCI_ENABLE_MASTER);

    out->bus = d.bus;
    out->dev = d.dev;
    out->fn = d.fn;
    out->vendor = d.vendor;
    out->device = d.device;
    out->abar = d.bar[5].base;      /* the ABAR is BAR5 */
    out->abar_size = d.bar[5].kind == PCI_BAR_MEM ? d.bar[5].size : 0;
    out->irq = d.irq;
    return 0;
}

/* --- interrupts: MSI and MSI-X ---------------------------------------- */

static int msi_allowed = 1;

void pci_set_msi_allowed(int allowed)
{
    msi_allowed = allowed;
}

/* Capabilities form a linked list in config space: each starts with its ID
   and the offset of the next. The count guards against a looped list. */
uint8_t pci_find_cap(const struct pci_device *d, uint8_t id)
{
    if (!(pci_config_read32(d->bus, d->dev, d->fn, PCI_OFF_COMMAND) & PCI_STATUS_CAPS))
        return 0;
    uint8_t off = (uint8_t)(pci_config_read32(d->bus, d->dev, d->fn, PCI_OFF_CAPS) & 0xFC);
    for (int n = 0; off >= 0x40 && n < 48; n++) {
        uint32_t head = pci_config_read32(d->bus, d->dev, d->fn, off);
        if ((head & 0xFF) == id)
            return off;
        off = (uint8_t)((head >> 8) & 0xFC);
    }
    return 0;
}

/* The upper 16 bits of a capability's first dword: its message control. */
static uint16_t cap_control(const struct pci_device *d, uint8_t cap)
{
    return (uint16_t)(pci_config_read32(d->bus, d->dev, d->fn, cap) >> 16);
}

static void set_cap_control(const struct pci_device *d, uint8_t cap, uint16_t ctl)
{
    uint32_t head = pci_config_read32(d->bus, d->dev, d->fn, cap);
    pci_config_write32(d->bus, d->dev, d->fn, cap, (head & 0xFFFF) | (uint32_t)ctl << 16);
}

static void intx_off(const struct pci_device *d)
{
    uint32_t cmd = pci_config_read32(d->bus, d->dev, d->fn, PCI_OFF_COMMAND);
    /* (Writing the status half back clears its error bits; that is fine.) */
    pci_config_write32(d->bus, d->dev, d->fn, PCI_OFF_COMMAND, cmd | PCI_CMD_INTX_OFF);
}

/* The message: written to a local APIC's address, with the vector as data
   (fixed delivery, edge-triggered: all zeros in the other bits). Bits
   19..12 name the processor (its APIC ID); first this one, CPU 0 during
   boot, then irq_spread() may send it elsewhere (msi_retarget). */
static uint32_t msi_address_for(uint32_t apic_id)
{
    return 0xFEE00000u | (apic_id & 0xFF) << 12;
}

static uint32_t msi_address(void)
{
    return msi_address_for(lapic_id());
}

/* Where each MSI's address register is, to write it again. */
static struct msi_place {
    uint8_t bus, dev, fn, cap;
    volatile uint32_t *entry;           /* MSI-X: its table entry; MSI: NULL */
} msi_places[IRQ_COUNT - IRQ_MSI_FIRST];

static void msi_retarget(void *ctx, uint32_t apic_id)
{
    struct msi_place *m = ctx;
    if (m->entry) {
        m->entry[3] = 1;                /* masked while it changes */
        m->entry[0] = msi_address_for(apic_id);
        m->entry[3] = 0;
    } else {
        /* One 32-bit write: the device sends to the old address or the
           new, never half of each. */
        pci_config_write32(m->bus, m->dev, m->fn, (uint8_t)(m->cap + 4), msi_address_for(apic_id));
    }
}

static void remember_msi(const struct pci_device *d, uint8_t cap, int irq,
                         volatile uint32_t *entry)
{
    struct msi_place *m = &msi_places[irq - IRQ_MSI_FIRST];
    *m = (struct msi_place){ d->bus, d->dev, d->fn, cap, entry };
    irq_set_retarget((uint8_t)irq, msi_retarget, m);
}

/* MSI-X: a table of {address, data, mask} entries in one of the BARs. We use
   entry 0 only. */
static int setup_msix(struct pci_device *d, uint8_t cap, int irq)
{
    uint16_t ctl = cap_control(d, cap);
    uint32_t table = pci_config_read32(d->bus, d->dev, d->fn, (uint8_t)(cap + 4));
    /* The low 3 bits name the BAR holding the table: 0..5 (6 and 7 are
       reserved: d->bar has 6 entries). */
    if ((table & 7) > 5)
        return 0;
    const struct pci_bar *bar = &d->bar[table & 7];
    if (bar->kind != PCI_BAR_MEM || !bar->base || (uint64_t)(table & ~7u) + 16 > bar->size)
        return 0;
    volatile uint32_t *e = vmm_map_mmio(bar->base + (table & ~7u), 16);
    if (!e)
        return 0;

    /* Memory decoding must be on to reach the table; mask the whole function
       while entry 0 is written, then enable. */
    uint32_t cmd = pci_config_read32(d->bus, d->dev, d->fn, PCI_OFF_COMMAND);
    pci_config_write32(d->bus, d->dev, d->fn, PCI_OFF_COMMAND, cmd | PCI_CMD_MEMORY);
    set_cap_control(d, cap, (uint16_t)(ctl | 1u << 15 | 1u << 14));     /* enable + mask all */
    e[0] = msi_address();
    e[1] = 0;
    e[2] = (uint32_t)IRQ_VECTOR(irq);
    e[3] = 0;                                   /* entry 0 unmasked */
    remember_msi(d, cap, irq, e);
    intx_off(d);
    set_cap_control(d, cap, (uint16_t)((ctl | 1u << 15) & ~(1u << 14)));
    return 1;
}

/* MSI: the address and data registers sit in the capability itself. */
static int setup_msi(struct pci_device *d, uint8_t cap, int irq)
{
    uint16_t ctl = cap_control(d, cap);
    int is64 = (ctl & (1u << 7)) != 0;
    uint8_t b = d->bus, v = d->dev, f = d->fn;

    pci_config_write32(b, v, f, (uint8_t)(cap + 4), msi_address());
    if (is64)
        pci_config_write32(b, v, f, (uint8_t)(cap + 8), 0);
    uint8_t data = (uint8_t)(cap + (is64 ? 12 : 8));
    uint32_t old = pci_config_read32(b, v, f, data);
    pci_config_write32(b, v, f, data, (old & 0xFFFF0000u) | (uint32_t)IRQ_VECTOR(irq));
    if (ctl & (1u << 8))                        /* per-vector masking: unmask vector 0 */
        pci_config_write32(b, v, f, (uint8_t)(cap + (is64 ? 16 : 12)), 0);
    remember_msi(d, cap, irq, NULL);
    intx_off(d);
    /* One message (multiple-message enable, bits 6..4, = 0), then enable. */
    set_cap_control(d, cap, (uint16_t)((ctl & ~(7u << 4)) | 1u));
    return 1;
}

int pci_irq_setup(struct pci_device *d)
{
    if (msi_allowed && lapic_ok()) {
        uint8_t msix = pci_find_cap(d, PCI_CAP_MSIX), msi = pci_find_cap(d, PCI_CAP_MSI);
        int irq = msix || msi ? irq_msi_alloc() : -1;
        int kind = PCI_IRQ_POLL;
        if (irq >= 0 && msix && setup_msix(d, msix, irq))
            kind = PCI_IRQ_MSIX;
        else if (irq >= 0 && msi && setup_msi(d, msi, irq))
            kind = PCI_IRQ_MSI;
        if (kind != PCI_IRQ_POLL) {
            d->irq = (uint8_t)irq;
            return kind;
        }
        /* (A number whose setup failed stays allocated: there are 16.) */
    }
    /* The legacy line: 0 and 2 are the timer and the cascade, 0xFF means
       none, and 16 and up would need an I/O APIC. */
    if (d->irq == 0 || d->irq == 2 || d->irq >= IRQ_MSI_FIRST) {
        d->irq = PCI_IRQ_NONE;
        return PCI_IRQ_POLL;
    }
    return PCI_IRQ_LINE;
}

const char *pci_irq_kind_name(int kind)
{
    switch (kind) {
    case PCI_IRQ_MSIX: return "MSI-X";
    case PCI_IRQ_MSI:  return "MSI";
    case PCI_IRQ_LINE: return "IRQ line";
    default:           return "no interrupt (polled)";
    }
}
