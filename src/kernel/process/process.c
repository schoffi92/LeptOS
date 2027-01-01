#include "process.h"
#include "signal.h"
#include "sched.h"
#include "elf.h"
#include "../kernel.h"
#include "../memory/pmm.h"
#include "../memory/vmm.h"
#include "../memory/heap.h"
#include "../hardware/cpu.h"
#include "../hardware/fpu.h"
#include "../hardware/isr.h"
#include "../hardware/smp.h"
#include "shm.h"
#include "vmarea.h"
#include "hvm.h"
#include "../klog.h"

static uint64_t next_pid = 1;               /* pids and thread ids */
static void detach_locked(struct process *p);
static void free_space(struct process *p);
static struct process *process_table;   /* live processes (not yet exiting) */

struct process *process_find(uint64_t pid)
{
    for (struct process *p = process_table; p; p = p->next_in_table)
        if (p->pid == pid)
            return p;
    return NULL;
}

struct task *process_find_thread(uint64_t tid)
{
    for (struct process *p = process_table; p; p = p->next_in_table)
        for (struct task *t = p->threads; t; t = t->next_in_process)
            if (t->tid == tid && t->state != TASK_DEAD)
                return t;
    return NULL;
}

void process_for_each(void (*fn)(struct process *p, void *ctx), void *ctx)
{
    for (struct process *p = process_table; p; p = p->next_in_table)
        fn(p, ctx);
}

/* One user's programs must not take all the memory and leave none to log in
   and end them: the limit is per real user, and root has none. */
static int too_many(const struct process *self)
{
    int n = 0;
    if (self->ruid == RAT_ROOT_UID)
        return 0;
    for (struct process *p = process_table; p; p = p->next_in_table)
        n += p->ruid == self->ruid;
    return n >= PROCESS_MAX_PER_USER;
}

static void table_remove(struct process *p)
{
    uint64_t flags = irq_save();
    for (struct process **link = &process_table; *link; link = &(*link)->next_in_table) {
        if (*link == p) {
            *link = p->next_in_table;
            break;
        }
    }
    irq_restore(flags);
}

/* On the way into user mode: interrupts off until iretq, and the big
   kernel lock let go (hardware/smp.h). */
static void leave_kernel(void)
{
    __asm__ volatile("cli");
    kernel_unlock();
}

/* First code of a process's task, still in ring 0. The scheduler has
   already switched CR3 to the process's address space and pointed
   TSS.RSP0 at this task's kernel stack. */
static void process_entry(void *arg)
{
    struct process *p = arg;
    leave_kernel();
    enter_user_mode(p->entry, p->initial_rsp, p->arg0, p->arg1, p->arg2, p->arg3,
                    p->arg4, p->arg5);
}

static void write_child(struct process *p, uint64_t va, const void *src, uint64_t len);

/*
 * A statically linked program with thread-local storage: its main thread's
 * block (ld.so makes it for a dynamic program). x86-64 keeps it below the
 * thread pointer (FS base), "variant II":
 *
 *   tp - block                             tp = FS base
 *   | the template: .tdata, then .tbss 0s | TCB: tp itself, then zeros |
 *
 * The linker put each variable at a fixed distance below tp, assuming the
 * block is round_up(memsz, align) long, with the segment's own alignment:
 * so it is. tp itself is aligned to that and to 16. The
 * TCB's first word points at itself (%fs:0 gives tp: how code finds the
 * address of a thread-local). Pages from the mmap area, like any memory.
 */
#define TCB_SIZE 64

static const char *setup_tls(struct process *p, const struct elf_loaded *l, const uint8_t *image)
{
    if (!l->tls_memsz)
        return NULL;
    uint64_t a = l->tls_align;          /* the linker's distances use this */
    uint64_t block = (l->tls_memsz + a - 1) & ~(a - 1);
    uint64_t total = (block + 16 + TCB_SIZE + PAGE_SIZE - 1) & ~(uint64_t)(PAGE_SIZE - 1);
    int64_t found = usermem_find_range(p, total);
    if (found < 0)
        return "no room for thread-local storage";
    uint64_t base = (uint64_t)found;
    for (uint64_t off = 0; off < total; off += PAGE_SIZE) {
        uint64_t phys = pmm_alloc_page();
        if (!phys)
            return "out of memory";
        memset(phys_to_virt(phys), 0, PAGE_SIZE);
        if (vmm_map_page_in(p->pml4, base + off, phys, PTE_USER | PTE_WRITABLE | PTE_NX)) {
            pmm_free_page(phys);
            return "out of memory";     /* the caller frees the address space */
        }
    }
    p->mmap_next = base + total + PAGE_SIZE;  /* a gap, as mmap leaves */
    uint64_t tp = (base + block + 15) & ~(uint64_t)15;  /* 16-aligned, and so
                                                           aligned to `a` too */
    if (a > 16)
        tp = (base + block + a - 1) & ~(a - 1);
    if (l->tls_filesz)
        write_child(p, tp - block, image + l->tls_offset, l->tls_filesz);
    write_child(p, tp, &tp, sizeof tp);
    p->tls = tp;
    return NULL;
}

/* Into p's address space (p->pml4, made, not running): the program as the
   ELF file describes it, its thread-local storage, and the top of its
   stack. NULL, or what went wrong (the caller then destroys the space,
   which frees whatever was mapped). Spawn and exec both start here. */
static const char *load_program(struct process *p, const void *image, size_t size)
{
    struct elf_loaded loaded;
    const char *err = elf_load(p->pml4, image, size, &loaded);
    if (err)
        return err;
    p->entry = loaded.entry;
    p->arg2 = loaded.prog_entry;
    p->arg3 = loaded.prog_dynamic;
    p->arg4 = loaded.prog_phdr;
    p->arg5 = loaded.prog_phnum;
    err = setup_tls(p, &loaded, image);
    if (err)
        return err;

    /* Stack: read/write, never executable (rw-). Only the top pages now;
       the rest of USER_STACK_MAX is mapped as the program reaches it
       (process_grow_stack). Below that a guard page stays unmapped: a
       stack overflow faults and kills the process. */
    for (uint64_t i = 1; i <= USER_STACK_PAGES; i++) {
        uint64_t phys = pmm_alloc_page();
        if (!phys)
            return "out of memory";
        memset(phys_to_virt(phys), 0, PAGE_SIZE);
        if (vmm_map_page_in(p->pml4, USER_STACK_TOP - i * PAGE_SIZE, phys,
                            PTE_USER | PTE_WRITABLE | PTE_NX)) {
            pmm_free_page(phys);
            return "out of memory";
        }
    }
    return NULL;
}

/* process_create, with shared memory of `parent`'s mapped at the same
   addresses first (keep: RAT_EXEC_KEEP addresses, or NULL). */
static struct process *create_keeping(const char *name, const void *image, size_t size,
                                      uint64_t arg0, uint64_t arg1,
                                      struct process *parent, const uint64_t *keep)
{
    struct process *p = kzalloc(sizeof(*p));
    if (!p) {
        kprintf("process_spawn: cannot start '%s': out of memory\n", name);
        return NULL;
    }

    p->pid = next_pid++;
    p->pgid = p->sid = p->pid;          /* leads its own (spawn: the parent's) */
    for (size_t i = 0; name[i] && i < sizeof(p->name) - 1; i++)
        p->name[i] = name[i];
    p->arg0 = arg0;
    p->arg1 = arg1;
    p->state = PROCESS_RUNNING;
    p->initial_rsp = USER_STACK_TOP;
    p->mmap_next = RAT_MMAP_BASE;
    p->pml4 = vmm_create_address_space();
    if (!p->pml4) {
        kprintf("process_spawn: cannot start '%s': out of memory\n", name);
        kfree(p);
        return NULL;
    }

    const char *err = NULL;
    for (int i = 0; keep && i < RAT_EXEC_KEEP && !err; i++)
        if (keep[i] && shm_exec_keep(parent, p, keep[i]) < 0)
            err = "no such shared memory to pass on, or out of memory";
    if (!err)
        err = load_program(p, image, size);
    if (err) {
        kprintf("process_spawn: cannot load '%s': %s\n", name, err);
        shm_process_exit(p);                    /* the kept objects lose a mapping */
        vmm_destroy_address_space(p->pml4);     /* frees whatever was mapped */
        kfree(p);
        return NULL;
    }

    /* Visible to process_find (and so to senders) before it can run:
       messages sent to it now simply wait in its mailbox. */
    uint64_t flags = irq_save();
    p->next_in_table = process_table;
    process_table = p;
    irq_restore(flags);
    return p;
}

struct process *process_create(const char *name, const void *image, size_t size,
                               uint64_t arg0, uint64_t arg1)
{
    return create_keeping(name, image, size, arg0, arg1, NULL, NULL);
}

static void process_teardown(struct process *p, uint64_t exit_code);

/* No memory for its first thread: it ends before it began, as if killed
   (its parent's wait() then says PROCESS_NO_START_CODE). */
#define PROCESS_NO_START_CODE 127

/* First code of a forked child's task: back to user mode where the
   parent's fork() call returns, through the end of the interrupt path
   (asm/isr.asm) with the parent's saved registers. */
static void fork_entry(void *arg)
{
    struct process *p = arg;
    struct interrupt_frame f = *p->fork_frame;
    kfree(p->fork_frame);
    p->fork_frame = NULL;
    leave_kernel();
    isr_return_to_user(&f);
}

void process_start(struct process *p)
{
    p->started = 1;
    uint64_t flags = irq_save();        /* its FS base before it first runs */
    struct task *t = task_create_thread(p->name, p->fork_frame ? fork_entry : process_entry,
                                        p, p, p->pid);
    if (t) {
        t->fs_base = p->tls;            /* the main thread */
        t->sig_blocked = p->sig_initial_mask;
        t->sig_alt_sp = p->sig_initial_alt_sp;
        t->sig_alt_size = p->sig_initial_alt_size;
        if (p->fork_fpu) {              /* the parent's registers at fork() */
            memcpy(t->fpu_state, p->fork_fpu, fpu_state_size);
            fpu_state_free(p->fork_fpu_raw);
            p->fork_fpu = NULL;
        }
    }
    irq_restore(flags);
    if (!t) {
        kprintf("process_start: no memory for a thread of '%s'\n", p->name);
        process_teardown(p, PROCESS_NO_START_CODE);
        flags = irq_save();
        free_space(p);
        irq_restore(flags);
    }
}

/*
 * Ending all of a process's threads but the caller's (exit, a kill, exec)
 * may wait for one running on another processor, the big kernel lock let
 * go meanwhile (task_end_others). One such ending at a time, so two never
 * wait for each other: two threads of one process exiting at once, or one
 * exiting while another execs. Whoever comes second finds itself ended
 * (killed while it waited here): 0, and it goes.
 */
static int ending_busy;

static int ending_begin(void)
{
    while (ending_busy) {
        kernel_relax();
        if (task_current()->kill)
            return 0;
    }
    ending_busy = 1;
    return 1;
}

static void detach_locked(struct process *p);

static void ending_done(void)
{
    ending_busy = 0;
}

struct process *process_spawn(const char *name, const void *image, size_t size,
                              uint64_t arg0, uint64_t arg1)
{
    struct process *p = process_create(name, image, size, arg0, arg1);
    if (p)
        process_start(p);
    return p;
}

uint64_t process_wait(struct process *p)
{
    while (p->state != PROCESS_ZOMBIE)
        task_sleep_ms(10);

    uint64_t code = p->exit_code;
    kfree(p);
    return code;
}

/* The bookkeeping a process does as it ends, whether it exits itself or is
   killed: hand off children, stop being reachable, tell its watchers, and
   release its IPC/driver/log state. Not the address space -- that waits for
   the scheduler to switch off its stacks (process_thread_reaped). */
static void process_teardown(struct process *p, uint64_t exit_code)
{
    p->exit_code = exit_code;
    p->state = PROCESS_EXITING;

    /* Its children lose the one process that could wait for them. One
       still suspended never runs: the parent spawned it suspended to set
       it up first (grants, ...) and did not finish; started, it would run
       half set up. It ends here, as process_kill ends one never started. */
    struct process *unstarted[PROCESS_MAX_CHILDREN];
    int n_unstarted = 0;
    uint64_t flags = irq_save();
    for (int i = 0; i < PROCESS_MAX_CHILDREN; i++) {
        struct process *c = p->children[i];
        if (c) {
            if (c->suspended) {
                c->suspended = 0;
                unstarted[n_unstarted++] = c;
            }
            p->children[i] = NULL;
            c->parent = NULL;
            detach_locked(c);
        }
    }
    irq_restore(flags);
    for (int i = 0; i < n_unstarted; i++)
        process_discard(unstarted[i]);

    /* Nobody can send to it or look it up any more; queued messages are
       simply dropped with the process. */
    table_remove(p);

    /* Tell everyone who asked (watch) that it is gone. */
    flags = irq_save();
    for (int i = 0; i < PROCESS_MAX_WATCHERS; i++) {
        struct process *w = p->watchers[i] ? process_find(p->watchers[i]) : NULL;
        if (w)
            ipc_send_from_kernel(w, RAT_MSG_EXITED, &p->pid, sizeof(p->pid));
    }
    irq_restore(flags);

    ipc_process_exit(p);
    signal_process_exit(p);
    driver_process_exit(p);
    klog_process_exit(p);

    /* Its parent hears of it (SIGCHLD, ignored unless caught). A parent
       that ignores SIGCHLD on purpose, or set SA_NOCLDWAIT, never asks for
       its children: they leave its table by themselves (POSIX), or they
       would fill it up. */
    signal_child_event(p, 0);
    flags = irq_save();
    struct process *parent = p->parent;
    if (parent && parent->state == PROCESS_RUNNING && signal_children_unwanted(parent)) {
        for (int i = 0; i < PROCESS_MAX_CHILDREN; i++)
            if (parent->children[i] == p)
                parent->children[i] = NULL;
        p->parent = NULL;
        detach_locked(p);
    }
    p->ended = 1;                       /* process_wait_child counts it as over */
    irq_restore(flags);
}

void process_exit(uint64_t exit_code)
{
    struct process *p = process_current();
    if (!p)
        panic("process_exit: not called from a process");
    if (!ending_begin())
        task_die();                     /* another thread ends the process */

    /* Any thread may end the process (exit() or a fault): the others end
       with it, wherever they are -- first, so none runs on another
       processor while the process comes apart. The address space cannot be
       freed here: CR3 still points to it, and we are running on this
       task's stack. The scheduler frees each task once it has switched
       away, and the last one's process_thread_reaped frees the rest. */
    uint64_t flags = irq_save();
    p->hold_reap = 1;
    task_end_others(p);
    irq_restore(flags);

    process_teardown(p, exit_code);

    irq_save();
    p->live_threads = 0;
    p->hold_reap = 0;
    ending_done();
    task_exit();
}

/* 128 + SIGKILL, as a shell reports a killed program (Unix convention). */
#define PROCESS_KILLED_CODE 137

/* End another process with this exit code: its teardown runs here, in the
   caller's context; the victim may be blocked anywhere, and the scheduler
   frees its task and address space. */
int64_t process_end(struct process *target, uint64_t code)
{
    if (target == process_current())
        process_exit(code);

    /* Waiting for another ending to finish, the target may have ended (and
       gone): look for it again. */
    uint64_t pid = target->pid;
    if (ending_busy) {
        if (!ending_begin())
            task_die();                 /* our own process is being ended */
        target = process_find(pid);
        if (!target || target->state == PROCESS_EXITING) {
            ending_done();
            return 0;
        }
    } else {
        ending_begin();
    }

    /* Its threads end first (none may go on running on another processor
       while it comes apart); the scheduler reaps and frees them. */
    uint64_t flags = irq_save();
    target->hold_reap = 1;
    task_end_others(target);
    irq_restore(flags);

    /* It stays its parent's child: a killed process ends like one that
       exits, as a zombie its parent collects with wait() (and frees). If
       the parent is gone or detached it, `detached` is already set and it
       frees itself. Taking it out of the parent's table here used to free
       it under a parent already sleeping in wait() for it. */
    process_teardown(target, code);

    flags = irq_save();
    if (target->threads)
        target->live_threads = 0;
    else {
        target->suspended = 0;          /* never started, never will be: */
        free_space(target);             /* resume() refuses it, wait() takes it */
    }
    target->hold_reap = 0;
    ending_done();
    irq_restore(flags);
    return 0;
}

/* End another process (SIGKILL). Root may end anyone; others only their
   own processes. */
int64_t process_kill(struct process *self, uint64_t pid)
{
    uint64_t flags = irq_save();
    struct process *target = process_find(pid);
    if (!target) {
        irq_restore(flags);
        return RAT_ENOPROC;
    }
    if (!process_may_signal(self, target)) {
        irq_restore(flags);
        return RAT_EPERM;
    }
    irq_restore(flags);

    target->term_sig = RAT_SIGKILL;
    return process_end(target, PROCESS_KILLED_CODE);
}

void process_thread_reaped(struct process *p, struct task *t)
{
    for (struct task **link = &p->threads; *link; link = &(*link)->next_in_process) {
        if (*link == t) {
            *link = t->next_in_process;
            break;
        }
    }
    if (!p->threads)
        free_space(p);                  /* the last thread is gone */
}

/* ------------------------------------------------------------------------ */
/* Threads                                                                  */
/* ------------------------------------------------------------------------ */

struct thread_start {
    uint64_t entry, rsp, arg;
};

/* First code of a new thread, in ring 0 like process_entry. */
static void thread_entry(void *arg)
{
    struct thread_start ts = *(struct thread_start *)arg;
    kfree(arg);
    leave_kernel();
    enter_user_mode(ts.entry, ts.rsp, ts.arg, 0, 0, 0, 0, 0);
}

/* A new thread of `self`: it starts at `entry` with `arg` in rdi, on the
   stack the program made for it (stack_top, 16-byte aligned), and with its
   FS base at `tls`. It is entered as if called: a 0 return address is
   pushed, so a C function sees the stack aligned as usual -- and must end
   with thread_exit (returning goes nowhere: it faults). */
int64_t process_thread_create(struct process *self, uint64_t entry, uint64_t stack_top,
                              uint64_t arg, uint64_t tls)
{
    if ((stack_top & 15) || tls >= USER_STACK_TOP)
        return RAT_EINVAL;
    if (!vmm_user_range_ok(entry, 1, 0) || stack_top < 8 ||
        !vmm_user_range_ok(stack_top - 8, 8, 1))
        return RAT_EFAULT;
    if (self->live_threads >= PROCESS_MAX_THREADS)
        return RAT_EFULL;
    struct thread_start *ts = kmalloc(sizeof(*ts));
    if (!ts)
        return RAT_ENOSPC;

    *(uint64_t *)(stack_top - 8) = 0;   /* the return address: none */
    ts->entry = entry;
    ts->rsp = stack_top - 8;
    ts->arg = arg;
    uint64_t flags = irq_save();
    uint64_t tid = next_pid++;
    struct task *t = task_create_thread(self->name, thread_entry, ts, self, tid);
    if (t) {
        t->fs_base = tls;               /* before it first runs: still off */
        t->sig_blocked = task_current()->sig_blocked;   /* as POSIX: its creator's */
    }
    irq_restore(flags);
    if (!t) {
        kfree(ts);
        return RAT_ENOSPC;
    }
    return (int64_t)tid;
}

/* The calling thread ends. The last one ends the process, with this code. */
void process_thread_exit(uint64_t exit_code, uint64_t done)
{
    struct process *p = process_current();
    irq_save();
    if (p->live_threads <= 1)
        process_exit(exit_code);
    p->live_threads--;
    signal_repost(p, task_current());   /* what waited for us goes to another */
    /* We run on the kernel stack now: the user stack is free to go. */
    if (done && (done & 3) == 0 && vmm_user_range_ok(done, sizeof(uint32_t), 1)) {
        *(volatile uint32_t *)done = 1;
        futex_wake(p, done, (uint64_t)-1);
    }
    task_exit();                        /* the scheduler frees it */
}

/* The process's last thread has been freed: its memory goes too. */
static void free_space(struct process *p)
{
    kfree(p->fork_frame);           /* a forked child that never ran */
    p->fork_frame = NULL;
    if (p->fork_fpu)
        fpu_state_free(p->fork_fpu_raw);
    p->fork_fpu = NULL;
    /* Shared pages are PTE_NOT_OWNED, so destroying the address space
       leaves them alone; the objects just lose one mapping each. */
    shm_process_exit(p);
    area_free_all(p);
    hvm_process_exit(p);
    if (p->setid_image)
        shm_drop(p->setid_image);   /* a set-ID grant never used */
    p->setid_image = NULL;
    vmm_destroy_address_space(p->pml4);
    p->pml4 = 0;
    p->state = PROCESS_ZOMBIE;      /* process_wait may now free p */
    if (p->detached)
        kfree(p);                   /* ...unless nobody ever will */
}

/* Interrupts off: the scheduler's reaper must not run in between. */
static void detach_locked(struct process *p)
{
    if (p->state == PROCESS_ZOMBIE)
        kfree(p);                   /* already over: nobody collected it */
    else
        p->detached = 1;            /* free it when it ends */
}

void process_discard(struct process *p)
{
    process_teardown(p, PROCESS_KILLED_CODE);
    uint64_t flags = irq_save();
    p->detached = 1;                    /* nobody waits for it: freed below */
    free_space(p);
    irq_restore(flags);
}

void process_detach(struct process *p)
{
    uint64_t flags = irq_save();
    detach_locked(p);
    irq_restore(flags);
}

int64_t process_getcred(struct process *self)
{
    return (int64_t)((uint64_t)self->uid | (uint64_t)self->gid << 32);
}

/* Root may become anyone (all three IDs: for good); everyone else may
   only "change" to what they already are. So a program that drops root
   (a login program, a server that starts a user's program) cannot get it
   back. */
int64_t process_setcred(struct process *self, uint64_t uid, uint64_t gid)
{
    if (uid >= RAT_NO_ID || gid >= RAT_NO_ID)
        return RAT_EINVAL;
    if (self->uid != RAT_ROOT_UID && (uid != self->uid || gid != self->gid))
        return RAT_EPERM;
    if (self->uid == RAT_ROOT_UID) {
        self->ruid = self->suid = (uint32_t)uid;
        self->rgid = self->sgid = (uint32_t)gid;
    }
    self->uid = (uint32_t)uid;
    self->gid = (uint32_t)gid;
    return 0;
}

int64_t process_getids(struct process *self, uint64_t user_ids)
{
    if (!vmm_user_range_ok(user_ids, sizeof(struct rat_ids), 1))
        return RAT_EFAULT;
    struct rat_ids ids = { .ruid = self->ruid, .euid = self->uid, .suid = self->suid,
                           .rgid = self->rgid, .egid = self->gid, .sgid = self->sgid,
                           .secure = self->setid_started != 0 };
    memcpy((void *)user_ids, &ids, sizeof(ids));
    return 0;
}

/*
 * POSIX.1-1990's setuid and setgid, with saved IDs (_POSIX_SAVED_IDS),
 * and the later seteuid and setegid. "Appropriate privileges" is an
 * effective user ID of root, for the group calls too.
 *
 *   setuid(id)   root: real, effective and saved all become id (for
 *                good, unless id is root). Others: id must be their real
 *                or saved user ID, and only the effective one changes --
 *                so a set-user-ID program can drop its owner's rights and
 *                take them back.
 *   seteuid(id)  only the effective ID: root may pick any; others, their
 *                real or saved one.
 *   setgid, setegid: the same over the group IDs.
 */
int64_t process_setids(struct process *self, uint64_t op, uint64_t id)
{
    if (id >= RAT_NO_ID)
        return RAT_EINVAL;
    uint32_t v = (uint32_t)id;
    int privileged = self->uid == RAT_ROOT_UID;
    int group = op == RAT_SET_GID || op == RAT_SET_EGID;
    if (op < RAT_SET_UID || op > RAT_SET_EGID)
        return RAT_EINVAL;
    uint32_t *real = group ? &self->rgid : &self->ruid;
    uint32_t *eff = group ? &self->gid : &self->uid;
    uint32_t *saved = group ? &self->sgid : &self->suid;
    if (!privileged && v != *real && v != *saved)
        return RAT_EPERM;
    if (privileged && (op == RAT_SET_UID || op == RAT_SET_GID))
        *real = *saved = v;
    *eff = v;
    return 0;
}

int64_t process_setid_grant(struct process *self, uint64_t user_grant)
{
    if (self->uid != RAT_ROOT_UID)
        return RAT_EPERM;
    if (!vmm_user_range_ok(user_grant, sizeof(struct rat_setid_grant), 0))
        return RAT_EFAULT;
    struct rat_setid_grant g;
    memcpy(&g, (const void *)user_grant, sizeof(g));
    if (g.size == 0)
        return RAT_EINVAL;
    struct shm *s = shm_hold(self, g.shm);
    if (!s)
        return RAT_EINVAL;
    uint64_t flags = irq_save();
    struct process *p = process_find(g.pid);
    if (!p || p->state != PROCESS_RUNNING) {
        irq_restore(flags);
        shm_drop(s);
        return RAT_ENOPROC;
    }
    struct shm *old = p->setid_image;   /* one grant at a time: the newest */
    p->setid_image = s;
    p->setid_uid = g.uid;
    p->setid_gid = g.gid;
    p->setid_size = g.size;
    irq_restore(flags);
    if (old)
        shm_drop(old);
    return 0;
}

/* Does the grant cover this image: the whole granted file, mapped
   read-only from its start? (Not a slice of it: a set-ID file with
   another program inside would run that one with its owner's IDs.) */
static int grant_matches(struct process *self, uint64_t image, uint64_t size)
{
    return self->setid_image && size == self->setid_size &&
           shm_read_only_view(self, self->setid_image, image, size);
}

int process_may_signal(const struct process *self, const struct process *p)
{
    if (self->uid == RAT_ROOT_UID)
        return 1;
    return self->ruid == p->ruid || self->ruid == p->suid ||
           self->uid == p->ruid || self->uid == p->suid;
}

/*
 * watch(): tell `self` when `pid` ends. A process has PROCESS_MAX_WATCHERS
 * slots. Watching twice keeps one slot (one notice). A slot is taken
 * free, or else from a watcher that has ended (pids are never reused): a
 * long-lived service is watched by many short-lived programs, and their
 * slots must come back.
 */
int64_t process_watch(struct process *self, uint64_t pid)
{
    int users = 0;      /* watchers that are not root's */
    uint64_t flags = irq_save();
    struct process *target = process_find(pid);
    int64_t result = RAT_ENOPROC;
    int found = 0;

    if (target) {
        result = RAT_EFULL;
        // Is already in?
        for (int i=0; found == 0 && i < PROCESS_MAX_WATCHERS; i++) {
            if (self->pid == target->watchers[i]) {
                found = 1;
                result = 0;
            }
            struct process *w = target->watchers[i] ? process_find(target->watchers[i]) : NULL;
            if (w && w->uid != RAT_ROOT_UID)
                users++;
        }
        if (!found && self->uid != RAT_ROOT_UID && users >= PROCESS_USER_WATCHERS) {
            irq_restore(flags);
            return RAT_EFULL;
        }

        // Search for pid 0
        for (int i = 0; found == 0 && i < PROCESS_MAX_WATCHERS; i++) {
            if (target->watchers[i] == 0) {
                target->watchers[i] = self->pid;
                result = 0;
                found = 1;
            }
        }

        // Search for a pid that can no longer be found
        for (int i = 0; found == 0 && i < PROCESS_MAX_WATCHERS; i++) {
            struct process* watcher_process = process_find(target->watchers[i]);
            if (watcher_process == NULL) {
                target->watchers[i] = self->pid;
                result = 0;
                found = 1;
            }
        }
    }
    irq_restore(flags);
    return result;
}

/* ------------------------------------------------------------------------ */
/* spawn and wait from user space                                           */
/* ------------------------------------------------------------------------ */

/* Copy into a (not yet running) process's memory, page by page through its
   page tables: its address space is not the one loaded. */
static void write_child(struct process *p, uint64_t va, const void *src, uint64_t len)
{
    const uint8_t *s = src;
    while (len) {
        uint64_t in_page = PAGE_SIZE - (va & (PAGE_SIZE - 1));
        uint64_t chunk = len < in_page ? len : in_page;
        uint64_t phys = vmm_translate_in(p->pml4, va);
        if (phys == VMM_NOT_MAPPED)
            panic("process: argument area outside the stack");
        memcpy(phys_to_virt(phys), s, chunk);
        va += chunk;
        s += chunk;
        len -= chunk;
    }
}

/*
 * Put the command line and the environment on the child's stack, the way
 * main(argc, argv) expects it:
 *
 *   USER_STACK_TOP  ->  (end of stack)
 *                       "prog\0arg1\0HOME=/\0"    the strings
 *                       argv[0] argv[1] NULL envp[0] NULL
 *   initial_rsp     ->  (16-byte aligned; the stack grows down from here)
 *
 * `block` was checked by the caller: argc + envc strings, each 0-terminated.
 */
static void place_args(struct process *p, const char *block, uint64_t size, uint64_t argc,
                       uint64_t envc, uint64_t *ptrs)
{
    uint64_t strings = (USER_STACK_TOP - size) & ~(uint64_t)15;
    write_child(p, strings, block, size);

    uint64_t slots = argc + 1 + envc + 1;
    uint64_t off = 0, n = 0;
    for (uint64_t i = 0; i < argc + envc; i++) {
        if (i == argc)
            ptrs[n++] = 0;              /* argv ends, envp starts */
        ptrs[n++] = strings + off;
        while (block[off])
            off++;
        off++;                          /* past the 0 */
    }
    if (envc == 0)
        ptrs[n++] = 0;
    ptrs[n++] = 0;

    uint64_t argv_va = (strings - slots * sizeof(uint64_t)) & ~(uint64_t)15;
    write_child(p, argv_va, ptrs, slots * sizeof(uint64_t));

    p->initial_rsp = argv_va;
    p->arg0 = argc;
    p->arg1 = argv_va;
}

/* Copy and check a command line from user memory: exactly argc + envc
   0-terminated strings filling [user, user + size). Returns a kmalloc'd
   copy, or NULL. */
static char *copy_args(uint64_t user, uint64_t size, uint64_t argc, uint64_t envc)
{
    if (size == 0 || size > RAT_ARGS_MAX || argc == 0 || argc > RAT_ARGC_MAX ||
        envc > RAT_ENVC_MAX)
        return NULL;
    if (!vmm_user_range_ok(user, size, 0))
        return NULL;
    char *block = kmalloc(size);
    if (!block)
        return NULL;
    memcpy(block, (const void *)user, size);

    uint64_t zeros = 0;
    for (uint64_t i = 0; i < size; i++)
        zeros += block[i] == '\0';
    if (zeros != argc + envc || block[size - 1] != '\0') {
        kfree(block);
        return NULL;
    }
    return block;
}

/* A process name from user memory: a short 0-terminated string, checked
   byte by byte. 0, or -1 if empty, too long or not all readable. */
static int copy_name(uint64_t user, char name[16])
{
    for (size_t len = 0; len < 16; len++) {
        if (!vmm_user_range_ok(user + len, 1, 0))
            return -1;
        name[len] = *(const char *)(user + len);
        if (!name[len])
            return len ? 0 : -1;
    }
    return -1;
}

/* A program path from user memory (0: none, out stays ""). 0, or -1 if
   too long or not readable. */
static int copy_path(uint64_t user, char out[RAT_PROC_PATH_MAX])
{
    out[0] = 0;
    if (!user)
        return 0;
    for (size_t len = 0; len < RAT_PROC_PATH_MAX; len++) {
        if (!vmm_user_range_ok(user + len, 1, 0))
            return -1;
        out[len] = *(const char *)(user + len);
        if (!out[len])
            return 0;
    }
    out[0] = 0;
    return -1;
}

int64_t process_spawn_from_user(struct process *self, uint64_t user_spawn)
{
    /* keep[] is only there if the flags say so (rat/abi.h). */
    const uint64_t base = offsetof(struct rat_spawn, keep);
    if (!vmm_user_range_ok(user_spawn, base, 0))
        return RAT_EFAULT;
    struct rat_spawn s = { 0 };
    memcpy(&s, (const void *)user_spawn, base);
    if (s.flags & ~(uint64_t)(RAT_SPAWN_SUSPENDED | RAT_SPAWN_AS | RAT_SPAWN_KEEP))
        return RAT_EINVAL;
    if (s.flags & RAT_SPAWN_KEEP) {
        if (!vmm_user_range_ok(user_spawn + base, sizeof(s.keep), 0))
            return RAT_EFAULT;
        memcpy(s.keep, (const void *)(user_spawn + base), sizeof(s.keep));
    }
    if (s.flags & RAT_SPAWN_AS) {
        if (self->uid != RAT_ROOT_UID)
            return RAT_EPERM;
        if (s.uid > 0xFFFFFFFFu || s.gid > 0xFFFFFFFFu)
            return RAT_EINVAL;
    }

    /* The image is read straight from the caller's memory (CR3 is still
       the caller's): check all of it first. The ELF loader then checks
       the file's contents, as for any other program. */
    if (s.image_size == 0 || s.image_size > SPAWN_IMAGE_MAX)
        return RAT_EINVAL;
    if (!vmm_user_range_ok(s.image, s.image_size, 0))
        return RAT_EFAULT;

    char name[sizeof(self->name)];
    if (copy_name(s.name, name) < 0)
        return RAT_EINVAL;
    char path[RAT_PROC_PATH_MAX];
    if (copy_path(s.path, path) < 0)
        return RAT_EINVAL;

    int slot = -1;
    for (int i = 0; i < PROCESS_MAX_CHILDREN && slot < 0; i++)
        if (!self->children[i])
            slot = i;
    if (slot < 0)
        return RAT_EFULL;

    if (too_many(self))
        return RAT_EFULL;

    /* The command line, checked before anything is created. */
    char *args = NULL;
    uint64_t *ptrs = NULL;              /* room for argv and envp */
    if (s.args_size) {
        args = copy_args(s.args, s.args_size, s.argc, s.envc);
        if (!args)
            return RAT_EINVAL;
        ptrs = kmalloc((s.argc + s.envc + 2) * sizeof(uint64_t));
        if (!ptrs) {
            kfree(args);
            return RAT_ENOSPC;
        }
    }

    /* No rights are passed on: a child gets no ports, IRQs or memory
       grants. Only the kernel hands out hardware. */
    struct process *child = create_keeping(name, (const void *)s.image, s.image_size,
                                           s.arg0, s.arg1, self, s.keep);
    if (!child) {
        kfree(args);
        kfree(ptrs);
        return RAT_EINVAL;              /* not a valid program */
    }
    if (args) {
        place_args(child, args, s.args_size, s.argc, s.envc, ptrs);
        kfree(args);
        kfree(ptrs);
    }
    memcpy(child->path, path, sizeof(path));
    child->parent = self;
    child->pgid = self->pgid;
    child->sid = self->sid;
    signal_inherit(child, self);
    child->uid = self->uid;             /* a child acts for the same user... */
    child->gid = self->gid;
    child->ruid = self->ruid;
    child->rgid = self->rgid;
    child->suid = self->suid;
    child->sgid = self->sgid;
    if (s.flags & RAT_SPAWN_AS) {       /* ...unless root chose another */
        child->uid = child->ruid = child->suid = (uint32_t)s.uid;
        child->gid = child->rgid = child->sgid = (uint32_t)s.gid;
    } else if (grant_matches(self, s.image, s.image_size)) {
        /* A set-ID grant for this image (as for exec): the child, a new
           program, runs with the file's IDs. */
        child->setid_started = 1;
        if (self->setid_uid != RAT_NO_ID)
            child->uid = self->setid_uid;
        if (self->setid_gid != RAT_NO_ID)
            child->gid = self->setid_gid;
    }
    child->suid = child->uid;           /* a new program: saved = effective */
    child->sgid = child->gid;
    if (self->setid_image) {            /* a grant is for one exec or spawn */
        shm_drop(self->setid_image);
        self->setid_image = NULL;
    }
    self->children[slot] = child;
    if (s.flags & RAT_SPAWN_SUSPENDED)
        child->suspended = 1;           /* resume() starts it */
    else
        process_start(child);
    return (int64_t)child->pid;
}

/*
 * exec: the calling process runs another program (rat/abi.h, struct
 * rat_exec). Everything that can fail happens first, into a scratch
 * process `n` that only holds the new address space: the kept shared
 * memory, the program, its stack and command line. Until then the caller
 * is untouched, and a failure just returns. After it there is no way
 * back: the other threads end, the old address space goes, and the
 * calling thread drops into the new program -- this never returns.
 */
int64_t process_exec(struct process *self, uint64_t user_exec)
{
    if (self->is_driver)
        return RAT_EPERM;               /* its devices know the old memory */
    if (!vmm_user_range_ok(user_exec, sizeof(struct rat_exec), 0))
        return RAT_EFAULT;
    struct rat_exec e;
    memcpy(&e, (const void *)user_exec, sizeof(e));
    if (e.image_size == 0 || e.image_size > SPAWN_IMAGE_MAX)
        return RAT_EINVAL;
    if (!vmm_user_range_ok(e.image, e.image_size, 0))
        return RAT_EFAULT;
    char name[sizeof(self->name)];
    if (copy_name(e.name, name) < 0)
        return RAT_EINVAL;
    char path[RAT_PROC_PATH_MAX];
    if (copy_path(e.path, path) < 0)
        return RAT_EINVAL;
    char *args = copy_args(e.args, e.args_size, e.argc, e.envc);
    uint64_t *ptrs = args ? kmalloc((e.argc + e.envc + 2) * sizeof(uint64_t)) : NULL;
    struct process *n = ptrs ? kzalloc(sizeof(*n)) : NULL;
    if (!n) {
        kfree(args);
        kfree(ptrs);
        return args ? RAT_ENOSPC : RAT_EINVAL;
    }

    /* The new address space, in n. The image is read from the caller's
       memory: CR3 is still the caller's. */
    int64_t result = 0;
    n->pml4 = vmm_create_address_space();
    n->mmap_next = RAT_MMAP_BASE;
    n->initial_rsp = USER_STACK_TOP;
    if (!n->pml4)
        result = RAT_ENOSPC;
    for (int i = 0; i < RAT_EXEC_KEEP && result == 0; i++)
        if (e.keep[i])
            result = shm_exec_keep(self, n, e.keep[i]);
    if (result == 0) {
        const char *err = load_program(n, (const void *)e.image, e.image_size);
        if (err) {
            kprintf("exec: cannot load '%s': %s\n", name, err);
            result = RAT_EINVAL;
        }
    }
    if (result == 0)
        place_args(n, args, e.args_size, e.argc, e.envc, ptrs);
    kfree(args);
    kfree(ptrs);
    /* A set-ID grant applies if the image is the one the helper read: in
       a read-only mapping of the granted object (the caller cannot have
       changed a byte of it). Looked at now, while the mapping is there. */
    int setid = result == 0 && grant_matches(self, e.image, e.image_size);
    uint32_t setid_uid = setid ? self->setid_uid : RAT_NO_ID;
    uint32_t setid_gid = setid ? self->setid_gid : RAT_NO_ID;
    /* A grant is for one exec, used or not. Taken off now: while we wait for
       the other threads below, the helper may bring a grant for another
       file, and its IDs must not go to this image. */
    if (self->setid_image) {
        shm_drop(self->setid_image);
        self->setid_image = NULL;
    }
    if (result < 0) {
        shm_process_exit(n);            /* the kept objects lose a mapping */
        if (n->pml4)
            vmm_destroy_address_space(n->pml4);
        kfree(n);
        return result;
    }

    /* The point of no return. Interrupts stay off until the new program
       runs: nothing may see the process half changed. The other threads
       end first: none may still run the old program on another processor
       when its address space goes. If another thread is ending the
       process meanwhile, it wins: this one goes, the new program never
       runs. */
    if (!ending_begin()) {
        shm_process_exit(n);
        vmm_destroy_address_space(n->pml4);
        kfree(n);
        task_die();
    }
    irq_save();
    struct task *me = task_current();
    self->hold_reap = 1;
    task_end_others(self);              /* the scheduler reaps and frees them */
    task_current()->rt = 0;             /* another program: not urgent */
    ipc_process_exec(self, me);         /* the other threads' calls are over */
    self->live_threads = 1;

    shm_process_exit(self);             /* the old mappings, then the kept ones */
    memcpy(self->shm_maps, n->shm_maps, sizeof(self->shm_maps));
    area_free_all(self);
    uint64_t old = self->pml4;
    self->pml4 = n->pml4;
    vmm_switch_address_space(self->pml4);
    hvm_process_exit(self);
    vmm_destroy_address_space(old);     /* (a COW page another uses stays) */
    self->hold_reap = 0;
    ending_done();

    self->entry = n->entry;
    self->initial_rsp = n->initial_rsp;
    self->mmap_next = n->mmap_next;
    self->tls = n->tls;
    self->arg0 = n->arg0;
    self->arg1 = n->arg1;
    self->arg2 = n->arg2;
    self->arg3 = n->arg3;
    self->arg4 = n->arg4;
    self->arg5 = n->arg5;
    memset(self->name, 0, sizeof(self->name));
    memcpy(self->name, name, sizeof(self->name) - 1);
    memcpy(self->path, path, sizeof(self->path));
    kfree(n);

    /* POSIX: the saved IDs are the effective ones after exec, which a
       set-ID grant sets first. */
    if (setid_uid != RAT_NO_ID)
        self->uid = setid_uid;
    if (setid_gid != RAT_NO_ID)
        self->gid = setid_gid;
    self->suid = self->uid;
    self->sgid = self->gid;
    self->setid_started = setid;
    if (self->setid_image)              /* one that came meanwhile */
        shm_drop(self->setid_image);
    self->setid_image = NULL;

    signal_exec(self, me);
    task_set_fs_base(self->tls);        /* 0 for a dynamic program: ld.so sets it */
    fpu_init_state(me->fpu_state);      /* the old program's registers go too */
    fpu_restore(me->fpu_state);
    leave_kernel();
    enter_user_mode(self->entry, self->initial_rsp, self->arg0, self->arg1, self->arg2,
                    self->arg3, self->arg4, self->arg5);
}

/*
 * fork: a new process that is a copy of the calling one -- its memory
 * (shared copy-on-write: vmm_clone_address_space), its shared memory
 * mappings, the calling thread's registers (rax 0: fork returns 0 in the
 * child), FPU state, FS base and blocked signals, the signal actions, the
 * identity, the group and session. Not the other threads (POSIX: only the
 * caller goes on in the child), its pending signals, its mailbox, its name
 * as a server, its watchers, or a driver's hardware (drivers may not fork).
 *
 * The child is suspended: the C library first gives it its open files
 * (fs_grant, pty_grant: the handles live in the services), then resumes it.
 */
int64_t process_fork(struct process *self, const struct interrupt_frame *f)
{
    if (self->is_driver)
        return RAT_EPERM;
    if (too_many(self))
        return RAT_EFULL;
    int slot = -1;
    for (int i = 0; i < PROCESS_MAX_CHILDREN && slot < 0; i++)
        if (!self->children[i])
            slot = i;
    if (slot < 0)
        return RAT_EFULL;

    struct process *p = kzalloc(sizeof(*p));
    struct interrupt_frame *frame = p ? kmalloc(sizeof(*frame)) : NULL;
    uint8_t *fpu = frame ? fpu_state_alloc(&p->fork_fpu_raw) : NULL;
    if (!fpu) {
        kfree(frame);
        kfree(p);
        return RAT_ENOSPC;
    }

    /* The copy is made with interrupts off: no other thread of ours runs
       kernel code in between. One running in user mode on another
       processor can still write until the flush reaches it: the child may
       see such a write, as it may on any system with threads. */
    uint64_t flags = irq_save();
    p->pml4 = area_fork(self, p) ? 0 : vmm_clone_address_space(self->pml4);
    if (p->pml4)
        hvm_fork(self, p->pml4);
    if (p->pml4)
        vmm_flush_all(self->pml4);      /* our writable pages are read-only now */
    fpu_save(fpu);                      /* the registers are still the caller's */
    irq_restore(flags);
    if (!p->pml4) {
        area_free_all(p);
        fpu_state_free(p->fork_fpu_raw);
        kfree(frame);
        kfree(p);
        return RAT_ENOSPC;
    }

    struct task *me = task_current();
    *frame = *f;
    frame->rax = 0;                     /* fork() returns 0 in the child */
    p->fork_frame = frame;
    p->fork_fpu = fpu;

    p->pid = next_pid++;
    memcpy(p->name, self->name, sizeof(p->name));
    memcpy(p->path, self->path, sizeof(p->path));
    p->state = PROCESS_RUNNING;
    p->mmap_next = self->mmap_next;
    p->tls = me->fs_base;
    p->uid = self->uid;
    p->gid = self->gid;
    p->ruid = self->ruid;
    p->rgid = self->rgid;
    p->suid = self->suid;
    p->sgid = self->sgid;               /* (a set-ID grant is not inherited) */
    p->setid_started = self->setid_started;
    p->parent = self;
    p->pgid = self->pgid;
    p->sid = self->sid;
    memcpy(p->sig_act, self->sig_act, sizeof(p->sig_act));
    p->sig_initial_mask = me->sig_blocked;
    p->sig_initial_alt_sp = me->sig_alt_sp;
    p->sig_initial_alt_size = me->sig_alt_size;
    shm_fork(self, p);
    p->suspended = 1;                   /* resume() starts it */

    flags = irq_save();
    p->next_in_table = process_table;
    process_table = p;
    self->children[slot] = p;
    irq_restore(flags);
    return (int64_t)p->pid;
}

int64_t process_resume(struct process *self, uint64_t pid)
{
    uint64_t flags = irq_save();
    int64_t result = RAT_ENOPROC;
    for (int i = 0; i < PROCESS_MAX_CHILDREN; i++) {
        struct process *c = self->children[i];
        if (c && c->pid == pid) {
            result = RAT_EINVAL;        /* ours, but already running */
            if (c->suspended) {
                c->suspended = 0;
                process_start(c);
                result = 0;
            }
        }
    }
    irq_restore(flags);
    return result;
}

/* The parent will not wait for this child (it started an app and moved on:
   the desktop, the file manager, a login session). Without this the child,
   once ended, would sit in one of the parent's PROCESS_MAX_CHILDREN slots
   until a wait() that never comes -- and after 64 launches the parent could
   start nothing more. Detached, the slot is free now and the process frees
   itself when it ends (or now, if it already has). */
int64_t process_detach_child(struct process *self, uint64_t pid)
{
    uint64_t flags = irq_save();
    int64_t result = RAT_ENOPROC;
    for (int i = 0; i < PROCESS_MAX_CHILDREN; i++) {
        struct process *c = self->children[i];
        if (c && c->pid == pid) {
            if (c->suspended) {         /* nobody could start it any more */
                result = RAT_EINVAL;
                break;
            }
            self->children[i] = NULL;
            c->parent = NULL;
            detach_locked(c);
            result = 0;
            break;
        }
    }
    irq_restore(flags);
    return result;
}

/* Wait for one child (pid), or for whichever ends first (pid 0: a shell
   collecting its background jobs). RAT_WAIT_NOHANG: never wait, say
   RAT_EAGAIN instead. A child is taken out of the table only once it is
   over, so asking again later finds it. RAT_WAIT_STATUS: the POSIX wait
   status instead of the exit code; RAT_WAIT_UNTRACED / CONTINUED: also a
   child that stopped or was continued (it stays in the table). A signal
   with a handler cuts the wait short: RAT_EINTR -- unless it came with a
   child's end (SIGCHLD): then that is the answer, and the handler runs on
   the way out. */
int64_t process_wait_child(struct process *self, uint64_t which, uint64_t flags)
{
    int posix = (flags & RAT_WAIT_STATUS) != 0;
    int group = (flags & RAT_WAIT_PGROUP) != 0;
    uint64_t pgid = group ? (which ? which : self->pgid) : 0;
    uint64_t pid = group ? 0 : which;   /* one child: the short answer */
    int interrupted = 0;
    for (;;) {
        int found = 0, ending = 0;
        for (int i = 0; i < PROCESS_MAX_CHILDREN; i++) {
            struct process *c = self->children[i];
            if (!c || (pid && c->pid != pid) || (group && c->pgid != pgid))
                continue;
            found = 1;
            if (pid && !(flags & RAT_WAIT_NOHANG)) {
                /* One child, waiting. It stays in the table until it is
                   a zombie (below): then it is taken out and freed in one
                   step, so a teardown or resume of ours always finds it.
                   A child waiting for sys_resume would never end. Exit
                   codes are cut to 0..255, as in Unix, so they never look
                   like one of the negative error codes. */
                struct process * child =self->children[i];
                if (child->suspended)
                    return RAT_EINVAL;
            }
            if (c->state == PROCESS_ZOMBIE) {
                self->children[i] = NULL;
                uint64_t cpid = c->pid;
                uint64_t status = signal_wait_status(c);
                int64_t code = (int64_t)(process_wait(c) & 0xFF);
                if (posix)
                    return pid ? (int64_t)status : (int64_t)(cpid << 16 | status);
                return pid ? code : (int64_t)(cpid << 8 | (uint64_t)code);
            }
            /* It has ended (its SIGCHLD is sent), and the scheduler has yet
               to free its threads: a moment, and not "still running". */
            if (c->ended) {
                ending = 1;
                continue;
            }
            /* A stop or a continue, reported once each (POSIX status only). */
            uint64_t report = 0;
            uint64_t irq = irq_save();
            if (posix && c->wait_report == 1 && c->stopped && (flags & RAT_WAIT_UNTRACED))
                report = 0x7f | (uint64_t)c->stop_sig << 8;
            else if (posix && c->wait_report == 2 && (flags & RAT_WAIT_CONTINUED))
                report = 0xffff;
            if (report)
                c->wait_report = 0;
            irq_restore(irq);
            if (report)
                return pid ? (int64_t)report : (int64_t)(c->pid << 16 | report);
        }
        if (!found)
            return RAT_ENOPROC;         /* no such child of ours */
        if (ending) {
            task_sleep_ms(1);
            continue;
        }
        if (flags & RAT_WAIT_NOHANG)
            return RAT_EAGAIN;
        if (interrupted)
            return RAT_EINTR;
        uint64_t irq = irq_save();
        int pending = signal_deliverable(task_current());
        irq_restore(irq);
        if (pending || task_sleep_interruptible(10))
            interrupted = 1;            /* a signal: look once more, it may be a child's */
    }
}

struct process *process_current(void)
{
    return task_current()->process;
}

int process_grow_stack(uint64_t addr)
{
    uint64_t lowest = USER_STACK_TOP - USER_STACK_MAX + PAGE_SIZE;   /* above the guard */
    if (addr < lowest || addr >= USER_STACK_TOP)
        return 0;
    struct process *p = process_current();
    if (!p)
        return 0;
    uint64_t page = addr & ~(uint64_t)(PAGE_SIZE - 1);
    uint64_t flags = irq_save();
    int done = 0;
    /* Not there yet? (Else: a real fault.) A page made unreadable is there:
       mapping over it would lose its frame. */
    if (!(vmm_entry_in(p->pml4, page) & PTE_PRESENT)) {
        uint64_t phys = pmm_alloc_page();
        if (phys) {
            memset(phys_to_virt(phys), 0, PAGE_SIZE);
            /* A page that was not present cannot be in the TLB: no flush. */
            if (vmm_map_page_in(p->pml4, page, phys, PTE_USER | PTE_WRITABLE | PTE_NX) == 0)
                done = 1;
            else
                pmm_free_page(phys);    /* (the fault then ends the process) */
        }
    }
    irq_restore(flags);
    return done;
}

/* ---- Process groups and sessions (SYS_PROCCTL) -------------------------- */

static int group_exists(uint64_t pgid, uint64_t sid)
{
    for (struct process *p = process_table; p; p = p->next_in_table)
        if (p->pgid == pgid && p->sid == sid && p->state == PROCESS_RUNNING)
            return 1;
    return 0;
}

/* A group whose processes have all ended but some are children of ours
   not yet waited for (a pipeline's first command that was quick): it
   may still be joined, as on Unix, where the zombie keeps it. */
static int child_group(struct process *self, uint64_t pgid)
{
    for (int i = 0; i < PROCESS_MAX_CHILDREN; i++)
        if (self->children[i] && self->children[i]->pgid == pgid && self->children[i]->sid == self->sid)
            return 1;
    return 0;
}

/* us (pid 0), or one of our children; NULL if neither. */
static struct process *self_or_child(struct process *self, uint64_t pid)
{
    if (!pid || pid == self->pid)
        return self;
    for (int i = 0; i < PROCESS_MAX_CHILDREN; i++)
        if (self->children[i] && self->children[i]->pid == pid)
            return self->children[i];
    return NULL;
}

static int64_t set_session(struct process *p)
{
    if (p->pgid == p->pid || group_exists(p->pid, p->sid))
        return RAT_EPERM;               /* it leads a group already */
    p->sid = p->pgid = p->pid;
    return (int64_t)p->sid;
}

/* RAT_PROC_GETPATH: copied out under irq_save, written to the caller
   after (user memory may fault in). */
static int64_t get_path(struct process *self, uint64_t pid, uint64_t user)
{
    if (!vmm_user_range_ok(user, RAT_PROC_PATH_MAX, 1))
        return RAT_EFAULT;
    char path[RAT_PROC_PATH_MAX];
    uint64_t flags = irq_save();
    struct process *p = pid ? process_find(pid) : self;
    int64_t r = !p ? RAT_ENOPROC
              : p->uid != self->uid && self->uid != RAT_ROOT_UID ? RAT_EPERM : 0;
    if (!r)
        memcpy(path, p->path, sizeof(path));
    irq_restore(flags);
    if (r)
        return r;
    path[RAT_PROC_PATH_MAX - 1] = 0;
    memcpy((void *)user, path, sizeof(path));
    int64_t len = 0;
    while (path[len])
        len++;
    return len;
}

int64_t process_ctl(struct process *self, uint64_t op, uint64_t pid, uint64_t arg)
{
    if (op == RAT_PROC_GETPATH)
        return get_path(self, pid, arg);
    uint64_t flags = irq_save();
    int64_t r;
    struct process *p;
    switch (op) {
    case RAT_PROC_GETPGID:
    case RAT_PROC_GETSID:
        p = pid ? process_find(pid) : self;
        r = !p ? RAT_ENOPROC : op == RAT_PROC_GETPGID ? (int64_t)p->pgid : (int64_t)p->sid;
        break;
    case RAT_PROC_GETPPID:
        r = self->parent ? (int64_t)self->parent->pid : self->pid == 1 ? 0 : 1;
        break;
    case RAT_PROC_SETPGID:
        p = self_or_child(self, pid);
        if (!p) {
            r = RAT_ENOPROC;
        } else if (p->sid != self->sid || p->sid == p->pid) {
            r = RAT_EPERM;              /* another session, or its leader */
        } else {
            uint64_t pgid = arg ? arg : p->pid;
            if (pgid != p->pid && !group_exists(pgid, self->sid) && !child_group(self, pgid)) {
                r = RAT_EPERM;          /* no such group in our session */
            } else {
                p->pgid = pgid;
                r = 0;
            }
        }
        break;
    case RAT_PROC_SETSID:
        p = self_or_child(self, pid);
        r = !p ? RAT_ENOPROC : (p != self && !p->suspended) ? RAT_EPERM : set_session(p);
        break;
    case RAT_PROC_JOIN: {
        struct process *to = process_find(arg);
        p = self_or_child(self, pid);
        if (!p || p == self || !to || to->state != PROCESS_RUNNING) {
            r = RAT_ENOPROC;
        } else if (self->uid != RAT_ROOT_UID || !p->suspended) {
            r = RAT_EPERM;
        } else {
            p->sid = to->sid;
            p->pgid = to->pgid;
            p->joined = to->pid;
            r = 0;
        }
        break;
    }
    case RAT_PROC_JOINED:
        p = process_find(pid);
        r = p && p->suspended && p->joined ? (int64_t)p->joined : RAT_ENOENT;
        break;
    case RAT_PROC_INSESSION:
        r = group_exists(pid, arg) ? 0 : RAT_ENOENT;
        break;
    case RAT_PROC_SIGDEFAULT:
    case RAT_PROC_SIGMASK:
        p = self_or_child(self, pid);
        if (!p || p == self) {
            r = RAT_ENOPROC;
        } else if (!p->suspended) {
            r = RAT_EPERM;              /* only before it runs */
        } else {
            arg &= ~(RAT_SIGBIT(RAT_SIGKILL) | RAT_SIGBIT(RAT_SIGSTOP));
            arg &= RAT_SIGBIT(RAT_NSIG) - 1;    /* signals 1..RAT_NSIG-1 only */
            if (op == RAT_PROC_SIGMASK) {
                p->sig_initial_mask = arg;
            } else {
                for (int s = 1; s < RAT_NSIG; s++)
                    if (arg & RAT_SIGBIT(s))
                        p->sig_act[s] = (struct rat_sigaction){ 0 };
            }
            r = 0;
        }
        break;
    default:
        r = RAT_EINVAL;
    }
    irq_restore(flags);
    return r;
}
