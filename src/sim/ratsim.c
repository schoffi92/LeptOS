/*
 * libratsim: LeptOS system calls for a host program (the LeptOS simulator).
 *
 * rat.h, compiled with RAT_SIM, sends every system call here instead of
 * trapping into the LeptOS kernel. What needs other processes (messages,
 * calls, names, spawning, shared memory, credentials, the process list)
 * goes to simkernel over this thread's connection (simproto.h); what a
 * process can do alone (the clock, sleeping, memory, futexes, random bytes)
 * is done here with the host's own calls, with LeptOS's results and errors.
 *
 * Also here: the few functions of LeptOS's rat.c that a host C library does
 * not have (rat_snprintf, print, rat_getenv...).
 *
 * The host's own calls are simhost.h's (Linux: simhost_posix.c, Windows:
 * simhost_win32.c).
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
/* Not MinGW's unistd.h: it wants MinGW's <io.h>, and finds lib/io.h. */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "rat.h"
#include "simhost.h"
#include "simproto.h"

#ifndef _WIN32
extern char **environ;
#endif

#ifdef _WIN32
/* A program that crashes says where: each frame of its stack as a module
   and an offset into it (addr2line -e bin/<program> for the program's
   own); Windows has no core dumps to look at. */
static void say_frame(int n, uintptr_t at)
{
    HMODULE m = NULL;
    char name[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)at, &m))
        GetModuleFileNameA(m, name, sizeof name);
    const char *base = strrchr(name, '\\');
    fprintf(stderr, "  #%d %s+0x%llx\n", n, base ? base + 1 : name,
            (unsigned long long)(at - (uintptr_t)m));
}

static LONG WINAPI say_crash(EXCEPTION_POINTERS *e)
{
    fprintf(stderr, "%s: exception %08lx\n", host_program_name(),
            (unsigned long)e->ExceptionRecord->ExceptionCode);
    CONTEXT c = *e->ContextRecord;
    for (int n = 0; n < 24 && c.Rip; n++) {
        say_frame(n, (uintptr_t)c.Rip);
        DWORD64 image;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &image, NULL);
        if (!f) {                       /* a leaf: its return address is on top */
            c.Rip = *(DWORD64 *)c.Rsp;
            c.Rsp += 8;
            continue;
        }
        void *data;
        DWORD64 frame;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, c.Rip, f, &c, &data, &frame, NULL);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Windows's C runtime buffers stderr when it is not a console: unbuffered,
   as on Linux, so what a program says reaches the log when it says it. */
__attribute__((constructor)) static void win_start(void)
{
    setvbuf(stderr, NULL, _IONBF, 0);
    SetUnhandledExceptionFilter(say_crash);
}
#endif

/* ---------------------------------------------------------------------- */
/* The connection                                                         */
/* ---------------------------------------------------------------------- */

static pthread_once_t once = PTHREAD_ONCE_INIT;
static char sock_path[260];
static uint64_t my_pid;                 /* this process, as LeptOS sees it */
static uint64_t boot_ns;                /* simkernel's start, host monotonic */
static __thread host_sock conn = -1;    /* this thread's connection */
static __thread uint64_t my_tid;

static void die(const char *what)
{
    fprintf(stderr, "ratsim: %s\n", what);
    _exit(127);
}

static int write_all(host_sock s, const void *buf, size_t len)
{
    const uint8_t *p = buf;
    while (len) {
        long n = host_send(s, p, len);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static int read_all(host_sock s, void *buf, size_t len)
{
    uint8_t *p = buf;
    while (len) {
        long n = host_recv(s, p, len);
        if (n <= 0)
            return -1;
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

static host_sock connect_kernel(void)
{
    host_sock s = host_connect(sock_path);
    if (s < 0)
        die("cannot reach simkernel");
    return s;
}

/* One request, its response. `out` gets up to `room` payload bytes (more
   are read and dropped). Returns the result; the response's numbers go to
   *r when it is not NULL. */
static int64_t ask2(uint32_t op, const uint64_t a[4], const void *p1, size_t n1,
                    const void *p2, size_t n2, void *out, size_t room,
                    struct sim_response *r);

static void hello(uint32_t op, uint64_t pid)
{
    const char *name = host_program_name();
    struct sim_response r;
    uint64_t a[4] = { pid, host_self_pid() };
    int64_t result = ask2(op, a, name, strlen(name), NULL, 0, NULL, 0, &r);
    if (result < 0)
        die("simkernel refused the connection");
    my_tid = r.out[0];
    if (op == SIM_HELLO) {
        my_pid = (uint64_t)result;
        boot_ns = r.out[2];
    }
}

static void init_process(void)
{
    const char *s = getenv(SIM_ENV_SOCKET);
    if (!s || strlen(s) >= sizeof(sock_path))
        die("not started by simkernel (" SIM_ENV_SOCKET " is not set)");
    strcpy(sock_path, s);
    conn = connect_kernel();
    hello(SIM_HELLO, 0);
}

static void ensure_conn(void)
{
    pthread_once(&once, init_process);
    if (conn < 0) {                     /* another thread of ours */
        conn = connect_kernel();
        hello(SIM_HELLO_THREAD, my_pid);
    }
}

static int64_t ask2(uint32_t op, const uint64_t a[4], const void *p1, size_t n1,
                    const void *p2, size_t n2, void *out, size_t room,
                    struct sim_response *r)
{
    if (op != SIM_HELLO && op != SIM_HELLO_THREAD)
        ensure_conn();
    struct sim_request q = { .op = op, .len = (uint32_t)(n1 + n2) };
    if (a)
        memcpy(q.a, a, sizeof(q.a));
    struct sim_response local;
    if (!r)
        r = &local;
    if (write_all(conn, &q, sizeof(q)) < 0 || (n1 && write_all(conn, p1, n1) < 0) ||
        (n2 && write_all(conn, p2, n2) < 0) || read_all(conn, r, sizeof(*r)) < 0)
        die("simkernel went away");
    size_t keep = r->len < room ? r->len : room;
    if (keep && read_all(conn, out, keep) < 0)
        die("simkernel went away");
    for (size_t left = r->len - keep; left;) {          /* more than room */
        uint8_t junk[256];
        size_t n = left < sizeof(junk) ? left : sizeof(junk);
        if (read_all(conn, junk, n) < 0)
            die("simkernel went away");
        left -= n;
    }
    return r->result;
}

static int64_t ask(uint32_t op, uint64_t a0, uint64_t a1, uint64_t a2)
{
    uint64_t a[4] = { a0, a1, a2, 0 };
    return ask2(op, a, NULL, 0, NULL, 0, NULL, 0, NULL);
}

/* ---------------------------------------------------------------------- */
/* Shared memory: host objects simkernel names, mapped here               */
/* ---------------------------------------------------------------------- */

#define MAX_MAPS 256
static struct { void *addr; uint64_t id, size; } maps[MAX_MAPS];
static pthread_mutex_t maps_lock = PTHREAD_MUTEX_INITIALIZER;

/* Map the host object `name` (simkernel made it) and remember it. */
static int64_t map_object(const char *name, uint64_t id, uint64_t size, int read_only)
{
    void *p = host_shm_map(name, size, read_only);
    if (!p)
        return RAT_ENOENT;
    pthread_mutex_lock(&maps_lock);
    int slot = -1;
    for (int i = 0; i < MAX_MAPS && slot < 0; i++)
        if (!maps[i].addr)
            slot = i;
    if (slot >= 0) {
        maps[slot].addr = p;
        maps[slot].id = id;
        maps[slot].size = size;
    }
    pthread_mutex_unlock(&maps_lock);
    if (slot < 0) {
        host_shm_unmap(p, size);
        return RAT_EFULL;
    }
    return (int64_t)(uintptr_t)p;
}

static int64_t shm_create(uint64_t size, struct rat_shm *result)
{
    char name[64] = "";
    struct sim_response r;
    uint64_t a[4] = { size };
    int64_t id = ask2(SYS_SHM_CREATE, a, NULL, 0, NULL, 0, name, sizeof(name) - 1, &r);
    if (id < 0)
        return id;
    int64_t addr = map_object(name, (uint64_t)id, r.out[0], 0);
    if (addr < 0) {
        ask(SYS_SHM_UNMAP, (uint64_t)id, 0, 0);      /* no mapping, no object */
        return addr;
    }
    *result = (struct rat_shm){ .id = (uint64_t)id, .address = (uint64_t)addr,
                                .size = r.out[0] };
    return 0;
}

static int64_t shm_map(uint64_t id, struct rat_shm *info)
{
    char name[64] = "";
    struct sim_response r;
    uint64_t a[4] = { id };
    int64_t got = ask2(SYS_SHM_MAP, a, NULL, 0, NULL, 0, name, sizeof(name) - 1, &r);
    if (got < 0)
        return got;
    int64_t addr = map_object(name, (uint64_t)got, r.out[0], (int)r.out[1]);
    if (addr < 0) {
        ask(SYS_SHM_UNMAP, (uint64_t)got, 0, 0);
        return addr;
    }
    if (info)
        *info = (struct rat_shm){ .id = (uint64_t)got, .address = (uint64_t)addr,
                                  .size = r.out[0] };
    return addr;
}

static int64_t shm_unmap(uint64_t address)
{
    uint64_t id = 0, size = 0;
    pthread_mutex_lock(&maps_lock);
    for (int i = 0; i < MAX_MAPS; i++)
        if (maps[i].addr && (uint64_t)(uintptr_t)maps[i].addr == address) {
            id = maps[i].id;
            size = maps[i].size;
            maps[i].addr = NULL;
            break;
        }
    pthread_mutex_unlock(&maps_lock);
    if (!size)
        return RAT_EINVAL;
    host_shm_unmap((void *)(uintptr_t)address, size);
    return ask(SYS_SHM_UNMAP, id, 0, 0);
}

/* ---------------------------------------------------------------------- */
/* The rest                                                               */
/* ---------------------------------------------------------------------- */

static int64_t futex_wait(volatile uint32_t *word, uint32_t expected, uint64_t ms)
{
    int r = host_futex_wait(word, expected, ms);
    return r == 1 ? RAT_EAGAIN : r == 2 ? RAT_ETIMEOUT : 0;
}

static int64_t spawn(const struct rat_spawn *s)
{
    if (s->flags & ~(uint64_t)(RAT_SPAWN_SUSPENDED | RAT_SPAWN_AS))
        return RAT_EINVAL;
    if (s->image_size == 0 || s->image_size > ((uint64_t)16 << 20))
        return RAT_EINVAL;
    if (s->args_size > RAT_ARGS_MAX || s->argc > RAT_ARGC_MAX || s->envc > RAT_ENVC_MAX)
        return RAT_EINVAL;
    char name[16] = "";
    const char *n = (const char *)(uintptr_t)s->name;
    size_t len = n ? strnlen(n, sizeof(name)) : 0;
    if (len == 0 || len == sizeof(name))
        return RAT_EINVAL;
    memcpy(name, n, len);

    /* name[16], the args block, the image: one payload. */
    size_t head = sizeof(name) + s->args_size;
    uint8_t *buf = malloc(head);
    if (!buf)
        return RAT_ENOSPC;
    memcpy(buf, name, sizeof(name));
    if (s->args_size)
        memcpy(buf + sizeof(name), (const void *)(uintptr_t)s->args, s->args_size);
    uint64_t a[4] = { s->flags, s->uid | s->gid << 32, s->args_size,
                      s->argc | s->envc << 32 };
    int64_t r = ask2(SYS_SPAWN, a, buf, head, (const void *)(uintptr_t)s->image,
                     s->image_size, NULL, 0, NULL);
    free(buf);
    return r;
}

static int64_t procstat(struct rat_procstat *ps)
{
    uint64_t max = ps->max < RAT_PROCSTAT_MAX ? ps->max : RAT_PROCSTAT_MAX;
    size_t room = max * sizeof(struct rat_procinfo);
    uint8_t *buf = malloc(room + sizeof(struct sim_procstat_totals));
    if (!buf)
        return RAT_ENOSPC;
    struct sim_response r;
    uint64_t a[4] = { max };
    int64_t count = ask2(SYS_PROCSTAT, a, NULL, 0, NULL, 0, buf,
                         room + sizeof(struct sim_procstat_totals), &r);
    if (count >= 0) {
        size_t recs = (size_t)count * sizeof(struct rat_procinfo);
        if (recs)
            memcpy((void *)(uintptr_t)ps->buffer, buf, recs);
        struct sim_procstat_totals t;
        memcpy(&t, buf + recs, sizeof(t));
        ps->count = (uint64_t)count;
        ps->total = r.out[0];
        ps->uptime_ns = t.uptime_ns;
        ps->mem_total_kib = t.mem_total_kib;
        ps->mem_free_kib = t.mem_free_kib;
        ps->ticks = t.ticks;
        ps->idle_ticks = t.idle_ticks;
        ps->tick_hz = t.tick_hz;
    }
    free(buf);
    return count;
}

int64_t rat_sim_syscall(uint64_t number, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    (void)a3;
    struct sim_response r;
    switch (number) {
    case SYS_EXIT:
        fflush(NULL);
        ask(SYS_EXIT, a0, 0, 0);
        _exit((int)(a0 & 0xFF));
    case SYS_WRITE: {
        uint64_t a[4] = { 0 };
        return ask2(SYS_WRITE, a, (const void *)(uintptr_t)a0, a1, NULL, 0, NULL, 0, NULL);
    }
    case SYS_GETPID:
        ensure_conn();
        return (int64_t)my_pid;
    case SYS_GETTID:
        ensure_conn();
        return (int64_t)my_tid;
    case SYS_SLEEP:
        host_sleep_ms(a0);
        return 0;
    case SYS_CLOCK:
        ensure_conn();
        return (int64_t)(host_now_ns() - boot_ns);
    case SYS_SEND: {
        uint64_t a[4] = { a0 };
        return ask2(SYS_SEND, a, (const void *)(uintptr_t)a1, sizeof(struct rat_message),
                    NULL, 0, NULL, 0, NULL);
    }
    case SYS_RECEIVE: {
        uint64_t a[4] = { a1 };
        return ask2(SYS_RECEIVE, a, NULL, 0, NULL, 0, (void *)(uintptr_t)a0,
                    sizeof(struct rat_message), NULL);
    }
    case SYS_REGISTER:
    case SYS_LOOKUP: {
        const char *name = (const char *)(uintptr_t)a0;
        size_t len = name ? strnlen(name, RAT_NAME_MAX) : RAT_NAME_MAX;
        if (len == RAT_NAME_MAX)
            return name ? RAT_EINVAL : RAT_EFAULT;
        uint64_t a[4] = { 0 };
        return ask2((uint32_t)number, a, name, len, NULL, 0, NULL, 0, NULL);
    }
    case SYS_CALL: {
        const struct rat_call *c = (const struct rat_call *)(uintptr_t)a1;
        if (c->request_len > RAT_CALL_MAX || c->reply_len > RAT_CALL_MAX)
            return RAT_EINVAL;
        uint64_t a[4] = { a0, c->reply_len };
        return ask2(SYS_CALL, a, (const void *)(uintptr_t)c->request, c->request_len, NULL, 0,
                    (void *)(uintptr_t)c->reply, c->reply_len, NULL);
    }
    case SYS_ACCEPT: {
        struct rat_accept *acc = (struct rat_accept *)(uintptr_t)a0;
        uint64_t room = acc->buffer_len < RAT_CALL_MAX ? acc->buffer_len : RAT_CALL_MAX;
        uint64_t a[4] = { room, acc->flags, acc->timeout_ms };
        int64_t client = ask2(SYS_ACCEPT, a, NULL, 0, NULL, 0, (void *)(uintptr_t)acc->buffer,
                              room, &r);
        if (client >= 0) {
            acc->request_len = r.out[0];
            acc->client_uid = (uint32_t)r.out[1];
            acc->client_gid = (uint32_t)(r.out[1] >> 32);
            if (acc->flags & RAT_ACCEPT_TID)
                acc->client_tid = r.out[2];
        }
        return client;
    }
    case SYS_REPLY: {
        const struct rat_reply *rep = (const struct rat_reply *)(uintptr_t)a1;
        if (rep->len > RAT_CALL_MAX)
            return RAT_EFAULT;
        uint64_t a[4] = { a0 };
        return ask2(SYS_REPLY, a, (const void *)(uintptr_t)rep->buffer, rep->len, NULL, 0,
                    NULL, 0, NULL);
    }
    case SYS_SPAWN:
        return spawn((const struct rat_spawn *)(uintptr_t)a0);
    case SYS_WAIT:
        return ask(SYS_WAIT, a0, a1, 0);
    case SYS_MMAP: {
        if (a1 == 0 || a1 > RAT_MMAP_MAX)
            return RAT_EINVAL;
        void *p = host_mem_alloc((void *)(uintptr_t)a0, a1);
        return p ? (int64_t)(uintptr_t)p : RAT_ENOSPC;
    }
    case SYS_MUNMAP:
        return host_mem_free((void *)(uintptr_t)a0, a1) == 0 ? 0 : RAT_EINVAL;
    case SYS_MPROTECT: {
        if ((a2 & RAT_PROT_WRITE) && (a2 & RAT_PROT_EXEC))
            return RAT_EINVAL;          /* W^X, as on LeptOS */
        return host_mem_protect((void *)(uintptr_t)a0, a1, (a2 & RAT_PROT_WRITE) != 0,
                                (a2 & RAT_PROT_EXEC) != 0) == 0 ? 0 : RAT_EINVAL;
    }
    case SYS_SHM_CREATE:
        return shm_create(a0, (struct rat_shm *)(uintptr_t)a1);
    case SYS_SHM_GRANT: {
        const struct rat_shm_grant *g = (const struct rat_shm_grant *)(uintptr_t)a0;
        return ask(SYS_SHM_GRANT, g->id, g->pid, g->read_only);
    }
    case SYS_SHM_MAP:
        return shm_map(a0, (struct rat_shm *)(uintptr_t)a1);
    case SYS_SHM_UNMAP:
        return shm_unmap(a0);
    case SYS_WATCH:
    case SYS_RESUME:
    case SYS_KILL:
    case SYS_DETACH:
    case SYS_POWER:
    case SYS_PARENT:
        return ask((uint32_t)number, a0, 0, 0);
    case SYS_GETCRED:
    case SYS_SETCRED:
    case SYS_KLOG_SUBSCRIBE:
        return ask((uint32_t)number, a0, a1, 0);
    case SYS_PROCSTAT:
        return procstat((struct rat_procstat *)(uintptr_t)a0);
    case SYS_KLOG_READ: {
        struct rat_klog_read *k = (struct rat_klog_read *)(uintptr_t)a0;
        uint64_t len = k->length < RAT_KLOG_READ_MAX ? k->length : RAT_KLOG_READ_MAX;
        uint64_t a[4] = { k->offset, len };
        int64_t n = ask2(SYS_KLOG_READ, a, NULL, 0, NULL, 0, (void *)(uintptr_t)k->buffer,
                         len, &r);
        if (n >= 0) {
            k->next_offset = r.out[0];
            k->lost = r.out[1];
        }
        return n;
    }
    case SYS_GETRANDOM: {
        if (a1 > RAT_GETRANDOM_MAX)
            return RAT_EINVAL;
        return host_random((void *)(uintptr_t)a0, a1) == 0 ? (int64_t)a1 : RAT_EIO;
    }
    case SYS_FUTEX_WAIT:
        return futex_wait((volatile uint32_t *)(uintptr_t)a0, (uint32_t)a1, a2);
    case SYS_FUTEX_WAKE:
        return host_futex_wake((volatile uint32_t *)(uintptr_t)a0, a1);
    case SYS_THREAD_EXIT:
        pthread_exit(NULL);
        return 0;                       /* (not marked noreturn everywhere) */
    case SYS_DISPLAY_GEOMETRY:
        return 0;                       /* no kernel console to fit */
    case SYS_BOOT_MODULE:
        return RAT_ENOENT;              /* GRUB loaded nothing */
    case SYS_IRQ_ACK:
    case SYS_DMA_ALLOC:
        return RAT_EPERM;               /* no hardware in the simulator */
    default:
        /* SYS_THREAD_CREATE, SYS_SET_FS_BASE: host programs use the host's
           threads (pthreads); LeptOS's own thread layer is not built. */
        return RAT_EINVAL;
    }
}

/* ---------------------------------------------------------------------- */
/* rat.c's functions                                                      */
/* ---------------------------------------------------------------------- */

void print(const char *s)
{
    sys_write(s, strlen(s));
}

int rat_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    return vsnprintf(buf, size, fmt, ap);   /* rat's formats are printf's */
}

int rat_snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

void rat_printf(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0)
        sys_write(buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
}

char **rat_environ(void)
{
    return environ;
}

const char *rat_getenv(const char *name)
{
    return getenv(name);
}
