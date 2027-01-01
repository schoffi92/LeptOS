/*
 * lapic.c: the local APIC, just enough for MSI.
 *
 * Its registers are 32-bit, 16 bytes apart, in a 4 KiB page whose address is
 * in the IA32_APIC_BASE MSR (0xFEE00000 unless the firmware moved it). A
 * firmware may already have switched it to x2APIC mode, where the same
 * registers are MSRs (0x800 + offset / 16) and the page does not answer; both
 * ways are handled.
 *
 * What we set:
 *   - the spurious-interrupt register: the software-enable bit and a vector
 *     (0xFF) whose handler just returns;
 *   - LINT0 as ExtINT and LINT1 as NMI: the "virtual wire" through which the
 *     8259 PIC's interrupts keep arriving exactly as before;
 *   - the APIC timer, error, performance and thermal entries masked;
 *   - the task priority 0: accept every vector.
 *
 * The APIC timer is the system tick when there is one (timer.c): it counts
 * down from a start value at the bus or crystal clock divided by 16, and
 * in periodic mode starts again by itself, raising its vector each time.
 * Its rate is not written anywhere, so timer.c measures it against a clock
 * whose rate is known (lapic_timer_measure).
 */

#include "lapic.h"
#include "cpu.h"
#include "../kernel.h"
#include "../memory/vmm.h"

#define MSR_APIC_BASE      0x1B
#define APIC_BASE_ENABLE   (1u << 11)
#define APIC_BASE_X2APIC   (1u << 10)

#define REG_ID        0x020
#define REG_VERSION   0x030
#define REG_TPR       0x080
#define REG_EOI       0x0B0
#define REG_ICR_LOW   0x300
#define REG_ICR_HIGH  0x310
#define REG_SVR       0x0F0
#define REG_LVT_CMCI  0x2F0
#define REG_LVT_TIMER 0x320
#define REG_LVT_THERM 0x330
#define REG_LVT_PERF  0x340
#define REG_LVT_LINT0 0x350
#define REG_LVT_LINT1 0x360
#define REG_LVT_ERROR 0x370
#define REG_TIMER_INIT  0x380
#define REG_TIMER_CUR   0x390
#define REG_TIMER_DIV   0x3E0

#define SVR_ENABLE    (1u << 8)
#define LVT_MASKED    (1u << 16)
#define LVT_EXTINT    (7u << 8)
#define LVT_NMI       (4u << 8)
#define LVT_PERIODIC  (1u << 17)
#define TIMER_DIV_16  0x3

static volatile uint32_t *regs;
static int x2apic;
static int usable;

static uint32_t rd(uint32_t reg)
{
    if (x2apic)
        return (uint32_t)rdmsr(0x800 + reg / 16);
    return regs[reg / 4];
}

static void wr(uint32_t reg, uint32_t v)
{
    if (x2apic)
        wrmsr(0x800 + reg / 16, v);
    else
        regs[reg / 4] = v;
}

int lapic_init(void)
{
    uint32_t a, b, c, d;
    cpuid(1, &a, &b, &c, &d);
    if (!(d & (1u << 9))) {
        kprintf("Local APIC: none (CPUID); no MSI\n");
        return 0;
    }

    uint64_t base = rdmsr(MSR_APIC_BASE);
    x2apic = (base & APIC_BASE_X2APIC) != 0;
    if (!(base & APIC_BASE_ENABLE))
        wrmsr(MSR_APIC_BASE, base | APIC_BASE_ENABLE);
    if (!x2apic) {
        regs = vmm_map_mmio(base & (uint64_t)0xFFFFFF000, 4096);
        if (!regs) {
            kprintf("Local APIC: cannot map its registers; no MSI\n");
            return 0;
        }
    }

    uint32_t version = rd(REG_VERSION);
    int max_lvt = (int)((version >> 16) & 0xFF);

    wr(REG_LVT_TIMER, LVT_MASKED);
    wr(REG_LVT_ERROR, LVT_MASKED);
    if (max_lvt >= 4)
        wr(REG_LVT_PERF, LVT_MASKED);
    if (max_lvt >= 5)
        wr(REG_LVT_THERM, LVT_MASKED);
    if (max_lvt >= 6)
        wr(REG_LVT_CMCI, LVT_MASKED);
    wr(REG_LVT_LINT0, LVT_EXTINT);      /* the PIC, as before */
    wr(REG_LVT_LINT1, LVT_NMI);
    wr(REG_TPR, 0);
    wr(REG_SVR, SVR_ENABLE | LAPIC_SPURIOUS_VECTOR);

    usable = 1;
    kprintf("Local APIC: id %u, version %02x, %s, at %lx: MSI available\n",
            lapic_id(), version & 0xFF, x2apic ? "x2APIC mode" : "xAPIC mode",
            base & (uint64_t)0xFFFFFF000);
    return 1;
}

int lapic_x2apic(void)
{
    return x2apic;
}

/* ---- other cores -------------------------------------------------------- */

#define ICR_INIT       (5u << 8)
#define ICR_STARTUP    (6u << 8)
#define ICR_NMI        (4u << 8)
#define ICR_ASSERT     (1u << 14)
#define ICR_PENDING    (1u << 12)       /* xAPIC: not sent yet */

/* Send an interprocessor interrupt: `low` is the ICR's low word. x2APIC
   writes the destination and the command in one MSR; xAPIC writes the
   destination first (the low word's write sends it), then waits until the
   APIC has sent it. Interrupts off meanwhile: a handler sending one of its
   own between the two xAPIC writes would send ours to its destination. */
static int send_ipi(uint32_t apic_id, uint32_t low)
{
    if (!usable)
        return -1;
    uint64_t flags = irq_save();
    int result = -1;
    if (x2apic) {
        /* This write does not wait for earlier ones to memory: the other
           core could be interrupted before it sees what for. */
        __asm__ volatile("mfence; lfence" ::: "memory");
        wrmsr(0x800 + REG_ICR_LOW / 16, ((uint64_t)apic_id << 32) | low);
        result = 0;
    } else {
        wr(REG_ICR_HIGH, apic_id << 24);
        wr(REG_ICR_LOW, low);
        for (int i = 0; i < 1000000; i++) {
            if (!(rd(REG_ICR_LOW) & ICR_PENDING)) {
                result = 0;
                break;
            }
            __builtin_ia32_pause();
        }
    }
    irq_restore(flags);
    return result;
}

int lapic_send_fixed(uint32_t apic_id, uint8_t vector)
{
    return send_ipi(apic_id, ICR_ASSERT | vector);
}

int lapic_send_nmi(uint32_t apic_id)
{
    return send_ipi(apic_id, ICR_NMI | ICR_ASSERT);
}

int lapic_send_init(uint32_t apic_id)
{
    return send_ipi(apic_id, ICR_INIT | ICR_ASSERT);
}

int lapic_send_sipi(uint32_t apic_id, uint8_t page)
{
    return send_ipi(apic_id, ICR_STARTUP | ICR_ASSERT | page);
}

void lapic_ap_init(void)
{
    /* The registers are at the same address on every core (each sees its
       own), so `regs` serves here too; the mode must match the first
       core's. */
    uint64_t base = rdmsr(MSR_APIC_BASE);
    if (!(base & APIC_BASE_ENABLE))
        wrmsr(MSR_APIC_BASE, base |= APIC_BASE_ENABLE);
    if (x2apic && !(base & APIC_BASE_X2APIC))
        wrmsr(MSR_APIC_BASE, base | APIC_BASE_X2APIC);

    uint32_t version = rd(REG_VERSION);
    int max_lvt = (int)((version >> 16) & 0xFF);
    wr(REG_LVT_TIMER, LVT_MASKED);
    wr(REG_LVT_ERROR, LVT_MASKED);
    if (max_lvt >= 4)
        wr(REG_LVT_PERF, LVT_MASKED);
    if (max_lvt >= 5)
        wr(REG_LVT_THERM, LVT_MASKED);
    if (max_lvt >= 6)
        wr(REG_LVT_CMCI, LVT_MASKED);
    wr(REG_LVT_LINT0, LVT_MASKED);
    wr(REG_LVT_LINT1, LVT_NMI);
    wr(REG_TPR, 0);
    wr(REG_SVR, SVR_ENABLE | LAPIC_SPURIOUS_VECTOR);
}

int lapic_ok(void)
{
    return usable;
}

uint32_t lapic_id(void)
{
    uint32_t id = rd(REG_ID);
    return x2apic ? id : id >> 24;
}

void lapic_eoi(void)
{
    wr(REG_EOI, 0);
}

uint32_t lapic_timer_measure(void (*wait)(void *), void *arg)
{
    if (!usable)
        return 0;
    wr(REG_TIMER_DIV, TIMER_DIV_16);
    wr(REG_LVT_TIMER, LVT_MASKED);          /* one-shot, no interrupt */
    wr(REG_TIMER_INIT, 0xFFFFFFFFu);
    wait(arg);
    uint32_t left = rd(REG_TIMER_CUR);
    wr(REG_TIMER_INIT, 0);                  /* stop it */
    return 0xFFFFFFFFu - left;
}

void lapic_timer_periodic(uint8_t vector, uint32_t count)
{
    wr(REG_TIMER_DIV, TIMER_DIV_16);
    wr(REG_LVT_TIMER, LVT_PERIODIC | vector);
    wr(REG_TIMER_INIT, count);
}
