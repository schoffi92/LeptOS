#include "irq.h"
#include "pic.h"
#include "lapic.h"
#include "random.h"
#include "smp.h"
#include "../kernel.h"
#include <rat/cpuinfo.h>

static irq_handler_t handlers[IRQ_COUNT];
static uint16_t msi_used;           /* bit i: IRQ_MSI_FIRST + i is allocated */

static char names[IRQ_COUNT][32];
static uint8_t target[IRQ_COUNT];   /* the processor it comes to (index) */
static irq_retarget_t retargets[IRQ_COUNT];
static void *retarget_ctx[IRQ_COUNT];
static uint64_t counts[IRQ_COUNT][SMP_MAX_CPUS];    /* how many came, on each */

void irq_register(uint8_t irq, irq_handler_t handler)
{
    if (irq >= IRQ_COUNT)
        return;
    handlers[irq] = handler;
    if (irq < PIC_IRQ_COUNT)
        pic_unmask(irq);
}

int irq_msi_alloc(void)
{
    for (int i = 0; i < IRQ_COUNT - IRQ_MSI_FIRST; i++)
        if (!(msi_used & (1u << i))) {
            msi_used |= (uint16_t)(1u << i);
            return IRQ_MSI_FIRST + i;
        }
    return -1;
}

int irq_is_msi(uint8_t irq)
{
    return irq >= IRQ_MSI_FIRST && irq < IRQ_COUNT &&
           (msi_used & (1u << (irq - IRQ_MSI_FIRST)));
}

void irq_dispatch(struct interrupt_frame *frame)
{
    uint8_t irq = (uint8_t)(frame->vector - PIC_IRQ_BASE);

    if (irq < PIC_IRQ_COUNT && pic_is_spurious(irq))
        return;             /* no handler, no EOI */

    random_irq(irq);        /* when it came is a little unpredictable: input for the RNG */
    struct cpu *c = this_cpu();
    counts[irq][c->index]++;
    c->irqs++;

    if (handlers[irq])
        handlers[irq](frame);

    /* Until the EOI, the controller holds back this interrupt and every
       lower-priority one: the PIC for its lines, the local APIC for MSIs. */
    if (irq < PIC_IRQ_COUNT)
        pic_send_eoi(irq);
    else
        lapic_eoi();
}

void irq_add_name(uint8_t irq, const char *name)
{
    if (irq >= IRQ_COUNT || !name || !name[0])
        return;
    char *n = names[irq];
    size_t used = 0, room = sizeof names[irq] - 1;
    while (n[used])
        used++;
    if (used && used < room)
        n[used++] = ',';
    for (size_t i = 0; name[i] && used < room; i++)
        n[used++] = name[i];
    n[used] = '\0';
}

/* The deal: the processors in turn, CPU 1 first and CPU 0 last. Once
   irq_spread has run, an MSI set up later (a driver started after the
   processors joined) gets the next one at once. */
static int spread_done, dealt;

static void deal(int irq)
{
    int list[SMP_MAX_CPUS], n = 0;
    uint32_t mask = smp_joined_mask();
    for (int i = 1; i < SMP_MAX_CPUS; i++)
        if (mask & (1u << i))
            list[n++] = i;
    list[n++] = 0;
    int cpu = list[dealt++ % n];
    retargets[irq](retarget_ctx[irq], cpus[cpu].apic_id);
    target[irq] = (uint8_t)cpu;
}

void irq_set_retarget(uint8_t irq, irq_retarget_t retarget, void *ctx)
{
    if (irq >= IRQ_COUNT)
        return;
    retargets[irq] = retarget;
    retarget_ctx[irq] = ctx;
    if (spread_done)
        deal(irq);
}

void irq_spread(void)
{
    spread_done = 1;
    for (int irq = IRQ_MSI_FIRST; irq < IRQ_COUNT; irq++)
        if (retargets[irq])
            deal(irq);
}

int irq_info(uint64_t index, struct rat_irq *out)
{
    uint64_t seen = 0;
    for (int irq = 0; irq < IRQ_COUNT; irq++) {
        if (!handlers[irq])
            continue;
        if (seen++ != index)
            continue;
        memset(out, 0, sizeof *out);
        out->irq = (uint32_t)irq;
        out->vector = (uint32_t)IRQ_VECTOR(irq);
        out->kind = irq < PIC_IRQ_COUNT ? RAT_IRQ_PIC : retargets[irq] ? RAT_IRQ_MSI
                                                                       : RAT_IRQ_LOCAL;
        out->cpu = target[irq];
        memcpy(out->name, names[irq], sizeof out->name);
        for (int i = 0; i < SMP_MAX_CPUS && i < RAT_IRQ_CPUS; i++)
            out->counts[i] = counts[irq][i];
        return 0;
    }
    return -1;
}
