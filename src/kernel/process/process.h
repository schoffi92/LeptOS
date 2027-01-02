#pragma once

#include <stddef.h>
#include <stdint.h>
#include "ipc.h"
#include "driver.h"
#include "shm.h"
#include "waitq.h"
#include <rat/signal.h>

/* A user program: its own address space plus the tasks (threads) that run
   it -- one at the start, more with SYS_THREAD_CREATE. */

/* The user stack, below the 128 TiB mark where the lower half ends. The
   program itself goes wherever its ELF file says (0x400000 by user.ld). */
#define USER_STACK_TOP   ((uint64_t)0x7FFFFFFFF000)
#define USER_STACK_PAGES 4              /* mapped at the start */
/* The stack may grow to USER_STACK_MAX: a touch below the mapped part, in
   this region, maps a fresh zeroed page (process_grow_stack) instead of
   killing the program. Its lowest page is never mapped: the guard. */
#define USER_STACK_MAX   ((uint64_t)8 << 20)

/* Exit code reported when the kernel kills a program for an exception. */
#define EXIT_KILLED_BASE 128            /* 128 + exception vector */

enum process_state {
    PROCESS_RUNNING,
    PROCESS_EXITING,    /* called exit, its task is not freed yet */
    PROCESS_ZOMBIE,     /* task and address space freed; exit code waits */
};

struct task;

#define PROCESS_MAX_CHILDREN 64     /* init keeps its services as children: 16 ran out */
#define PROCESS_MAX_THREADS  64
#define PROCESS_MAX_WATCHERS 24
#define PROCESS_USER_WATCHERS 8     /* of them for programs that are not root's:
                                       the rest is the system services' */
#define PROCESS_MAX_PER_USER 256    /* not root's */
#define SPAWN_IMAGE_MAX ((uint64_t)256 << 20)  /* 256 MiB: clang is 94, CMake and Node over 30 */

struct interrupt_frame;

struct process {
    uint64_t pid;
    char name[16];
    char path[RAT_PROC_PATH_MAX];       /* the program file spawn/exec named ("" none) */
    uint64_t pml4;                      /* address space (value for CR3) */
    uint64_t entry;                     /* first instruction (from the ELF file) */
    uint64_t initial_rsp;               /* stack pointer at entry (below any argv) */
    uint64_t mmap_next;                 /* where mmap(0, ...) puts the next region */
    struct task *threads;               /* its tasks, by next_in_process: until
                                           the scheduler frees them */
    int live_threads;                   /* of those, not ended */
    int hold_reap;                      /* its dead threads stay until the one
                                           ending them is done (task_end_others) */
    int started;                        /* process_start ran */
    volatile enum process_state state;
    uint64_t exit_code;
    uint64_t arg0, arg1;                /* handed to the program in rdi, rsi */
    uint64_t arg2, arg3;                /* rdx, rcx: for a dynamically linked
                                           program, its entry and _DYNAMIC
                                           (ld.so starts first); else 0 */
    uint64_t arg4, arg5;                /* r8, r9: and its program headers
                                           (address, count) */
    uint64_t tls;                       /* a static program's main thread:
                                           its FS base (0: no thread-locals) */
    struct mailbox mailbox;             /* messages waiting for this process */
    struct ipc_server server;           /* as a server (a client's call is
                                           its thread's: struct task) */
    struct io_port_range io_ranges[DRIVER_MAX_PORT_RANGES];  /* drivers only */
    int io_range_count;
    int is_driver;                      /* kernel granted it hardware: may DMA */
    struct driver_pci pci[DRIVER_MAX_PCI];  /* its PCI devices (drivers only) */
    int pci_count;
    struct shm_mapping shm_maps[PROCESS_MAX_SHM_MAPS];       /* shared memory */
    struct vm_area *areas;              /* reserved address space (vmarea.c) */
    int area_count;
    struct hvm *hvm;                    /* its virtual machine (hvm.c), or NULL */
    uint64_t hvm_grant, hvm_grant_all;  /* it may make one (0: no), of at most
                                           so many pages, and all guests */
    uint64_t watchers[PROCESS_MAX_WATCHERS];  /* pids to tell when we end */

    /* Who this process acts for: the effective IDs, which every check
       uses. Boot programs are root (0); a child starts as its parent;
       only root may change them freely (SYS_SETCRED, SYS_SETIDS).
       Servers learn them with every call (accept), from the kernel. */
    uint32_t uid, gid;
    uint32_t ruid, rgid;                /* real: who started it */
    uint32_t suid, sgid;                /* saved: a set-user-ID program's
                                           own, to return to (setuid) */
    /* A set-ID grant for the next exec (SYS_SETID_GRANT): the image's
       shared memory object (held), and the IDs it gives. */
    struct shm *setid_image;
    uint32_t setid_uid, setid_gid;
    uint64_t setid_size;                /* the image: exactly this long */
    int setid_started;                  /* started set-ID (rat_ids.secure) */
    int suspended;                      /* spawned, not started yet */
    uint64_t joined;                    /* RAT_PROC_JOIN: whose session and group it took */

    /* A forked child not started yet (process_fork): it begins where its
       parent's fork() call returns, with the parent's registers (rax 0)
       and FPU state, saved here until process_start. */
    struct interrupt_frame *fork_frame;
    uint8_t *fork_fpu;
    void *fork_fpu_raw;
    uint64_t cpu_ticks;                 /* timer ticks that found it running */
    struct process *next_in_table;      /* list of live processes */

    /* Family: a process started with spawn() is the child of its starter,
       which may wait() for it. Without anyone to wait (the parent exited,
       or the process was detached), it is freed as soon as it ends. */
    struct process *parent;             /* NULL: started by the kernel */
    uint64_t pgid, sid;                 /* its process group and session
                                           (SYS_PROCCTL): a spawned child's
                                           are its parent's */
    struct process *children[PROCESS_MAX_CHILDREN];
    int detached;

    /* Signals (signal.c, rat/signal.h). */
    struct rat_sigaction sig_act[RAT_NSIG];
    uint64_t sig_pending;               /* sent to the process, not yet taken */
    struct rat_siginfo sig_info[RAT_NSIG];  /* the last of each sent */
    uint64_t sig_initial_mask;          /* the main thread's blocked set */
    uint64_t sig_initial_alt_sp, sig_initial_alt_size;  /* and its alternate stack (fork) */
    int stopped;                        /* by SIGSTOP and friends: its threads
                                           wait in stop_wq at the next return
                                           to user mode */
    int stop_sig;
    int ended;                          /* its teardown is done and its parent
                                           told; its threads are still to be freed */
    int wait_report;                    /* for the parent's wait: 1 stopped,
                                           2 continued, 0 nothing new */
    struct waitq stop_wq;
    uint32_t term_sig;                  /* the signal that ended it, or 0 */
};

/* The live process with this pid, or NULL. Call with interrupts off: the
   process may otherwise exit while the caller uses it. */
struct process *process_find(uint64_t pid);
/* A live thread of any process, by its thread id (a main thread's is the
   pid). */
struct task *process_find_thread(uint64_t tid);

/* SYS_PROCCTL: process groups, sessions, the parent (RAT_PROC_*). */
int64_t process_ctl(struct process *self, uint64_t op, uint64_t pid, uint64_t arg);

/* Call fn for every live process (interrupts must be off). */
void process_for_each(void (*fn)(struct process *p, void *ctx), void *ctx);

/* Create a process from an ELF executable image, but do not run it yet:
   the caller can grant it rights first (driver_grant_*). Returns NULL (and
   prints why) if the file is not a valid LeptOS program. */
struct process *process_create(const char *name, const void *image, size_t size,
                               uint64_t arg0, uint64_t arg1);

/* Let a created process run. */
void process_start(struct process *p);

/* process_create + process_start. */
struct process *process_spawn(const char *name, const void *image, size_t size,
                              uint64_t arg0, uint64_t arg1);

/* Wait until the process has ended, free it, and return its exit code. */
uint64_t process_wait(struct process *p);

/* Nobody will wait for p: free it by itself when it ends. */
void process_detach(struct process *p);

/* SYS_FORK: a copy of the caller (f: its system call frame), sharing its
   memory copy-on-write, suspended until resume(). Only the calling thread
   is copied. -> the child's pid. */
int64_t process_fork(struct process *self, const struct interrupt_frame *f);

/* SYS_EXEC: the caller runs another program (struct rat_exec). Returns
   only on failure, with nothing changed. */
int64_t process_exec(struct process *self, uint64_t user_exec);

/* System call resume: start a suspended child. */
int64_t process_resume(struct process *self, uint64_t pid);

/* System calls getcred and setcred. */
int64_t process_getcred(struct process *self);
int64_t process_setcred(struct process *self, uint64_t uid, uint64_t gid);
int64_t process_getids(struct process *self, uint64_t user_ids);
int64_t process_setids(struct process *self, uint64_t op, uint64_t id);
int64_t process_setid_grant(struct process *self, uint64_t user_grant);
/* May `self` send a signal to p? (Root, or a real or effective user ID of
   self is p's real or saved one.) */
int process_may_signal(const struct process *self, const struct process *p);

/* End a process that was created but never started (process_create
   without process_start: a driver whose grants failed, a suspended child
   whose parent died) and free it. */
void process_discard(struct process *p);

/* System call watch: tell `self` (RAT_MSG_EXITED) when process `pid` ends. */
int64_t process_watch(struct process *self, uint64_t pid);
int64_t process_kill(struct process *self, uint64_t pid);
/* End another process (or this one) with exit code `code`; its teardown
   runs in the caller's context (signal.c, for a signal that ends it). */
int64_t process_end(struct process *target, uint64_t code);
int64_t process_detach_child(struct process *self, uint64_t pid);

/* System calls spawn and wait (user pointers are checked here). */
int64_t process_spawn_from_user(struct process *self, uint64_t user_spawn);
int64_t process_wait_child(struct process *self, uint64_t pid, uint64_t flags);

/* System calls mmap and munmap: anonymous memory (process/usermem.c). */
int64_t usermem_mmap(struct process *self, uint64_t addr, uint64_t len);
/* The task ended in the middle of it: the pages it had ready. */
void usermem_free_zeroed(struct task *t);
int64_t usermem_mprotect(struct process *self, uint64_t addr, uint64_t len, uint64_t prot);
int64_t usermem_munmap(struct process *self, uint64_t addr, uint64_t len);
/* mprotect that also takes 0, no access; [addr, addr + len) is checked. */
int64_t usermem_protect(struct process *self, uint64_t addr, uint64_t len, uint64_t prot);
/* Page aligned, and inside the program's half? */
int usermem_range_ok(uint64_t addr, uint64_t size);
/* Unmap what is mapped in [start, end) and free the pages p owns. */
void usermem_unmap_pages(struct process *p, uint64_t start, uint64_t end);
int64_t usermem_dma_alloc(struct process *self, uint64_t user_result);
/* Where the kernel puts `size` bytes it picks the address for (mmap(0),
   shared memory, DMA, TLS): a free run from mmap_next on, followed by a free
   guard page. RAT_ENOSPC if there is none below the stack's area. The
   caller sets mmap_next past it (size + a page) once it has mapped it. */
int64_t usermem_find_range(struct process *p, uint64_t size);

/* End the calling process (from a system call or an exception handler). */
__attribute__((noreturn)) void process_exit(uint64_t exit_code);

struct process *process_current(void);

/* `addr` is in the running process's stack region but not mapped: map a
   zeroed page there. 1 if it did; 0 if `addr` is not a place the stack
   may grow to (or no memory is left) -- then it is a real fault. */
int process_grow_stack(uint64_t addr);

/* Scheduler hook: thread t of process p is being freed. The last one
   frees the address space. */
void process_thread_reaped(struct process *p, struct task *t);

/* System calls thread_create and thread_exit. */
int64_t process_thread_create(struct process *self, uint64_t entry, uint64_t stack_top,
                              uint64_t arg, uint64_t tls);
/* done: 0, or a user address the kernel sets to 1 (and wakes its futex
   sleepers) once the thread is off its user stack, for pthread_join. */
__attribute__((noreturn)) void process_thread_exit(uint64_t exit_code, uint64_t done);

/* System calls futex_wait and futex_wake (process/futex.c). */
int64_t futex_wait(struct process *self, uint64_t addr, uint64_t expected, uint64_t timeout_ms);
int64_t futex_wake(struct process *self, uint64_t addr, uint64_t count);

/* Defined in asm/usermode.asm */
__attribute__((noreturn)) void enter_user_mode(uint64_t rip, uint64_t rsp,
                                               uint64_t arg0, uint64_t arg1,
                                               uint64_t arg2, uint64_t arg3,
                                               uint64_t arg4, uint64_t arg5);
