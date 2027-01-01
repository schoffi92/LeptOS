/*
 * svm.c: AMD's SVM: finding it, switching it on, running guests with it.
 *
 * A processor may run guests once EFER.SVME is set and VM_HSAVE_PA holds
 * the address of a page of its own, where VMRUN keeps the host's state.
 * Both are per processor. We ask for nested paging too (the processor
 * translates the guest's addresses through a second set of page tables):
 * without it the kernel would have to follow every page table the guest
 * writes.
 *
 * The firmware can turn SVM off for good (VM_CR.SVMDIS): most PCs have a
 * setting for it, often called "SVM Mode" or "AMD-V".
 */

#include "virt.h"
#include "cpu.h"
#include "fpu.h"
#include "lapic.h"
#include "smp.h"
#include "../kernel.h"
#include "../memory/heap.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"
#include "../process/sched.h"

#include <rat/abi.h>
#include <rat/hvm.h>

#define MSR_VM_CR       0xC0010114
#define MSR_VM_HSAVE_PA 0xC0010117
#define VM_CR_SVMDIS    (1ull << 4)
#define EFER_SVME       (1ull << 12)

#define SVM_EDX_NP          (1u << 0)
#define SVM_EDX_NRIPS       (1u << 3)
#define SVM_EDX_FLUSH_ASID  (1u << 6)
#define SVM_EDX_DECODE      (1u << 7)

static uint64_t host_area[SMP_MAX_CPUS];    /* svm_enter's page for the host's half */

/* What the processor we run on offers: RAT_HVM_READY, or why not. */
static uint32_t look(struct rat_hvm_info *out)
{
    uint32_t a, b, c, d;
    cpuid(0x80000000, &a, &b, &c, &d);
    uint32_t highest = a;
    if (rdmsr(MSR_VM_CR) & VM_CR_SVMDIS)
        return RAT_HVM_FIRMWARE;
    if (highest < 0x8000000A)
        return RAT_HVM_NO_NESTED;
    cpuid(0x8000000A, &a, &b, &c, &d);
    out->revision = a & 0xFF;
    out->asids = b;
    out->features = (d & SVM_EDX_NRIPS ? RAT_HVM_F_NRIP : 0) |
                    (d & SVM_EDX_FLUSH_ASID ? RAT_HVM_F_FLUSH_ASID : 0) |
                    (d & SVM_EDX_DECODE ? RAT_HVM_F_DECODE : 0);
    /* ASID 0 is the host's: a guest needs one more. */
    return (d & SVM_EDX_NP) && b >= 2 ? RAT_HVM_READY : RAT_HVM_NO_NESTED;
}

/* Switch it on, on the processor we run on. */
static uint32_t enable(void)
{
    uint64_t page = pmm_alloc_page(), area = pmm_alloc_page();
    if (!page || !area) {
        if (page)
            pmm_free_page(page);
        return RAT_HVM_NO_MEMORY;
    }
    memset(phys_to_virt(page), 0, PAGE_SIZE);
    memset(phys_to_virt(area), 0, PAGE_SIZE);
    host_area[this_cpu()->index] = area;
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SVME);
    wrmsr(MSR_VM_HSAVE_PA, page);
    return RAT_HVM_READY;
}

/* ---- Running guests --------------------------------------------------------
 *
 * The VMCB (virtual machine control block) is a page the processor reads at
 * VMRUN and writes when the guest stops: what is to stop the guest, then
 * its system registers. The offsets are from AMD's manual (APM volume 2,
 * appendix B).
 *
 * What the guest may do without us: everything that touches only its own
 * registers and memory, its page tables included. What stops it: ports,
 * MSRs (but the few VMSAVE and VMLOAD swap), cpuid, hlt, the SVM
 * instructions, xsetbv and others that would change this computer.
 */

struct __attribute__((packed)) vmcb_segment {
    uint16_t selector, attributes;
    uint32_t limit;
    uint64_t base;
};

struct __attribute__((packed)) vmcb {
    uint32_t cr_intercepts, dr_intercepts, exception_intercepts;
    uint32_t intercepts1, intercepts2, intercepts3;
    uint8_t reserved018[0x40 - 0x18];
    uint64_t iopm, msrpm, tsc_offset;
    uint32_t asid;
    uint8_t tlb_control, reserved05D[3];
    uint64_t interrupt_control;
    uint64_t interrupt_shadow;
    uint64_t exit_code, exit_info1, exit_info2, exit_event;
    uint64_t nested_control;
    uint8_t reserved098[0xA8 - 0x98];
    uint64_t event, nested_cr3, lbr_control;
    uint32_t clean, reserved0C4;
    uint64_t next_rip;
    uint8_t fetched, bytes[15];
    uint8_t reserved0E0[0x400 - 0xE0];

    struct vmcb_segment es, cs, ss, ds, fs, gs, gdtr, ldtr, idtr, tr;
    uint8_t reserved4A0[0x4CB - 0x4A0];
    uint8_t cpl;
    uint32_t reserved4CC;
    uint64_t efer;
    uint8_t reserved4D8[0x548 - 0x4D8];
    uint64_t cr4, cr3, cr0, dr7, dr6, rflags, rip;
    uint8_t reserved580[0x5D8 - 0x580];
    uint64_t rsp;
    uint8_t reserved5E0[0x5F8 - 0x5E0];
    uint64_t rax, star, lstar, cstar, sfmask, kernel_gs_base;
    uint64_t sysenter_cs, sysenter_esp, sysenter_eip, cr2;
    uint8_t reserved648[0x668 - 0x648];
    uint64_t pat;
    uint8_t reserved670[0x1000 - 0x670];
};
_Static_assert(sizeof(struct vmcb) == PAGE_SIZE, "the VMCB is a page");
_Static_assert(offsetof(struct vmcb, iopm) == 0x40 && offsetof(struct vmcb, exit_code) == 0x70 &&
               offsetof(struct vmcb, event) == 0xA8 && offsetof(struct vmcb, next_rip) == 0xC8 &&
               offsetof(struct vmcb, es) == 0x400 && offsetof(struct vmcb, efer) == 0x4D0 &&
               offsetof(struct vmcb, cr4) == 0x548 && offsetof(struct vmcb, rip) == 0x578 &&
               offsetof(struct vmcb, rax) == 0x5F8 && offsetof(struct vmcb, cr2) == 0x640 &&
               offsetof(struct vmcb, pat) == 0x668, "the VMCB's layout");

/* intercepts1 */
#define STOP_INTR     (1u << 0)
#define STOP_NMI      (1u << 1)
#define STOP_SMI      (1u << 2)
#define STOP_INIT     (1u << 3)
#define STOP_RDPMC    (1u << 15)
#define STOP_CPUID    (1u << 18)
#define STOP_INVD     (1u << 22)
#define STOP_HLT      (1u << 24)
#define STOP_INVLPGA  (1u << 26)
#define STOP_IO       (1u << 27)
#define STOP_MSR      (1u << 28)
#define STOP_FERR     (1u << 30)
#define STOP_SHUTDOWN (1u << 31)
/* intercepts2: vmrun (the processor insists), vmmcall, vmload, vmsave, stgi,
   clgi, skinit, rdtscp, wbinvd, monitor, mwait (both), xsetbv, rdpru */
#define STOP_SECOND   0x7EFFu

#define EXIT_EXCEPTION   0x40
#define EXIT_INTR        0x60
#define EXIT_INIT        0x63
#define EXIT_RDPMC       0x6F
#define EXIT_CPUID       0x72
#define EXIT_INVD        0x76
#define EXIT_HLT         0x78
#define EXIT_IO          0x7B
#define EXIT_MSR         0x7C
#define EXIT_FERR        0x7E
#define EXIT_SHUTDOWN    0x7F
#define EXIT_VMMCALL     0x81
#define EXIT_RDTSCP      0x87
#define EXIT_WBINVD      0x89
#define EXIT_MONITOR     0x8A
#define EXIT_MWAIT       0x8B
#define EXIT_MWAIT_ARMED 0x8C
#define EXIT_XSETBV      0x8D
#define EXIT_NESTED      0x400

#define V_IRQ          (1ull << 8)
#define V_INTR_MASKING (1ull << 24)

#define VECTOR_DB 1
#define VECTOR_AC 17
#define VECTOR_MC 18

#define EVENT_VALID (1ull << 31)
#define EVENT_BITS  0xFFFFFFFF80000FFFull   /* the others must be zero */

#define EFER_GUEST ((1ull << 0) | (1ull << 8) | (1ull << 10) | EFER_NXE)  /* SCE LME LMA NXE */

struct vcpu {
    struct vmcb *vmcb;
    uint64_t vmcb_phys;
    uint64_t dr[4];             /* DR0-DR3: the VMCB has no place for them */
    uint8_t *fpu;
    void *fpu_raw;
    uint64_t again;             /* an event whose delivery the last stop cut off */
    uint64_t rip;               /* where it stopped (for the interrupt shadow) */
    int cpu;                    /* the processor it ran on last, and with ... */
    uint64_t asid_round;        /* ... which round of that one's ASIDs */
};

static uint64_t iopm, msrpm;    /* which ports and MSRs stop a guest (all alike) */

/* A guest's translations in the TLB carry its ASID, so that they can stay
   while something else runs. Each processor deals its ASIDs out in turn;
   when they are used up it flushes them all and starts a new round, and a
   guest with one of an older round, or from another processor, gets a new
   one: so none is ever used again with old translations under it. */
static struct { uint64_t round; uint32_t next; } asids[SMP_MAX_CPUS];

void svm_enter(uint64_t vmcb, uint64_t *regs, uint64_t host);     /* asm/svm.asm */

/* Let guests use this MSR directly. */
static void msr_free(uint8_t *map, uint32_t msr)
{
    uint32_t at = msr < 0x2000 ? msr : msr - 0xC0000000 + 0x2000;
    map[at / 4] &= (uint8_t)~(3u << (at % 4 * 2));
}

/* CPU 0, once: the maps. */
static int make_maps(void)
{
    static const uint32_t swapped[] = {
        0xC0000081, 0xC0000082, 0xC0000083, 0xC0000084,     /* STAR LSTAR CSTAR SFMASK */
        0xC0000100, 0xC0000101, 0xC0000102,                 /* the FS, GS, kernel GS bases */
        0x174, 0x175, 0x176,                                /* SYSENTER_CS ESP EIP */
        0x277,                                              /* PAT: the guest's own */
    };
    iopm = pmm_alloc_contig_within(3, 0, 0);
    msrpm = pmm_alloc_contig_within(2, 0, 0);
    if (!iopm || !msrpm)
        return 0;
    memset(phys_to_virt(iopm), 0xFF, 3 * PAGE_SIZE);
    memset(phys_to_virt(msrpm), 0xFF, 2 * PAGE_SIZE);
    for (unsigned i = 0; i < sizeof swapped / sizeof swapped[0]; i++)
        msr_free(phys_to_virt(msrpm), swapped[i]);
    return 1;
}

static void vcpu_free(struct vcpu *v);
static void set_state(struct vcpu *v, const struct rat_hvm_state *s);

static struct vcpu *vcpu_create(uint64_t npt)
{
    struct vcpu *v = kzalloc(sizeof(*v));
    if (!v)
        return NULL;
    v->vmcb_phys = pmm_alloc_page();
    v->fpu = fpu_state_alloc(&v->fpu_raw);
    if (!v->vmcb_phys || !v->fpu) {
        vcpu_free(v);
        return NULL;
    }
    v->vmcb = phys_to_virt(v->vmcb_phys);
    v->cpu = -1;
    struct vmcb *b = v->vmcb;
    memset(b, 0, sizeof *b);
    /* #DB and #AC too: a guest can make the processor raise them without
       end while it delivers them, and no interrupt gets in between. We put
       them back in, one at a time. A machine check is ours. */
    b->exception_intercepts = 1u << VECTOR_DB | 1u << VECTOR_AC | 1u << VECTOR_MC;
    b->intercepts1 = STOP_INTR | STOP_NMI | STOP_SMI | STOP_INIT | STOP_RDPMC | STOP_CPUID | STOP_INVD |
                     STOP_HLT | STOP_INVLPGA | STOP_IO | STOP_MSR | STOP_FERR | STOP_SHUTDOWN;
    b->intercepts2 = STOP_SECOND;
    b->iopm = iopm;
    b->msrpm = msrpm;
    b->interrupt_control = V_INTR_MASKING;
    b->nested_control = 1;
    b->nested_cr3 = npt;

    /* After a reset: real mode, at the top of the first 4 GiB (rip 0xFFF0). */
    struct rat_hvm_state s = {
        .cs = { 0xF000, 0x9B, 0xFFFF, 0xFFFF0000 },
        .tr = { 0, 0x8B, 0xFFFF, 0 }, .ldtr = { 0, 0x82, 0xFFFF, 0 },
        .gdtr = { 0, 0, 0xFFFF, 0 }, .idtr = { 0, 0, 0xFFFF, 0 },
        .cr0 = 0x60000010, .dr6 = 0xFFFF0FF0, .dr7 = 0x400,
        .pat = 0x0007040600070406ull,
    };
    s.es = s.ss = s.ds = s.fs = s.gs = (struct rat_hvm_segment){ 0, 0x93, 0xFFFF, 0 };
    set_state(v, &s);
    return v;
}

static void vcpu_free(struct vcpu *v)
{
    if (v->vmcb_phys)
        pmm_free_page(v->vmcb_phys);
    if (v->fpu)
        fpu_state_free(v->fpu_raw);
    kfree(v);
}

/* The records and the VMCB have the same segments. */
_Static_assert(sizeof(struct rat_hvm_segment) == sizeof(struct vmcb_segment) &&
               offsetof(struct rat_hvm_state, tr) == offsetof(struct vmcb, tr) - offsetof(struct vmcb, es),
               "ten segments, in the VMCB's order");
#define SEGMENTS (10 * sizeof(struct vmcb_segment))

static void get_state(struct vcpu *v, struct rat_hvm_state *s)
{
    const struct vmcb *b = v->vmcb;
    memset(s, 0, sizeof *s);
    memcpy(&s->es, (const uint8_t *)b + offsetof(struct vmcb, es), SEGMENTS);
    s->cr0 = b->cr0, s->cr2 = b->cr2, s->cr3 = b->cr3, s->cr4 = b->cr4;
    memcpy(s->dr, v->dr, sizeof s->dr);
    s->dr6 = b->dr6, s->dr7 = b->dr7;
    s->efer = b->efer & ~EFER_SVME;
    s->pat = b->pat;
    s->star = b->star, s->lstar = b->lstar, s->cstar = b->cstar, s->sfmask = b->sfmask;
    s->kernel_gs_base = b->kernel_gs_base;
    s->sysenter_cs = b->sysenter_cs, s->sysenter_esp = b->sysenter_esp;
    s->sysenter_eip = b->sysenter_eip;
    s->tsc_offset = b->tsc_offset;
    s->cpl = b->cpl;
}

/* Values the processor will not have make VMRUN fail (RAT_HVM_EXIT_INVALID),
   no more: nothing here needs checking for our sake. EFER.SVME must be set
   for VMRUN; it is not the guest's to see. */
static void set_state(struct vcpu *v, const struct rat_hvm_state *s)
{
    struct vmcb *b = v->vmcb;
    memcpy((uint8_t *)b + offsetof(struct vmcb, es), &s->es, SEGMENTS);
    b->cr0 = s->cr0, b->cr2 = s->cr2, b->cr3 = s->cr3, b->cr4 = s->cr4;
    memcpy(v->dr, s->dr, sizeof v->dr);
    b->dr6 = s->dr6, b->dr7 = s->dr7;
    b->efer = (s->efer & EFER_GUEST) | EFER_SVME;
    b->pat = s->pat;
    b->star = s->star, b->lstar = s->lstar, b->cstar = s->cstar, b->sfmask = s->sfmask;
    b->kernel_gs_base = s->kernel_gs_base;
    b->sysenter_cs = s->sysenter_cs, b->sysenter_esp = s->sysenter_esp;
    b->sysenter_eip = s->sysenter_eip;
    b->tsc_offset = s->tsc_offset;
    b->cpl = s->cpl & 3;
}

static void load_drs(const uint64_t dr[4])
{
    __asm__ volatile("mov %0, %%dr0; mov %1, %%dr1; mov %2, %%dr2; mov %3, %%dr3"
                     : : "r"(dr[0]), "r"(dr[1]), "r"(dr[2]), "r"(dr[3]));
}

static void save_drs(uint64_t dr[4])
{
    __asm__ volatile("mov %%dr0, %0; mov %%dr1, %1; mov %%dr2, %2; mov %%dr3, %3"
                     : "=r"(dr[0]), "=r"(dr[1]), "=r"(dr[2]), "=r"(dr[3]));
}

/* An ASID for v on this processor, and what VMRUN is to flush. */
static void take_asid(struct vcpu *v, int cpu)
{
    v->vmcb->tlb_control = 0;
    if (v->cpu == cpu && v->asid_round == asids[cpu].round)
        return;
    if (!asids[cpu].round || asids[cpu].next >= virt_asids()) {
        asids[cpu].round++;
        asids[cpu].next = 1;                    /* 0 is the host's */
        v->vmcb->tlb_control = 1;               /* all of them, on this processor */
    }
    v->vmcb->asid = asids[cpu].next++;
    v->cpu = cpu;
    v->asid_round = asids[cpu].round;
}

/* One instruction it may not run itself: what, and how long it is where
   the processor does not say (there are no prefixes anyone would use). */
static enum vcpu_stop stopped_at(const struct vmcb *b, struct rat_hvm_run *r, uint32_t exit,
                                uint32_t instruction, unsigned length)
{
    r->exit = exit;
    r->instruction = instruction;
    r->next_rip = virt_features() & RAT_HVM_F_NRIP ? b->next_rip : b->rip + length;
    return VCPU_EXIT;
}

static enum vcpu_stop why(struct vcpu *v, struct rat_hvm_run *r)
{
    const struct vmcb *b = v->vmcb;
    uint64_t one = b->exit_info1;
    switch (b->exit_code) {
    case EXIT_EXCEPTION + VECTOR_DB:            /* DR6 has it already */
        v->again = RAT_HVM_EVENT(VECTOR_DB, RAT_HVM_EVENT_EXCEPTION, 0, 0);
        return VCPU_AGAIN;
    case EXIT_EXCEPTION + VECTOR_AC:
        v->again = RAT_HVM_EVENT(VECTOR_AC, RAT_HVM_EVENT_EXCEPTION, 1, 0);
        return VCPU_AGAIN;
    case EXIT_EXCEPTION + VECTOR_MC:
        panic("Machine Check (while a guest ran)");
    case EXIT_IO:
        r->exit = RAT_HVM_EXIT_IO;
        r->address = one >> 16 & 0xFFFF;
        r->size = one >> 4 & 7;
        r->access = (one & 1 ? 0 : RAT_HVM_ACCESS_WRITE) | (one & 4 ? RAT_HVM_ACCESS_STRING : 0) |
                    (one & 8 ? RAT_HVM_ACCESS_REPEAT : 0);
        r->next_rip = b->exit_info2;
        return VCPU_EXIT;
    case EXIT_MSR:
        r->address = (uint32_t)r->regs[RAT_HVM_RCX];
        r->access = one ? RAT_HVM_ACCESS_WRITE : 0;
        return stopped_at(b, r, RAT_HVM_EXIT_MSR, 0, 2);
    case EXIT_NESTED:
        r->address = b->exit_info2;
        r->access = (one & 2 ? RAT_HVM_ACCESS_WRITE : 0) | (one & 16 ? RAT_HVM_ACCESS_FETCH : 0) |
                    (one >> 33 & 1 ? RAT_HVM_ACCESS_TABLES : 0);
        if (virt_features() & RAT_HVM_F_DECODE) {
            r->byte_count = b->fetched & 15;
            memcpy(r->bytes, b->bytes, sizeof b->bytes);
        }
        return VCPU_FAULT;
    case EXIT_CPUID:
        return stopped_at(b, r, RAT_HVM_EXIT_CPUID, 0, 2);
    case EXIT_HLT:
        return stopped_at(b, r, RAT_HVM_EXIT_HALT, 0, 1);
    case EXIT_VMMCALL:
        return stopped_at(b, r, RAT_HVM_EXIT_HYPERCALL, 0, 3);
    case EXIT_INVD:
        return stopped_at(b, r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_INVD, 2);
    case EXIT_WBINVD:
        return stopped_at(b, r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_WBINVD, 2);
    case EXIT_RDPMC:
        return stopped_at(b, r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_RDPMC, 2);
    case EXIT_RDTSCP:
        return stopped_at(b, r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_RDTSCP, 3);
    case EXIT_MONITOR:
        return stopped_at(b, r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_MONITOR, 3);
    case EXIT_MWAIT:
    case EXIT_MWAIT_ARMED:
        return stopped_at(b, r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_MWAIT, 3);
    case EXIT_XSETBV:
        return stopped_at(b, r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_XSETBV, 3);
    case EXIT_SHUTDOWN:
        r->exit = RAT_HVM_EXIT_SHUTDOWN;
        return VCPU_EXIT;
    case ~0ull:
    case 0xFFFFFFFFull:
        r->exit = RAT_HVM_EXIT_INVALID;
        return VCPU_EXIT;
    }
    if ((b->exit_code >= EXIT_INTR && b->exit_code <= EXIT_INIT) || b->exit_code == EXIT_FERR)
        return VCPU_AGAIN;                       /* the host's interrupts */
    r->exit = RAT_HVM_EXIT_INSTRUCTION;
    r->instruction = RAT_HVM_I_OTHER;
    return VCPU_EXIT;
}

static enum vcpu_stop run(struct vcpu *v, struct rat_hvm_run *r)
{
    struct vmcb *b = v->vmcb;
    struct cpu *c = this_cpu();
    uint8_t *host_fpu = task_current()->fpu_state;

    b->rax = r->regs[RAT_HVM_RAX];
    b->rsp = r->regs[RAT_HVM_RSP];
    b->rflags = (r->rflags & 0x3F7FD5) | 2;
    if (r->rip != v->rip)
        b->interrupt_shadow = 0;    /* gone past the instruction it covered */
    b->rip = r->rip;
    b->interrupt_control = V_INTR_MASKING | (r->cr8 & 15);
    if (r->irq & RAT_HVM_IRQ) {
        uint64_t vector = r->irq & 0xFF;
        b->interrupt_control |= V_IRQ | (vector >> 4) << 16 | vector << 32;
    }
    if (v->again) {
        b->event = v->again;
        v->again = 0;
        if (r->event)
            lapic_send_fixed(c->apic_id, IPI_RESCHED_VECTOR);   /* stops the
                                       guest right after this one: then r's */
    } else {
        b->event = r->event & EVENT_BITS;
        r->event = 0;
    }
    uint64_t entered_with = b->event;
    b->clean = 0;
    take_asid(v, c->index);
    r->exit = r->access = r->size = r->instruction = r->byte_count = 0;
    r->next_rip = r->address = 0;

    /* From here to the lock nothing of the kernel's is touched but this
       processor's own, v and r. */
    kernel_unlock();
    fpu_save(host_fpu);
    fpu_restore(v->fpu);
    load_drs(v->dr);
    svm_enter(v->vmcb_phys, r->regs, host_area[c->index]);
    save_drs(v->dr);
    fpu_save(v->fpu);
    fpu_restore(host_fpu);
    kernel_lock();

    r->regs[RAT_HVM_RAX] = b->rax;
    r->regs[RAT_HVM_RSP] = b->rsp;
    r->rflags = b->rflags;
    r->rip = v->rip = b->rip;
    r->cr8 = b->interrupt_control & 15;
    /* Stopped while it was entering a handler: that starts over. For int n,
       int3 and into the guest just runs the instruction again. */
    uint64_t cut = b->exit_event;
    unsigned type = cut >> 8 & 7, vector = cut & 0xFF;
    if (type == 3 && vector >= 32) {            /* QEMU's way to say type 0 */
        type = 0;
        cut &= ~(7ull << 8);
    }
    if ((cut & EVENT_VALID) && type != 4 && !(type == 3 && (vector == 3 || vector == 4)))
        v->again = cut & EVENT_BITS;
    /* The guest took r->irq: the processor cleared V_IRQ, or it was cut off
       taking it (V_IRQ may be set still, but `again` brings it). An event
       cut off that we entered with was not r->irq. */
    int entered_irq = (entered_with & EVENT_VALID) && !(entered_with >> 8 & 7);
    if (!(b->interrupt_control & V_IRQ) || ((cut & EVENT_VALID) && type == 0 && !entered_irq))
        r->irq = 0;
    enum vcpu_stop stop = why(v, r);
    /* Refused: did it flush, if it was to? Not known, and an ASID may still
       find an earlier guest's pages. So the next one to run here flushes. */
    if (stop == VCPU_EXIT && r->exit == RAT_HVM_EXIT_INVALID) {
        v->cpu = -1;
        asids[c->index].next = virt_asids();
    }
    return stop;
}

const struct virt_ops svm_ops = {
    .name = "AMD SVM",
    .look = look, .setup = make_maps, .enable = enable,
    .create = vcpu_create, .free = vcpu_free,
    .get_state = get_state, .set_state = set_state, .run = run,
};
