/*
 * thread.c - POSIX threads: newlib's per-thread state, starting, joining
 * and ending threads, thread-specific data, pthread_once, scheduling
 * (docs/threads.md). The waiting objects are in pthread_sync.c.
 *
 * newlib keeps what must be separate for every thread -- errno, strtok's
 * and rand's state, the buffers of asctime and friends -- in a struct
 * _reent, and finds the current one through __getreent()
 * (__DYNAMIC_REENT__, tools/build-newlib.sh). The main thread uses
 * newlib's own (_impure_ptr); every other thread has one in its record.
 *
 * A thread (struct __pthread, what a pthread_t points to) has:
 *   - a stack, mapped here, with a read-only guard page below it, so
 *     running off the end faults instead of scribbling over something
 *     (the kernel has no "no access" pages; a stack is only written);
 *   - its thread-local storage from the dynamic loader (api->tls_new),
 *     which the kernel makes its FS base;
 *   - its own struct _reent.
 * When it ends, the kernel sets t->done once it is off its stack
 * (sys_thread_exit_notify). Then whoever joins it frees all three; a
 * detached thread goes on a list instead, and the next pthread_create or
 * pthread_join frees it.
 */
#define _GNU_SOURCE                     /* cpu_set_t, the affinity calls */
#include <errno.h>
#include <pthread.h>
#include <reent.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/prctl.h>

#include "rat.h"
#include "posix.h"

/* newlib's (signal/signal.c), not in its headers. */
int _init_signal_r(struct _reent *);

#define PAGE            4096
#define DEFAULT_STACK   (256 * 1024)

enum { JOINABLE, DETACHED, ENDED };     /* ENDED: over, not yet joined */

struct __pthread {
    void *(*fn)(void *);
    void *arg;
    void *result;
    uint8_t *map;               /* guard page + stack */
    size_t map_size;
    void *tp;                   /* thread pointer (its TLS) */
    int64_t tid;
    volatile uint32_t done;     /* set by the kernel: off its stack */
    volatile uint32_t state;    /* JOINABLE, DETACHED, ENDED */
    struct __pthread *next_dead;
    char name[16];
    struct _reent reent;
};

static struct __pthread main_thread = { .state = JOINABLE, .name = "main" };

#define TLS_IE __thread __attribute__((tls_model("initial-exec")))
static TLS_IE struct __pthread *current;     /* NULL: the main thread */
static TLS_IE struct __pthread_cleanup *cleanups;

struct _reent *__getreent(void)
{
    struct __pthread *t = current;
    return t ? &t->reent : _impure_ptr;
}

pthread_t pthread_self(void)
{
    struct __pthread *t = current;
    return t ? t : &main_thread;
}

int pthread_equal(pthread_t a, pthread_t b)
{
    return a == b;
}

/* ---- thread-specific data ----------------------------------------------- */

/* A key's slot holds a value only while the sequence number matches: a
   key deleted and made again does not see the old values. */
static struct {
    uint32_t seq;               /* odd: in use */
    void (*destructor)(void *);
} keys[PTHREAD_KEYS_MAX];
static struct posix_lock key_lock;
static TLS_IE struct {
    uint32_t seq;
    void *value;
} specific[PTHREAD_KEYS_MAX];

int pthread_key_create(pthread_key_t *key, void (*destructor)(void *))
{
    posix_lock(&key_lock);
    for (unsigned k = 0; k < PTHREAD_KEYS_MAX; k++)
        if (!(keys[k].seq & 1)) {
            keys[k].seq++;
            keys[k].destructor = destructor;
            posix_unlock(&key_lock);
            *key = k;
            return 0;
        }
    posix_unlock(&key_lock);
    return EAGAIN;
}

int pthread_key_delete(pthread_key_t key)
{
    if (key >= PTHREAD_KEYS_MAX || !(keys[key].seq & 1))
        return EINVAL;
    posix_lock(&key_lock);
    keys[key].seq++;
    keys[key].destructor = NULL;
    posix_unlock(&key_lock);
    return 0;
}

void *pthread_getspecific(pthread_key_t key)
{
    if (key >= PTHREAD_KEYS_MAX || specific[key].seq != keys[key].seq)
        return NULL;
    return specific[key].value;
}

int pthread_setspecific(pthread_key_t key, const void *value)
{
    if (key >= PTHREAD_KEYS_MAX || !(keys[key].seq & 1))
        return EINVAL;
    specific[key].seq = keys[key].seq;
    specific[key].value = (void *)value;
    return 0;
}

/* At a thread's end: each non-NULL value goes to its key's destructor, a
   few rounds over, since a destructor may set values again. */
static void run_destructors(void)
{
    for (int round = 0; round < PTHREAD_DESTRUCTOR_ITERATIONS; round++) {
        int any = 0;
        for (unsigned k = 0; k < PTHREAD_KEYS_MAX; k++) {
            void (*d)(void *) = keys[k].destructor;
            void *v = specific[k].value;
            if (!d || !v || specific[k].seq != keys[k].seq)
                continue;
            specific[k].value = NULL;
            d(v);
            any = 1;
        }
        if (!any)
            break;
    }
}

/* ---- cleanup handlers ---------------------------------------------------- */

void __pthread_cleanup_push(struct __pthread_cleanup *c, void (*routine)(void *), void *arg)
{
    c->__routine = routine;
    c->__arg = arg;
    c->__next = cleanups;
    cleanups = c;
}

void __pthread_cleanup_pop(struct __pthread_cleanup *c, int execute)
{
    cleanups = c->__next;
    if (execute)
        c->__routine(c->__arg);
}

static void run_cleanups(void)
{
    while (cleanups) {
        struct __pthread_cleanup *c = cleanups;
        cleanups = c->__next;
        c->__routine(c->__arg);
    }
}

/* ---- starting and ending ------------------------------------------------- */

static volatile uint32_t live_threads;  /* besides the main thread */

int posix_other_threads(void)
{
    return __atomic_load_n(&live_threads, __ATOMIC_ACQUIRE) != 0;
}

static struct __pthread *dead;          /* ended detached threads */
static struct posix_lock dead_lock;

void posix_fork_threads(int when)
{
    if (when > 0) {
        posix_lock(&key_lock);
        posix_lock(&dead_lock);
        return;
    }
    if (when < 0)       /* only we came along; the main thread is not counted */
        __atomic_store_n(&live_threads, current ? 1 : 0, __ATOMIC_RELEASE);
    posix_unlock(&dead_lock);
    posix_unlock(&key_lock);
}

static void free_thread(struct __pthread *t)
{
    posix_tls_free(t->tp);
    sys_munmap((uint64_t)(uintptr_t)t->map, t->map_size);
    free(t);
}

/* Free the detached threads that are off their stacks by now. */
static void reap(void)
{
    struct __pthread *over = NULL;
    posix_lock(&dead_lock);
    struct __pthread **p = &dead;
    while (*p) {
        struct __pthread *t = *p;
        if (__atomic_load_n(&t->done, __ATOMIC_ACQUIRE)) {
            *p = t->next_dead;
            t->next_dead = over;
            over = t;
        } else {
            p = &t->next_dead;
        }
    }
    posix_unlock(&dead_lock);
    /* Freed without the lock: free_thread takes the dynamic loader's, and
       fork takes that one first (posix_fork_locks), then ours. */
    while (over) {
        struct __pthread *t = over;
        over = t->next_dead;
        free_thread(t);
    }
}

static void wait_done(struct __pthread *t)
{
    while (__atomic_load_n(&t->done, __ATOMIC_ACQUIRE) == 0)
        sys_futex_wait(&t->done, 0, 0);
}

__attribute__((noreturn)) static void thread_end(struct __pthread *t, void *result)
{
    run_cleanups();
    run_destructors();
    t->result = result;
    _reclaim_reent(&t->reent);          /* what newlib allocated for it */
    uint32_t was = JOINABLE;
    if (!__atomic_compare_exchange_n(&t->state, &was, ENDED, 0, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        posix_lock(&dead_lock);         /* detached: nobody will join it */
        t->next_dead = dead;
        dead = t;
        posix_unlock(&dead_lock);
    }
    if (__atomic_sub_fetch(&live_threads, 1, __ATOMIC_ACQ_REL) == 0)
        sys_futex_wake(&live_threads, 1);       /* a main thread in pthread_exit */
    sys_thread_exit_notify(0, &t->done);
}

static void thread_main(void *p)
{
    struct __pthread *t = p;
    current = t;
    thread_end(t, t->fn(t->arg));
}

void pthread_exit(void *result)
{
    struct __pthread *t = current;
    if (t)
        thread_end(t, result);
    /* The main thread: the process goes on while other threads do, then
       ends the ordinary way (atexit handlers, stdio flushed). */
    run_cleanups();
    run_destructors();
    uint32_t n;
    while ((n = __atomic_load_n(&live_threads, __ATOMIC_ACQUIRE)) != 0)
        sys_futex_wait(&live_threads, n, 0);
    exit(0);
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start)(void *), void *arg)
{
    size_t stack = attr && attr->__stacksize ? attr->__stacksize : DEFAULT_STACK;
    size_t guard = attr ? attr->__guardsize : PAGE;
    stack = (stack + PAGE - 1) & ~(size_t)(PAGE - 1);
    guard = (guard + PAGE - 1) & ~(size_t)(PAGE - 1);
    if (stack < PTHREAD_STACK_MIN)
        return EINVAL;

    reap();
    if (!posix_other_threads())
        posix_share_table();            /* (posix.h) */
    struct __pthread *t = calloc(1, sizeof *t);
    if (!t)
        return EAGAIN;
    t->fn = start;
    t->arg = arg;
    t->state = attr && attr->__detachstate == PTHREAD_CREATE_DETACHED ? DETACHED : JOINABLE;
    t->map_size = guard + stack;
    int64_t m = sys_mmap(0, t->map_size);
    if (m < 0) {
        free(t);
        return EAGAIN;
    }
    t->map = (uint8_t *)(uintptr_t)m;
    if (guard)
        sys_mprotect((uint64_t)m, guard, RAT_PROT_READ);
    t->tp = posix_tls_new();
    if (!t->tp) {
        sys_munmap((uint64_t)m, t->map_size);
        free(t);
        return EAGAIN;
    }
    _REENT_INIT_PTR(&t->reent);

    __atomic_add_fetch(&live_threads, 1, __ATOMIC_ACQ_REL);
    void *top = t->map + t->map_size;               /* 16-byte aligned */
    /* With the lock, t stays ours until its tid is in it: a detached thread
       may be over at once, and another thread's reap() would free it. */
    posix_lock(&dead_lock);
    int64_t tid = sys_thread_create(thread_main, top, t, (uint64_t)(uintptr_t)t->tp);
    t->tid = tid;
    posix_unlock(&dead_lock);
    if (tid < 0) {                      /* too many threads, or no memory */
        __atomic_sub_fetch(&live_threads, 1, __ATOMIC_ACQ_REL);
        free_thread(t);
        return EAGAIN;
    }
    *thread = t;
    return 0;
}

int pthread_join(pthread_t t, void **result)
{
    if (t == pthread_self())
        return EDEADLK;
    if (t == &main_thread || __atomic_load_n(&t->state, __ATOMIC_ACQUIRE) == DETACHED)
        return EINVAL;
    wait_done(t);
    if (result)
        *result = t->result;
    free_thread(t);
    reap();
    return 0;
}

int pthread_detach(pthread_t t)
{
    if (t == &main_thread)
        return 0;               /* nobody can join it anyway */
    uint32_t was = JOINABLE;
    if (__atomic_compare_exchange_n(&t->state, &was, DETACHED, 0, __ATOMIC_ACQ_REL,
                                    __ATOMIC_ACQUIRE))
        return 0;               /* it goes on the dead list when it ends */
    if (was == DETACHED)
        return EINVAL;
    wait_done(t);               /* ENDED already: ours to free */
    free_thread(t);
    return 0;
}

int pthread_once(pthread_once_t *once, void (*init)(void))
{
    for (;;) {
        uint32_t s = __atomic_load_n(&once->__state, __ATOMIC_ACQUIRE);
        if (s == 2)
            return 0;
        if (s == 0) {
            if (__atomic_compare_exchange_n(&once->__state, &s, 1, 0, __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE)) {
                init();
                __atomic_store_n(&once->__state, 2, __ATOMIC_RELEASE);
                sys_futex_wake(&once->__state, (uint64_t)-1);
                return 0;
            }
            continue;
        }
        sys_futex_wait(&once->__state, 1, 0);       /* another thread runs it */
    }
}

/* ---- names, scheduling, signals, the rest -------------------------------- */

int pthread_setname_np(pthread_t t, const char *name)
{
    if (strlen(name) >= sizeof t->name)
        return ERANGE;
    strcpy(t->name, name);
    return 0;
}

int pthread_getname_np(pthread_t t, char *name, size_t len)
{
    if (strlen(t->name) >= len)
        return ERANGE;
    strcpy(name, t->name);
    return 0;
}

/* Linux's way to name the calling thread (sys/prctl.h). As on Linux, a
 * longer name is cut to fit, not refused. */
int prctl(int option, ...)
{
    va_list ap;
    va_start(ap, option);
    char *arg = va_arg(ap, char *);
    va_end(ap);
    pthread_t self = pthread_self();
    if (option == PR_SET_NAME) {
        snprintf(self->name, sizeof self->name, "%s", arg);
        return 0;
    }
    if (option == PR_GET_NAME) {
        memcpy(arg, self->name, sizeof self->name);
        return 0;
    }
    errno = EINVAL;
    return -1;
}

/* One processor and round-robin: one policy, one priority. */
int sched_yield(void)
{
    sys_sleep(0);
    return 0;
}

int sched_get_priority_max(int policy)
{
    (void)policy;
    return 0;
}

int sched_get_priority_min(int policy)
{
    (void)policy;
    return 0;
}

int sched_getparam(pid_t pid, struct sched_param *param)
{
    (void)pid;
    param->sched_priority = 0;
    return 0;
}

int sched_setparam(pid_t pid, const struct sched_param *param)
{
    (void)pid;
    if (param->sched_priority != 0) {
        errno = EINVAL;
        return -1;
    }
    return 0;
}

/* ---- Processors (docs/smp.md) --------------------------------------------- */

int __sched_cpucount(size_t size, const cpu_set_t *set)
{
    int n = 0;
    for (size_t i = 0; i < size / sizeof(unsigned long); i++)
        n += __builtin_popcountl(set->__bits[i]);
    return n;
}

static int errno_of(int64_t r)
{
    return r == RAT_ENOPROC ? ESRCH : r == RAT_EPERM ? EPERM : EINVAL;
}

/* Thread `tid`'s processors into set (0, or an errno). */
static int get_affinity(uint64_t tid, size_t size, cpu_set_t *set)
{
    if (!set || size < sizeof(unsigned long))
        return EINVAL;
    int64_t r = sys_procctl(RAT_PROC_GETAFFINITY, tid, 0);
    if (r < 0)
        return errno_of(r);
    memset(set, 0, size);
    set->__bits[0] = (unsigned long)r;
    return 0;
}

static int set_affinity(uint64_t tid, size_t size, const cpu_set_t *set)
{
    if (!set || size < sizeof(unsigned long))
        return EINVAL;
    uint64_t mask = set->__bits[0] & 0xFFFFFFFFul;      /* 32 processors at most */
    int64_t r = sys_procctl(RAT_PROC_SETAFFINITY, tid, mask);
    return r < 0 ? errno_of(r) : 0;
}

int sched_getaffinity(pid_t pid, size_t size, cpu_set_t *set)
{
    int e = get_affinity((uint64_t)pid, size, set);
    if (e) {
        errno = e;
        return -1;
    }
    return 0;
}

int sched_setaffinity(pid_t pid, size_t size, const cpu_set_t *set)
{
    int e = set_affinity((uint64_t)pid, size, set);
    if (e) {
        errno = e;
        return -1;
    }
    return 0;
}

int sched_getcpu(void)
{
    return (int)sys_procctl(RAT_PROC_GETCPU, 0, 0);
}

static uint64_t tid_of(pthread_t t)
{
    return t == &main_thread ? (uint64_t)getpid() : (uint64_t)t->tid;
}

int pthread_getaffinity_np(pthread_t t, size_t size, cpu_set_t *set)
{
    if (t->state == ENDED || t->done)
        return ESRCH;
    return get_affinity(tid_of(t), size, set);
}

int pthread_setaffinity_np(pthread_t t, size_t size, const cpu_set_t *set)
{
    if (t->state == ENDED || t->done)
        return ESRCH;
    return set_affinity(tid_of(t), size, set);
}

int sched_getscheduler(pid_t pid)
{
    (void)pid;
    return SCHED_OTHER;
}

int sched_setscheduler(pid_t pid, int policy, const struct sched_param *param)
{
    (void)pid;
    if (policy != SCHED_OTHER || param->sched_priority != 0) {
        errno = EINVAL;
        return -1;
    }
    return SCHED_OTHER;
}

int sched_rr_get_interval(pid_t pid, struct timespec *interval)
{
    (void)pid;
    interval->tv_sec = 0;
    interval->tv_nsec = 10000000;       /* the timer's 100 Hz slice */
    return 0;
}

int pthread_getschedparam(pthread_t t, int *policy, struct sched_param *param)
{
    (void)t;
    *policy = SCHED_OTHER;
    param->sched_priority = 0;
    return 0;
}

/* Asked for a priority we do not have: no harm in going on without it. */
int pthread_setschedparam(pthread_t t, int policy, const struct sched_param *param)
{
    (void)t;
    (void)policy;
    (void)param;
    return 0;
}

int pthread_setschedprio(pthread_t t, int prio)
{
    (void)t;
    (void)prio;
    return 0;
}

int pthread_getconcurrency(void)
{
    return 0;
}

int pthread_setconcurrency(int level)
{
    return level < 0 ? EINVAL : 0;
}

/* fork's handlers (POSIX): prepare in the reverse order they were given,
   parent and child in that order. posix/syscalls.c's fork calls
   posix_atfork_run. */
#define ATFORK_MAX 32
static struct {
    void (*prepare)(void), (*parent)(void), (*child)(void);
} atfork[ATFORK_MAX];
static int atfork_count;

int pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void))
{
    if (atfork_count == ATFORK_MAX)
        return ENOMEM;
    atfork[atfork_count].prepare = prepare;
    atfork[atfork_count].parent = parent;
    atfork[atfork_count].child = child;
    atfork_count++;
    return 0;
}

void posix_atfork_run(int when)
{
    if (when == 0) {
        for (int i = atfork_count - 1; i >= 0; i--)
            if (atfork[i].prepare)
                atfork[i].prepare();
        return;
    }
    for (int i = 0; i < atfork_count; i++) {
        void (*fn)(void) = when == 1 ? atfork[i].parent : atfork[i].child;
        if (fn)
            fn();
    }
}

/* To thread t (its own blocked set decides when it acts on it; a
   signal whose action ends the process still ends all of it). */
int pthread_kill(pthread_t t, int sig)
{
    if (sig < 0 || sig >= NSIG)
        return EINVAL;
    if (t->state == ENDED || t->done)
        return ESRCH;
    int64_t tid = t == &main_thread ? (int64_t)getpid() : t->tid;
    int64_t r = sys_procctl(RAT_PROC_TKILL, (uint64_t)tid, (uint64_t)sig);
    return r == 0 ? 0 : r == RAT_ENOPROC ? ESRCH : EINVAL;
}

int pthread_cancel(pthread_t t)
{
    (void)t;
    return ENOSYS;
}

int pthread_setcancelstate(int state, int *old)
{
    (void)state;
    if (old)
        *old = PTHREAD_CANCEL_ENABLE;
    return 0;
}

int pthread_setcanceltype(int type, int *old)
{
    (void)type;
    if (old)
        *old = PTHREAD_CANCEL_DEFERRED;
    return 0;
}

void pthread_testcancel(void)
{
}

/* ---- attributes ------------------------------------------------------------ */

int pthread_attr_init(pthread_attr_t *a)
{
    *a = (pthread_attr_t){ .__stacksize = DEFAULT_STACK, .__guardsize = PAGE,
                           .__detachstate = PTHREAD_CREATE_JOINABLE,
                           .__scope = PTHREAD_SCOPE_SYSTEM,
                           .__inheritsched = PTHREAD_INHERIT_SCHED,
                           .__schedpolicy = SCHED_OTHER };
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *a)
{
    (void)a;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *a, int state)
{
    if (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    a->__detachstate = state;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *a, int *state)
{
    *state = a->__detachstate;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *a, size_t size)
{
    if (size < PTHREAD_STACK_MIN)
        return EINVAL;
    a->__stacksize = size;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *a, size_t *size)
{
    *size = a->__stacksize ? a->__stacksize : DEFAULT_STACK;
    return 0;
}

int pthread_attr_setguardsize(pthread_attr_t *a, size_t size)
{
    a->__guardsize = size;
    return 0;
}

int pthread_attr_getguardsize(const pthread_attr_t *a, size_t *size)
{
    *size = a->__guardsize;
    return 0;
}

int pthread_attr_setscope(pthread_attr_t *a, int scope)
{
    if (scope == PTHREAD_SCOPE_PROCESS)
        return ENOTSUP;
    if (scope != PTHREAD_SCOPE_SYSTEM)
        return EINVAL;
    a->__scope = scope;
    return 0;
}

int pthread_attr_getscope(const pthread_attr_t *a, int *scope)
{
    *scope = a->__scope;
    return 0;
}

int pthread_attr_setinheritsched(pthread_attr_t *a, int inherit)
{
    if (inherit != PTHREAD_INHERIT_SCHED && inherit != PTHREAD_EXPLICIT_SCHED)
        return EINVAL;
    a->__inheritsched = inherit;
    return 0;
}

int pthread_attr_getinheritsched(const pthread_attr_t *a, int *inherit)
{
    *inherit = a->__inheritsched;
    return 0;
}

int pthread_attr_setschedpolicy(pthread_attr_t *a, int policy)
{
    if (policy != SCHED_OTHER)
        return ENOTSUP;
    a->__schedpolicy = policy;
    return 0;
}

int pthread_attr_getschedpolicy(const pthread_attr_t *a, int *policy)
{
    *policy = a->__schedpolicy;
    return 0;
}

int pthread_attr_setschedparam(pthread_attr_t *a, const struct sched_param *param)
{
    a->__priority = param->sched_priority;
    return 0;
}

int pthread_attr_getschedparam(const pthread_attr_t *a, struct sched_param *param)
{
    param->sched_priority = a->__priority;
    return 0;
}
