/*
 * hwinfo.c - SYS_HWINFO: what the kernel knows of the machine, raw, for
 * hwreport (rat/hwinfo.h). Root only: the ACPI tables and the PCI
 * configuration say a lot about a PC, and nothing a program needs.
 */

#include "hwinfo.h"
#include "kernel.h"
#include "console.h"
#include "crash.h"
#include "boot_modules.h"
#include "memory/pmm.h"
#include "memory/vmm.h"
#include "hardware/acpi.h"
#include "hardware/pci.h"
#include "hardware/timer.h"
#include "hardware/smp.h"
#include "hardware/irq.h"
#include <rat/cpuinfo.h>
#include <rat/abi.h>
#include <rat/hwinfo.h>

extern char kernel_phys_start[];

#define MEM_MAX 128

static struct rat_hw_mem mem[MEM_MAX];
static int nmem;
static char bootloader[64];
static int uefi;

void hwinfo_note_mem(uint64_t start, uint64_t length, uint32_t type)
{
    if (nmem < MEM_MAX)
        mem[nmem++] = (struct rat_hw_mem){ start, length, type, 0 };
}

void hwinfo_note_bootloader(const char *name)
{
    size_t i = 0;
    for (; name[i] && i < sizeof bootloader - 1; i++)
        bootloader[i] = name[i];
    bootloader[i] = '\0';
}

void hwinfo_note_uefi(void)
{
    uefi = 1;
}

static void copy_str(char *dst, size_t size, const char *src)
{
    size_t i = 0;
    for (; src && src[i] && i < size - 1; i++)
        dst[i] = src[i];
    dst[i] = '\0';
}

static void boot_info(struct rat_hw_boot *b)
{
    memset(b, 0, sizeof *b);
    b->firmware = uefi ? RAT_HW_UEFI : RAT_HW_BIOS;
    char oem[6];
    b->acpi_revision = acpi_rsdp_info(oem);
    if (b->acpi_revision >= 0)
        for (int i = 0; i < 6; i++)
            b->acpi_oem[i] = oem[i];
    b->kernel_phys = (uint64_t)kernel_phys_start + kernel_phys_offset;
    b->usable_bytes = pmm_usable_page_count() * 4096;
    uint64_t s, e;
    for (int i = 0; pmm_range(i, &s, &e); i++)
        if (e > 0x100000000ull)
            b->high_bytes += e - (s > 0x100000000ull ? s : 0x100000000ull);
    crash_places(b->crash_record);
    struct console_fb fb;
    if (console_framebuffer(&fb)) {
        b->fb_width = fb.width;
        b->fb_height = fb.height;
        b->fb_pitch = fb.pitch;
    }
    const char *clock, *tick, *measured;
    timer_sources(&clock, &b->clock_rate, &tick, &measured);
    b->tick_hz = timer_hz();
    copy_str(b->clock, sizeof b->clock, clock);
    copy_str(b->tick, sizeof b->tick, tick);
    copy_str(b->measured, sizeof b->measured, measured);
    copy_str(b->bootloader, sizeof b->bootloader, bootloader);
    copy_str(b->cmdline, sizeof b->cmdline, boot_command_line());
}

int64_t hwinfo(uint64_t kind, uint64_t index, uint64_t buffer, uint64_t length)
{
    static struct rat_hw_boot boot;
    static struct rat_hw_pci pci;
    const void *item;
    uint64_t size;

    switch (kind) {
    case RAT_HW_BOOT:
        if (index != 0)
            return RAT_ENOENT;
        boot_info(&boot);
        item = &boot;
        size = sizeof boot;
        break;
    case RAT_HW_MEMMAP:
        if (index >= (uint64_t)nmem)
            return RAT_ENOENT;
        item = &mem[index];
        size = sizeof mem[0];
        break;
    case RAT_HW_PCI: {
        if (index > 4096)
            return RAT_ENOENT;
        uint8_t bus, dev, fn;
        if (pci_function_nth((int)index, &bus, &dev, &fn) < 0)
            return RAT_ENOENT;
        memset(&pci, 0, sizeof pci);
        pci.bus = bus;
        pci.dev = dev;
        pci.fn = fn;
        for (int i = 0; i < 64; i++)
            pci.config[i] = pci_config_read32(bus, dev, fn, (uint8_t)(i * 4));
        item = &pci;
        size = sizeof pci;
        break;
    }
    case RAT_HW_ACPI: {
        if (index > 1024)
            return RAT_ENOENT;
        uint64_t phys;
        const struct acpi_sdt *t = acpi_table((int)index, &phys);
        if (!t)
            return RAT_ENOENT;
        item = t;
        size = t->length;
        break;
    }
    default:
        return RAT_EINVAL;
    }

    if (buffer && length) {
        if (length > size)
            length = size;
        if (!vmm_user_range_ok(buffer, length, 1))
            return RAT_EFAULT;
        memcpy((void *)buffer, item, length);
    }
    return (int64_t)size;
}

int64_t cpuinfo(uint64_t index, uint64_t buffer)
{
    if (index >= (uint64_t)smp_cpu_count())
        return RAT_ENOENT;
    if (!vmm_user_range_ok(buffer, sizeof(struct rat_cpu), 1))
        return RAT_EFAULT;
    const struct cpu *c = &cpus[index];
    struct rat_cpu r;
    memset(&r, 0, sizeof r);
    r.index = (uint32_t)index;
    r.apic_id = c->apic_id;
    r.online = (uint32_t)c->online;
    r.count = (uint32_t)smp_cpu_count();
    r.count_online = (uint32_t)smp_online_count();
    r.family = c->family;
    r.model = c->model;
    r.stepping = c->stepping;
    r.apic_timer_hz = c->apic_timer_hz;
    r.ticks = c->ticks;
    r.idle_ticks = c->idle_ticks;
    r.irqs = c->irqs;
    r.resched_ipis = c->resched_ipis;
    r.flush_ipis = c->flush_ipis;
    r.tsc_offset_ns = c->tsc_offset_ns;
    r.tsc_error_ns = c->tsc_error_ns;
    r.tsc_hz = smp_tsc_hz();
    r.tsc_invariant = (uint32_t)smp_tsc_invariant();
    r.joined = (uint32_t)c->joined;
    memcpy(r.vendor, c->vendor, sizeof r.vendor);
    memcpy(r.brand, c->brand, sizeof r.brand);
    memcpy((void *)buffer, &r, sizeof r);
    return 0;
}

int64_t irqinfo(uint64_t index, uint64_t buffer)
{
    if (!vmm_user_range_ok(buffer, sizeof(struct rat_irq), 1))
        return RAT_EFAULT;
    struct rat_irq r;
    if (irq_info(index, &r) < 0)
        return RAT_ENOENT;
    memcpy((void *)buffer, &r, sizeof r);
    return 0;
}
