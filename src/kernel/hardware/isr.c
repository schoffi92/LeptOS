#include "isr.h"
#include "../process/signal.h"
#include "lapic.h"
#include "../memory/kstack.h"
#include "irq.h"
#include "pic.h"
#include "cpu.h"
#include "idt.h"
#include "../process/syscall.h"
#include "../process/process.h"
#include "../process/vmarea.h"
#include "../process/sched.h"
#include "../kernel.h"
#include "../console.h"
#include "../memory/vmm.h"
#include "smp.h"

/* 22 saved values x 8 bytes; must match the pushes in asm/isr.asm. */
_Static_assert(sizeof(struct interrupt_frame) == 22 * 8,
               "interrupt_frame does not match the stack layout in isr.asm");

static const char *const exception_names[32] = {
    "Divide Error",                 /*  0 #DE */
    "Debug",                        /*  1 #DB */
    "Non-Maskable Interrupt",       /*  2     */
    "Breakpoint",                   /*  3 #BP */
    "Overflow",                     /*  4 #OF */
    "BOUND Range Exceeded",         /*  5 #BR */
    "Invalid Opcode",               /*  6 #UD */
    "Device Not Available",         /*  7 #NM */
    "Double Fault",                 /*  8 #DF */
    "Coprocessor Segment Overrun",  /*  9     */
    "Invalid TSS",                  /* 10 #TS */
    "Segment Not Present",          /* 11 #NP */
    "Stack-Segment Fault",          /* 12 #SS */
    "General Protection Fault",     /* 13 #GP */
    "Page Fault",                   /* 14 #PF */
    "Reserved",                     /* 15     */
    "x87 Floating-Point Error",     /* 16 #MF */
    "Alignment Check",              /* 17 #AC */
    "Machine Check",                /* 18 #MC */
    "SIMD Floating-Point Error",    /* 19 #XM */
    "Virtualization Exception",     /* 20 #VE */
    "Control Protection",           /* 21 #CP */
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved",
    "Hypervisor Injection",         /* 28 #HV */
    "VMM Communication",            /* 29 #VC */
    "Security Exception",           /* 30 #SX */
    "Reserved",                     /* 31     */
};

/* Page fault error code bits (Intel SDM Vol. 3A, 4.7) */
#define PF_PRESENT (1 << 0)     /* 0: page not present, 1: protection violation */
#define PF_WRITE   (1 << 1)     /* 0: read, 1: write */
#define PF_USER    (1 << 2)     /* 0: kernel mode, 1: user mode */
#define PF_RSVD    (1 << 3)     /* a reserved bit was set in a paging entry */
#define PF_FETCH   (1 << 4)     /* instruction fetch (NX violation) */

static void print_page_fault(uint64_t error)
{
    kprintf("    faulting address (CR2) = %016lx\n", read_cr2());
    kprintf("    cause: %s, %s, %s mode%s\n",
            error & PF_PRESENT ? "protection violation" : "page not present",
            error & PF_FETCH ? "instruction fetch" : error & PF_WRITE ? "write" : "read",
            error & PF_USER ? "user" : "kernel",
            error & PF_RSVD ? ", reserved bit set" : "");
}

/* What happens after the handler: nothing more (an exception handled), a
   task switch if one is due and signals on the way back to user mode (an
   interrupt), or signals only (a system call). */
enum { AFTER_NOTHING, AFTER_IRQ, AFTER_SYSCALL };

/* NMIs that were no order to stop: counted, printed by the next interrupt
   that holds the kernel lock. */
static unsigned nmi_seen;
static volatile uint64_t nmi_rip;

static int dispatch(struct interrupt_frame *f)
{
    /* Hardware interrupts are normal events: handle them and return. The
       EOI is sent before any task switch, so the next tick can come even
       if we switch to another task for a while. */
    if (f->vector >= PIC_IRQ_BASE && f->vector < IRQ_VECTOR(IRQ_COUNT)) {
        irq_dispatch(f);
        return AFTER_IRQ;
    }
    /* From another processor: look at the run queue. Or this processor's
       own tick (not CPU 0's: that one is an MSI, above). */
    if (f->vector == IPI_RESCHED_VECTOR) {
        lapic_eoi();
        this_cpu()->resched_ipis++;
        this_cpu()->need_resched = 1;
        return AFTER_IRQ;
    }
    if (f->vector == AP_TICK_VECTOR) {
        lapic_eoi();
        sched_tick();
        return AFTER_IRQ;
    }

    if (f->vector == SYSCALL_VECTOR) {
        syscall_dispatch(f);            /* system calls come only from ring 3 */
        return AFTER_SYSCALL;
    }

    /* A stray interrupt on a vector nothing uses: end it at the local
       APIC (harmless if it did not come from there) and go on. Noted the
       first few times only: a device stuck sending it would fill the log. */
    if (f->vector == ISR_UNEXPECTED_VECTOR) {
        static int noted;
        if (lapic_ok())
            lapic_eoi();
        if (noted < 5 && ++noted)
            kprintf("unexpected interrupt (a vector 64-254 nothing uses): ignored%s\n",
                    noted == 5 ? "; no more of these notes" : "");
        return AFTER_NOTHING;
    }

    /* The low 2 bits of the saved CS are the privilege level the CPU was
       running at when the exception happened. */
    int from_user = (f->cs & 3) == 3;

    /* An NMI is the hardware's (a watchdog, a debugger, a parity error the
       chipset reports), not the fault of whoever ran: note it, go on. */
    if (f->vector == 2) {
        /* Not kprintf: it wakes the log's readers, and whoever holds the
           lock may be changing those very queues. isr_handler prints it. */
        nmi_rip = f->rip;
        __atomic_add_fetch(&nmi_seen, 1, __ATOMIC_RELEASE);
        return AFTER_NOTHING;
    }
    /* A machine check is broken hardware, not the program's fault either;
       carrying on after it is not safe. (Only if CR4.MCE is set: we leave
       it clear, and the CPU then resets instead.) */
    if (f->vector == 18) {
        console_reclaim();
        kprintf("\n*** machine check (exception 18) at RIP=%016lx: a hardware error\n", f->rip);
        panic("Machine Check");
    }

    /* A write to a copy-on-write page (after fork), by the program or by
       the kernel writing to the program's memory: the writer gets its own
       copy, and the write is tried again. */
    if (f->vector == 14 && (f->error_code & PF_PRESENT) && (f->error_code & PF_WRITE) &&
        read_cr2() < USER_SPACE_END && process_current() &&
        vmm_cow_fault(read_cr3() & PTE_ADDR_MASK, read_cr2()))
        return AFTER_NOTHING;

    /* A program reaching below the mapped part of its stack: give it the
       page and let it go on, as if it had always been there. */
    if (f->vector == 14 && from_user && !(f->error_code & PF_PRESENT) &&
        process_grow_stack(read_cr2()))
        return AFTER_NOTHING;

    /* Reserved address space touched for the first time (vmarea.c), by the
       program or by the kernel working for it. */
    if (f->vector == 14 && !(f->error_code & PF_PRESENT) && read_cr2() < USER_SPACE_END &&
        area_fault(read_cr2(), (f->error_code & PF_WRITE) != 0))
        return AFTER_NOTHING;

    /* The kernel, working for a program, touched that program's memory
       and faulted: an address it checked has since gone, or become
       read-only (another thread unmapped it while this one slept), or a
       copy-on-write copy found no free page. The program's doing, so the
       program goes -- not the machine. The low 64 KiB are never user
       memory: a fault there is a kernel null pointer, still a panic. */
    if (f->vector == 14 && !from_user && read_cr2() >= 0x10000 &&
        read_cr2() < USER_SPACE_END && process_current()) {
        struct process *p = process_current();
        kprintf("\n*** page fault in kernel mode at %016lx, RIP=%016lx: '%s' (pid %lu) "
                "gave the kernel a bad address\n", read_cr2(), f->rip, p->name, p->pid);
        print_page_fault(f->error_code);
        kprintf("    => user program killed\n");
        p->term_sig = (uint32_t)signal_fault_sig(14);
        process_exit(EXIT_KILLED_BASE + 14);
    }

    /* A program with a handler for the fault's signal (SIGSEGV, SIGFPE...)
       gets to run it: the handler may repair things, or jump away. */
    if (from_user && signal_fault(f, f->vector, f->vector == 14 ? read_cr2() : 0))
        return AFTER_NOTHING;

    /* A kernel exception is the end: make sure the report is on the screen,
       not hidden behind the desktop. (A crashing program is not: it is
       ended and the desktop goes on.) */
    if (!from_user)
        console_reclaim();

    const char *name = f->vector < 32 ? exception_names[f->vector] : "Unknown";

    kprintf("\n*** CPU exception %lu in %s mode: %s, error code 0x%lx\n",
            f->vector, from_user ? "user" : "kernel", name, f->error_code);

    if (f->vector == 14) {
        print_page_fault(f->error_code);
        if (!from_user && kstack_is_guard(read_cr2()))
            kprintf("    => a task's kernel stack overflowed (hit its guard page)\n");
    }

    if (f->vector == 8) {
        /* A double fault usually follows a fault the CPU could not deliver.
           CR2 still holds the address of the last page fault: inside the
           stack guard page, that means the stack ran out and the CPU could
           not even push the page fault frame. */
        extern char boot_stack_guard[];
        uint64_t cr2 = read_cr2();
        kprintf("    last page fault address (CR2) = %016lx\n", cr2);
        if (cr2 >= (uint64_t)boot_stack_guard && cr2 < (uint64_t)boot_stack_guard + 4096)
            kprintf("    => kernel stack overflow (hit the guard page)\n");
        else if (kstack_is_guard(cr2))
            kprintf("    => a task's kernel stack overflowed (hit its guard page)\n");
    }

    kprintf("    RIP=%016lx CS=%04lx RFLAGS=%016lx\n", f->rip, f->cs, f->rflags);
    kprintf("    RSP=%016lx SS=%04lx\n", f->rsp, f->ss);
    kprintf("    RAX=%016lx RBX=%016lx RCX=%016lx\n", f->rax, f->rbx, f->rcx);
    kprintf("    RDX=%016lx RSI=%016lx RDI=%016lx\n", f->rdx, f->rsi, f->rdi);
    kprintf("    RBP=%016lx R8 =%016lx R9 =%016lx\n", f->rbp, f->r8, f->r9);
    kprintf("    R10=%016lx R11=%016lx R12=%016lx\n", f->r10, f->r11, f->r12);
    kprintf("    R13=%016lx R14=%016lx R15=%016lx\n", f->r13, f->r14, f->r15);

    /* A faulting program is the program's problem, not the kernel's: end
       it and carry on. (Later, some page faults, like stack growth, will be
       fixed up here and the program resumed.) */
    if (from_user) {
        /* The top of its stack: return addresses among these show who
           called the code that faulted. */
        const uint64_t *sp = (const uint64_t *)f->rsp;
        if (vmm_user_range_ok_nogrow(f->rsp, 12 * sizeof(uint64_t), 0)) {
            kprintf("    stack:");
            for (int i = 0; i < 12; i++)
                kprintf("%s %016lx", i == 6 ? "\n          " : "", sp[i]);
            kprintf("\n");
        }
        struct process *p = process_current();
        if (p) {
            kprintf("    => user program killed: '%s' (pid %lu)\n", p->name, p->pid);
            p->term_sig = (uint32_t)signal_fault_sig(f->vector);
        } else {
            kprintf("    => user program killed\n");
        }
        process_exit(EXIT_KILLED_BASE + f->vector);
    }

    /* An exception in the kernel itself is a kernel bug. The backtrace
       starts where it happened. */
    panic_at(name, f->rip, f->rbp);
}

static void report_nmi(void)
{
    static unsigned reported;
    unsigned seen = __atomic_load_n(&nmi_seen, __ATOMIC_ACQUIRE);
    if (seen == reported)
        return;
    reported = seen;
    kprintf("NMI (non-maskable interrupt) at RIP=%016lx: ignored (%u so far)\n", nmi_rip, seen);
}

/*
 * Every interrupt and exception (asm/isr.asm). Kernel code runs under the
 * big kernel lock (hardware/smp.h): taken here unless this processor holds
 * it already (it interrupted kernel code), and let go on the way back to
 * user mode, or at the end of a handler that took it only for itself.
 */
void isr_handler(struct interrupt_frame *f)
{
    /* A TLB shootdown needs no lock: the sender holds it, and waits. */
    if (f->vector == IPI_FLUSH_VECTOR) {
        this_cpu()->flush_ipis++;       /* (its own: no other core writes it) */
        smp_flush_service();
        lapic_eoi();
        return;
    }
    /* NMI, double fault, machine check never wait for the lock: an NMI can
       come while this processor waits for it. An NMI may be a panic's
       order to stop. */
    if (f->vector == 2 || f->vector == 8 || f->vector == 18) {
        if (f->vector == 2)
            smp_nmi_check();
        dispatch(f);
        return;
    }

    int from_user = (f->cs & 3) == 3;
    int took = !this_cpu()->bkl;
    if (took)
        kernel_lock();
    else if (from_user)
        panic("isr: the big kernel lock held in user mode");
    /* Ended while it ran (task_end_others): a system call or an exception
       is not even started. An interrupt is handled first -- above all its
       EOI must go out, or the local APIC holds back every interrupt of
       lower priority on this processor for good -- and the check on the
       way out ends it. */
    if (from_user && (f->vector < PIC_IRQ_BASE || f->vector == SYSCALL_VECTOR) &&
        task_current()->kill)
        task_die();

    report_nmi();
    int after = dispatch(f);

    /* Ended meanwhile: now, not after another task's turn (task_end_others
       waits for this one). */
    if (from_user && task_current()->kill)
        task_die();

    /* A task switch, if due -- but not where the code interrupted had
       interrupts off, and not in a handler that took the lock just for
       itself (it interrupted the idle loop's halt, which looks itself). The
       task may go on on another processor afterwards. */
    if (after == AFTER_IRQ && (f->rflags & RFLAGS_IF) && (from_user || !took))
        sched_preempt_check();
    /* A system call may have woken an urgent thread, which does not wait for
       the next tick. */
    else if (after == AFTER_SYSCALL && from_user)
        sched_preempt_check();
    if (from_user) {
        if (after != AFTER_NOTHING)
            signal_return_to_user(f);   /* signals sent while it was away */
        if (task_current()->kill)
            task_die();
        kernel_unlock();
    } else if (took) {
        kernel_unlock();
    }
}
