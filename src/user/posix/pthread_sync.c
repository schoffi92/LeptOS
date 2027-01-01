/*
 * pthread_sync.c - what threads wait on: mutexes, condition variables,
 * read-write locks, spin locks, barriers and semaphores (docs/threads.md).
 *
 * Each sleeps on a futex: a word in the object itself, which the kernel
 * sleeps on only while it still holds the value the thread saw
 * (sys_futex_wait). Taking a free mutex or posting a semaphore nobody
 * waits for makes no system call.
 *
 * Deadlines (the timed calls) are absolute times on a clock -- the real
 * time unless a condition variable was told otherwise -- turned into the
 * milliseconds the kernel wants, again after every wake-up.
 */
#include <errno.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <time.h>

#include "rat.h"
#include "posix.h"

/* ---- time ------------------------------------------------------------------ */

/* Milliseconds until `abs` on `clock` (at least 1), or ETIMEDOUT/EINVAL. */
static int ms_until(clockid_t clock, const struct timespec *abs, uint64_t *ms)
{
    if (abs->tv_nsec < 0 || abs->tv_nsec >= 1000000000)
        return EINVAL;
    struct timespec now;
    clock_gettime(clock, &now);
    int64_t ns = ((int64_t)abs->tv_sec - now.tv_sec) * 1000000000 +
                 (abs->tv_nsec - now.tv_nsec);
    if (ns <= 0)
        return ETIMEDOUT;
    *ms = ((uint64_t)ns + 999999) / 1000000;
    return 0;
}

/* ---- the futex lock under mutexes -------------------------------------- */

/* 0 free, 1 taken, 2 taken and someone may sleep on it. */
static int word_lock(volatile unsigned *w, const struct timespec *abs)
{
    unsigned c = 0;
    if (__atomic_compare_exchange_n(w, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return 0;
    if (c != 2)
        c = __atomic_exchange_n(w, 2, __ATOMIC_ACQUIRE);
    while (c != 0) {
        uint64_t ms = 0;
        if (abs) {
            int e = ms_until(CLOCK_REALTIME, abs, &ms);
            if (e)
                return e;
        }
        sys_futex_wait(w, 2, ms);
        c = __atomic_exchange_n(w, 2, __ATOMIC_ACQUIRE);
    }
    return 0;
}

static void word_unlock(volatile unsigned *w)
{
    if (__atomic_fetch_sub(w, 1, __ATOMIC_RELEASE) != 1) {
        __atomic_store_n(w, 0, __ATOMIC_RELEASE);
        sys_futex_wake(w, 1);
    }
}

/* The calling thread: its thread pointer (the TCB's self pointer). */
static inline void *me(void)
{
    void *tp;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(tp));
    return tp;
}

/* ---- mutexes ----------------------------------------------------------------- */

int pthread_mutexattr_init(pthread_mutexattr_t *a)
{
    *a = (pthread_mutexattr_t){ .__type = PTHREAD_MUTEX_DEFAULT };
    return 0;
}

int pthread_mutexattr_destroy(pthread_mutexattr_t *a)
{
    (void)a;
    return 0;
}

int pthread_mutexattr_settype(pthread_mutexattr_t *a, int type)
{
    if (type != PTHREAD_MUTEX_NORMAL && type != PTHREAD_MUTEX_RECURSIVE &&
        type != PTHREAD_MUTEX_ERRORCHECK)
        return EINVAL;
    a->__type = type;
    return 0;
}

int pthread_mutexattr_gettype(const pthread_mutexattr_t *a, int *type)
{
    *type = a->__type;
    return 0;
}

int pthread_mutexattr_setpshared(pthread_mutexattr_t *a, int pshared)
{
    if (pshared == PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    a->__pshared = pshared;
    return 0;
}

int pthread_mutexattr_getpshared(const pthread_mutexattr_t *a, int *pshared)
{
    *pshared = a->__pshared;
    return 0;
}

int pthread_mutex_init(pthread_mutex_t *m, const pthread_mutexattr_t *a)
{
    *m = (pthread_mutex_t){ .__type = a ? a->__type : PTHREAD_MUTEX_DEFAULT };
    return 0;
}

int pthread_mutex_destroy(pthread_mutex_t *m)
{
    return m->__word ? EBUSY : 0;
}

static int mutex_lock(pthread_mutex_t *m, const struct timespec *abs)
{
    void *self = me();
    if (m->__type != PTHREAD_MUTEX_NORMAL && m->__owner == self) {
        if (m->__type == PTHREAD_MUTEX_ERRORCHECK)
            return EDEADLK;
        m->__count++;                   /* recursive: again */
        return 0;
    }
    int e = word_lock(&m->__word, abs);
    if (e)
        return e;
    m->__owner = self;
    m->__count = 1;
    return 0;
}

int pthread_mutex_lock(pthread_mutex_t *m)
{
    return mutex_lock(m, NULL);
}

int pthread_mutex_timedlock(pthread_mutex_t *m, const struct timespec *abs)
{
    return mutex_lock(m, abs);
}

int pthread_mutex_trylock(pthread_mutex_t *m)
{
    void *self = me();
    if (m->__type == PTHREAD_MUTEX_RECURSIVE && m->__owner == self) {
        m->__count++;
        return 0;
    }
    unsigned c = 0;
    if (!__atomic_compare_exchange_n(&m->__word, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return EBUSY;
    m->__owner = self;
    m->__count = 1;
    return 0;
}

int pthread_mutex_unlock(pthread_mutex_t *m)
{
    if (m->__type != PTHREAD_MUTEX_NORMAL) {
        if (m->__owner != me())
            return EPERM;
        if (--m->__count > 0)
            return 0;                   /* recursive: still held */
    }
    m->__owner = NULL;
    m->__count = 0;
    word_unlock(&m->__word);
    return 0;
}

/* ---- condition variables ---------------------------------------------------- */

int pthread_condattr_init(pthread_condattr_t *a)
{
    *a = (pthread_condattr_t){ .__clock = CLOCK_REALTIME };
    return 0;
}

int pthread_condattr_destroy(pthread_condattr_t *a)
{
    (void)a;
    return 0;
}

int pthread_condattr_setclock(pthread_condattr_t *a, clockid_t clock)
{
    if (clock != CLOCK_REALTIME && clock != CLOCK_MONOTONIC)
        return EINVAL;
    a->__clock = clock;
    return 0;
}

int pthread_condattr_getclock(const pthread_condattr_t *a, clockid_t *clock)
{
    *clock = a->__clock ? a->__clock : CLOCK_REALTIME;
    return 0;
}

int pthread_condattr_setpshared(pthread_condattr_t *a, int pshared)
{
    if (pshared == PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    a->__pshared = pshared;
    return 0;
}

int pthread_condattr_getpshared(const pthread_condattr_t *a, int *pshared)
{
    *pshared = a->__pshared;
    return 0;
}

int pthread_cond_init(pthread_cond_t *c, const pthread_condattr_t *a)
{
    *c = (pthread_cond_t){ .__clock = a && a->__clock != CLOCK_REALTIME ? a->__clock : 0 };
    return 0;
}

int pthread_cond_destroy(pthread_cond_t *c)
{
    (void)c;
    return 0;
}

/*
 * Note the sequence number, give up the mutex, and sleep while the number
 * is still the one noted: a signal between the two moves it, so the sleep
 * returns at once and nothing is missed. Waking early is allowed (POSIX
 * callers loop on their condition). The mutex is taken back as contended
 * (2), since others may be sleeping on it after a broadcast.
 */
static int cond_wait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abs)
{
    unsigned seq = __atomic_load_n(&c->__seq, __ATOMIC_ACQUIRE);
    void *owner = m->__owner;
    unsigned count = m->__count;
    if (m->__type != PTHREAD_MUTEX_NORMAL && owner != me())
        return EPERM;
    m->__owner = NULL;
    m->__count = 0;
    word_unlock(&m->__word);

    /* The kernel counts a timeout in ticks and may end it a little early:
       the clock says whether the deadline has passed. */
    int e = 0;
    uint64_t ms = 0;
    do {
        if (abs)
            e = ms_until(c->__clock ? c->__clock : CLOCK_REALTIME, abs, &ms);
    } while (!e && sys_futex_wait(&c->__seq, seq, ms) == RAT_ETIMEOUT);

    unsigned w = __atomic_exchange_n(&m->__word, 2, __ATOMIC_ACQUIRE);
    while (w != 0) {
        sys_futex_wait(&m->__word, 2, 0);
        w = __atomic_exchange_n(&m->__word, 2, __ATOMIC_ACQUIRE);
    }
    m->__owner = owner;
    m->__count = count;
    return e;
}

int pthread_cond_wait(pthread_cond_t *c, pthread_mutex_t *m)
{
    return cond_wait(c, m, NULL);
}

int pthread_cond_timedwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *abs)
{
    return cond_wait(c, m, abs);
}

int pthread_cond_signal(pthread_cond_t *c)
{
    __atomic_add_fetch(&c->__seq, 1, __ATOMIC_RELEASE);
    sys_futex_wake(&c->__seq, 1);
    return 0;
}

int pthread_cond_broadcast(pthread_cond_t *c)
{
    __atomic_add_fetch(&c->__seq, 1, __ATOMIC_RELEASE);
    sys_futex_wake(&c->__seq, (uint64_t)-1);
    return 0;
}

/* ---- read-write locks ------------------------------------------------------ */

/* Built on a mutex and two condition variables. Writers go first: once
   one waits, new readers wait too, so a stream of readers cannot starve
   it. */

int pthread_rwlockattr_init(pthread_rwlockattr_t *a)
{
    a->__pshared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_rwlockattr_destroy(pthread_rwlockattr_t *a)
{
    (void)a;
    return 0;
}

int pthread_rwlockattr_setpshared(pthread_rwlockattr_t *a, int pshared)
{
    if (pshared == PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    a->__pshared = pshared;
    return 0;
}

int pthread_rwlockattr_getpshared(const pthread_rwlockattr_t *a, int *pshared)
{
    *pshared = a->__pshared;
    return 0;
}

int pthread_rwlock_init(pthread_rwlock_t *l, const pthread_rwlockattr_t *a)
{
    (void)a;
    *l = (pthread_rwlock_t)PTHREAD_RWLOCK_INITIALIZER;
    return 0;
}

int pthread_rwlock_destroy(pthread_rwlock_t *l)
{
    return l->__readers || l->__writer ? EBUSY : 0;
}

static int rdlock(pthread_rwlock_t *l, const struct timespec *abs, int try)
{
    pthread_mutex_lock(&l->__lock);
    int e = 0;
    while (!e && (l->__writer || l->__writers_waiting))
        e = try ? EBUSY : cond_wait(&l->__readable, &l->__lock, abs);
    if (!e)
        l->__readers++;
    pthread_mutex_unlock(&l->__lock);
    return e;
}

static int wrlock(pthread_rwlock_t *l, const struct timespec *abs, int try)
{
    pthread_mutex_lock(&l->__lock);
    int e = 0;
    l->__writers_waiting++;
    while (!e && (l->__writer || l->__readers))
        e = try ? EBUSY : cond_wait(&l->__writable, &l->__lock, abs);
    l->__writers_waiting--;
    if (!e)
        l->__writer = 1;
    else if (!l->__writers_waiting)
        pthread_cond_broadcast(&l->__readable);     /* gave up: readers may go */
    pthread_mutex_unlock(&l->__lock);
    return e;
}

int pthread_rwlock_rdlock(pthread_rwlock_t *l)
{
    return rdlock(l, NULL, 0);
}

int pthread_rwlock_tryrdlock(pthread_rwlock_t *l)
{
    return rdlock(l, NULL, 1);
}

int pthread_rwlock_timedrdlock(pthread_rwlock_t *l, const struct timespec *abs)
{
    return rdlock(l, abs, 0);
}

int pthread_rwlock_wrlock(pthread_rwlock_t *l)
{
    return wrlock(l, NULL, 0);
}

int pthread_rwlock_trywrlock(pthread_rwlock_t *l)
{
    return wrlock(l, NULL, 1);
}

int pthread_rwlock_timedwrlock(pthread_rwlock_t *l, const struct timespec *abs)
{
    return wrlock(l, abs, 0);
}

int pthread_rwlock_unlock(pthread_rwlock_t *l)
{
    pthread_mutex_lock(&l->__lock);
    if (l->__writer)
        l->__writer = 0;
    else if (l->__readers)
        l->__readers--;
    if (!l->__readers && l->__writers_waiting)
        pthread_cond_signal(&l->__writable);
    else if (!l->__writers_waiting)
        pthread_cond_broadcast(&l->__readable);
    pthread_mutex_unlock(&l->__lock);
    return 0;
}

/* ---- spin locks --------------------------------------------------------------- */

/* One processor: spinning only wastes the slice the holder needs, so a
   spin lock that is taken yields instead. */
int pthread_spin_init(pthread_spinlock_t *s, int pshared)
{
    if (pshared == PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    *s = 0;
    return 0;
}

int pthread_spin_destroy(pthread_spinlock_t *s)
{
    (void)s;
    return 0;
}

int pthread_spin_lock(pthread_spinlock_t *s)
{
    while (__atomic_exchange_n(s, 1, __ATOMIC_ACQUIRE))
        sys_sleep(0);
    return 0;
}

int pthread_spin_trylock(pthread_spinlock_t *s)
{
    return __atomic_exchange_n(s, 1, __ATOMIC_ACQUIRE) ? EBUSY : 0;
}

int pthread_spin_unlock(pthread_spinlock_t *s)
{
    __atomic_store_n(s, 0, __ATOMIC_RELEASE);
    return 0;
}

/* ---- barriers ------------------------------------------------------------------- */

int pthread_barrierattr_init(pthread_barrierattr_t *a)
{
    a->__pshared = PTHREAD_PROCESS_PRIVATE;
    return 0;
}

int pthread_barrierattr_destroy(pthread_barrierattr_t *a)
{
    (void)a;
    return 0;
}

int pthread_barrierattr_setpshared(pthread_barrierattr_t *a, int pshared)
{
    if (pshared == PTHREAD_PROCESS_SHARED)
        return ENOTSUP;
    a->__pshared = pshared;
    return 0;
}

int pthread_barrierattr_getpshared(const pthread_barrierattr_t *a, int *pshared)
{
    *pshared = a->__pshared;
    return 0;
}

int pthread_barrier_init(pthread_barrier_t *b, const pthread_barrierattr_t *a, unsigned count)
{
    (void)a;
    if (count == 0)
        return EINVAL;
    *b = (pthread_barrier_t){ .__lock = PTHREAD_MUTEX_INITIALIZER,
                              .__done = PTHREAD_COND_INITIALIZER, .__count = count };
    return 0;
}

int pthread_barrier_destroy(pthread_barrier_t *b)
{
    return b->__waiting ? EBUSY : 0;
}

/* The last of `count` to arrive starts a new round and lets all go; it is
   the one told PTHREAD_BARRIER_SERIAL_THREAD. */
int pthread_barrier_wait(pthread_barrier_t *b)
{
    pthread_mutex_lock(&b->__lock);
    unsigned round = b->__round;
    if (++b->__waiting == b->__count) {
        b->__waiting = 0;
        b->__round++;
        pthread_cond_broadcast(&b->__done);
        pthread_mutex_unlock(&b->__lock);
        return PTHREAD_BARRIER_SERIAL_THREAD;
    }
    while (round == b->__round)
        cond_wait(&b->__done, &b->__lock, NULL);
    pthread_mutex_unlock(&b->__lock);
    return 0;
}

/* ---- semaphores ----------------------------------------------------------------- */

int sem_init(sem_t *s, int pshared, unsigned int value)
{
    if (pshared) {
        errno = ENOSYS;                 /* futexes are per process */
        return -1;
    }
    if (value > SEM_VALUE_MAX) {
        errno = EINVAL;
        return -1;
    }
    s->__value = value;
    s->__waiters = 0;
    return 0;
}

int sem_destroy(sem_t *s)
{
    (void)s;
    return 0;
}

int sem_trywait(sem_t *s)
{
    unsigned v = __atomic_load_n(&s->__value, __ATOMIC_ACQUIRE);
    while (v > 0)
        if (__atomic_compare_exchange_n(&s->__value, &v, v - 1, 0, __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE))
            return 0;
    errno = EAGAIN;
    return -1;
}

/* Sleep while the value is 0. A post in between changes it, and the kernel
   only sleeps while it is still 0: no wake-up is lost. */
static int sem_wait_until(sem_t *s, const struct timespec *abs)
{
    for (;;) {
        unsigned v = __atomic_load_n(&s->__value, __ATOMIC_ACQUIRE);
        while (v > 0)
            if (__atomic_compare_exchange_n(&s->__value, &v, v - 1, 0, __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE))
                return 0;
        uint64_t ms = 0;
        if (abs) {
            int e = ms_until(CLOCK_REALTIME, abs, &ms);
            if (e) {
                errno = e;
                return -1;
            }
        }
        __atomic_add_fetch(&s->__waiters, 1, __ATOMIC_SEQ_CST);
        int64_t r = sys_futex_wait(&s->__value, 0, ms);
        __atomic_sub_fetch(&s->__waiters, 1, __ATOMIC_SEQ_CST);
        if (r == RAT_EINTR && !rat_restartable(r)) {
            errno = EINTR;              /* a handler ran: Ctrl-C, say */
            return -1;
        }
    }
}

int sem_wait(sem_t *s)
{
    return sem_wait_until(s, NULL);
}

int sem_timedwait(sem_t *s, const struct timespec *abs)
{
    return sem_wait_until(s, abs);
}

int sem_post(sem_t *s)
{
    unsigned v = __atomic_load_n(&s->__value, __ATOMIC_ACQUIRE);
    do {
        if (v >= SEM_VALUE_MAX) {
            errno = EOVERFLOW;
            return -1;
        }
    } while (!__atomic_compare_exchange_n(&s->__value, &v, v + 1, 0, __ATOMIC_SEQ_CST,
                                          __ATOMIC_ACQUIRE));
    if (__atomic_load_n(&s->__waiters, __ATOMIC_SEQ_CST))
        sys_futex_wake(&s->__value, 1);
    return 0;
}

int sem_getvalue(sem_t *s, int *value)
{
    *value = (int)__atomic_load_n(&s->__value, __ATOMIC_ACQUIRE);
    return 0;
}

/* Named semaphores would live between processes: none. */
sem_t *sem_open(const char *name, int flags, ...)
{
    (void)name;
    (void)flags;
    errno = ENOSYS;
    return SEM_FAILED;
}

int sem_close(sem_t *s)
{
    (void)s;
    errno = ENOSYS;
    return -1;
}

int sem_unlink(const char *name)
{
    (void)name;
    errno = ENOSYS;
    return -1;
}
