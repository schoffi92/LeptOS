/*
 * main.c - lept kernel C entry point.
 *
 * Called from start.asm in 64-bit long mode with the first 4 GiB
 * identity-mapped. For now it brings up the kernel console (VGA text mode
 * plus COM1 serial), checks the Multiboot2 handoff and prints what GRUB
 * gave us: command line, memory map and modules (the virtual drive).
 */

#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>

#include "kernel.h"
#include "console.h"
#include "multiboot2.h"
#include "hardware/gdt.h"
#include "hardware/idt.h"
#include "hardware/io.h"
#include "hardware/pic.h"
#include "hardware/timer.h"
#include "hardware/smp.h"
#include "hardware/virt.h"
#include "hardware/pci.h"
#include "hardware/lapic.h"
#include "hardware/power.h"
#include "hardware/acpi.h"
#include "hardware/cpuprot.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "memory/heap.h"
#include "process/process.h"
#include "process/ipc.h"

#include "boot_modules.h"
#include <rat/display.h>
#include <rat/svga.h>
#include <rat/nic_ids.h>
#include "klog.h"
#include "crash.h"
#include "hwinfo.h"
#include "process/sched.h"
#include "hardware/cpu.h"
#include "hardware/fpu.h"
#include "hardware/random.h"

/* ------------------------------------------------------------------------ */
/* Freestanding helpers (the compiler may emit calls to these)              */
/* ------------------------------------------------------------------------ */

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = dst;
    while (n--)
        *d++ = (uint8_t)c;
    return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = dst;
    const uint8_t *s = src;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        while (n--)
            d[n] = s[n];
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x - *y;
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Multiboot2 information                                                   */
/* ------------------------------------------------------------------------ */

static const char *mmap_type_name(uint32_t type)
{
    switch (type) {
    case MB2_MMAP_USABLE: return "usable";
    case MB2_MMAP_RESERVED: return "reserved";
    case MB2_MMAP_ACPI_RECLAIMABLE: return "ACPI reclaimable";
    case MB2_MMAP_ACPI_NVS: return "ACPI NVS";
    case MB2_MMAP_BAD: return "bad memory";
    default: return "unknown";
    }
}

/* Kernel command line from GRUB (the text after the kernel path in grub.cfg).
   Copied, not pointed to: GRUB's data is not reachable at its old address
   once vmm_init switches page tables. */
static char boot_cmdline[256];

const char *boot_command_line(void)
{
    return boot_cmdline;
}

static int str_contains(const char *haystack, const char *needle)
{
    for (; *haystack; haystack++) {
        const char *h = haystack, *n = needle;
        while (*n && *h == *n) {
            h++;
            n++;
        }
        if (!*n)
            return 1;
    }
    return 0;
}

/* rootsize= on the command line: how big diskinit makes the RatFS
   partition of a blank disk. "10%" gives the percentage in *pct; "4G",
   "512M" or a bare number (MiB) gives MiB in *mib. Both 0 without it (or
   with a value that does not parse): diskinit's default. */
static void parse_rootsize(uint64_t *mib, uint64_t *pct)
{
    *mib = *pct = 0;
    const char *key = "rootsize=";
    for (const char *h = boot_cmdline; *h; h++) {
        const char *a = h, *k = key;
        while (*k && *a == *k) {
            a++;
            k++;
        }
        if (*k)
            continue;
        uint64_t v = 0;
        int digits = 0;
        while (*a >= '0' && *a <= '9' && v < (1ull << 40)) {
            v = v * 10 + (uint64_t)(*a++ - '0');
            digits++;
        }
        if (!digits)
            return;
        if (*a == '%')
            *pct = v > 0 && v < 100 ? v : 0;
        else if (*a == 'G' || *a == 'g')
            *mib = v * 1024;
        else if (*a == 'T' || *a == 't')
            *mib = v * 1024 * 1024;
        else
            *mib = v;                   /* M, m or nothing: MiB */
        return;
    }
}

/* root= on the command line: the MBR signature (8 hex digits, bytes
   440-443 as a little-endian number) of the disk the system runs from. The
   installer writes it into the disk's grub.cfg; the storage drivers get it,
   and the one whose disk carries it serves that disk as "disk" as well.
   Returned as ROOT_GIVEN | signature, or 0 without it: then the first
   storage driver is "disk", as before there was a choice.

   root=ram: no disk is the system's (ROOT_GIVEN | 0; signatures are never
   0, a blank disk's is). The system runs from the RAM drive and every disk
   is left alone, so the installer may erase any of them. If root= is given
   twice (a menu entry adding root=ram to the disk's own), the last counts. */
#define ROOT_GIVEN (1ull << 32)

/* A storage driver just started: wait until it serves its disk (it has
   registered a name) or has ended (no disk), at most 10 s, so the disks are
   there before diskinit and fs look for them, and the first one to serve
   "disk" is always the same one. */
static void wait_for_storage(struct process *p)
{
    for (int ms = 0; ms < 10000; ms += 10) {
        if (ipc_has_name(p->pid) || p->state == PROCESS_ZOMBIE)
            return;
        task_sleep_ms(10);
    }
    kprintf("Driver '%s' (pid %lu) has no disk after 10 s; going on\n", p->name, p->pid);
}

static uint64_t parse_root(void)
{
    uint64_t found = 0;                 /* the last root= counts */
    for (const char *h = boot_cmdline; *h; h++) {
        if (h != boot_cmdline && h[-1] != ' ')
            continue;                   /* "root=" must start a word */
        const char *a = h, *k = "root=";
        while (*k && *a == *k) {
            a++;
            k++;
        }
        if (*k)
            continue;
        if (a[0] == 'r' && a[1] == 'a' && a[2] == 'm' && (a[3] == ' ' || a[3] == '\0')) {
            found = ROOT_GIVEN;
            continue;
        }
        uint64_t v = 0;
        int digits = 0;
        for (; digits < 8; digits++, a++) {
            char c = *a;
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 :
                    c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0)
                break;
            v = v << 4 | (uint64_t)d;
        }
        found = digits == 8 ? ROOT_GIVEN | v : 0;
    }
    return found;
}

/* ---- Storage drivers ------------------------------------------------------ */

/* What ahcid and nvmed get in arg1, beside root= (bits 0-32, parse_root):
   which disk this driver serves (bits 48-55: the n in sata<n> / nvme<n>)
   and, for ahcid, its port (bits 40-44) and what it is for: a disk (bit
   45) or the CD/DVD drives (46). */
#define STORAGE_INDEX(n)   ((uint64_t)(n) << 48)
#define AHCI_PORT(p)       ((uint64_t)(p) << 40)
#define AHCI_HAS_DISK      (1ull << 45)
#define AHCI_DRIVES        (1ull << 46)

#define AHCI_REG_GHC   0x04
#define AHCI_REG_PI    0x0C
#define AHCI_GHC_AE    (1u << 31)
#define AHCI_PX_SIG    0x24
#define AHCI_PX_SSTS   0x28
#define AHCI_SIG_ATAPI 0xEB140101u
#define AHCI_SIG_SEMB  0xC33C0101u
#define AHCI_SIG_PM    0x96690101u

struct storage_count {
    unsigned sata, nvme;
};

/* Start one storage driver with registers at `vbase`; 0 if it runs. */
static int start_storage_driver(const char *module, const struct boot_module *m,
                                uint64_t phys, uint64_t size, uint64_t vbase,
                                uint8_t bus, uint8_t dev, uint8_t fn, uint64_t arg1)
{
    struct process *p = process_create(module, boot_module_data(m), boot_module_size(m),
                                       vbase, arg1);
    if (p && driver_grant_mmio(p, phys, size, vbase) == 0 &&
        driver_grant_pci(p, bus, dev, fn) == 0) {
        process_start(p);
        kprintf("Driver '%s' (pid %lu) started\n", module, p->pid);
        wait_for_storage(p);
        process_detach(p);              /* a service: nobody waits for it */
        return 0;
    }
    kprintf("Driver '%s' could not be created or mapped\n", module);
    if (p)
        process_discard(p);             /* created, never started: freed */
    return -1;
}

/* "1 3 4" for the bits of `mask`, "none" for none (one kprintf, so the
   line is not split by others'). `out` holds 100 bytes. */
static void port_list(uint32_t mask, char *out)
{
    char *o = out;
    for (uint32_t port = 0; port < 32; port++) {
        if (!(mask & (1u << port)))
            continue;
        if (o != out)
            *o++ = ' ';
        if (port >= 10)
            *o++ = (char)('0' + port / 10);
        *o++ = (char)('0' + port % 10);
    }
    if (o == out) {
        const char *none = "none";
        while (*none)
            *o++ = *none++;
    }
    *o = '\0';
}

#define AHCI_ABAR_VBASE 0x40000000ull   /* where ahcid sees the HBA */
#define AHCI_ABAR_MAX   0x2000ull       /* host control + up to 32 ports */

static void start_ahci(struct storage_count *count)
{
    const struct boot_module *ahcid = boot_module_find("ahcid");
    int drives_served = 0;
    struct pci_ahci hba;
    int n = 0;
    for (; pci_find_ahci(n, &hba) == 0; n++) {
        if (!ahcid) {
            kprintf("No AHCI driver: the 'ahcid' module is missing\n");
            return;
        }
        if (hba.abar_size < 0x100 || !hba.abar) {
            /* Not even the host control registers: a broken BAR. */
            kprintf("AHCI controller with a %lu-byte register block: not started\n",
                    hba.abar_size);
            continue;
        }
        /* What BAR5 decodes, no more: past it may lie another device's
           registers. (Only the ports it has are used.) */
        uint64_t size = hba.abar_size < AHCI_ABAR_MAX ? hba.abar_size : AHCI_ABAR_MAX;
        volatile uint32_t *regs = vmm_map_mmio(hba.abar, size);
        if (!regs) {
            kprintf("AHCI controller: its registers cannot be mapped\n");
            continue;
        }
        regs[AHCI_REG_GHC / 4] |= AHCI_GHC_AE;
        uint32_t pi = regs[AHCI_REG_PI / 4];
        uint32_t disks = 0, drives = 0;
        for (uint32_t port = 0; port < 32 && 0x100 + (port + 1) * 0x80 <= size; port++) {
            if (!(pi & (1u << port)))
                continue;
            volatile uint32_t *pr = &regs[(0x100 + port * 0x80) / 4];
            if ((pr[AHCI_PX_SSTS / 4] & 0xF) != 3)
                continue;                   /* nothing there (or no link) */
            uint32_t sig = pr[AHCI_PX_SIG / 4];
            if (sig == AHCI_SIG_ATAPI)
                drives |= 1u << port;
            else if (sig != AHCI_SIG_SEMB && sig != AHCI_SIG_PM)
                disks |= 1u << port;
        }
        kprintf("AHCI controller %d at %02x:%02x.%u (vendor %04x device %04x), ABAR %lx\n",
                n, hba.bus, hba.dev, hba.fn, hba.vendor, hba.device, hba.abar);
        char dlist[100], clist[100];
        port_list(disks, dlist);
        port_list(drives, clist);
        kprintf("  disks on ports: %s; CD/DVD drives on: %s\n", dlist, clist);
        if (drives && drives_served)
            kprintf("  its CD/DVD drives are not served (only one controller's are)\n");
        for (uint32_t port = 0; port < 32; port++) {
            if (!(disks & (1u << port)))
                continue;
            if (count->sata == 256)
                break;
            uint64_t arg = parse_root() | STORAGE_INDEX(count->sata) | AHCI_PORT(port) |
                           AHCI_HAS_DISK;
            if (start_storage_driver("ahcid", ahcid, hba.abar, size, AHCI_ABAR_VBASE,
                                     hba.bus, hba.dev, hba.fn, arg) == 0)
                count->sata++;
        }
        /* The CD/DVD drives have a driver of their own: one that spins a bad
           disc for half a minute must not keep the system's disk waiting. */
        if (drives && !drives_served &&
            start_storage_driver("ahcid", ahcid, hba.abar, size, AHCI_ABAR_VBASE, hba.bus,
                                 hba.dev, hba.fn, parse_root() | AHCI_DRIVES) == 0)
            drives_served = 1;
    }
    if (n == 0)
        kprintf("No AHCI controller on the PCI bus; AHCI driver not started\n");
}

#define HDA_MAX 4               /* HD Audio controllers: more are left alone */

/* Start hdad for one HD Audio controller: one memory BAR (BAR0) with all
   its registers, mapped into the driver (cache-disabled) at HDA_REGS_VBASE;
   main(that address, IRQ). */
static void start_hda(struct pci_device *hda)
{
    const uint64_t HDA_REGS_VBASE = 0x40000000;
    const struct boot_module *hdad = boot_module_find("hdad");
    int how;
    if (!hdad || hda->bar[0].kind != PCI_BAR_MEM || !hda->bar[0].size ||
        (how = pci_irq_setup(hda)) == PCI_IRQ_POLL)
        return;
    pci_enable(hda, PCI_ENABLE_MEMORY | PCI_ENABLE_MASTER);
    kprintf("  interrupts: %s %u\n", pci_irq_kind_name(how), hda->irq);
    struct process *p = process_create("hdad", boot_module_data(hdad), boot_module_size(hdad),
                                       HDA_REGS_VBASE, hda->irq);
    if (p &&
        driver_grant_mmio(p, hda->bar[0].base, hda->bar[0].size, HDA_REGS_VBASE) == 0 &&
        driver_grant_pci(p, hda->bus, hda->dev, hda->fn) == 0 &&
        driver_grant_irq(p, hda->irq) == 0) {
        process_start(p);
        kprintf("Driver 'hdad' (pid %lu) started\n", p->pid);
        process_detach(p);
    } else {
        kprintf("HD Audio driver could not be created or granted its registers/IRQ\n");
        if (p)
            process_discard(p);     /* created, never started: freed */
    }
}

#define NVME_REGS_VBASE 0x40000000ull

static void start_nvme(struct storage_count *count)
{
    const struct boot_module *nvmed = boot_module_find("nvmed");
    struct pci_device nvme;
    int n = 0;
    for (; pci_find_class_nth(PCI_CLASS_STORAGE, PCI_SUBCLASS_NVM, PCI_PROGIF_NVME, n,
                              &nvme) == 0; n++) {
        if (!nvmed || nvme.bar[0].kind != PCI_BAR_MEM || !nvme.bar[0].size) {
            kprintf("NVMe controller found, but no 'nvmed' module or no register BAR\n");
            continue;
        }
        kprintf("NVMe controller %d at %02x:%02x.%u (vendor %04x device %04x), BAR0 %lx "
                "(%lu KiB)\n", n, nvme.bus, nvme.dev, nvme.fn, nvme.vendor, nvme.device,
                nvme.bar[0].base, nvme.bar[0].size / 1024);
        if (count->nvme == 256)
            break;
        pci_enable(&nvme, PCI_ENABLE_MEMORY | PCI_ENABLE_MASTER);
        /* It polls, so it gets no IRQ. */
        if (start_storage_driver("nvmed", nvmed, nvme.bar[0].base, nvme.bar[0].size,
                                 NVME_REGS_VBASE, nvme.bus, nvme.dev, nvme.fn,
                                 parse_root() | STORAGE_INDEX(count->nvme)) == 0)
            count->nvme++;
    }
    if (n == 0)
        kprintf("No NVMe controller on the PCI bus\n");
}

static void parse_multiboot(const struct mb2_info *mbi)
{
    uint64_t usable = 0;
    int modules = 0;

    mb2_for_each_tag(tag, mbi) {
        switch (tag->type) {
        case MB2_TAG_CMDLINE: {
            const char *src = ((const struct mb2_tag_string *)tag)->string;
            size_t i = 0;
            for (; src[i] && i < sizeof(boot_cmdline) - 1; i++)
                boot_cmdline[i] = src[i];
            boot_cmdline[i] = '\0';
            kprintf("  cmdline:    '%s'\n", boot_cmdline);
            break;
        }

        case MB2_TAG_BOOTLOADER:
            kprintf("  bootloader: %s\n", ((const struct mb2_tag_string *)tag)->string);
            hwinfo_note_bootloader(((const struct mb2_tag_string *)tag)->string);
            break;

        case MB2_TAG_EFI32:
        case MB2_TAG_EFI64:
            hwinfo_note_uefi();
            break;

        case MB2_TAG_BASIC_MEMINFO: {
            const struct mb2_tag_basic_meminfo *m = (const void *)tag;
            kprintf("  memory:     %u KiB lower, %u KiB upper\n", m->mem_lower, m->mem_upper);
            break;
        }

        case MB2_TAG_MODULE: {
            const struct mb2_tag_module *m = (const void *)tag;
            kprintf("  module:     %08x-%08x (%u KiB) '%s'\n",
                    m->mod_start, m->mod_end,
                    (m->mod_end - m->mod_start) / 1024, m->cmdline);
            boot_module_add(m->cmdline, m->mod_start, m->mod_end);
            modules++;
            break;
        }

        case MB2_TAG_MMAP: {
            const struct mb2_tag_mmap *m = (const void *)tag;
            kprintf("  memory map:\n");
            mb2_for_each_mmap_entry(en, m) {
                kprintf("    %016lx-%016lx %s\n",
                        en->addr, en->addr + en->len - 1, mmap_type_name(en->type));
                hwinfo_note_mem(en->addr, en->len, en->type);
                if (en->type == MB2_MMAP_USABLE)
                    usable += en->len;
            }
            break;
        }

        /* UEFI firmware has no BIOS area to scan for the ACPI tables; GRUB
           copies the RSDP into these tags instead. Prefer the 2.0 one. */
        case MB2_TAG_ACPI_OLD:
        case MB2_TAG_ACPI_NEW: {
            const struct mb2_tag *t = tag;
            int is_new = t->type == MB2_TAG_ACPI_NEW;
            if (acpi_set_rsdp((const uint8_t *)t + sizeof *t, t->size - sizeof *t, is_new))
                kprintf("  ACPI:       RSDP %s from the boot loader\n",
                        is_new ? "2.0+" : "1.0");
            break;
        }

        default:
            break;
        }
    }

    kprintf("  usable RAM: %lu MiB, %d module(s)\n", usable / (1024 * 1024), modules);
    if (modules == 0)
        kprintf("  warning: no virtual drive module loaded\n");
}

/* Quick sanity check of the physical memory manager. */
static void pmm_self_test(void)
{
    uint64_t free_before = pmm_free_page_count();
    uint64_t a = pmm_alloc_page();
    uint64_t b = pmm_alloc_page();
    uint64_t c = pmm_alloc_page();
    if (!a || !b || !c || a == b || b == c || a == c)
        panic("pmm self-test: bad allocation");

    /* A physical address becomes a usable pointer through the direct map.
       Write the whole page to prove it is real RAM. */
    volatile uint8_t *pa = phys_to_virt(a);
    memset((void *)pa, 0xAB, PAGE_SIZE);
    if (pa[PAGE_SIZE - 1] != 0xAB)
        panic("pmm self-test: page is not writable RAM");

    pmm_free_page(b);
    uint64_t d = pmm_alloc_page();

    kprintf("PMM test: got %lx %lx %lx, freed %lx, next alloc %lx (%s)\n",
            a, b, c, b, d, d == b ? "reused" : "NOT reused");

    /* DMA buffers stay below 4 GiB, whatever ordinary pages do (above it,
       when there is RAM there: they come from the highest zone first). */
    uint64_t dma = pmm_alloc_dma(2);
    if (!dma || dma + 2 * PAGE_SIZE > (4ull << 30))
        panic("pmm self-test: a DMA buffer is not below 4 GiB");
    if (a >= (4ull << 30))
        kprintf("PMM test: ordinary pages come from above 4 GiB, DMA from %lx\n", dma);
    pmm_free_page(dma);
    pmm_free_page(dma + PAGE_SIZE);

    pmm_free_page(a);
    pmm_free_page(c);
    pmm_free_page(d);
    if (pmm_free_page_count() != free_before)
        panic("pmm self-test: free page count does not match");
}

/* Check a few translations of the new page tables. */
#define VGA_PHYS 0xB8000    /* a known physical address for the direct map check */

static void vmm_self_test(void)
{
    extern char text_start[];

    if (vmm_translate((uint64_t)text_start) != kernel_image_phys((uint64_t)text_start))
        panic("vmm self-test: kernel code is not mapped where it was loaded");
    if (vmm_translate(kernel_image_phys((uint64_t)text_start)) != VMM_NOT_MAPPED)
        panic("vmm self-test: the old low kernel mapping is still there");
    if (vmm_translate(DIRECT_MAP_BASE + VGA_PHYS) != VGA_PHYS)
        panic("vmm self-test: direct map is wrong");
    if (vmm_translate(0) != VMM_NOT_MAPPED)
        panic("vmm self-test: page 0 is mapped");
    kprintf("VMM test: kernel at %lx -> physical %lx, low half empty\n",
            (uint64_t)text_start, vmm_translate((uint64_t)text_start));
}

/* Allocate, reuse and free heap blocks, then check everything merged back. */
static void heap_self_test(void)
{
    void *a = kmalloc(24);
    void *b = kmalloc(1000);
    void *c = kmalloc(5000);        /* spans more than one page */
    void *d = kmalloc(16);
    void *all[] = { a, b, c, d };

    for (int i = 0; i < 4; i++) {
        uint64_t p = (uint64_t)all[i];
        if (!p || (p & 15) || p < HEAP_BASE)
            panic("heap self-test: bad pointer");
    }
    memset(a, 1, 24);
    memset(b, 2, 1000);
    memset(c, 3, 5000);
    memset(d, 4, 16);

    /* Free a block in the middle: the next fitting request reuses it. */
    kfree(b);
    void *e = kmalloc(500);
    struct kheap_stats busy = kheap_get_stats();

    kfree(a);
    kfree(c);
    kfree(d);
    kfree(e);
    struct kheap_stats idle = kheap_get_stats();

    kprintf("Heap test: %lu blocks (%lu bytes used), freed block %s, "
            "after freeing all: %lu block, %lu KiB free\n",
            busy.blocks, busy.used_bytes, e == b ? "reused" : "NOT reused",
            idle.blocks, idle.free_bytes >> 10);
    if (idle.blocks != 1 || idle.used_bytes != 0)
        panic("heap self-test: free blocks were not merged");
}

/* Start the program in GRUB module `name` (no special rights). With
   `wait`, wait for it to exit and log its exit code. */
static void start_program_args(const char *name, int wait, uint64_t arg0, uint64_t arg1)
{
    const struct boot_module *m = boot_module_find(name);
    if (!m) {
        kprintf("Program '%s': no such boot module\n", name);
        return;
    }
    struct process *p = process_spawn(name, boot_module_data(m), boot_module_size(m),
                                      arg0, arg1);
    if (!p)
        return;
    if (!wait) {
        process_detach(p);
        return;
    }
    uint64_t pid = p->pid;
    uint64_t code = process_wait(p);
    kprintf("Program '%s' (pid %lu) exited with code %lu\n", name, pid, code);
}

/*
 * What the display server gets besides the framebuffer: the graphics card
 * (rat/display.h). Its memory BARs are mapped at DISPLAY_BAR_ADDRESS(i):
 * video memory (prefetchable) cacheable, registers cache-disabled; its I/O
 * BARs' ports are opened. *b records all of it for the display server.
 * Nothing found or nothing grantable is no error: the display server then
 * uses the framebuffer alone.
 */
static void display_grant_card(struct process *d, struct display_boot *b)
{
    struct pci_device card;
    if (pci_find_class(PCI_CLASS_DISPLAY, PCI_SUBCLASS_VGA, PCI_ANY, &card) != 0) {
        kprintf("No PCI graphics card: the display uses the boot framebuffer\n");
        return;
    }
    if (str_contains(boot_cmdline, "nogpu")) {
        kprintf("Graphics card %04x:%04x left alone (nogpu): the display uses the boot "
                "framebuffer\n", card.vendor, card.device);
        return;
    }
    pci_enable(&card, PCI_ENABLE_IO | PCI_ENABLE_MEMORY);
    b->pci_vendor = card.vendor;
    b->pci_device = card.device;
    b->pci_bus = card.bus;
    b->pci_dev = card.dev;
    b->pci_fn = card.fn;
    b->pci_irq = card.irq;
    b->pci_class = card.class_code;
    b->pci_subclass = card.subclass;
    b->pci_prog_if = card.prog_if;
    if (card.vendor == SVGA_PCI_VENDOR && card.device == SVGA_PCI_DEVICE &&
        card.bar[0].kind == PCI_BAR_IO)
        console_set_svga((uint16_t)card.bar[0].base);
    kprintf("Graphics card %04x:%04x at %02x:%02x.%u\n",
            card.vendor, card.device, card.bus, card.dev, card.fn);

    for (int i = 0; i < 6; i++) {
        const struct pci_bar *bar = &card.bar[i];
        struct display_bar *out = &b->bar[i];
        out->phys = bar->base;
        out->size = bar->size;
        out->prefetch = bar->prefetch;
        if (bar->kind == PCI_BAR_IO && bar->size && bar->base + bar->size <= 0x10000) {
            if (driver_grant_ports(d, (uint16_t)bar->base, (uint16_t)bar->size) == 0)
                out->kind = DISPLAY_BAR_IO;
        } else if (bar->kind == PCI_BAR_MEM && bar->size && !(bar->base & (PAGE_SIZE - 1))) {
            uint64_t size = bar->size < DISPLAY_BAR_MAX ? bar->size : DISPLAY_BAR_MAX;
            int r = bar->prefetch
                ? driver_grant_video(d, bar->base, size, DISPLAY_BAR_ADDRESS(i))
                : driver_grant_mmio(d, bar->base, size, DISPLAY_BAR_ADDRESS(i));
            if (r == 0) {
                out->kind = DISPLAY_BAR_MEM;
                out->addr = DISPLAY_BAR_ADDRESS(i);
            }
        }
        if (bar->kind != PCI_BAR_NONE)
            kprintf("  BAR%d: %s %lx, %lu %s%s%s\n", i, bar->kind == PCI_BAR_IO ? "ports" : "memory",
                    bar->base, bar->kind == PCI_BAR_IO ? bar->size : bar->size >> 10,
                    bar->kind == PCI_BAR_IO ? "ports" : "KiB",
                    bar->prefetch ? ", prefetchable" : "",
                    out->kind == DISPLAY_BAR_NONE ? " (not granted)" : "");
    }
}

static void start_program(const char *name, int wait)
{
    start_program_args(name, wait, 0, 0);
}

/* Scheduler demo tasks. ping and pong sleep between messages; spinner never
   gives up the CPU voluntarily, so the others only get to run because the
   timer interrupt takes the CPU away from it (preemption). */
static void ping_task(void *arg)
{
    (void)arg;
    for (int i = 1; i <= 5; i++) {
        kprintf("  [ping] %d of 5 (task %lu)\n", i, task_current()->id);
        task_sleep_ms(200);
    }
}

static void pong_task(void *arg)
{
    (void)arg;
    for (int i = 1; i <= 3; i++) {
        kprintf("  [pong] %d of 3 (task %lu)\n", i, task_current()->id);
        task_sleep_ms(350);
    }
}

static void spinner_task(void *arg)
{
    (void)arg;
    uint64_t start = timer_ticks(), loops = 0;
    while (timer_ticks() - start < 50)    /* busy for 50 ticks = 0.5 s */
        loops++;
    kprintf("  [spinner] busy-looped %lu times over 50 ticks without yielding\n", loops);
}

/* Deliberate crashes to check the exception and paging protections.
   Pick them from the GRUB menu (they put test=... on the command line). */
static uint8_t code_in_data[] = { 0xC3 };      /* "ret", but in a data page */

/* Endless recursion with a local buffer to eat the stack quickly. The
   buffer is used after the call, so gcc cannot turn it into a loop. */
static uint64_t recursion_depth;

static void stack_overflow(void)
{
    volatile uint8_t buffer[256];
    buffer[0] = (uint8_t)recursion_depth++;
    stack_overflow();
    buffer[1] = buffer[0];
}

static void run_boot_test(void)
{
    if (str_contains(boot_cmdline, "test=stackoverflow")) {
        kprintf("test=stackoverflow: recursing until the stack runs out\n");
        stack_overflow();
    }
    if (str_contains(boot_cmdline, "test=ud")) {
        kprintf("test=ud: executing ud2 (invalid opcode)\n");
        __asm__ volatile("ud2");
    }
    if (str_contains(boot_cmdline, "test=null")) {
        kprintf("test=null: reading from address 0\n");
        /* Through a volatile variable: a literal null dereference is
           undefined behaviour, and gcc may turn it into ud2 instead. */
        volatile uint64_t *volatile null_ptr = 0;
        (void)*null_ptr;
    }
    if (str_contains(boot_cmdline, "test=wp")) {
        extern char text_start[];   /* first byte of kernel code */
        kprintf("test=wp: writing into kernel code\n");
        *(volatile char *)text_start = 0;
    }
    if (str_contains(boot_cmdline, "test=doublefree")) {
        kprintf("test=doublefree: freeing the same block twice\n");
        void *p = kmalloc(64);
        kfree(p);
        kfree(p);
    }
    if (str_contains(boot_cmdline, "test=nx")) {
        kprintf("test=nx: calling code stored in a data page\n");
        ((void (*)(void))(uint64_t)code_in_data)();
    }
}

/* ------------------------------------------------------------------------ */
/* Entry point                                                              */
/* ------------------------------------------------------------------------ */

void kernel_main(uint32_t magic, uint64_t mbi_addr)
{
    /* Before anything can fault or panic: this processor's struct cpu in
       GS, and the big kernel lock, which kernel code always holds
       (hardware/smp.h). */
    smp_early_init();

    /* The screen comes first: GRUB may have switched to a graphics mode, and
       then nothing is visible until the console draws its own characters.
       The boot information is only trusted with the right magic number. */
    int boot_info_ok = magic == MB2_BOOT_MAGIC && !(mbi_addr & 7);
    console_init(boot_info_ok ? (const struct mb2_info *)mbi_addr : NULL);
    console_set_color(COLOR_LIGHT_GREY, COLOR_BLACK);
    console_clear();

    console_set_color(COLOR_LIGHT_CYAN, COLOR_BLACK);
    kprintf("LeptOS x86-64\n");
    console_set_color(COLOR_LIGHT_GREY, COLOR_BLACK);

    if (magic != MB2_BOOT_MAGIC)
        panic("not booted by a Multiboot2 loader");
    if (mbi_addr & 7)
        panic("Multiboot2 info is not 8-byte aligned");
    console_describe();

    gdt_init();
    kprintf("GDT loaded: kernel + user segments, TSS with double fault stack\n");
    idt_init();
    kprintf("IDT loaded: %d vectors\n", IDT_ENTRIES);

    kprintf("Multiboot2 info at %p:\n", (void *)mbi_addr);
    parse_multiboot((const struct mb2_info *)mbi_addr);

    pmm_init((const struct mb2_info *)mbi_addr);
    crash_claim();          /* the crash record's pages, before anyone else's */

    /* After this, mbi_addr and every other low physical address are no
       longer mapped: use phys_to_virt(). */
    vmm_init();
    kprintf("VMM: kernel page tables active, direct map at %lx, NX %s, video memory %s\n",
            DIRECT_MAP_BASE, vmm_nx_enabled() ? "on" : "not supported",
            vmm_wc_flags() ? "write-combining (PAT)" : "write-back (no PAT)");
    console_map_framebuffer();
    crash_init(boot_cmdline);   /* a record from the last boot? panic=<s> */
    vmm_self_test();
    pmm_self_test();
    heap_self_test();

    run_boot_test();

    /* The firmware's tables: the timers, power-off and reset need them. */
    acpi_init();

    /* Hardware interrupts: remap the PIC first; the local APIC, for
       message-signalled interrupts (MSI) and its timer (the PIC's lines
       keep arriving through it unchanged); then the tick and the clock;
       only then let interrupts in. */
    pic_init();
    lapic_init();
    if (str_contains(boot_cmdline, "nomsi")) {
        pci_set_msi_allowed(0);
        kprintf("MSI turned off (nomsi): devices use their IRQ lines\n");
    }
    timer_init(boot_cmdline);
    __asm__ volatile("sti");
    timer_report();

    fpu_init();             /* before any task exists: tasks copy its template */
    cpu_protect_init();     /* SMEP, UMIP: the CPU guards the kernel too */
    kprintf("FPU: %s, saved per task on every switch\n", fpu_describe());
    random_init();          /* self-test, then seed; interrupts add to it from now on */
    random_add(boot_cmdline, sizeof boot_cmdline);  /* in the next reseed */
    kprintf("Random: ChaCha20 + BLAKE2s self-test passed, seeded from %s\n", random_source());
    /* Virtual machines: can the processor run them? */
    virt_init(!str_contains(boot_cmdline, "nosvm") && !str_contains(boot_cmdline, "novmx"));
    smp_init(boot_cmdline);     /* the other cores: started, waiting for the scheduler */
    sched_init();
    smp_start_scheduling();     /* ... which they may join now */

    /* Scheduler demo (GRUB "Tests" menu): kernel tasks that sleep, and one
       that never yields, all sharing the CPU. Runs to the end first. */
    if (str_contains(boot_cmdline, "demo=sched")) {
        uint64_t before = sched_task_count();
        task_create("ping", ping_task, NULL);
        task_create("pong", pong_task, NULL);
        task_create("spinner", spinner_task, NULL);
        while (sched_task_count() > before)
            task_sleep_ms(50);
        kprintf("Scheduler demo: all tasks finished and were freed\n");
    }

    /* The log service: a user process that serves forever. */
    const struct boot_module *logd = boot_module_find("logd");
    struct process *logd_process = NULL;
    if (logd)
        logd_process = process_spawn("logd", boot_module_data(logd),
                                     boot_module_size(logd), 0, 0);
    if (!logd_process)
        kprintf("No log service: the 'logd' module is missing or invalid\n");
    else
        process_detach(logd_process);   /* nobody waits for a service */

    /* The input service: every keyboard and mouse driver feeds it, and the
       display listens to it ("input"). No hardware of its own. */
    const struct boot_module *inputd = boot_module_find("inputd");
    struct process *inputd_process = inputd ?
        process_spawn("inputd", boot_module_data(inputd), boot_module_size(inputd), 0, 0) : NULL;
    if (inputd_process)
        process_detach(inputd_process);
    else
        kprintf("No input service: the 'inputd' module is missing or invalid\n");

    /* The PS/2 driver (keyboard and mouse share one controller): created,
       given exactly its hardware, then started, so it never runs without
       its rights (or with more). */
    const struct boot_module *ps2 = boot_module_find("ps2");
    struct process *ps2_process = ps2 ? process_create("ps2", boot_module_data(ps2),
                                                       boot_module_size(ps2), 0, 0)
                                      : NULL;
    if (ps2_process) {
        driver_grant_ports(ps2_process, 0x60, 1);   /* data */
        driver_grant_ports(ps2_process, 0x64, 1);   /* status / commands */
        driver_grant_irq(ps2_process, 1);           /* keyboard */
        driver_grant_irq(ps2_process, 12);          /* mouse */
        process_start(ps2_process);
        kprintf("Driver 'ps2' (pid %lu): ports 0x60 and 0x64, IRQ 1 and 12\n", ps2_process->pid);
        process_detach(ps2_process);
    } else {
        kprintf("No PS/2 driver: the 'ps2' module is missing or invalid\n");
    }

    /* The real-time clock driver: the CMOS chip's two ports, nothing else. */
    const struct boot_module *rtc = boot_module_find("rtc");
    struct process *rtc_process = rtc ? process_create("rtc", boot_module_data(rtc),
                                                       boot_module_size(rtc), 0, 0)
                                      : NULL;
    if (rtc_process) {
        driver_grant_ports(rtc_process, 0x70, 2);   /* CMOS register select, data */
        process_start(rtc_process);
        kprintf("Driver 'rtc' (pid %lu): ports 0x70 and 0x71\n", rtc_process->pid);
        process_detach(rtc_process);
    }

    /* The SATA disks: one ahcid per disk, so each serves one block device
       (sata0, sata1, ... in the order found: controller by controller,
       port by port). The kernel finds each AHCI controller on the PCI bus
       (and turns its memory space and bus mastering on), looks at which
       of its ports have a disk or a CD/DVD drive, then maps the register
       block (the ABAR) into each driver before starting it, so a driver
       sees the registers directly at AHCI_ABAR_VBASE and needs no PCI
       access of its own. The drivers of one controller share its
       registers, each using only its own port's. The CD/DVD drives of the
       first controller that has any go to one driver more (it serves them
       on the name "ahci" for satacd). Without root=, sata0 is
       the system's "disk" (see parse_root). */
    struct storage_count disks = { 0, 0 };
    start_ahci(&disks);

    /* The NVMe disks: one nvmed per controller (two drivers cannot share
       one: it has a single admin queue), its first namespace, served as
       nvme0, nvme1, ... Started after the SATA disks: without root=, the
       first driver to serve a disk serves "disk", so SATA comes first,
       every time. */
    start_nvme(&disks);

    /* The USB host controller (xHCI): the first one. Its registers (BAR0)
       are mapped at XHCI_REGS_VBASE; main(that address, IRQ), the IRQ only
       where it has one of its own (MSI, MSI-X): 0 otherwise, and it polls.
       Its keyboards and mice feed inputd. */
    const uint64_t XHCI_REGS_VBASE = 0x40000000;
    struct pci_device xhci;
    const struct boot_module *xhcid = boot_module_find("xhcid");
    if (pci_find_class(PCI_CLASS_SERIAL_BUS, PCI_SUBCLASS_USB, PCI_PROGIF_XHCI, &xhci) < 0) {
        kprintf("No USB 3 (xHCI) controller on the PCI bus\n");
    } else if (!xhcid || xhci.bar[0].kind != PCI_BAR_MEM || !xhci.bar[0].size) {
        kprintf("xHCI controller found, but no 'xhcid' module or no register BAR\n");
    } else {
        kprintf("xHCI controller at %02x:%02x.%u (vendor %04x device %04x), BAR0 %lx (%lu KiB)\n",
                xhci.bus, xhci.dev, xhci.fn, xhci.vendor, xhci.device, xhci.bar[0].base,
                xhci.bar[0].size / 1024);
        pci_enable(&xhci, PCI_ENABLE_MEMORY | PCI_ENABLE_MASTER);
        int how = pci_irq_setup(&xhci);
        uint8_t irq = how == PCI_IRQ_MSI || how == PCI_IRQ_MSIX ? xhci.irq : 0;
        kprintf("  interrupts: %s\n", pci_irq_kind_name(irq ? how : PCI_IRQ_POLL));
        struct process *p = process_create("xhcid", boot_module_data(xhcid),
                                           boot_module_size(xhcid), XHCI_REGS_VBASE, irq);
        if (p && driver_grant_mmio(p, xhci.bar[0].base, xhci.bar[0].size, XHCI_REGS_VBASE) == 0 &&
            driver_grant_pci(p, xhci.bus, xhci.dev, xhci.fn) == 0 &&
            (!irq || driver_grant_irq(p, irq) == 0)) {
            process_start(p);
            kprintf("Driver 'xhcid' (pid %lu) started\n", p->pid);
            process_detach(p);
        } else {
            kprintf("xHCI driver could not be created or mapped\n");
            if (p)
                process_discard(p);     /* created, never started: freed */
        }
    }

    /* The sound card. A VirtualBox VM has at most one audio controller:
       ICH AC'97 or Intel HD Audio on the PCI bus, or a Sound Blaster 16 on
       the old ISA bus (which cannot be found this way; its driver probes
       for it). The kernel reports what it finds and starts the matching
       driver, granting it only that controller. */
    {
        struct pci_device snd;
        const char *what = 0;
        if (pci_find_class(PCI_CLASS_MULTIMEDIA, PCI_SUBCLASS_HDA, PCI_ANY, &snd) == 0)
            what = "Intel HD Audio";
        else if (pci_find_class(PCI_CLASS_MULTIMEDIA, PCI_SUBCLASS_AUDIO, PCI_ANY, &snd) == 0)
            what = "AC'97";
        if (!what) {
            kprintf("No PCI audio controller (a Sound Blaster 16 is probed by its driver)\n");
        } else {
            kprintf("%s controller at %02x:%02x.%u (vendor %04x device %04x), IRQ %u\n",
                    what, snd.bus, snd.dev, snd.fn, snd.vendor, snd.device, snd.irq);
            for (int i = 0; i < 6; i++) {
                const struct pci_bar *bar = &snd.bar[i];
                if (bar->kind == PCI_BAR_IO)
                    kprintf("  BAR%d: I/O ports %lx, %lu ports\n", i, bar->base, bar->size);
                else if (bar->kind == PCI_BAR_MEM)
                    kprintf("  BAR%d: memory %lx, %lu bytes%s\n", i, bar->base, bar->size,
                            bar->is64 ? " (64-bit)" : "");
            }
        }

        /* No PCI audio: perhaps a Sound Blaster 16 on the ISA bus. ISA
           cannot be enumerated, so start its driver anyway, with the
           card's usual resources: ports 0x220-0x22F, the second ISA DMA
           controller (0xC0-0xDF, 16-bit channels) and channel 5's page
           register, IRQ 5. The driver probes the card and simply ends if
           there is none (then the null driver plays instead). */
        const struct boot_module *sb16d = boot_module_find("sb16d");
        if (!what && sb16d) {
            struct process *p = process_create("sb16d", boot_module_data(sb16d),
                                               boot_module_size(sb16d), 0, 0);
            if (p &&
                driver_grant_ports(p, 0x220, 16) == 0 &&
                driver_grant_ports(p, 0xC0, 32) == 0 &&
                driver_grant_ports(p, 0x8B, 1) == 0 &&
                driver_grant_irq(p, 5) == 0) {
                process_start(p);
                kprintf("Driver 'sb16d' (pid %lu) started to probe for a Sound Blaster 16\n",
                        p->pid);
                process_detach(p);
            } else {
                kprintf("Sound Blaster 16 driver could not be created or granted its ports/IRQ\n");
                if (p)
                    process_discard(p);     /* created, never started: freed */
            }
        }

        /* Intel HD Audio: a driver for each controller, for a PC often has
           two, one of them only for the monitor's sound (HDMI), and only
           the codec tells which: the driver of one without loudspeakers
           or jacks ends. */
        int how;
        if (what && snd.subclass == PCI_SUBCLASS_HDA) {
            struct pci_device hda;
            for (int n = 0; n < HDA_MAX && pci_find_class_nth(PCI_CLASS_MULTIMEDIA, PCI_SUBCLASS_HDA,
                                                              PCI_ANY, n, &hda) == 0; n++) {
                if (n)
                    kprintf("Intel HD Audio controller at %02x:%02x.%u (vendor %04x device %04x), "
                            "IRQ %u\n", hda.bus, hda.dev, hda.fn, hda.vendor, hda.device, hda.irq);
                start_hda(&hda);
            }
        }

        /* AC'97: two I/O BARs -- BAR0 the codec's mixer registers (NAM),
           BAR1 the DMA engine (NABM). The driver gets both port ranges and
           the IRQ; their bases arrive as main(NAM | NABM << 16, IRQ). */
        const struct boot_module *ac97d = boot_module_find("ac97d");
        if (what && snd.subclass == PCI_SUBCLASS_AUDIO && ac97d &&
            snd.bar[0].kind == PCI_BAR_IO && snd.bar[1].kind == PCI_BAR_IO &&
            (how = pci_irq_setup(&snd)) != PCI_IRQ_POLL) {
            pci_enable(&snd, PCI_ENABLE_IO | PCI_ENABLE_MASTER);
            kprintf("  interrupts: %s %u\n", pci_irq_kind_name(how), snd.irq);
            uint64_t ports = snd.bar[0].base | (snd.bar[1].base << 16);
            struct process *p = process_create("ac97d", boot_module_data(ac97d),
                                               boot_module_size(ac97d), ports, snd.irq);
            if (p &&
                driver_grant_ports(p, (uint16_t)snd.bar[0].base, (uint16_t)snd.bar[0].size) == 0 &&
                driver_grant_pci(p, snd.bus, snd.dev, snd.fn) == 0 &&
                driver_grant_ports(p, (uint16_t)snd.bar[1].base, (uint16_t)snd.bar[1].size) == 0 &&
                driver_grant_irq(p, snd.irq) == 0) {
                process_start(p);
                kprintf("Driver 'ac97d' (pid %lu) started\n", p->pid);
                process_detach(p);
            } else {
                kprintf("AC'97 driver could not be created or granted its ports/IRQ\n");
                if (p)
                    process_discard(p);     /* created, never started: freed */
            }
        }
    }

    /* Network: the first Ethernet card with a driver (rat/nic_ids.h: Intel's
       PRO/1000 family in e1000d, Realtek's RTL8111/8168 in rtl8168d). Its
       registers are a memory BAR, mapped into the driver (cache-disabled) at
       NIC_REGS_VBASE; main(that address, RAT_NIC_ARG(IRQ, device ID)). The
       driver then moves frames by DMA. One card: the network is "eth0". */
    {
        struct pci_device nic;
        const uint64_t NIC_REGS_VBASE = 0x40000000;
        const struct rat_nic_id *id = 0;
        int seen = 0;
        for (int n = 0; !id && pci_find_class_nth(PCI_CLASS_NETWORK, PCI_SUBCLASS_ETHERNET,
                                                    PCI_ANY, n, &nic) == 0; n++) {
            seen++;
            id = rat_nic_find(nic.vendor, nic.device);
            if (!id)
                kprintf("Ethernet card %04x:%04x: no driver for it\n", nic.vendor, nic.device);
        }
        /* The registers: BAR0 on Intel's cards, the first memory BAR after
           the I/O one on Realtek's (BAR2, 64-bit). */
        int bar = -1;
        for (int b = 0; id && b < 6 && bar < 0; b++)
            if (nic.bar[b].kind == PCI_BAR_MEM && nic.bar[b].size)
                bar = b;
        const char *drv = id ? rat_nic_driver(id->family) : 0;
        const struct boot_module *mod = drv ? boot_module_find(drv) : 0;
        if (!seen) {
            kprintf("No Ethernet card\n");
        } else if (!id) {
            ;                                   /* said above */
        } else if (!mod || bar < 0) {
            kprintf("Ethernet card %s: %s\n", id->name,
                    !mod ? "its driver is not on the boot modules" : "no register BAR");
        } else {
            /* With no interrupt at all, the driver polls the card. */
            pci_enable(&nic, PCI_ENABLE_MEMORY | PCI_ENABLE_MASTER);
            int how = pci_irq_setup(&nic);
            kprintf("Ethernet card %s (%04x:%04x) at %02x:%02x.%u, registers %lx, %s %u\n",
                    id->name, nic.vendor, nic.device, nic.bus, nic.dev, nic.fn,
                    nic.bar[bar].base, pci_irq_kind_name(how), nic.irq);
            struct process *p = process_create(drv, boot_module_data(mod), boot_module_size(mod),
                                               NIC_REGS_VBASE, RAT_NIC_ARG(nic.irq, nic.device));
            if (p &&
                driver_grant_mmio(p, nic.bar[bar].base, nic.bar[bar].size, NIC_REGS_VBASE) == 0 &&
                driver_grant_pci(p, nic.bus, nic.dev, nic.fn) == 0 &&
                (how == PCI_IRQ_POLL || driver_grant_irq(p, nic.irq) == 0)) {
                process_start(p);
                kprintf("Driver '%s' (pid %lu) started\n", drv, p->pid);
                process_detach(p);
            } else {
                kprintf("%s could not be created or granted its registers/IRQ\n", drv);
                if (p)
                    process_discard(p);     /* created, never started: freed */
            }
        }
    }

    /* VirtualBox's guest device, VMMDev (80ee:cafe): the screen following
       the VM window, mouse integration (rat/vmmdev.h). BAR0 is its request
       port, BAR1 its memory, mapped (cache-disabled) at VMMDEV_MEMORY_VBASE;
       main(the port, IRQ). */
    {
        struct pci_device vmm;
        const uint64_t VMMDEV_MEMORY_VBASE = 0x40000000;
        const struct boot_module *vmmdevd = boot_module_find("vmmdevd");
        if (pci_find_class(PCI_CLASS_SYSTEM, PCI_SUBCLASS_SYSTEM_OTHER, PCI_ANY, &vmm) == 0 &&
            vmm.vendor == 0x80EE && vmm.device == 0xCAFE && vmmdevd &&
            vmm.bar[0].kind == PCI_BAR_IO && vmm.bar[0].size &&
            vmm.bar[1].kind == PCI_BAR_MEM && vmm.bar[1].size &&
            pci_irq_setup(&vmm) != PCI_IRQ_POLL) {
            kprintf("VirtualBox VMMDev at %02x:%02x.%u, port %lx, memory %lx, IRQ %u\n",
                    vmm.bus, vmm.dev, vmm.fn, vmm.bar[0].base, vmm.bar[1].base, vmm.irq);
            pci_enable(&vmm, PCI_ENABLE_IO | PCI_ENABLE_MEMORY | PCI_ENABLE_MASTER);
            struct process *p = process_create("vmmdevd", boot_module_data(vmmdevd),
                                               boot_module_size(vmmdevd), vmm.bar[0].base, vmm.irq);
            if (p &&
                driver_grant_ports(p, (uint16_t)vmm.bar[0].base, (uint16_t)vmm.bar[0].size) == 0 &&
                driver_grant_pci(p, vmm.bus, vmm.dev, vmm.fn) == 0 &&
                driver_grant_mmio(p, vmm.bar[1].base, vmm.bar[1].size, VMMDEV_MEMORY_VBASE) == 0 &&
                driver_grant_irq(p, vmm.irq) == 0) {
                process_start(p);
                kprintf("Driver 'vmmdevd' (pid %lu) started\n", p->pid);
                process_detach(p);
            } else {
                kprintf("VMMDev driver could not be created or granted its port/memory/IRQ\n");
                if (p)
                    process_discard(p);     /* created, never started: freed */
            }
        }
    }

    /* The serial driver: COM2 (the kernel keeps COM1 for its own output).
       Without a COM2 the driver says so and ends. */
    const struct boot_module *serial = boot_module_find("serial");
    struct process *serial_process = serial ? process_create("serial", boot_module_data(serial),
                                                             boot_module_size(serial), 0, 0)
                                            : NULL;
    if (serial_process) {
        driver_grant_ports(serial_process, 0x2F8, 8);   /* the UART's registers */
        driver_grant_irq(serial_process, 3);
        process_start(serial_process);
        kprintf("Driver 'serial' (pid %lu): ports 0x2F8-0x2FF, IRQ 3\n", serial_process->pid);
        process_detach(serial_process);
        start_program("serecho", 0);
    }

    /* The block driver for the virtual drive: GRUB's "drive" module is
       mapped into it at DRIVE_USER_BASE, and only into it. */
    const uint64_t DRIVE_USER_BASE = 0x40000000;   /* 1 GiB */
    const struct boot_module *drive = boot_module_find("drive");
    const struct boot_module *blockd = boot_module_find("blockd");
    if (drive && blockd) {
        uint64_t drive_size = boot_module_size(drive);
        struct process *b = process_create("blockd", boot_module_data(blockd),
                                           boot_module_size(blockd),
                                           DRIVE_USER_BASE, drive_size);
        if (b && driver_grant_memory(b, drive->phys_start, drive_size,
                                     DRIVE_USER_BASE, 1) == 0) {
            process_start(b);
            kprintf("Driver 'blockd' (pid %lu): drive at physical %lx, %lu KiB\n",
                    b->pid, drive->phys_start, drive_size / 1024);
            process_detach(b);

            const struct boot_module *blktest = boot_module_find("blktest");
            if (blktest) {
                struct process *t = process_spawn("blktest", boot_module_data(blktest),
                                                  boot_module_size(blktest), 0, 0);
                if (t) {
                    uint64_t pid = t->pid;
                    kprintf("Block driver test (pid %lu) exited with code %lu\n",
                            pid, process_wait(t));
                }
            }
        } else {
            kprintf("Could not start the block driver\n");
            if (b)
                process_discard(b);     /* created, never started: freed */
        }
    }

    /* The partition reader: GRUB's "parts" module is an MBR disk image,
       mapped into partd like the drive is into blockd. partd parses the MBR
       and serves the first partition as the "part1" block device. */
    const uint64_t PARTS_USER_BASE = 0x50000000;   /* 1.25 GiB */
    const struct boot_module *parts = boot_module_find("parts");
    const struct boot_module *partd = boot_module_find("partd");
    if (parts && partd) {
        uint64_t parts_size = boot_module_size(parts);
        struct process *p = process_create("partd", boot_module_data(partd),
                                           boot_module_size(partd),
                                           PARTS_USER_BASE, parts_size);
        if (p && driver_grant_memory(p, parts->phys_start, parts_size,
                                     PARTS_USER_BASE, 1) == 0) {
            process_start(p);
            kprintf("Partition reader 'partd' (pid %lu): image at physical %lx, %lu KiB\n",
                    p->pid, parts->phys_start, parts_size / 1024);
            process_detach(p);

            const struct boot_module *parttest = boot_module_find("parttest");
            if (parttest) {
                struct process *t = process_spawn("parttest", boot_module_data(parttest),
                                                  boot_module_size(parttest), 0, 0);
                if (t) {
                    uint64_t pid = t->pid;
                    kprintf("Partition test (pid %lu) exited with code %lu\n",
                            pid, process_wait(t));
                }
            }
        } else {
            kprintf("Could not start the partition reader\n");
            if (p)
                process_discard(p);     /* created, never started: freed */
        }
    }

    /* Lay out the real disk if it is still blank (RatFS from the RAM
       image in partition 1, ext2 in partition 2), so the filesystem has a
       persistent home. rootsize= says how big partition 1 gets. Must
       finish before fs mounts. */
    uint64_t root_mib, root_pct;
    parse_rootsize(&root_mib, &root_pct);
    start_program_args("diskinit", 1, root_mib, root_pct);

    /* The disk's partitions as their own block devices: "disk1" (the RatFS
       root, which fs mounts) and "disk2" (ext2 data, which ext2fs serves
       from launch.list). Each exits quietly when the disk has no MBR or no
       such partition. */
    start_program_args("diskpart", 0, 1, 0);
    start_program_args("diskpart", 0, 2, 0);

    /* Check the root before fs mounts it: fsck.ratfs -p on the SATA disk's
       partition 1 (it waits for diskpart's name). A clean volume is
       skipped at once; one left in use is repaired; anything worse is left
       marked, and fs warns. Without a SATA disk it does nothing. */
    start_program("ratfsck", 1);

    /* The mount service: holds the mount table the fs client library routes
       by. Started before fs so its name is up when the first client mounts. */
    start_program("mountd", 0);

    /* devfs: the synthetic filesystem mounted at /dev (/dev/null, /dev/zero). */
    start_program("devfs", 0);

    /* procfs: the synthetic filesystem mounted at /proc (kernel statistics). */
    start_program("procfs", 0);

    /* The filesystem server: no hardware rights, it talks to a block device.
       Started after blktest and diskinit, which write blocks directly. */
    start_program("fs", 0);
    start_program("fstest", 1);
    start_program("ptyd", 0);              /* pseudo-terminals */
    start_program("lockd", 0);             /* record locks (fcntl F_SETLK) */
    start_program("setidd", 0);            /* set-user-ID programs (rat/setid.h) */

    /* Shared memory between two processes (the owner waits for the user,
       so both are started before waiting for either). */
    const struct boot_module *shmtest = boot_module_find("shmtest");
    if (shmtest) {
        uint64_t read_only = str_contains(boot_cmdline, "test=shmro");
        struct process *a = process_spawn("shm-owner", boot_module_data(shmtest),
                                          boot_module_size(shmtest), 1, read_only);
        struct process *b = process_spawn("shm-user", boot_module_data(shmtest),
                                          boot_module_size(shmtest), 2, read_only);
        if (a && b) {
            uint64_t pa = a->pid, pb = b->pid;
            uint64_t ca = process_wait(a), cb = process_wait(b);
            kprintf("Shared memory test: owner (pid %lu) exited with %lu, user (pid %lu) with %lu\n",
                    pa, ca, pb, cb);
        }
    }

    /* Identities: a server learns who calls it from the kernel. */
    const struct boot_module *credtest = boot_module_find("credtest");
    if (credtest) {
        struct process *srv = process_spawn("cred-server", boot_module_data(credtest),
                                            boot_module_size(credtest), 1, 0);
        struct process *cli = process_spawn("cred-client", boot_module_data(credtest),
                                            boot_module_size(credtest), 2, 0);
        if (srv && cli) {
            uint64_t cs = process_wait(srv), cc = process_wait(cli);
            kprintf("Identity test: server exited with %lu, client with %lu\n", cs, cc);
        }
    }

    /* Two processes running the same program at the same addresses, each
       in its own address space. The crash tests only affect the first. */
    uint64_t mode = 0;
    if (str_contains(boot_cmdline, "test=userkernel"))
        mode = 1;
    if (str_contains(boot_cmdline, "test=userio"))
        mode = 2;

    /* The program is an ELF file that GRUB loaded as the module "hello". */
    const struct boot_module *hello = boot_module_find("hello");
    if (!hello) {
        kprintf("No 'hello' module loaded by GRUB: skipping the user programs\n");
    } else {
        const uint8_t *image = boot_module_data(hello);
        uint64_t image_size = boot_module_size(hello);

        /* A truncated copy of the file must be rejected, not crash anything. */
        if (process_spawn("broken", image, 100, 0, 0) == NULL)
            kprintf("A truncated ELF file was rejected, good\n");

        struct process *p1 = process_spawn("hello-1", image, image_size, mode, 1);
        struct process *p2 = process_spawn("hello-2", image, image_size, 0, 2);
        if (!p1 || !p2)
            panic("could not start the hello program");
        kprintf("Started processes %lu and %lu from the %lu-byte ELF file, entry %lx\n",
                p1->pid, p2->pid, image_size, p1->entry);

        uint64_t pid1 = p1->pid, pid2 = p2->pid;
        uint64_t code1 = process_wait(p1);
        uint64_t code2 = process_wait(p2);
        kprintf("Process %lu exited with code %lu, process %lu with code %lu\n",
                pid1, code1, pid2, code2);
    }

    /* The log file logd has been writing on the drive. */
    /* A program that starts another program, read from the drive. */
    /* Starts hello from the drive. (The POSIX tests come later, from
       launch.list: they live in the tests pack.) */
    start_program("launch", 1);

    start_program_args("logcat", 1, 12, 0);    /* the last 12 lines */

    /* The journal: shows the last lines of the kernel log. arg0 = follow
       (keep printing new lines), arg1 = how many lines from the end. */
    const struct boot_module *journal = boot_module_find("journal");
    if (journal) {
        struct process *j = process_spawn("journal", boot_module_data(journal),
                                          boot_module_size(journal), 0, 8);
        if (j)
            process_wait(j);
    }


    console_set_color(COLOR_LIGHT_GREEN, COLOR_BLACK);
    kprintf("\nBoot complete.\n");
    console_set_color(COLOR_LIGHT_GREY, COLOR_BLACK);

    /* The display server takes over the screen: the framebuffer is mapped
       into it, and from now on the console writes only to serial and the
       kernel log (a kernel exception or panic takes the screen back). */
    struct console_fb screen;
    const struct boot_module *display = boot_module_find("display");
    uint64_t boot_page = 0;
    int display_up = 0;
    if (display && console_framebuffer(&screen) && (boot_page = pmm_alloc_page()) != 0) {
        /* struct display_boot, on a page of its own that the display
           server may read (never freed: the display server never ends). */
        struct display_boot *b = phys_to_virt(boot_page);
        memset(b, 0, PAGE_SIZE);
        b->version = DISPLAY_BOOT_VERSION;
        b->fb_width = screen.width;
        b->fb_height = screen.height;
        b->fb_pitch = screen.pitch;
        b->fb_phys = screen.phys;
        b->fb_addr = DISPLAY_FB_ADDRESS;
        struct process *d = process_create("display", boot_module_data(display),
                                           boot_module_size(display), DISPLAY_BOOT_ADDRESS,
                                           DISPLAY_BOOT_VERSION);
        if (d)
            display_grant_card(d, b);
        if (d && driver_grant_memory(d, boot_page, PAGE_SIZE, DISPLAY_BOOT_ADDRESS, 0) == 0 &&
            driver_grant_video(d, screen.phys, (uint64_t)screen.pitch * screen.height,
                               DISPLAY_FB_ADDRESS) == 0) {
            console_set_display((uint64_t)d->pid);
            kprintf("Display server (pid %lu): handing over the %ux%u screen\n",
                    d->pid, screen.width, screen.height);
            console_handover();
            process_start(d);
            process_detach(d);
            display_up = 1;
        } else if (d) {
            process_discard(d);         /* created, never started: freed */
        }
    }
    if (!display_up)
        kprintf("No display server (%s): the system starts without a desktop\n",
                !display ? "the 'display' module is missing" :
                !console_framebuffer(&screen) ? "no framebuffer: a text screen" :
                "it could not be started");

    /* The rest is up to init: it starts what /kernel/launch.list on the
       drive names (the kernel itself reads no files). Without a display
       too: the services, the disks, the network and a shell on the serial
       line still work. */
    start_program_args("init", 0, str_contains(boot_cmdline, "tests") != 0, 0);

    /* Test: a kernel panic while the desktop is on the screen must take the
       screen back, so the message is seen. */
    if (str_contains(boot_cmdline, "test=panicdesktop")) {
        task_sleep_ms(2000);
        panic("test: a kernel panic while the display server owns the screen");
    }

    /* Tests: the ACPI tables, read the way reboot and power-off read them
       (on a real PC they may lie above the direct map). */
    if (str_contains(boot_cmdline, "test=poweroff")) {
        task_sleep_ms(5000);
        kprintf("test: power-off\n");
        power_off();
    }
    if (str_contains(boot_cmdline, "test=reboot")) {
        task_sleep_ms(5000);
        kprintf("test: reboot\n");
        power_reboot();
    }

    /* The main task now just shows the uptime in the corner of the screen.
       Sleeping hands the CPU to other tasks (or the idle task) instead of
       busy-waiting. */
    for (;;) {
        char status[24] = " up ";
        uint64_t seconds = timer_ticks() / timer_hz();
        char digits[20];
        int n = 0, pos = 4;
        do {
            digits[n++] = (char)('0' + seconds % 10);
            seconds /= 10;
        } while (seconds);
        while (n)
            status[pos++] = digits[--n];
        status[pos++] = ' ';
        status[pos++] = 's';
        status[pos++] = ' ';
        status[pos] = '\0';
        console_status(status);
        task_sleep_ms(1000);
    }
}
