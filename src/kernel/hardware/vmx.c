/*
 * vmx.c: Intel's VT-x: finding it, switching it on, running guests with it.
 *
 * A processor may run guests in "VMX operation": CR4.VMXE set, then VMXON
 * with a page of its own. A guest's processor is a VMCS, a page only the
 * vmread and vmwrite instructions know the inside of. We ask for:
 *
 *   - EPT, the second set of page tables every address of the guest's goes
 *     through (what AMD calls nested paging);
 *   - "unrestricted guest": it may run in real mode, as after a reset;
 *   - VPIDs, tags for the guest's translations in the TLB.
 * All three came with the Core i3/i5/i7 of 2010 (Westmere); an older VT-x is
 * not used.
 *
 * The firmware can lock VT-x off (IA32_FEATURE_CONTROL): the setting is often
 * called "Intel Virtualization Technology" or "VT-x". The numbers here are
 * from Intel's manual (SDM volume 3, chapters 25-29, appendixes A-C).
 */

#include "virt.h"
#include "cpu.h"
#include "fpu.h"
#include "gdt.h"
#include "lapic.h"
#include "smp.h"
#include "../kernel.h"
#include "../memory/heap.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"
#include "../process/sched.h"

#include <rat/abi.h>
#include <rat/hvm.h>

#define MSR_FEATURE_CONTROL 0x3A
#define FEATURE_LOCKED      (1ull << 0)
#define FEATURE_VMX         (1ull << 2)     /* outside SMX: the ordinary way */
#define MSR_VMX_BASIC       0x480
#define BASIC_TRUE_CONTROLS (1ull << 55)
#define MSR_VMX_PIN         0x481
#define MSR_VMX_PRIMARY     0x482
#define MSR_VMX_EXIT        0x483
#define MSR_VMX_ENTRY       0x484
#define MSR_VMX_CR0_FIXED0  0x486
#define MSR_VMX_CR0_FIXED1  0x487
#define MSR_VMX_CR4_FIXED0  0x488
#define MSR_VMX_CR4_FIXED1  0x489
#define MSR_VMX_SECONDARY   0x48B
#define MSR_VMX_EPT_VPID    0x48C
#define MSR_VMX_TRUE        0x48D           /* PIN, PRIMARY, EXIT, ENTRY again */
#define EPT_VPID_NEEDED     (1ull << 6 | 1ull << 14 | 1ull << 20 | 1ull << 25 | \
                             1ull << 32 | 1ull << 42)
                            /* 4 levels, write-back, INVEPT (one table), INVVPID (all) */

#define CR0_PE   (1ull << 0)
#define CR0_NE   (1ull << 5)
#define CR0_NW   (1ull << 29)
#define CR0_CD   (1ull << 30)
#define CR0_PG   (1ull << 31)
#define CR4_PAE  (1ull << 5)
#define CR4_VMXE (1ull << 13)
#define EFER_LME (1ull << 8)
#define EFER_LMA (1ull << 10)
#define EFER_GUEST (1ull << 0 | EFER_LME | EFER_LMA | EFER_NXE)     /* SCE too */

/* ---- The VMCS's fields ------------------------------------------------------ */

enum {
    /* Controls. */
    VPID = 0x0000, MSR_BITMAP = 0x2004, TSC_OFFSET = 0x2010, VIRTUAL_APIC = 0x2012, EPT_POINTER = 0x201A,
    PIN = 0x4000, PRIMARY = 0x4002, EXCEPTIONS = 0x4004, EXIT = 0x400C, ENTRY = 0x4012,
    ENTRY_EVENT = 0x4016, ENTRY_EVENT_CODE = 0x4018, TPR_THRESHOLD = 0x401C, SECONDARY = 0x401E,
    CR0_MASK = 0x6000, CR4_MASK = 0x6002, CR0_SHADOW = 0x6004, CR4_SHADOW = 0x6006,
    /* Why it stopped. */
    GUEST_PHYSICAL = 0x2400, REASON = 0x4402, EXIT_EVENT = 0x4404, CUT_EVENT = 0x4408, CUT_EVENT_CODE = 0x440A,
    INSTRUCTION_LENGTH = 0x440C, QUALIFICATION = 0x6400,
    /* The guest. Its segments (ES CS SS DS FS GS LDTR TR) are 2 apart. */
    GUEST_SELECTOR = 0x0800, GUEST_LIMIT = 0x4800, GUEST_RIGHTS = 0x4814, GUEST_BASE = 0x6806,
    GUEST_GDTR_LIMIT = 0x4810, GUEST_IDTR_LIMIT = 0x4812, GUEST_GDTR_BASE = 0x6816, GUEST_IDTR_BASE = 0x6818,
    GUEST_LINK = 0x2800, GUEST_DEBUGCTL = 0x2802, GUEST_PAT = 0x2804, GUEST_EFER = 0x2806, GUEST_PDPTE = 0x280A,
    GUEST_BLOCKED = 0x4824, GUEST_ACTIVITY = 0x4826, GUEST_SYSENTER_CS = 0x482A,
    GUEST_CR0 = 0x6800, GUEST_CR3 = 0x6802, GUEST_CR4 = 0x6804, GUEST_DR7 = 0x681A, GUEST_RSP = 0x681C,
    GUEST_RIP = 0x681E, GUEST_RFLAGS = 0x6820, GUEST_PENDING_DEBUG = 0x6822,
    GUEST_SYSENTER_ESP = 0x6824, GUEST_SYSENTER_EIP = 0x6826,
    /* The host, as it is to be after a stop (HOST_RSP and HOST_RIP: asm/vmx.asm). */
    HOST_CS = 0x0C02, HOST_SS = 0x0C04, HOST_TR = 0x0C0C, HOST_PAT = 0x2C00, HOST_EFER = 0x2C02,
    HOST_SYSENTER_CS = 0x4C00, HOST_CR0 = 0x6C00, HOST_CR3 = 0x6C02, HOST_CR4 = 0x6C04,
    HOST_FS_BASE = 0x6C06, HOST_GS_BASE = 0x6C08, HOST_TR_BASE = 0x6C0A, HOST_GDTR_BASE = 0x6C0C,
    HOST_IDTR_BASE = 0x6C0E, HOST_SYSENTER_ESP = 0x6C10, HOST_SYSENTER_EIP = 0x6C12,
};
enum { SEG_ES, SEG_CS, SEG_SS, SEG_DS, SEG_FS, SEG_GS, SEG_LDTR, SEG_TR };

/* PIN: the host's interrupts and NMIs stop the guest. */
#define PIN_WANT       (1u << 0 | 1u << 3)
#define PRIMARY_WINDOW (1u << 2)            /* stop as soon as it can take an interrupt */
/* PRIMARY: the TSC offset; hlt, mwait, rdpmc; the TPR; all ports; the MSR
   bitmap; monitor; and SECONDARY counts. */
#define PRIMARY_WANT   (1u << 3 | 1u << 7 | 1u << 10 | 1u << 11 | 1u << 21 | 1u << 24 | 1u << 28 | \
                        1u << 29 | 1u << 31)
/* SECONDARY: EPT, VPID, wbinvd, unrestricted guest. */
#define SECONDARY_WANT (1u << 1 | 1u << 5 | 1u << 6 | 1u << 7)
/* EXIT: keep the guest's DR7, PAT and EFER, load the host's; 64-bit host. */
#define EXIT_WANT      (1u << 2 | 1u << 9 | 1u << 18 | 1u << 19 | 1u << 20 | 1u << 21)
/* ENTRY: load the guest's DR7, PAT and EFER. */
#define ENTRY_WANT     (1u << 2 | 1u << 14 | 1u << 15)
#define ENTRY_LONG     (1u << 9)            /* EFER.LMA, once more */

#define RIGHTS_UNUSABLE (1u << 16)

#define BLOCKED_STI (1u << 0)
#define BLOCKED_SS  (1u << 1)
#define BLOCKED_BY_INSTRUCTION (BLOCKED_STI | BLOCKED_SS)

/* Why the guest stopped (REASON, the low 16 bits). */
enum {
    STOP_EXCEPTION = 0, STOP_INTERRUPT = 1, STOP_TRIPLE_FAULT = 2, STOP_INIT = 3, STOP_SIPI = 4,
    STOP_WINDOW = 7, STOP_CPUID = 10, STOP_HLT = 12, STOP_INVD = 13, STOP_RDPMC = 15, STOP_VMCALL = 18,
    STOP_CR = 28, STOP_IO = 30, STOP_RDMSR = 31, STOP_WRMSR = 32, STOP_MWAIT = 36, STOP_MONITOR = 39,
    STOP_TPR = 43, STOP_EPT = 48, STOP_WBINVD = 54, STOP_XSETBV = 55,
};
#define REASON_REFUSED (1u << 31)           /* it did not start: the guest's state makes no sense */

#define VECTOR_DB 1
#define VECTOR_GP 13
#define VECTOR_AC 17
#define VECTOR_MC 18

/* The records' events (rat/hvm.h) are the VMCS's, with the error code above. */
#define EVENT_VALID (1ull << 31)
#define EVENT_CODE  (1ull << 11)
#define EVENT_BITS  0xFFFFFFFF80000FFFull

struct vcpu {
    uint64_t vmcs, tpr_page;    /* physical */
    uint64_t ept;               /* the root of the guest's nested tables */
    uint64_t cr2, dr[4], dr6;   /* the VMCS has no place for these */
    uint64_t swapped[5];        /* ... and these MSRs */
    uint8_t *fpu;
    void *fpu_raw;
    uint64_t again;             /* an event whose delivery the last stop cut off */
    uint64_t rip;               /* where it stopped (for the interrupt shadow) */
    int pdptes;                 /* the four entries of PAE paging are to be read */
    int cpu;                    /* the processor it ran on last, and with ... */
    uint32_t vpid;              /* ... which VPID, */
    uint64_t round;             /* of which round of that processor's */
};

static const uint32_t swapped_msrs[5] = {   /* STAR LSTAR CSTAR SFMASK, kernel GS base */
    0xC0000081, 0xC0000082, 0xC0000083, 0xC0000084, 0xC0000102,
};
static uint64_t msr_bitmap;
static uint32_t pin, primary, secondary, exit_controls, entry_controls;
static uint32_t revision;

/* VPIDs are dealt out as svm.c does ASIDs: in turn, a new one for a guest that
   comes from another processor, all flushed when they are used up. */
static struct { uint64_t round; uint32_t next; } vpids[SMP_MAX_CPUS];

int vmx_enter(uint64_t *regs);              /* asm/vmx.asm */

/* ---- The instructions ------------------------------------------------------- */

static inline uint64_t vmread(uint64_t field)
{
    uint64_t v = 0;
    __asm__ volatile("vmread %1, %0" : "+r"(v) : "r"(field) : "cc");
    return v;
}

static inline void vmwrite(uint64_t field, uint64_t v)
{
    __asm__ volatile("vmwrite %1, %0" : : "r"(field), "r"(v) : "cc");
}

/* 0: done */
static int vmxon(uint64_t page)
{
    uint8_t bad;
    __asm__ volatile("vmxon %1; setbe %0" : "=qm"(bad) : "m"(page) : "cc", "memory");
    return bad;
}

/* Make v's VMCS the current one of this processor. A VMCS may be on one
   processor only and part of it is kept inside that, so each use ends with
   put_away: then the thread may go on anywhere. */
static void take_out(const struct vcpu *v)
{
    __asm__ volatile("vmptrld %0" : : "m"(v->vmcs) : "cc", "memory");
}

static void put_away(const struct vcpu *v)
{
    __asm__ volatile("vmclear %0" : : "m"(v->vmcs) : "cc", "memory");
}

static void invept(uint64_t ept_pointer)
{
    struct { uint64_t pointer, zero; } what = { ept_pointer, 0 };
    __asm__ volatile("invept %0, %1" : : "m"(what), "r"(1ull) : "cc", "memory");
}

static void invvpid_all(void)
{
    struct { uint64_t vpid, address; } what = { 0, 0 };
    __asm__ volatile("invvpid %0, %1" : : "m"(what), "r"(2ull) : "cc", "memory");
}

/* ---- Finding it, switching it on --------------------------------------------- */

/* Controls the processor lets us set: `want` and what it insists on; 0 if it
   lacks one of them. Bits it insists on in the old MSRs and not in the "true"
   ones would stop the guest at every change of CR3. */
static uint32_t controls(uint32_t msr, uint32_t want)
{
    if (msr >= MSR_VMX_PIN && msr <= MSR_VMX_ENTRY && (rdmsr(MSR_VMX_BASIC) & BASIC_TRUE_CONTROLS))
        msr = msr - MSR_VMX_PIN + MSR_VMX_TRUE;
    uint64_t allowed = rdmsr(msr);
    if (want & ~(uint32_t)(allowed >> 32))
        return 0;
    return want | (uint32_t)allowed;
}

static uint32_t look(struct rat_hvm_info *out)
{
    uint64_t control = rdmsr(MSR_FEATURE_CONTROL);
    if ((control & FEATURE_LOCKED) && !(control & FEATURE_VMX))
        return RAT_HVM_FIRMWARE;
    out->revision = (uint32_t)rdmsr(MSR_VMX_BASIC) & 0x7FFFFFFF;
    out->asids = 4096;                      /* VPIDs have 16 bits; as many as are of use */
    out->features = RAT_HVM_F_NRIP;
    if (!controls(MSR_VMX_PIN, PIN_WANT) || !controls(MSR_VMX_PRIMARY, PRIMARY_WANT | PRIMARY_WINDOW) ||
        !controls(MSR_VMX_SECONDARY, SECONDARY_WANT) ||
        (rdmsr(MSR_VMX_EPT_VPID) & EPT_VPID_NEEDED) != EPT_VPID_NEEDED ||
        !controls(MSR_VMX_EXIT, EXIT_WANT) || !controls(MSR_VMX_ENTRY, ENTRY_WANT | ENTRY_LONG))
        return RAT_HVM_NO_NESTED;
    return RAT_HVM_READY;
}

/* Let guests use this MSR directly. */
static void msr_free(uint8_t *map, uint32_t msr)
{
    uint32_t at = msr < 0x2000 ? msr : msr - 0xC0000000 + 0x2000;
    map[at / 8] &= (uint8_t)~(1u << at % 8);                /* rdmsr */
    map[0x800 + at / 8] &= (uint8_t)~(1u << at % 8);        /* wrmsr */
}

static int setup(void)
{
    static const uint32_t in_vmcs[] = {
        0xC0000100, 0xC0000101,                             /* the FS, GS bases */
        0x174, 0x175, 0x176,                                /* SYSENTER_CS ESP EIP */
        0x277,                                              /* PAT: the guest's own */
    };
    msr_bitmap = pmm_alloc_page();
    if (!msr_bitmap)
        return 0;
    uint8_t *map = phys_to_virt(msr_bitmap);
    memset(map, 0xFF, PAGE_SIZE);
    for (unsigned i = 0; i < sizeof in_vmcs / sizeof in_vmcs[0]; i++)
        msr_free(map, in_vmcs[i]);
    for (unsigned i = 0; i < sizeof swapped_msrs / sizeof swapped_msrs[0]; i++)
        msr_free(map, swapped_msrs[i]);

    revision = (uint32_t)rdmsr(MSR_VMX_BASIC) & 0x7FFFFFFF;
    pin = controls(MSR_VMX_PIN, PIN_WANT);
    primary = controls(MSR_VMX_PRIMARY, PRIMARY_WANT);
    secondary = controls(MSR_VMX_SECONDARY, SECONDARY_WANT);
    exit_controls = controls(MSR_VMX_EXIT, EXIT_WANT);
    entry_controls = controls(MSR_VMX_ENTRY, ENTRY_WANT);
    return 1;
}

static uint32_t enable(void)
{
    uint64_t page = pmm_alloc_page();
    if (!page)
        return RAT_HVM_NO_MEMORY;
    memset(phys_to_virt(page), 0, PAGE_SIZE);
    *(uint32_t *)phys_to_virt(page) = (uint32_t)rdmsr(MSR_VMX_BASIC) & 0x7FFFFFFF;

    uint64_t control = rdmsr(MSR_FEATURE_CONTROL);
    if (!(control & FEATURE_LOCKED))        /* the firmware left it to us */
        wrmsr(MSR_FEATURE_CONTROL, control | FEATURE_VMX | FEATURE_LOCKED);
    write_cr0((read_cr0() | rdmsr(MSR_VMX_CR0_FIXED0)) & rdmsr(MSR_VMX_CR0_FIXED1));
    write_cr4((read_cr4() | rdmsr(MSR_VMX_CR4_FIXED0)) & rdmsr(MSR_VMX_CR4_FIXED1));
    if (vmxon(page)) {
        write_cr4(read_cr4() & ~CR4_VMXE);
        pmm_free_page(page);
        return RAT_HVM_FIRMWARE;
    }
    return RAT_HVM_READY;
}

/* ---- The guest's registers ----------------------------------------------------- */

/* Where the VMCS has the records' segments (es cs ss ds fs gs gdtr ldtr idtr tr). */
static const int8_t segment_at[10] = {
    SEG_ES, SEG_CS, SEG_SS, SEG_DS, SEG_FS, SEG_GS, -1, SEG_LDTR, -1, SEG_TR,
};

/* The processor checks each segment as if a descriptor had just been loaded.
   What a program can hardly mean otherwise is put right: used segments are
   marked accessed (TR: busy), and the G bit follows from the limit. */
static void put_segment(int at, const struct rat_hvm_segment *s, unsigned cpl)
{
    uint32_t rights = (s->attributes & 0xFFu) | (s->attributes & 0xF00u) << 4;
    if (!(rights & 0x80))
        rights |= RIGHTS_UNUSABLE;
    else if (at == SEG_TR)
        rights |= 2;
    else if (at != SEG_LDTR)
        rights |= 1;
    rights = s->limit > 0xFFFFF ? rights | 1u << 15 : (s->limit & 0xFFF) != 0xFFF ? rights & ~(1u << 15) : rights;
    if (at == SEG_SS)                       /* its level is the guest's */
        rights = (rights & ~0x60u) | cpl << 5;
    vmwrite(GUEST_SELECTOR + 2 * at, s->selector);
    vmwrite(GUEST_LIMIT + 2 * at, s->limit);
    vmwrite(GUEST_RIGHTS + 2 * at, rights);
    vmwrite(GUEST_BASE + 2 * at, s->base);
}

static void get_state(struct vcpu *v, struct rat_hvm_state *s)
{
    memset(s, 0, sizeof *s);
    take_out(v);
    struct rat_hvm_segment *segments = &s->es;
    for (int i = 0; i < 10; i++) {
        int at = segment_at[i];
        if (at < 0)
            continue;
        uint32_t rights = (uint32_t)vmread(GUEST_RIGHTS + 2 * at);
        if (rights & RIGHTS_UNUSABLE)
            rights &= ~0x80u;
        segments[i] = (struct rat_hvm_segment){
            .selector = (uint16_t)vmread(GUEST_SELECTOR + 2 * at),
            .attributes = (uint16_t)((rights & 0xFF) | (rights >> 4 & 0xF00)),
            .limit = (uint32_t)vmread(GUEST_LIMIT + 2 * at),
            .base = vmread(GUEST_BASE + 2 * at),
        };
    }
    s->cpl = vmread(GUEST_RIGHTS + 2 * SEG_SS) >> 5 & 3;
    s->gdtr.limit = (uint32_t)vmread(GUEST_GDTR_LIMIT), s->gdtr.base = vmread(GUEST_GDTR_BASE);
    s->idtr.limit = (uint32_t)vmread(GUEST_IDTR_LIMIT), s->idtr.base = vmread(GUEST_IDTR_BASE);
    uint64_t ours = vmread(CR0_MASK);       /* these bits it sees from the shadow */
    s->cr0 = (vmread(GUEST_CR0) & ~ours) | (vmread(CR0_SHADOW) & ours);
    ours = vmread(CR4_MASK);
    s->cr4 = (vmread(GUEST_CR4) & ~ours) | (vmread(CR4_SHADOW) & ours);
    s->cr3 = vmread(GUEST_CR3);
    s->cr2 = v->cr2;
    memcpy(s->dr, v->dr, sizeof s->dr);
    s->dr6 = v->dr6, s->dr7 = vmread(GUEST_DR7);
    s->efer = vmread(GUEST_EFER);
    s->pat = vmread(GUEST_PAT);
    s->star = v->swapped[0], s->lstar = v->swapped[1], s->cstar = v->swapped[2];
    s->sfmask = v->swapped[3], s->kernel_gs_base = v->swapped[4];
    s->sysenter_cs = vmread(GUEST_SYSENTER_CS);
    s->sysenter_esp = vmread(GUEST_SYSENTER_ESP), s->sysenter_eip = vmread(GUEST_SYSENTER_EIP);
    s->tsc_offset = vmread(TSC_OFFSET);
    put_away(v);
}

/* CR0 as the guest wants it. In VMX operation NE must be set. CD and NW are
   not the guest's alone: the processor does not put the host's back at a
   stop, and LeptOS would go on without its caches. */
static void put_cr0(uint64_t cr0)
{
    vmwrite(GUEST_CR0, (cr0 | CR0_NE) & ~(CR0_CD | CR0_NW));
    vmwrite(CR0_SHADOW, cr0);
}

/* EFER, whose LMA follows from LME and paging, and the control that says
   LMA once more. */
static void put_efer(uint64_t efer, uint64_t cr0)
{
    efer &= EFER_GUEST & ~EFER_LMA;
    if ((efer & EFER_LME) && (cr0 & CR0_PG))
        efer |= EFER_LMA;
    vmwrite(GUEST_EFER, efer);
    vmwrite(ENTRY, entry_controls | (efer & EFER_LMA ? ENTRY_LONG : 0));
}

/* The nearest address there is: bits 48-63 like bit 47. */
static uint64_t canonical(uint64_t address)
{
    return (uint64_t)((int64_t)(address << 16) >> 16);
}

/* Values the processor will not have make VMLAUNCH fail (RAT_HVM_EXIT_INVALID),
   no more: what is in the VMCS needs no checking for our sake. */
static void set_state(struct vcpu *v, const struct rat_hvm_state *s)
{
    take_out(v);
    const struct rat_hvm_segment *segments = &s->es;
    for (int i = 0; i < 10; i++)
        if (segment_at[i] >= 0)
            put_segment(segment_at[i], &segments[i], s->cpl & 3);
    vmwrite(GUEST_GDTR_LIMIT, s->gdtr.limit), vmwrite(GUEST_GDTR_BASE, s->gdtr.base);
    vmwrite(GUEST_IDTR_LIMIT, s->idtr.limit), vmwrite(GUEST_IDTR_BASE, s->idtr.base);
    put_cr0(s->cr0);
    vmwrite(GUEST_CR4, s->cr4 | CR4_VMXE);
    vmwrite(CR4_SHADOW, s->cr4);
    vmwrite(GUEST_CR3, s->cr3);
    put_efer(s->efer, s->cr0);
    v->cr2 = s->cr2;
    memcpy(v->dr, s->dr, sizeof v->dr);
    v->dr6 = (s->dr6 & 0xE00F) | 0xFFFF0FF0;        /* (others would fault: they go straight in) */
    vmwrite(GUEST_DR7, s->dr7);
    vmwrite(GUEST_PAT, s->pat);
    /* These the kernel itself writes to the MSRs: what makes wrmsr fault must
       not get there. */
    v->swapped[0] = s->star, v->swapped[1] = canonical(s->lstar), v->swapped[2] = canonical(s->cstar);
    v->swapped[3] = s->sfmask & 0xFFFFFFFF, v->swapped[4] = canonical(s->kernel_gs_base);
    vmwrite(GUEST_SYSENTER_CS, s->sysenter_cs);
    vmwrite(GUEST_SYSENTER_ESP, s->sysenter_esp), vmwrite(GUEST_SYSENTER_EIP, s->sysenter_eip);
    vmwrite(TSC_OFFSET, s->tsc_offset);
    v->pdptes = 1;
    v->cpu = -1;                            /* none of its old translations */
    put_away(v);
}

static uint64_t ept_pointer(const struct vcpu *v)
{
    return v->ept | 3 << 3 | 6;             /* 4 levels; the tables are write-back memory */
}

static void vcpu_free(struct vcpu *v)
{
    if (v->vmcs)
        pmm_free_page(v->vmcs);
    if (v->tpr_page)
        pmm_free_page(v->tpr_page);
    if (v->fpu)
        fpu_state_free(v->fpu_raw);
    kfree(v);
}

static struct vcpu *vcpu_create(uint64_t npt)
{
    struct vcpu *v = kzalloc(sizeof(*v));
    if (!v)
        return NULL;
    v->vmcs = pmm_alloc_page();
    v->tpr_page = pmm_alloc_page();
    v->fpu = fpu_state_alloc(&v->fpu_raw);
    if (!v->vmcs || !v->tpr_page || !v->fpu) {
        vcpu_free(v);
        return NULL;
    }
    v->ept = npt;
    memset(phys_to_virt(v->tpr_page), 0, PAGE_SIZE);
    memset(phys_to_virt(v->vmcs), 0, PAGE_SIZE);
    *(uint32_t *)phys_to_virt(v->vmcs) = revision;
    put_away(v);                            /* (this also makes a new one ready) */

    take_out(v);
    /* A fresh VMCS holds what it likes: every field in use is written. */
    static const uint16_t zero[] = {
        0x4006, 0x4008, 0x400A,             /* page faults and CR3 stop nothing */
        0x400E, 0x4010, 0x4014,             /* no lists of MSRs */
        0x401A, ENTRY_EVENT, ENTRY_EVENT_CODE, TPR_THRESHOLD,
        GUEST_DEBUGCTL, GUEST_BLOCKED, GUEST_ACTIVITY, GUEST_PENDING_DEBUG, 0x4828,
        GUEST_PDPTE, GUEST_PDPTE + 2, GUEST_PDPTE + 4, GUEST_PDPTE + 6,
        0x0C00, 0x0C06, 0x0C08, 0x0C0A,     /* the host's ES, DS, FS, GS */
    };
    for (unsigned i = 0; i < sizeof zero / sizeof zero[0]; i++)
        vmwrite(zero[i], 0);
    vmwrite(PIN, pin), vmwrite(PRIMARY, primary), vmwrite(SECONDARY, secondary);
    vmwrite(EXIT, exit_controls), vmwrite(ENTRY, entry_controls);
    /* As in svm.c: #DB and #AC, which a guest can make the processor raise
       without end, and the machine check, which is ours. */
    vmwrite(EXCEPTIONS, 1u << VECTOR_DB | 1u << VECTOR_AC | 1u << VECTOR_MC);
    vmwrite(MSR_BITMAP, msr_bitmap);
    vmwrite(VIRTUAL_APIC, v->tpr_page);
    vmwrite(EPT_POINTER, ept_pointer(v));
    vmwrite(GUEST_LINK, ~0ull);
    vmwrite(CR0_MASK, CR0_NE | CR0_CD | CR0_NW);
    vmwrite(CR4_MASK, CR4_VMXE);
    vmwrite(HOST_CS, GDT_KERNEL_CODE), vmwrite(HOST_SS, GDT_KERNEL_DATA), vmwrite(HOST_TR, GDT_TSS);
    put_away(v);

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

/* ---- What a guest's write to CR0 or CR4 needs of us ------------------------------ */

/* Eight bytes of the guest's memory; 0 where it never touched any. */
static uint64_t guest_read(const struct vcpu *v, uint64_t guest)
{
    uint64_t *table = phys_to_virt(v->ept), e = 0;
    if (guest >= RAT_HVM_GUEST_END)
        return 0;
    for (int shift = 39; shift >= 12; shift -= 9) {
        e = table[(guest >> shift) & 511];
        if (!(e & PTE_PRESENT))
            return 0;
        table = phys_to_virt(e & PTE_ADDR_MASK);
    }
    return *(uint64_t *)((uint8_t *)table + (guest & (PAGE_SIZE - 1) & ~7ull));
}

/* 32-bit paging with PAE keeps the four top entries in the processor. It
   loads them itself when the guest writes CR3, but not where we set CR0. */
static void read_pdptes(struct vcpu *v)
{
    v->pdptes = 0;
    if (!(vmread(GUEST_CR0) & CR0_PG) || !(vmread(GUEST_CR4) & CR4_PAE) || (vmread(GUEST_EFER) & EFER_LMA))
        return;
    uint64_t at = vmread(GUEST_CR3) & 0xFFFFFFE0;
    for (uint64_t i = 0; i < 4; i++)
        vmwrite(GUEST_PDPTE + 2 * i, guest_read(v, at + 8 * i));
}

/* The guest changed a bit of CR0 that is ours to keep (NE, CD, NW), or
   CR4.VMXE. Do the whole write as the processor would. */
static enum vcpu_stop write_cr(struct vcpu *v, struct rat_hvm_run *r, uint64_t what, uint64_t length)
{
    unsigned cr = what & 15, from = what >> 8 & 15;
    uint64_t value = r->regs[from], old = vmread(GUEST_CR0), efer = vmread(GUEST_EFER);
    int code64 = (efer & EFER_LMA) && (vmread(GUEST_RIGHTS + 2 * SEG_CS) & 1u << 13);
    if (!code64)
        value &= 0xFFFFFFFF;
    int bad = (what >> 4 & 3) || cr != 0 || value >> 32 || ((value & CR0_PG) && !(value & CR0_PE)) ||
              ((value & CR0_NW) && !(value & CR0_CD)) || (code64 && !(value & CR0_PG));
    if (!bad && (value & ~old & CR0_PG) && (efer & EFER_LME))
        bad = !(vmread(GUEST_CR4) & CR4_PAE) || (vmread(GUEST_RIGHTS + 2 * SEG_CS) & 1u << 13);
    if (bad) {
        v->again = RAT_HVM_EVENT(VECTOR_GP, RAT_HVM_EVENT_EXCEPTION, old & CR0_PE, 0);
        return VCPU_AGAIN;
    }
    put_cr0(value | 1 << 4);                /* (ET is always 1) */
    put_efer(efer, value);
    if ((value & CR0_PG) && (efer & EFER_LME))  /* a 16-bit TSS is none in 64-bit mode */
        vmwrite(GUEST_RIGHTS + 2 * SEG_TR, (vmread(GUEST_RIGHTS + 2 * SEG_TR) & ~15ull) | 11);
    if ((value ^ old) & (CR0_PG | CR0_PE))
        v->cpu = -1;                        /* its translations are void */
    v->pdptes = 1;
    vmwrite(GUEST_BLOCKED, vmread(GUEST_BLOCKED) & ~(uint64_t)BLOCKED_BY_INSTRUCTION);
    r->rip = v->rip = r->rip + length;
    return VCPU_AGAIN;
}

/* ---- Running ---------------------------------------------------------------------- */

static void load_drs(const uint64_t dr[4], uint64_t dr6)
{
    __asm__ volatile("mov %0, %%dr0; mov %1, %%dr1; mov %2, %%dr2; mov %3, %%dr3; mov %4, %%dr6"
                     : : "r"(dr[0]), "r"(dr[1]), "r"(dr[2]), "r"(dr[3]), "r"(dr6));
}

static void save_drs(uint64_t dr[4], uint64_t *dr6)
{
    __asm__ volatile("mov %%dr0, %0; mov %%dr1, %1; mov %%dr2, %2; mov %%dr3, %3; mov %%dr6, %4"
                     : "=r"(dr[0]), "=r"(dr[1]), "=r"(dr[2]), "=r"(dr[3]), "=r"(*dr6));
}

struct __attribute__((packed)) table_register { uint16_t limit; uint64_t base; };

/* The host's side: what differs between processors and programs. */
static void put_host(const struct table_register *gdt, const struct table_register *idt)
{
    const uint64_t *tss = (const uint64_t *)(gdt->base + GDT_TSS);
    vmwrite(HOST_CR0, read_cr0()), vmwrite(HOST_CR3, read_cr3()), vmwrite(HOST_CR4, read_cr4());
    vmwrite(HOST_FS_BASE, rdmsr(0xC0000100)), vmwrite(HOST_GS_BASE, rdmsr(0xC0000101));
    vmwrite(HOST_TR_BASE, (tss[0] >> 16 & 0xFFFFFF) | (tss[0] >> 56) << 24 | tss[1] << 32);
    vmwrite(HOST_GDTR_BASE, gdt->base), vmwrite(HOST_IDTR_BASE, idt->base);
    vmwrite(HOST_PAT, rdmsr(MSR_PAT)), vmwrite(HOST_EFER, rdmsr(MSR_EFER));
    vmwrite(HOST_SYSENTER_CS, rdmsr(0x174));
    vmwrite(HOST_SYSENTER_ESP, rdmsr(0x175)), vmwrite(HOST_SYSENTER_EIP, rdmsr(0x176));
}

/* A stop leaves these three with the largest or smallest limit there is. That
   of the TSS counts: the I/O permissions of programs lie at its end. */
static void mend_tables(const struct table_register *gdt, const struct table_register *idt)
{
    __asm__ volatile("lgdt %0; lidt %1" : : "m"(*gdt), "m"(*idt));
    *(uint64_t *)(gdt->base + GDT_TSS) &= ~(1ull << 41);    /* "busy": ltr wants it free */
    __asm__ volatile("ltr %0" : : "r"((uint16_t)GDT_TSS) : "memory");
}

/* A VPID for v on this processor. The nested translations are flushed with
   it: they are kept by the address of the tables, which may have been
   another guest's before. */
static void take_vpid(struct vcpu *v, int cpu)
{
    if (v->cpu == cpu && v->round == vpids[cpu].round)
        return;
    if (!vpids[cpu].round || vpids[cpu].next >= virt_asids()) {
        vpids[cpu].round++;
        vpids[cpu].next = 1;                /* 0 is the host's */
        invvpid_all();
    }
    v->vpid = vpids[cpu].next++;
    v->cpu = cpu;
    v->round = vpids[cpu].round;
    invept(ept_pointer(v));
}

static enum vcpu_stop stopped_at(struct rat_hvm_run *r, uint32_t exit, uint32_t instruction, uint64_t length)
{
    r->exit = exit;
    r->instruction = instruction;
    r->next_rip = r->rip + length;
    return VCPU_EXIT;
}

/* (The VMCS is still out.) */
static enum vcpu_stop why(struct vcpu *v, struct rat_hvm_run *r, uint32_t reason, uint32_t event)
{
    uint64_t what = vmread(QUALIFICATION), length = vmread(INSTRUCTION_LENGTH);
    switch (reason & 0xFFFF) {
    case STOP_EXCEPTION:
        switch (event & 0xFF) {
        case VECTOR_DB:                     /* DR6 is left to us, and DR7.GD */
            v->dr6 = (v->dr6 & ~0xFull) | (what & 0x600F);
            if (what & 1u << 13)
                vmwrite(GUEST_DR7, vmread(GUEST_DR7) & ~(1ull << 13));
            if ((event >> 8 & 7) == 5)      /* the int1 instruction: its handler returns after it */
                r->rip = v->rip = r->rip + length;
            v->again = RAT_HVM_EVENT(VECTOR_DB, RAT_HVM_EVENT_EXCEPTION, 0, 0);
            return VCPU_AGAIN;
        case VECTOR_AC:
            v->again = RAT_HVM_EVENT(VECTOR_AC, RAT_HVM_EVENT_EXCEPTION, 1, 0);
            return VCPU_AGAIN;
        case VECTOR_MC:
            panic("Machine Check (while a guest ran)");
        }
        return VCPU_AGAIN;                  /* an NMI: run() has seen to it */
    case STOP_INTERRUPT: case STOP_INIT: case STOP_SIPI: case STOP_WINDOW: case STOP_TPR:
        return VCPU_AGAIN;
    case STOP_CR:
        return write_cr(v, r, what, length);
    case STOP_IO:
        r->address = what >> 16 & 0xFFFF;
        r->size = (what & 7) + 1;
        r->access = (what & 8 ? 0 : RAT_HVM_ACCESS_WRITE) | (what & 16 ? RAT_HVM_ACCESS_STRING : 0) |
                    (what & 32 ? RAT_HVM_ACCESS_REPEAT : 0);
        return stopped_at(r, RAT_HVM_EXIT_IO, 0, length);
    case STOP_RDMSR:
    case STOP_WRMSR:
        r->address = (uint32_t)r->regs[RAT_HVM_RCX];
        r->access = (reason & 0xFFFF) == STOP_WRMSR ? RAT_HVM_ACCESS_WRITE : 0;
        return stopped_at(r, RAT_HVM_EXIT_MSR, 0, length);
    case STOP_EPT:
        r->address = vmread(GUEST_PHYSICAL);
        r->access = (what & 2 ? RAT_HVM_ACCESS_WRITE : 0) | (what & 4 ? RAT_HVM_ACCESS_FETCH : 0) |
                    ((what >> 7 & 3) == 1 ? RAT_HVM_ACCESS_TABLES : 0);
        return VCPU_FAULT;
    case STOP_CPUID:
        return stopped_at(r, RAT_HVM_EXIT_CPUID, 0, length);
    case STOP_HLT:
        return stopped_at(r, RAT_HVM_EXIT_HALT, 0, length);
    case STOP_VMCALL:
        return stopped_at(r, RAT_HVM_EXIT_HYPERCALL, 0, length);
    case STOP_INVD:
        return stopped_at(r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_INVD, length);
    case STOP_WBINVD:
        return stopped_at(r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_WBINVD, length);
    case STOP_RDPMC:
        return stopped_at(r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_RDPMC, length);
    case STOP_MONITOR:
        return stopped_at(r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_MONITOR, length);
    case STOP_MWAIT:
        return stopped_at(r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_MWAIT, length);
    case STOP_XSETBV:
        return stopped_at(r, RAT_HVM_EXIT_INSTRUCTION, RAT_HVM_I_XSETBV, length);
    case STOP_TRIPLE_FAULT:
        r->exit = RAT_HVM_EXIT_SHUTDOWN;
        return VCPU_EXIT;
    }
    r->exit = RAT_HVM_EXIT_INSTRUCTION;     /* the VMX ones, a task switch */
    r->instruction = RAT_HVM_I_OTHER;
    return VCPU_EXIT;
}

/* What the guest is to begin with: an event, or r->irq if it can take it now.
   If it cannot, it is to stop once it can. */
static void put_event(struct vcpu *v, struct rat_hvm_run *r, struct cpu *c)
{
    uint64_t event = 0, blocked = vmread(GUEST_BLOCKED);
    if (r->rip != v->rip)
        blocked &= ~(uint64_t)BLOCKED_BY_INSTRUCTION;   /* gone past the instruction it covered */
    if (v->again) {
        event = v->again;
        v->again = 0;
        if (r->event)
            lapic_send_fixed(c->apic_id, IPI_RESCHED_VECTOR);   /* stops the
                                       guest right after this one: then r's */
    } else {
        event = r->event & EVENT_BITS;
        r->event = 0;
    }

    uint32_t window = 0, threshold = 0;
    uint64_t vector = r->irq & 0xFF, priority = vector >> 4;
    if (r->irq & RAT_HVM_IRQ) {
        if (priority <= (r->cr8 & 15)) {
            threshold = (uint32_t)priority;
        } else if ((event & EVENT_VALID) || !(r->rflags & RFLAGS_IF) || (blocked & BLOCKED_BY_INSTRUCTION)) {
            window = PRIMARY_WINDOW;
        } else {
            event = EVENT_VALID | vector;   /* type 0: from outside */
            r->irq = 0;
        }
    }
    if (event & EVENT_VALID) {
        /* An NMI in the shadow of mov ss: the processor would refuse. */
        blocked &= ~(uint64_t)BLOCKED_BY_INSTRUCTION;
        if (!(vmread(GUEST_CR0) & CR0_PE))
            event &= ~EVENT_CODE;           /* no error codes in real mode */
    }
    if (!(r->rflags & RFLAGS_IF))
        blocked &= ~(uint64_t)BLOCKED_STI;
    vmwrite(GUEST_BLOCKED, blocked);
    if (blocked & BLOCKED_BY_INSTRUCTION)   /* single steps under one: said twice, or refused */
        vmwrite(GUEST_PENDING_DEBUG, (vmread(GUEST_PENDING_DEBUG) & ~(1ull << 14)) |
                                     (r->rflags >> 8 & 1) << 14);
    vmwrite(ENTRY_EVENT, (uint32_t)event);
    vmwrite(ENTRY_EVENT_CODE, event >> 32);
    vmwrite(PRIMARY, primary | window);
    vmwrite(TPR_THRESHOLD, threshold);
}

static enum vcpu_stop run(struct vcpu *v, struct rat_hvm_run *r)
{
    struct cpu *c = this_cpu();
    uint8_t *host_fpu = task_current()->fpu_state;
    volatile uint32_t *tpr = (volatile uint32_t *)((uint8_t *)phys_to_virt(v->tpr_page) + 0x80);
    struct table_register gdt, idt;
    __asm__ volatile("sgdt %0; sidt %1" : "=m"(gdt), "=m"(idt));

    take_out(v);
    put_host(&gdt, &idt);
    take_vpid(v, c->index);
    vmwrite(VPID, v->vpid);
    if (v->pdptes)
        read_pdptes(v);
    vmwrite(GUEST_RSP, r->regs[RAT_HVM_RSP]);
    vmwrite(GUEST_RIP, r->rip);
    vmwrite(GUEST_RFLAGS, (r->rflags & 0x3F7FD5) | 2);
    *tpr = (uint32_t)(r->cr8 & 15) << 4;
    put_event(v, r, c);
    r->exit = r->access = r->size = r->instruction = r->byte_count = 0;
    r->next_rip = r->address = 0;

    /* From here to the lock nothing of the kernel's is touched but this
       processor's own, v and r. */
    kernel_unlock();
    uint64_t mine[5];
    uint16_t ds, es;
    __asm__ volatile("mov %%ds, %0; mov %%es, %1" : "=r"(ds), "=r"(es));
    for (int i = 0; i < 5; i++) {
        mine[i] = rdmsr(swapped_msrs[i]);
        wrmsr(swapped_msrs[i], v->swapped[i]);
    }
    fpu_save(host_fpu);
    fpu_restore(v->fpu);
    load_drs(v->dr, v->dr6);
    __asm__ volatile("mov %0, %%cr2" : : "r"(v->cr2));
    int refused = vmx_enter(r->regs);
    v->cr2 = read_cr2();
    save_drs(v->dr, &v->dr6);
    fpu_save(v->fpu);
    fpu_restore(host_fpu);
    for (int i = 0; i < 5; i++) {
        v->swapped[i] = rdmsr(swapped_msrs[i]);
        wrmsr(swapped_msrs[i], mine[i]);
    }
    __asm__ volatile("mov %0, %%ds; mov %1, %%es" : : "r"(ds), "r"(es));
    mend_tables(&gdt, &idt);
    uint32_t reason = refused ? REASON_REFUSED : (uint32_t)vmread(REASON);
    uint32_t event = reason ? 0 : (uint32_t)vmread(EXIT_EVENT);     /* (reason 0: an exception) */
    if (!reason && (event >> 8 & 7) == RAT_HVM_EVENT_NMI)
        __asm__ volatile("int $2" : : : "memory");  /* the host's: it was taken off the processor */
    kernel_lock();

    enum vcpu_stop stop;
    if (reason & REASON_REFUSED) {
        r->exit = RAT_HVM_EXIT_INVALID;
        v->rip = r->rip;
        stop = VCPU_EXIT;
    } else {
        r->regs[RAT_HVM_RSP] = vmread(GUEST_RSP);
        r->rflags = vmread(GUEST_RFLAGS);
        r->rip = v->rip = vmread(GUEST_RIP);
        r->cr8 = *tpr >> 4 & 15;
        /* Stopped while it was entering a handler: that starts over. For int
           n, int3 and into the guest just runs the instruction again. */
        uint64_t cut = vmread(CUT_EVENT);
        unsigned type = cut >> 8 & 7;
        if ((cut & EVENT_VALID) && type < 4)
            v->again = ((cut & (EVENT_VALID | 0xFFF)) | (cut & EVENT_CODE ? vmread(CUT_EVENT_CODE) << 32 : 0));
        stop = why(v, r, reason, event);
    }
    put_away(v);
    return stop;
}

const struct virt_ops vmx_ops = {
    .name = "Intel VT-x",
    .page_bits = 6 << 3,                    /* write-back memory */
    .look = look, .setup = setup, .enable = enable,
    .create = vcpu_create, .free = vcpu_free,
    .get_state = get_state, .set_state = set_state, .run = run,
};
