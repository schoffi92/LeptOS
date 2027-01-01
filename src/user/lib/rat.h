#pragma once

/* LeptOS user-space library: system calls and a few basics.
   (A real C library, newlib, comes later.) */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <rat/abi.h>
#include <rat/cpuinfo.h>
#include <rat/hvm.h>
#include <rat/virt.h>
#include <rat/signal.h>

#ifdef RAT_SIM
/* Built for the LeptOS simulator (src/sim, docs/simulator.md): a host
   program, whose system calls go to the simulator's kernel (simkernel)
   through libratsim. Everything below them is the same code. */
int64_t rat_sim_syscall(uint64_t number, uint64_t arg0, uint64_t arg1, uint64_t arg2,
                        uint64_t arg3);

static inline int64_t syscall2(uint64_t number, uint64_t arg0, uint64_t arg1)
{
    return rat_sim_syscall(number, arg0, arg1, 0, 0);
}

static inline int64_t syscall3(uint64_t number, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    return rat_sim_syscall(number, arg0, arg1, arg2, 0);
}
#else
/* System call: rax = number, rdi/rsi = arguments, int 0x80, result in rax.
   The kernel saves and restores every other register. */
static inline int64_t syscall2(uint64_t number, uint64_t arg0, uint64_t arg1)
{
    int64_t result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "D"(arg0), "S"(arg1)
                     : "memory");
    return result;
}

/* The same with a third argument, in rdx. */
static inline int64_t syscall3(uint64_t number, uint64_t arg0, uint64_t arg1, uint64_t arg2)
{
    int64_t result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "D"(arg0), "S"(arg1), "d"(arg2)
                     : "memory");
    return result;
}
#endif

static inline int64_t sys_write(const char *buffer, size_t length)
{
    return syscall2(SYS_WRITE, (uint64_t)buffer, length);
}

__attribute__((noreturn)) static inline void sys_exit(int code)
{
    syscall2(SYS_EXIT, (uint64_t)code, 0);
    for (;;)
        ;
}

static inline int64_t sys_getpid(void)
{
    return syscall2(SYS_GETPID, 0, 0);
}

static inline int64_t sys_sleep(uint64_t milliseconds)
{
    return syscall2(SYS_SLEEP, milliseconds, 0);
}

/* Messages: send never waits; receive waits until a message arrives and
   returns the sender's pid. */
static inline int64_t sys_send(uint64_t pid, const struct rat_message *message)
{
    return syscall2(SYS_SEND, pid, (uint64_t)message);
}

static inline int64_t sys_receive(struct rat_message *message)
{
    return syscall2(SYS_RECEIVE, (uint64_t)message, 0);
}

/* Like sys_receive, but gives up after timeout_ms: RAT_ETIMEOUT. */
static inline int64_t sys_receive_timeout(struct rat_message *message, uint64_t timeout_ms)
{
    return syscall2(SYS_RECEIVE, (uint64_t)message, timeout_ms ? timeout_ms : 1);
}

/* A message if one is waiting, else RAT_ETIMEOUT at once. */
static inline int64_t sys_receive_poll(struct rat_message *message)
{
    return syscall2(SYS_RECEIVE, (uint64_t)message, RAT_RECEIVE_POLL);
}

static inline int64_t sys_register(const char *name)
{
    return syscall2(SYS_REGISTER, (uint64_t)name, 0);
}

static inline int64_t sys_lookup(const char *name)
{
    return syscall2(SYS_LOOKUP, (uint64_t)name, 0);
}

/* Read part of the kernel log; see struct rat_klog_read. Returns the number
   of bytes copied (0 = nothing new yet). */
static inline int64_t sys_klog_read(struct rat_klog_read *request)
{
    return syscall2(SYS_KLOG_READ, (uint64_t)request, 0);
}

/* A boot module's name and size, and bytes of it; see struct
   rat_boot_module. Returns the bytes copied; root only. */
static inline int64_t sys_boot_module(struct rat_boot_module *request)
{
    return syscall2(SYS_BOOT_MODULE, (uint64_t)request, 0);
}

/* The kernel's crash record (RAT_CRASH_READ, _FORGET, _PANIC); root only. */
static inline int64_t sys_crash(uint64_t op, void *buffer, uint64_t length)
{
    return syscall3(SYS_CRASH, op, (uint64_t)buffer, length);
}

/* Start the ELF program in image[0..size) as a child process; returns its
   pid. The child gets no special rights. */
static inline int64_t sys_spawn(const void *image, size_t size, const char *name,
                                uint64_t arg0, uint64_t arg1)
{
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = size, .name = (uint64_t)name,
        .arg0 = arg0, .arg1 = arg1,
    };
    return syscall2(SYS_SPAWN, (uint64_t)&s, 0);
}

/* spawn with a command line: `argc` 0-terminated strings in args[0..size).
   The child's main gets (argc, argv). */
static inline int64_t sys_spawn_args(const void *image, size_t size, const char *name,
                                     const char *args, size_t args_size, uint64_t argc)
{
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = size, .name = (uint64_t)name,
        .args = (uint64_t)args, .args_size = args_size, .argc = argc,
    };
    return syscall2(SYS_SPAWN, (uint64_t)&s, 0);
}

/* The same, with an environment: `envc` more strings after the argc
   arguments in the block (see struct rat_spawn). */
static inline int64_t sys_spawn_env(const void *image, size_t size, const char *name,
                                    const char *block, size_t block_size, uint64_t argc,
                                    uint64_t envc, uint64_t flags)
{
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = size, .name = (uint64_t)name,
        .args = (uint64_t)block, .args_size = block_size, .argc = argc, .envc = envc,
        .flags = flags,
    };
    return syscall2(SYS_SPAWN, (uint64_t)&s, 0);
}

/* spawn with everything spelled out (struct rat_spawn), e.g. RAT_SPAWN_AS. */
static inline int64_t sys_spawn_full(const struct rat_spawn *s)
{
    return syscall2(SYS_SPAWN, (uint64_t)s, 0);
}

/* Start a child spawned with RAT_SPAWN_SUSPENDED. */
static inline int64_t sys_resume(uint64_t pid)
{
    return syscall2(SYS_RESUME, pid, 0);
}

/* The live process list and a few system totals; see struct rat_procstat.
   Set .buffer and .max before calling; returns the number written. */
static inline int64_t sys_procstat(struct rat_procstat *request)
{
    return syscall2(SYS_PROCSTAT, (uint64_t)request, 0);
}

/* The parent of process `pid` (0: none); RAT_ENOPROC if there is none. */
static inline int64_t sys_parent(uint64_t pid)
{
    return syscall2(SYS_PARENT, pid, 0);
}

/* Bring the machine down: RAT_POWER_REBOOT / _OFF / _HALT. Root only; it does
   not return on success. Unprivileged programs ask the powerd service instead. */
static inline int64_t sys_power(uint64_t action)
{
    return syscall2(SYS_POWER, action, 0);
}

/* End a process: one of your own (same uid), or any if you are root. */
static inline int64_t sys_kill(uint64_t pid)
{
    return syscall2(SYS_KILL, pid, 0);
}

/* Signals (rat/signal.h, docs/signals.md). A handler needs a restorer:
   code that calls SYS_SIGRETURN (the C library has one; RAT_SIGRESTORER
   below makes one in a native program). */
static inline int64_t sys_sigaction(uint64_t sig, const struct rat_sigaction *act,
                                    struct rat_sigaction *old)
{
    return syscall3(SYS_SIGACTION, sig, (uint64_t)act, (uint64_t)old);
}

static inline int64_t sys_sigprocmask(uint64_t how, uint64_t set)
{
    return syscall2(SYS_SIGPROCMASK, how, set);
}

static inline int64_t sys_sigpending(void)
{
    return syscall2(SYS_SIGPENDING, 0, 0);
}

static inline int64_t sys_sigsuspend(uint64_t set)
{
    return syscall2(SYS_SIGSUSPEND, set, 0);
}

static inline int64_t sys_sigsend(uint64_t pid, uint64_t sig)
{
    return syscall2(SYS_SIGSEND, pid, sig);
}

/* sigwait: one of set, taken (rat/abi.h SYS_SIGWAIT). */
static inline int64_t sys_sigwait(uint64_t set, void *info, uint64_t timeout_ms)
{
    return syscall3(SYS_SIGWAIT, set, (uint64_t)(uintptr_t)info, timeout_ms);
}

/* Process groups, sessions, the parent (RAT_PROC_* in rat/abi.h). */
/* A copy of this process, suspended until sys_resume: the child's pid
   here, 0 in the child (SYS_FORK; the C library's fork() does the rest). */
static inline int64_t sys_fork(void)
{
    return syscall2(SYS_FORK, 0, 0);
}

/* Returns only on failure. */
static inline int64_t sys_exec(const struct rat_exec *e)
{
    return syscall2(SYS_EXEC, (uint64_t)e, 0);
}

static inline int64_t sys_procctl(uint64_t op, uint64_t pid, uint64_t arg)
{
    return syscall3(SYS_PROCCTL, op, pid, arg);
}

#ifndef RAT_SIM
/* Defines `void name(void)`: a handler's restorer (it never returns). */
#define RAT_SIGRESTORER(name)                                               \
    void name(void);                                                        \
    __asm__(".text\n.global " #name "\n" #name ":\n"                       \
            "    mov $49, %eax\n    int $0x80\n    ud2\n")
#endif

/* Say you will not wait for a child you started: its slot is freed now (a
   process may have 16 children it has not waited for), and it cleans up
   after itself when it ends. For "start it and move on" launchers. */
static inline int64_t sys_detach(uint64_t pid)
{
    return syscall2(SYS_DETACH, pid, 0);
}

/* Anonymous memory: zeroed, read/write, never executable. addr 0 lets the
   kernel choose. Returns the address or a negative RAT_E* code. */
static inline int64_t sys_mmap(uint64_t addr, uint64_t length)
{
    return syscall2(SYS_MMAP, addr, length);
}

static inline int64_t sys_munmap(uint64_t addr, uint64_t length)
{
    return syscall2(SYS_MUNMAP, addr, length);
}

/* Change what the program may do with its own pages: RAT_PROT_READ,
   | RAT_PROT_WRITE or | RAT_PROT_EXEC, never both of the last two (W^X).
   Not for shared memory. Returns 0 or a negative RAT_E* code. */
static inline int64_t sys_mprotect(uint64_t addr, uint64_t length, uint64_t prot)
{
    return syscall3(SYS_MPROTECT, addr, length, prot);
}

/* DMA memory for a driver: contiguous, cache-disabled pages the device can
   reach. Fills result->vaddr (use it) and result->paddr (give it to the
   device). Returns 0, or RAT_EPERM if the process is not a driver. */
static inline int64_t sys_dma_alloc(uint64_t size, struct rat_dma *result)
{
    result->size = size;                /* the kernel reads the size from here */
    result->flags = 0;
    return syscall2(SYS_DMA_ALLOC, (uint64_t)result, 0);
}

/* Like sys_dma_alloc, with RAT_DMA_* flags (RAT_DMA_ISA: for the 8237). */
/* The display server only: the picture in the boot framebuffer is now
   width x height (pitch bytes per line), for the kernel's panic screen. */
static inline int64_t sys_display_geometry(uint32_t width, uint32_t height, uint32_t pitch)
{
    return syscall3(SYS_DISPLAY_GEOMETRY, width, height, pitch);
}

static inline int64_t sys_dma_alloc_flags(uint64_t size, uint64_t flags, struct rat_dma *result)
{
    result->size = size;
    result->flags = flags;
    return syscall2(SYS_DMA_ALLOC, (uint64_t)result, 0);
}

/* Shared memory: create (and map) an object; returns 0 and fills *result. */
static inline int64_t sys_shm_create(uint64_t size, struct rat_shm *result)
{
    return syscall2(SYS_SHM_CREATE, size, (uint64_t)result);
}

/* Let process `pid` map object `id` (only the creator may). */
static inline int64_t sys_shm_grant(uint64_t id, uint64_t pid, int read_only)
{
    struct rat_shm_grant g = { .id = id, .pid = pid, .read_only = (uint64_t)read_only };
    return syscall2(SYS_SHM_GRANT, (uint64_t)&g, 0);
}

/* Map object `id`; returns its address or a negative RAT_E* code. */
static inline int64_t sys_shm_map(uint64_t id)
{
    return syscall2(SYS_SHM_MAP, id, 0);
}

/* Map object `id` and learn its size too (servers must check sizes). */
static inline int64_t sys_shm_map_info(uint64_t id, struct rat_shm *info)
{
    return syscall2(SYS_SHM_MAP, id, (uint64_t)info);
}

/* Get a RAT_MSG_EXITED message (from pid 0) when process `pid` ends. */
static inline int64_t sys_watch(uint64_t pid)
{
    return syscall2(SYS_WATCH, pid, 0);
}

static inline int64_t sys_shm_unmap(uint64_t address)
{
    return syscall2(SYS_SHM_UNMAP, address, 0);
}

/* Nanoseconds since boot. */
static inline int64_t sys_clock(void)
{
    return syscall2(SYS_CLOCK, 0, 0);
}

/* `length` (at most RAT_GETRANDOM_MAX) cryptographic-quality random bytes
   from the kernel -> length. Keys, nonces, TCP sequence numbers. */
static inline int64_t sys_getrandom(void *buffer, uint64_t length)
{
    return syscall2(SYS_GETRANDOM, (uint64_t)buffer, length);
}

/* Wait for a child to end; returns its exit code (0..255). */
static inline int64_t sys_wait(uint64_t pid)
{
    return syscall2(SYS_WAIT, pid, 0);
}

/* The same with flags (RAT_WAIT_NOHANG), and pid 0 for any child, which
   returns pid << 8 | exit code. */
static inline int64_t sys_wait_flags(uint64_t pid, uint64_t flags)
{
    return syscall2(SYS_WAIT, pid, flags);
}

/* The log service: get RAT_MSG_KLOG notices when the kernel logs something. */
static inline int64_t sys_klog_subscribe(void)
{
    return syscall2(SYS_KLOG_SUBSCRIBE, 0, 0);
}

/* Drivers: the IRQ announced by a RAT_MSG_IRQ message has been handled. */
static inline int64_t sys_irq_ack(uint8_t irq)
{
    return syscall2(SYS_IRQ_ACK, irq, 0);
}

/* Client: send a request to `server` and wait for the reply. Returns the
   number of reply bytes, or a negative RAT_E* code. */
static inline int64_t sys_call(uint64_t server, const void *request, size_t request_len,
                               void *reply, size_t reply_len)
{
    struct rat_call c = {
        .request = (uint64_t)request, .request_len = request_len,
        .reply = (uint64_t)reply, .reply_len = reply_len,
    };
    return syscall2(SYS_CALL, server, (uint64_t)&c);
}

/* Server: wait for the next request. Returns the client's pid (pass it to
   sys_reply) and sets *request_len to the request's full length. */
static inline int64_t sys_accept(void *buffer, size_t buffer_len, uint64_t *request_len)
{
    struct rat_accept a = { .buffer = (uint64_t)buffer, .buffer_len = buffer_len };
    int64_t client = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
    *request_len = a.request_len;
    return client;
}

/* Server: like sys_accept, but also returns RAT_EMSG when a mailbox message
   is waiting (then call sys_receive, which will not block). */
static inline int64_t sys_accept_or_message(void *buffer, size_t buffer_len,
                                            uint64_t *request_len)
{
    struct rat_accept a = { .buffer = (uint64_t)buffer, .buffer_len = buffer_len,
                            .flags = RAT_ACCEPT_MESSAGES };
    int64_t client = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
    *request_len = a.request_len;
    return client;
}

/* Server: like sys_accept_or_message, and also who the caller is (uid and
   gid, filled in by the kernel: a server can trust them). */
/* sys_accept_or_message, and the calling thread: reply to
   RAT_REPLY_TO_THREAD | *tid to answer exactly this call later. */
static inline int64_t sys_accept_tid(void *buffer, size_t buffer_len, uint64_t *request_len,
                                     uint64_t *tid)
{
    struct rat_accept a = { .buffer = (uint64_t)buffer, .buffer_len = buffer_len,
                            .flags = RAT_ACCEPT_MESSAGES | RAT_ACCEPT_TID };
    int64_t client = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
    *request_len = a.request_len;
    *tid = a.client_tid;
    return client;
}

static inline int64_t sys_accept_cred(void *buffer, size_t buffer_len, uint64_t *request_len,
                                      int messages_too, uint32_t *uid, uint32_t *gid)
{
    struct rat_accept a = { .buffer = (uint64_t)buffer, .buffer_len = buffer_len,
                            .flags = messages_too ? RAT_ACCEPT_MESSAGES : 0 };
    int64_t client = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
    *request_len = a.request_len;
    *uid = a.client_uid;
    *gid = a.client_gid;
    return client;
}

/* Server: like sys_accept_cred, but gives up after timeout_ms (0: never)
   with RAT_ETIMEOUT -- for a server that also keeps timers. */
static inline int64_t sys_accept_timeout(void *buffer, size_t buffer_len, uint64_t *request_len,
                                         int messages_too, uint32_t *uid, uint32_t *gid,
                                         uint64_t timeout_ms)
{
    struct rat_accept a = { .buffer = (uint64_t)buffer, .buffer_len = buffer_len,
                            .flags = messages_too ? RAT_ACCEPT_MESSAGES : 0,
                            .timeout_ms = timeout_ms };
    int64_t client = syscall2(SYS_ACCEPT, (uint64_t)&a, 0);
    *request_len = a.request_len;
    *uid = a.client_uid;
    *gid = a.client_gid;
    return client;
}

/* Who we are. */
static inline void sys_getcred(uint32_t *uid, uint32_t *gid)
{
    uint64_t c = (uint64_t)syscall2(SYS_GETCRED, 0, 0);
    *uid = (uint32_t)c;
    *gid = (uint32_t)(c >> 32);
}

/* Become another user (only root may). */
static inline int64_t sys_setcred(uint32_t uid, uint32_t gid)
{
    return syscall2(SYS_SETCRED, uid, gid);
}

/* The real, effective and saved IDs; POSIX's setuid family (RAT_SET_*). */
static inline int64_t sys_getids(struct rat_ids *ids)
{
    return syscall2(SYS_GETIDS, (uint64_t)ids, 0);
}

static inline int64_t sys_setids(uint32_t op, uint32_t id)
{
    return syscall2(SYS_SETIDS, op, id);
}

/* Root: process g->pid's next exec of the image in shared memory object
   g->shm takes g's IDs (the set-user-ID helper). */
static inline int64_t sys_setid_grant(const struct rat_setid_grant *g)
{
    return syscall2(SYS_SETID_GRANT, (uint64_t)g, 0);
}

#ifdef RAT_SIM
static inline int64_t syscall4(uint64_t number, uint64_t arg0, uint64_t arg1, uint64_t arg2,
                               uint64_t arg3)
{
    return rat_sim_syscall(number, arg0, arg1, arg2, arg3);
}
#else
/* The same with a fourth argument, in rcx (int 0x80 keeps every register). */
static inline int64_t syscall4(uint64_t number, uint64_t arg0, uint64_t arg1, uint64_t arg2,
                               uint64_t arg3)
{
    int64_t result;
    __asm__ volatile("int $0x80"
                     : "=a"(result)
                     : "a"(number), "D"(arg0), "S"(arg1), "d"(arg2), "c"(arg3)
                     : "memory");
    return result;
}
#endif

/* Processor `index` (rat/cpuinfo.h): 0, RAT_ENOENT past the last. */
static inline int64_t sys_cpuinfo(uint64_t index, struct rat_cpu *cpu)
{
    return syscall2(SYS_CPUINFO, index, (uint64_t)cpu);
}

/* Virtual machines (rat/hvm.h). */
static inline int64_t sys_hvm(uint64_t op, uint64_t a, uint64_t b)
{
    return syscall3(SYS_HVM, op, a, b);
}

/* May this process have a guest? Asks virtd: 0, or RAT_EPERM (its user is
   not in the group virt), RAT_ENOENT (no virtd). *max: the most memory. */
static inline int64_t sys_hvm_ask(uint64_t *max)
{
    int64_t virtd = sys_lookup(VIRTD_NAME);
    if (virtd < 0)
        return virtd;
    struct virtd_request rq = { .op = VIRTD_ASK };
    struct virtd_reply rp = { .status = RAT_EIO };
    int64_t r = sys_call((uint64_t)virtd, &rq, sizeof rq, &rp, sizeof rp);
    if (r >= 0 && max)
        *max = rp.guest_max;
    return r < 0 ? r : rp.status;
}

/* What this computer can run: 0. */
static inline int64_t sys_hvm_info(struct rat_hvm_info *info)
{
    return syscall3(SYS_HVM, RAT_HVM_INFO, (uint64_t)info, sizeof *info);
}

/* The index-th interrupt in use (rat/cpuinfo.h): 0, RAT_ENOENT past the
   last. */
static inline int64_t sys_irqinfo(uint64_t index, struct rat_irq *irq)
{
    return syscall2(SYS_IRQINFO, index, (uint64_t)irq);
}

/* The machine as the kernel knows it (rat/hwinfo.h): item `index` of
   `kind`, up to length bytes; returns its size. Root only. */
static inline int64_t sys_hwinfo(uint64_t kind, uint64_t index, void *buffer, uint64_t length)
{
    return syscall4(SYS_HWINFO, kind, index, (uint64_t)buffer, length);
}

/* Threads (docs/threads.md). A new thread runs entry(arg) on the stack
   whose (16-byte aligned) top is stack_top, with its FS base at tls; it
   must end with sys_thread_exit. Returns its thread id. */
static inline int64_t sys_thread_create(void (*entry)(void *), void *stack_top, void *arg,
                                        uint64_t tls)
{
    return syscall4(SYS_THREAD_CREATE, (uint64_t)entry, (uint64_t)stack_top, (uint64_t)arg, tls);
}

__attribute__((noreturn)) static inline void sys_thread_exit(int code)
{
    syscall2(SYS_THREAD_EXIT, (uint64_t)code, 0);
    for (;;)
        ;
}

/* sys_thread_exit, and the kernel sets *done to 1 and wakes its futex
   sleepers once the thread no longer runs on its stack: a joining thread
   may then free that stack. */
__attribute__((noreturn)) static inline void sys_thread_exit_notify(int code, volatile uint32_t *done)
{
    syscall2(SYS_THREAD_EXIT, (uint64_t)code, (uint64_t)done);
    for (;;)
        ;
}

/* Sleep while *word == expected (timeout_ms 0: no limit): 0 when woken,
   RAT_EAGAIN if it was not, RAT_ETIMEOUT. */
static inline int64_t sys_futex_wait(volatile uint32_t *word, uint32_t expected, uint64_t timeout_ms)
{
    return syscall3(SYS_FUTEX_WAIT, (uint64_t)word, expected, timeout_ms);
}

/* Wake up to n threads sleeping on word: how many it woke. */
static inline int64_t sys_futex_wake(volatile uint32_t *word, uint64_t n)
{
    return syscall2(SYS_FUTEX_WAKE, (uint64_t)word, n);
}

static inline int64_t sys_set_fs_base(uint64_t base)
{
    return syscall2(SYS_SET_FS_BASE, base, 0);
}

static inline int64_t sys_gettid(void)
{
    return syscall2(SYS_GETTID, 0, 0);
}

/* A lock between threads (docs/threads.md): 0 free, 1 taken, 2 taken and
   someone sleeps on it (futex_wait). Not recursive. Zero-initialised. */
struct rat_mutex {
    volatile uint32_t word;
};

static inline void rat_mutex_lock(struct rat_mutex *m)
{
    uint32_t c = 0;
    if (__atomic_compare_exchange_n(&m->word, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;                         /* free: ours, no system call */
    if (c != 2)
        c = __atomic_exchange_n(&m->word, 2, __ATOMIC_ACQUIRE);
    while (c != 0) {                    /* taken: sleep until it changes */
        sys_futex_wait(&m->word, 2, 0);
        c = __atomic_exchange_n(&m->word, 2, __ATOMIC_ACQUIRE);
    }
}

static inline int rat_mutex_trylock(struct rat_mutex *m)
{
    uint32_t c = 0;
    return __atomic_compare_exchange_n(&m->word, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
}

static inline void rat_mutex_unlock(struct rat_mutex *m)
{
    if (__atomic_fetch_sub(&m->word, 1, __ATOMIC_RELEASE) != 1) {
        __atomic_store_n(&m->word, 0, __ATOMIC_RELEASE);
        sys_futex_wake(&m->word, 1);    /* someone slept: wake one */
    }
}

/* Data each thread needs its own copy of, in code that also goes into the
   shared libraries (compiled with RAT_SHARED_LIB, mk/sharedlibs.mk): a
   client library's request and reply buffers, say, so that one thread
   blocked in a call does not hold up another's. There it is thread-local
   (the libraries are loaded at the start, so "initial exec" will do).
   Elsewhere -- native programs, the dynamic loader itself -- there may be
   no thread-local storage at all: plain data there. */
#ifdef RAT_SHARED_LIB
#define RAT_PER_THREAD __thread __attribute__((tls_model("initial-exec")))
#else
#define RAT_PER_THREAD
#endif

/* Server: answer the request accepted from `client`: the pid accept gave
   (the call of that process accepted last), or a calling thread's id. */
static inline int64_t sys_reply(uint64_t client, const void *buffer, size_t len)
{
    struct rat_reply r = { .buffer = (uint64_t)buffer, .len = len };
    return syscall2(SYS_REPLY, client, (uint64_t)&r);
}

size_t strlen(const char *s);
int memcmp(const void *a, const void *b, size_t n);
int strcmp(const char *a, const char *b);

/* The environment the program was started with (NAME=value strings, NULL
   terminated), or NULL if it had none. rat_getenv returns a variable's value
   (the text after '='), or NULL if it is not set. */
char **rat_environ(void);
const char *rat_getenv(const char *name);
void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);

/* cmdout.h. (Hidden: ld.so has this too, and reads it before it has
   relocated itself.) */
extern __attribute__((visibility("hidden"))) void (*rat_print_to)(const char *s, size_t len);
void print(const char *s);

/* printf-style formatting with %s %c %d %u %x %o %p, the l modifier and a
   field width (%5d, %02u: zero-padded; %10s, %-10s: a string padded on the
   left, or on the right). */
int rat_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int rat_snprintf(char *buf, size_t size, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));
void rat_printf(const char *fmt, ...)       /* one write per call */
    __attribute__((format(printf, 1, 2)));
