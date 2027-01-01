#pragma once

#include <stdint.h>

/*
 * Processor virtualization (docs/virtual-machines.md): AMD's SVM (svm.c) or
 * Intel's VT-x (vmx.c), behind one set of functions. virt.c picks the one
 * the processor has; process/hvm.c, the system call, knows only this.
 */

struct vcpu;                    /* one processor of a guest; each back end has its own */
struct rat_hvm_info;
struct rat_hvm_run;
struct rat_hvm_state;

/* Why run() came back. */
enum vcpu_stop {
    VCPU_AGAIN,         /* nothing for the program: look around, run on */
    VCPU_EXIT,          /* r->exit says it */
    VCPU_FAULT,         /* r->address has no nested entry, or not that right
                           (r->access): give it its page, or it is an exit */
};

struct virt_ops {
    const char *name;               /* "AMD SVM" */
    uint64_t page_bits;             /* what an entry for a guest's page needs besides
                                       PTE_PRESENT, PTE_WRITABLE and PTE_USER: those three
                                       mean read, write and run to both */

    /* What the processor we run on offers: RAT_HVM_READY, or why not. */
    uint32_t (*look)(struct rat_hvm_info *out);
    int (*setup)(void);             /* CPU 0, once, before enable; 0: no memory */
    uint32_t (*enable)(void);       /* switch it on, on the processor we run on */

    /* In the state after a reset; npt: the root of the guest's nested page
       tables. NULL without memory. */
    struct vcpu *(*create)(uint64_t npt);
    void (*free)(struct vcpu *v);
    void (*get_state)(struct vcpu *v, struct rat_hvm_state *s);
    void (*set_state)(struct vcpu *v, const struct rat_hvm_state *s);

    /* Let the guest run once, on this processor, with r's registers. Call
       with interrupts off and the big kernel lock held; it lets the lock go
       meanwhile. An interrupt for the host stops the guest and is still
       pending on return. */
    enum vcpu_stop (*run)(struct vcpu *v, struct rat_hvm_run *r);
};

extern const struct virt_ops svm_ops, vmx_ops;

extern const struct virt_ops *virt;     /* NULL: guests cannot run */

/* RAT_HVM_F_* and the address space tags that all processors have. */
uint32_t virt_features(void);
uint32_t virt_asids(void);

/* CPU 0, before smp_init: look, say so in the boot log, switch it on
   (allowed 0: the kernel option nosvm or novmx). */
void virt_init(int allowed);
/* Another processor, as it joins the scheduler (big kernel lock held). */
void virt_init_cpu(void);

/* SYS_HVM's RAT_HVM_INFO. */
int64_t virt_info(uint64_t buffer, uint64_t size);
