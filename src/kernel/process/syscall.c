#include "syscall.h"
#include "process.h"
#include "sched.h"
#include "ipc.h"
#include "driver.h"
#include "../kernel.h"
#include "../klog.h"
#include "../crash.h"
#include "../hwinfo.h"
#include "signal.h"
#include "vmarea.h"
#include "hvm.h"
#include "../hardware/timer.h"
#include "../hardware/random.h"
#include "../hardware/cpu.h"
#include "../console.h"
#include "../hardware/cpu.h"
#include "../hardware/power.h"
#include "../hardware/smp.h"
#include "../memory/vmm.h"
#include "../memory/pmm.h"
#include "../boot_modules.h"

#define WRITE_MAX 4096      /* longest single write, to keep the console sane */
#define SLEEP_MAX 60000     /* one minute */

/*
 * Every pointer from user space is hostile until checked. Without the check
 * a program could pass a kernel address and have the kernel print (or, for
 * a read() call, overwrite) kernel memory on its behalf, using the kernel's
 * privileges: the "confused deputy" problem.
 *
 * The check runs against the current address space: the caller's, since
 * the scheduler loads a process's page tables whenever its task runs.
 */
static int writing;             /* a program's text is on its way out */

static int64_t sys_write(uint64_t buffer, uint64_t length)
{
    if (length > WRITE_MAX || !vmm_user_range_ok(buffer, length, 0))
        return RAT_EFAULT;

    /* Prefix and text as one unit, so another program cannot print in
       between. console_write, not kprintf: program output is not kernel
       log.
       But not with interrupts off all along (a system call starts with
       them off): 4 KiB at 115200 baud is 350 ms, and the clock, the disks
       and the network would wait that long. So: in pieces, with interrupts
       on and the kernel lock let go between them, or every system call on
       every processor would wait. No switch to another task meanwhile
       (no_preempt), and `writing` keeps programs on other processors from
       printing in between. They may unmap the text, though, or end this
       thread: looked at after every piece. A kernel message may still fall
       between two pieces. */
    while (writing) {
        sched_pause();
        if (task_current()->kill)
            return RAT_EINTR;           /* (ends on the way out) */
    }
    writing = 1;
    const char *name = process_current()->name;
    size_t name_len = 0;
    while (name[name_len])
        name_len++;
    struct task *me = task_current();
    me->no_preempt = 1;
    console_write("  [", 3);
    console_write(name, name_len);
    console_write("] ", 2);
    uint64_t done = 0;
    while (done < length && !me->kill && vmm_user_range_ok(buffer + done, length - done, 0)) {
        uint64_t piece = length - done < 64 ? length - done : 64;  /* ~6 ms on serial */
        console_write((const char *)buffer + done, piece);
        done += piece;
        __asm__ volatile("sti; nop; cli" ::: "memory");     /* waiting interrupts run */
        kernel_relax();
    }
    me->no_preempt = 0;
    writing = 0;
    return done || !length ? (int64_t)done : RAT_EFAULT;
}

/* The kernel log can hold kernel addresses (crash register dumps), which
   help an attacker: only root and the group "log" may read it. The kernel
   knows who a process is, so this is the kernel's own check, whatever
   program it runs. */
static int may_read_klog(const struct process *p)
{
    return p->uid == RAT_ROOT_UID || p->gid == RAT_LOG_GID;
}

static int64_t sys_klog_read(uint64_t user_request)
{
    if (!may_read_klog(process_current()))
        return RAT_EPERM;
    if (!vmm_user_range_ok(user_request, sizeof(struct rat_klog_read), 1))
        return RAT_EFAULT;
    struct rat_klog_read req;
    memcpy(&req, (const void *)user_request, sizeof(req));

    if (req.length > RAT_KLOG_READ_MAX)
        req.length = RAT_KLOG_READ_MAX;
    if (!vmm_user_range_ok(req.buffer, req.length, 1))
        return RAT_EFAULT;

    klog_reader_caught_up(process_current());
    uint64_t copied = klog_read(req.offset, (char *)req.buffer, req.length,
                                &req.next_offset, &req.lost);
    memcpy((void *)user_request, &req, sizeof(req));
    return (int64_t)copied;
}

/* procstat: copy the live process list into the caller's buffer, with a few
   system totals. Any process may read it -- names and pids are not secret,
   like /proc on a Unix. */
struct procstat_ctx {
    struct rat_procinfo *out;   /* the user buffer, checked already */
    uint64_t cap;               /* how many fit */
    uint64_t count;             /* written so far */
    uint64_t total;            /* seen so far (even past cap) */
};

static void procstat_one(struct process *p, void *ctx)
{
    struct procstat_ctx *c = ctx;
    c->total++;
    if (c->count >= c->cap)
        return;                 /* out of room: still counted in total */
    struct rat_procinfo *o = &c->out[c->count++];
    o->pid = p->pid;
    o->ppid = p->parent ? p->parent->pid : 0;
    o->uid = p->uid;
    o->gid = p->gid;
    o->state = (uint32_t)p->state;
    o->flags = (p->suspended ? RAT_PROC_SUSPENDED : 0) | (p->stopped ? RAT_PROC_STOPPED : 0);
    memcpy(o->name, p->name, sizeof(o->name));
    o->cpu_ticks = p->cpu_ticks;
    o->cpu = p->threads ? (uint32_t)p->threads->cpu : 0;
    o->threads = 0;
    for (struct task *t = p->threads; t; t = t->next_in_process)
        if (t->state != TASK_DEAD)
            o->threads++;
}

static int64_t sys_procstat(uint64_t user_request)
{
    if (!vmm_user_range_ok(user_request, sizeof(struct rat_procstat), 1))
        return RAT_EFAULT;
    struct rat_procstat req;
    memcpy(&req, (const void *)user_request, sizeof(req));

    uint64_t cap = req.max < RAT_PROCSTAT_MAX ? req.max : RAT_PROCSTAT_MAX;
    if (cap && !vmm_user_range_ok(req.buffer, cap * sizeof(struct rat_procinfo), 1))
        return RAT_EFAULT;

    /* Interrupts off: the process list must not change under us, and the
       user pages we just checked cannot be unmapped before we write them. */
    struct procstat_ctx ctx = { .out = (struct rat_procinfo *)req.buffer,
                                .cap = cap, .count = 0, .total = 0 };
    uint64_t flags = irq_save();
    process_for_each(procstat_one, &ctx);
    req.ticks = timer_ticks();            /* the same instant as the list */
    req.idle_ticks = sched_idle_ticks();
    irq_restore(flags);
    req.tick_hz = timer_hz();

    req.count = ctx.count;
    req.total = ctx.total;
    req.uptime_ns = req.ticks * (1000000000ull / timer_hz());
    req.mem_total_kib = pmm_usable_page_count() * (PAGE_SIZE / 1024);
    req.mem_free_kib = pmm_free_page_count() * (PAGE_SIZE / 1024);
    memcpy((void *)user_request, &req, sizeof(req));
    return (int64_t)ctx.count;
}

/* Random bytes, made in a kernel buffer a piece at a time and copied out:
   the user pages are checked first, and only written with interrupts off
   (as in sys_procstat), so they cannot vanish in between. */
static int64_t sys_getrandom(uint64_t user_buffer, uint64_t length)
{
    if (length > RAT_GETRANDOM_MAX)
        return RAT_EINVAL;
    if (length && !vmm_user_range_ok(user_buffer, length, 1))
        return RAT_EFAULT;
    uint8_t piece[256];
    for (uint64_t done = 0; done < length; ) {
        uint64_t n = length - done < sizeof piece ? length - done : sizeof piece;
        random_get(piece, n);
        uint64_t flags = irq_save();
        memcpy((void *)(user_buffer + done), piece, n);
        irq_restore(flags);
        done += n;
    }
    memset(piece, 0, sizeof piece);
    return (int64_t)length;
}

/* boot_module: a file GRUB loaded, as the kernel holds it, or the command
   line. Root only: the modules are the system itself (kernel.elf among
   them), and only the installer has a use for them. */
static int64_t sys_crash(struct process *self, uint64_t op, uint64_t buffer, uint64_t length)
{
    if (self->uid != RAT_ROOT_UID)
        return RAT_EPERM;
    switch (op) {
    case RAT_CRASH_READ: {
        uint64_t n = crash_saved(0, 0);
        if (length > n)
            length = n;
        if (buffer && length) {
            if (!vmm_user_range_ok(buffer, length, 1))
                return RAT_EFAULT;
            crash_saved((char *)buffer, length);
        }
        return (int64_t)n;
    }
    case RAT_CRASH_FORGET:
        crash_forget();
        kprintf("Crash record: saved by '%s' (pid %lu); forgotten\n", self->name, self->pid);
        return 0;
    case RAT_CRASH_PANIC:
        kprintf("Crash record: '%s' (pid %lu) asks for a test panic\n", self->name, self->pid);
        panic("a test: crashsave --panic asked for it");
    case RAT_CRASH_FAULT:
        kprintf("Crash record: '%s' (pid %lu) asks for a test page fault in the kernel\n",
                self->name, self->pid);
        crash_test_fault();
        return 0;
    default:
        return RAT_EINVAL;
    }
}

static int64_t sys_boot_module(struct process *self, uint64_t user_request)
{
    if (self->uid != RAT_ROOT_UID)
        return RAT_EPERM;
    if (!vmm_user_range_ok(user_request, sizeof(struct rat_boot_module), 1))
        return RAT_EFAULT;
    struct rat_boot_module req;
    memcpy(&req, (const void *)user_request, sizeof(req));

    const uint8_t *data;
    uint64_t size;
    memset(req.name, 0, sizeof req.name);
    if (req.index == RAT_BOOT_CMDLINE) {
        data = (const uint8_t *)boot_command_line();
        for (size = 0; data[size]; size++)
            ;
    } else {
        const struct boot_module *m = boot_module_at(req.index);
        if (!m)
            return RAT_ENOENT;
        data = boot_module_data(m);
        size = boot_module_size(m);
        memcpy(req.name, m->name, sizeof req.name - 1);
    }
    req.size = size;

    uint64_t n = 0;
    if (req.buffer && req.offset < size) {
        n = size - req.offset;
        if (n > req.length)
            n = req.length;
        if (n > RAT_BOOT_READ_MAX)
            n = RAT_BOOT_READ_MAX;
        if (!vmm_user_range_ok(req.buffer, n, 1))
            return RAT_EFAULT;
        memcpy((void *)req.buffer, data + req.offset, n);
    }
    memcpy((void *)user_request, &req, sizeof(req));
    return (int64_t)n;
}

static int64_t sys_sleep(uint64_t ms)
{
    if (ms > SLEEP_MAX)
        return RAT_EINVAL;
    if (ms == 0) {
        task_yield();           /* only let whoever else is ready run first */
        return 0;
    }
    uint64_t flags = irq_save();
    int pending = signal_deliverable(task_current());
    irq_restore(flags);
    if (pending || task_sleep_interruptible(ms))
        return RAT_EINTR;       /* a signal with a handler came first */
    return 0;
}

/* Bring the machine down. Root only: a power action is irreversible and
   affects every user, so an unprivileged program must go through a service
   (powerd) that decides who may ask. Does not return on success. */
static int64_t sys_power(struct process *self, uint64_t action)
{
    if (self->uid != RAT_ROOT_UID)
        return RAT_EPERM;
    switch (action) {
    case RAT_POWER_REBOOT:
        kprintf("power: rebooting\n");
        power_reboot();
        break;
    case RAT_POWER_OFF:
        kprintf("power: shutting down\n");
        power_off();
        break;
    case RAT_POWER_HALT:
        kprintf("power: halting\n");
        power_halt();
        break;
    case RAT_POWER_BUTTON:
        return power_button();
    default:
        return RAT_EINVAL;
    }
    return 0;                    /* unreachable unless the hardware refused */
}

void syscall_dispatch(struct interrupt_frame *f)
{
    struct process *self = process_current();
    int64_t result;

    switch (f->rax) {
    case SYS_EXIT:
        process_exit(f->rdi);
    case SYS_WRITE:
        result = sys_write(f->rdi, f->rsi);
        break;
    case SYS_GETPID:
        result = (int64_t)self->pid;
        break;
    case SYS_SLEEP:
        result = sys_sleep(f->rdi);
        break;
    case SYS_SEND:
        result = ipc_send(self, f->rdi, f->rsi);
        break;
    case SYS_RECEIVE:
        result = ipc_receive(self, f->rdi, f->rsi);
        break;
    case SYS_REGISTER:
        result = ipc_register(self, f->rdi);
        break;
    case SYS_LOOKUP:
        result = ipc_lookup(f->rdi);
        break;
    case SYS_KLOG_READ:
        result = sys_klog_read(f->rdi);
        break;
    case SYS_IRQ_ACK:
        result = driver_irq_ack(self, f->rdi);
        break;
    case SYS_CALL:
        result = ipc_call(self, f->rdi, f->rsi);
        break;
    case SYS_ACCEPT:
        result = ipc_accept(self, f->rdi);
        break;
    case SYS_REPLY:
        result = ipc_reply(self, f->rdi, f->rsi);
        break;
    case SYS_SPAWN:
        result = process_spawn_from_user(self, f->rdi);
        break;
    case SYS_WAIT:
        result = process_wait_child(self, f->rdi, f->rsi);
        break;
    case SYS_MMAP:
        result = usermem_mmap(self, f->rdi, f->rsi);
        break;
    case SYS_MUNMAP:
        result = usermem_munmap(self, f->rdi, f->rsi);
        break;
    case SYS_DMA_ALLOC:
        result = usermem_dma_alloc(self, f->rdi);
        break;
    case SYS_DISPLAY_GEOMETRY:
        result = console_set_geometry(self->pid, (uint32_t)f->rdi, (uint32_t)f->rsi,
                                      (uint32_t)f->rdx);
        break;
    case SYS_CLOCK:
        /* Time since boot, in nanoseconds (timer.c: the HPET's or the PM
           timer's counter when there is one, so finer than a tick). */
        result = (int64_t)timer_ns();
        break;
    case SYS_SHM_CREATE:
        result = shm_create(self, f->rdi, f->rsi);
        break;
    case SYS_SHM_GRANT:
        result = shm_grant(self, f->rdi);
        break;
    case SYS_SHM_MAP:
        result = shm_map(self, f->rdi, f->rsi);
        break;
    case SYS_SHM_UNMAP:
        result = shm_unmap(self, f->rdi);
        break;
    case SYS_GETCRED:
        result = process_getcred(self);
        break;
    case SYS_RESUME:
        result = process_resume(self, f->rdi);
        break;
    case SYS_SETCRED:
        result = process_setcred(self, f->rdi, f->rsi);
        break;
    case SYS_WATCH:
        result = process_watch(self, f->rdi);
        break;
    case SYS_PROCSTAT:
        result = sys_procstat(f->rdi);
        break;
    case SYS_PARENT: {
        uint64_t flags = irq_save();        /* the table must not change under us */
        struct process *p = process_find(f->rdi);
        result = !p ? RAT_ENOPROC : p->parent ? (int64_t)p->parent->pid : 0;
        irq_restore(flags);
        break;
    }
    case SYS_KLOG_SUBSCRIBE:
        /* The first allowed subscriber (the log service) keeps it. */
        result = may_read_klog(self) ? klog_subscribe(self) : RAT_EPERM;
        break;
    case SYS_POWER:
        result = sys_power(self, f->rdi);
        break;
    case SYS_KILL:
        result = process_kill(self, f->rdi);
        break;
    case SYS_DETACH:
        result = process_detach_child(self, f->rdi);
        break;
    case SYS_GETRANDOM:
        result = sys_getrandom(f->rdi, f->rsi);
        break;
    case SYS_MPROTECT:
        result = usermem_mprotect(self, f->rdi, f->rsi, f->rdx);
        break;
    case SYS_THREAD_CREATE:
        result = process_thread_create(self, f->rdi, f->rsi, f->rdx, f->rcx);
        break;
    case SYS_THREAD_EXIT:
        process_thread_exit(f->rdi, f->rsi);
    case SYS_FUTEX_WAIT:
        result = futex_wait(self, f->rdi, f->rsi, f->rdx);
        break;
    case SYS_FUTEX_WAKE:
        result = futex_wake(self, f->rdi, f->rsi);
        break;
    case SYS_SET_FS_BASE:
        result = task_set_fs_base(f->rdi);
        break;
    case SYS_GETTID:
        result = (int64_t)task_current()->tid;
        break;
    case SYS_BOOT_MODULE:
        result = sys_boot_module(self, f->rdi);
        break;
    case SYS_CRASH:
        result = sys_crash(self, f->rdi, f->rsi, f->rdx);
        break;
    case SYS_HWINFO:
        result = self->uid == RAT_ROOT_UID ? hwinfo(f->rdi, f->rsi, f->rdx, f->rcx) : RAT_EPERM;
        break;
    case SYS_CPUINFO:
        result = cpuinfo(f->rdi, f->rsi);
        break;
    case SYS_IRQINFO:
        result = irqinfo(f->rdi, f->rsi);
        break;
    case SYS_SIGACTION:
        result = signal_sys_action(self, f->rdi, f->rsi, f->rdx);
        break;
    case SYS_SIGPROCMASK:
        result = signal_sys_procmask(f->rdi, f->rsi);
        break;
    case SYS_SIGPENDING:
        result = signal_sys_pending();
        break;
    case SYS_SIGSUSPEND:
        result = signal_sys_suspend(f->rdi);
        break;
    case SYS_SIGRETURN:
        result = signal_sys_return(f);  /* the interrupted rax, put back below */
        break;
    case SYS_SIGSEND:
        result = signal_sys_send(self, f->rdi, f->rsi);
        break;
    case SYS_ITIMER:
        result = signal_sys_itimer(self, f->rdi, f->rsi);
        break;
    case SYS_PROCCTL:
        if (f->rdi == RAT_PROC_TKILL)
            result = signal_sys_tkill(self, f->rsi, f->rdx);
        else if (f->rdi >= RAT_PROC_GETAFFINITY && f->rdi <= RAT_PROC_GETCPU)
            result = sched_affinity(self, f->rdi, f->rsi, f->rdx);
        else if (f->rdi == RAT_PROC_SETRT || f->rdi == RAT_PROC_GETRT)
            result = sched_urgent(self, f->rdi, f->rsi, f->rdx);
        else
            result = process_ctl(self, f->rdi, f->rsi, f->rdx);
        break;
    case SYS_SIGWAIT:
        result = signal_sys_wait(f->rdi, f->rsi, f->rdx);
        break;
    case SYS_FORK:
        result = process_fork(self, f);
        break;
    case SYS_EXEC:
        result = process_exec(self, f->rdi);    /* returns only on failure */
        break;
    case SYS_GETIDS:
        result = process_getids(self, f->rdi);
        break;
    case SYS_SETIDS:
        result = process_setids(self, f->rdi, f->rsi);
        break;
    case SYS_SETID_GRANT:
        result = process_setid_grant(self, f->rdi);
        break;
    case SYS_VM:
        result = area_sys_vm(self, f->rdi, f->rsi, f->rdx, f->rcx);
        break;
    case SYS_HVM:
        result = hvm_sys(self, f->rdi, f->rsi, f->rdx);
        break;
    case SYS_SIGALTSTACK:
        result = signal_sys_altstack(f, f->rdi, f->rsi);
        break;
    default:
        result = RAT_EINVAL;        /* unknown system call */
        break;
    }

    /* Returning lets isr_common restore the registers, now with the result
       in rax, and iretq back to ring 3. */
    f->rax = (uint64_t)result;
}
