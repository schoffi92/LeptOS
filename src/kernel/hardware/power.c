/*
 * power.c: reboot and power-off.
 *
 * Reboot first tries the ACPI reset register, which the FADT names on every
 * modern PC (a UEFI machine may have no 8042 at all); then it pulses the 8042
 * keyboard controller's reset line -- the oldest way, enough for a BIOS PC or
 * VirtualBox; then it forces a triple fault.
 *
 * Power-off has no legacy equivalent: the only portable route is ACPI. We find
 * the ACPI tables the firmware left in memory (RSDP -> RSDT/XSDT -> FADT), read
 * where the PM1 control registers live, and dig the S5 ("soft off") sleep type
 * out of the DSDT. Writing that sleep type with the enable bit set turns the
 * machine off. If any of that is missing we fall back to halting the CPU.
 *
 * The tables come from acpi.c, which found them at boot.
 *
 * The power button: with ACPI on, a press only sets a bit in the PM1 status
 * register, and the system decides. powerd asks for it a few times a second
 * (power_button). Not by interrupt: the SCI is shared with the firmware's
 * general purpose events, which only an AML interpreter could answer, and
 * unanswered they would keep it raised for ever.
 */

#include "power.h"
#include "acpi.h"
#include "io.h"
#include "../kernel.h"
#include "../memory/vmm.h"

#include <rat/abi.h>

#include <stdint.h>
#include <string.h>

/* --- halt ------------------------------------------------------------- */

void power_halt(void)
{
    __asm__ volatile("cli");
    for (;;)
        __asm__ volatile("hlt");
}

/* --- reboot ----------------------------------------------------------- */

static void acpi_reset(void);

void power_reboot(void)
{
    __asm__ volatile("cli");
    acpi_reset();
    kprintf("reboot: no ACPI reset register, or it did nothing; trying the keyboard controller\n");

    /* Wait for the 8042 input buffer to drain, then pulse the CPU reset. */
    for (int i = 0; i < 100000; i++)
        if (!(inb(0x64) & 0x02))
            break;
    outb(0x64, 0xFE);

    /* If that did nothing, force a triple fault: load an empty IDT and trip
       an interrupt, which the CPU cannot handle, so it resets. */
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) idt = { 0, 0 };
    __asm__ volatile("lidt %0" : : "m"(idt));
    __asm__ volatile("int3");

    power_halt();
}

/* --- ACPI power-off --------------------------------------------------- */

static int sig_eq(const char *a, const char *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return 0;
    return 1;
}

/* Find the \_S5_ sleep-type values in the DSDT's AML. The name is followed by
   a package whose first two elements are SLP_TYPa and SLP_TYPb. This handles
   the shape every common firmware (including VirtualBox) emits. */
static int find_s5(uint16_t *typa, uint16_t *typb)
{
    const struct acpi_sdt *dsdt = acpi_find("DSDT");
    if (!dsdt)
        return 0;
    const uint8_t *aml = (const uint8_t *)dsdt + sizeof(*dsdt);
    const uint8_t *end = (const uint8_t *)dsdt + dsdt->length;     /* acpi.c: all mapped */

    /* Every read below checks `p < end` first: a _S5_ near the end of a
       broken DSDT must not take us past the table (and its mapping). */
    for (const uint8_t *name = aml; name + 4 <= end; name++) {
        if (!sig_eq((const char *)name, "_S5_", 4))
            continue;
        const uint8_t *p = name + 4;
        /* Expect a PackageOp (0x12); optionally preceded by a NameOp (0x08). */
        if (p >= end || *p != 0x12)
            continue;
        p += 1;                 /* skip PackageOp */
        if (p >= end)
            return 0;
        p += (*p >> 6) + 1;     /* skip PkgLength (top 2 bits give extra bytes) */
        p += 1;                 /* skip element count */
        /* SLP_TYPa: a BytePrefix (0x0A) then the value, or a small int opcode. */
        if (p < end && *p == 0x0A)
            p++;
        if (p >= end)
            return 0;
        *typa = (uint16_t)((*p++ & 7) << 10);
        if (p < end && *p == 0x0A)
            p++;
        if (p >= end)
            return 0;
        *typb = (uint16_t)((*p & 7) << 10);
        return 1;
    }
    return 0;
}

/* Write the FADT's reset value to its reset register. On most PCs this resets
   at once; if it does not, the caller goes on to the older ways. */
static void acpi_reset(void)
{
    const struct acpi_fadt *f = (const struct acpi_fadt *)acpi_find("FACP");
    if (!f || f->h.revision < 2 || f->h.length < 129 || !(f->flags & ACPI_FADT_RESET_REG_SUP))
        return;

    uint64_t a = f->reset_reg.addr;
    switch (f->reset_reg.space) {
    case 0: {                   /* memory: a register, so mapped uncached */
        volatile uint8_t *reg = a ? vmm_map_mmio(a, 1) : 0;
        if (reg)
            *reg = f->reset_value;
        break;
    }
    case 1:                     /* I/O port */
        if (a && a <= 0xFFFF)
            outb((uint16_t)a, f->reset_value);
        break;
    case 2: {                   /* PCI config space of a device on bus 0 */
        uint32_t dev = (uint32_t)(a >> 32) & 0x1F, fn = (uint32_t)(a >> 16) & 7;
        uint32_t off = (uint32_t)a & 0xFF;
        outl(0xCF8, 0x80000000u | dev << 11 | fn << 8 | (off & 0xFC));
        outb((uint16_t)(0xCFC + (off & 3)), f->reset_value);
        break;
    }
    default:
        return;
    }
    for (int i = 0; i < 100000; i++)
        io_wait();              /* give it a moment before the next way */
}

#define SLP_EN     (1u << 13)
#define SLP_TYP    (7u << 10)
#define SCI_EN     (1u << 0)

/* Power-off cannot be done: say why (on a real PC, the only clue), stop. */
__attribute__((noreturn)) static void off_failed(const char *why)
{
    kprintf("power-off: %s; halting instead\n", why);
    power_halt();
    __builtin_unreachable();
}

/* Turn ACPI on if the firmware has not (a UEFI one has). */
static void acpi_mode_on(const struct acpi_fadt *f)
{
    uint16_t pm1a = (uint16_t)f->pm1a_cnt_blk;
    if (f->smi_cmd && f->acpi_enable && !(inw(pm1a) & SCI_EN)) {
        outb((uint16_t)f->smi_cmd, f->acpi_enable);
        for (int i = 0; i < 1000000 && !(inw(pm1a) & SCI_EN); i++)
            io_wait();
    }
}

#define PWRBTN_STS (1u << 8)

int power_button(void)
{
    static int state;                   /* 0: not looked yet, 1: a button, -1: none */
    const struct acpi_fadt *f = (const struct acpi_fadt *)acpi_find("FACP");
    if (!state) {
        state = -1;
        if (f && f->h.length > __builtin_offsetof(struct acpi_fadt, flags) + 3 &&
            !(f->flags & (ACPI_FADT_PWR_BUTTON | ACPI_FADT_HW_REDUCED)) &&
            f->pm1a_evt_blk && f->pm1a_cnt_blk) {
            acpi_mode_on(f);
            if (inw((uint16_t)f->pm1a_cnt_blk) & SCI_EN)
                state = 1;
        }
        kprintf("power: %s\n", state > 0 ? "watching the power button" : "no ACPI fixed power button");
        if (state > 0) {                /* the press that turned the machine on */
            outw((uint16_t)f->pm1a_evt_blk, PWRBTN_STS);
            if (f->pm1b_evt_blk)
                outw((uint16_t)f->pm1b_evt_blk, PWRBTN_STS);
        }
    }
    if (state < 0)
        return RAT_ENXIO;
    int pressed = 0;
    uint16_t blk[2] = { (uint16_t)f->pm1a_evt_blk, (uint16_t)f->pm1b_evt_blk };
    for (int i = 0; i < 2; i++)
        if (blk[i] && (inw(blk[i]) & PWRBTN_STS)) {
            outw(blk[i], PWRBTN_STS);   /* writing 1 clears it, and only it */
            pressed = 1;
        }
    return pressed;
}

void power_off(void)
{
    const struct acpi_fadt *f = (const struct acpi_fadt *)acpi_find("FACP");
    if (!f || f->h.length < __builtin_offsetof(struct acpi_fadt, pm2_cnt_blk))    /* to pm1b_cnt_blk */
        off_failed("no usable FADT (or no ACPI tables)");

    uint16_t typa = 0, typb = 0;
    if (!find_s5(&typa, &typb))
        off_failed("no \\_S5_ in the DSDT");

    uint16_t pm1a = (uint16_t)f->pm1a_cnt_blk;
    uint16_t pm1b = (uint16_t)f->pm1b_cnt_blk;
    if (!pm1a)
        off_failed("no PM1a control register");

    /* Make sure ACPI mode is on, or the PM1 writes are ignored. */
    acpi_mode_on(f);

    /* Only SLP_TYP and SLP_EN change: the other bits (SCI_EN above all)
       must stay as they are, or the firmware may ignore the request. */
    __asm__ volatile("cli");
    outw(pm1a, (uint16_t)((inw(pm1a) & ~SLP_TYP) | typa | SLP_EN));
    if (pm1b)
        outw(pm1b, (uint16_t)((inw(pm1b) & ~SLP_TYP) | typb | SLP_EN));

    /* Still here? The firmware did not take it. Stop the CPU. */
    off_failed("the firmware did not take the S5 request");
}
