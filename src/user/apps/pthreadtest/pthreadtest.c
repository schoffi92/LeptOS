/*
 * pthreadtest - POSIX threads in libc.so (docs/threads.md): threads and
 * their results, mutexes of the three kinds, condition variables (with
 * deadlines on both clocks), pthread_once, thread-specific data with
 * destructors, cleanup handlers, detached threads, semaphores, read-write
 * locks, spin locks, barriers, and more threads over time than the
 * kernel's limit at once. One PASS or FAIL line per check.
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <time.h>
#include <unistd.h>

#include "pty_client.h"

static int failures;

static void check(int ok, const char *what)
{
    printf("pthreadtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static long ms_since(const struct timespec *t0, clockid_t clock)
{
    struct timespec t;
    clock_gettime(clock, &t);
    return (t.tv_sec - t0->tv_sec) * 1000 + (t.tv_nsec - t0->tv_nsec) / 1000000;
}

static struct timespec in_ms(clockid_t clock, long ms)
{
    struct timespec t;
    clock_gettime(clock, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (ms % 1000) * 1000000;
    if (t.tv_nsec >= 1000000000) {
        t.tv_sec++;
        t.tv_nsec -= 1000000000;
    }
    return t;
}

/* ---- 1. a counter under a mutex: no update lost ---- */

static pthread_mutex_t counter_lock = PTHREAD_MUTEX_INITIALIZER;
static int counter;

static void *count_up(void *arg)
{
    (void)arg;
    for (int i = 0; i < 5000; i++) {
        pthread_mutex_lock(&counter_lock);
        int v = counter;
        if (i % 250 == 0)
            sched_yield();              /* let the others try to get in */
        counter = v + 1;
        pthread_mutex_unlock(&counter_lock);
    }
    return NULL;
}

/* ---- 2. results, pthread_exit and cleanup handlers ---- */

static int cleaned;

static void cleanup(void *arg)
{
    cleaned += (int)(intptr_t)arg;
}

static void deep_exit(int n)
{
    if (n == 0)
        pthread_exit((void *)(intptr_t)42);
    deep_exit(n - 1);
}

static void *exiter(void *arg)
{
    (void)arg;
    pthread_cleanup_push(cleanup, (void *)1);
    pthread_cleanup_push(cleanup, (void *)10);
    pthread_cleanup_pop(1);             /* runs: +10 */
    deep_exit(5);                       /* runs the other: +1 */
    pthread_cleanup_pop(0);
    return NULL;
}

static void *doubler(void *arg)
{
    return (void *)((intptr_t)arg * 2);
}

/* ---- 3. mutex kinds ---- */

static pthread_mutex_t shared_mutex;
static int other_result;

static void *try_other(void *arg)
{
    (void)arg;
    other_result = pthread_mutex_trylock(&shared_mutex);
    if (other_result == 0)
        pthread_mutex_unlock(&shared_mutex);
    return NULL;
}

static void *unlock_other(void *arg)
{
    (void)arg;
    other_result = pthread_mutex_unlock(&shared_mutex);
    return NULL;
}

/* ---- 4. a bounded queue: producer and consumer ---- */

#define QSIZE 4
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_not_empty = PTHREAD_COND_INITIALIZER;
static pthread_cond_t q_not_full = PTHREAD_COND_INITIALIZER;
static int queue[QSIZE], q_head, q_len;

static void *producer(void *arg)
{
    (void)arg;
    for (int i = 1; i <= 200; i++) {
        pthread_mutex_lock(&q_lock);
        while (q_len == QSIZE)
            pthread_cond_wait(&q_not_full, &q_lock);
        queue[(q_head + q_len++) % QSIZE] = i;
        pthread_cond_signal(&q_not_empty);
        pthread_mutex_unlock(&q_lock);
    }
    return NULL;
}

static void *consumer(void *arg)
{
    (void)arg;
    long sum = 0;
    for (int i = 0; i < 200; i++) {
        pthread_mutex_lock(&q_lock);
        while (q_len == 0)
            pthread_cond_wait(&q_not_empty, &q_lock);
        sum += queue[q_head];
        q_head = (q_head + 1) % QSIZE;
        q_len--;
        pthread_cond_signal(&q_not_full);
        pthread_mutex_unlock(&q_lock);
    }
    return (void *)sum;
}

/* ---- 5. once, keys ---- */

static pthread_once_t once = PTHREAD_ONCE_INIT;
static int once_runs;

static void once_init(void)
{
    once_runs++;
    usleep(20000);                      /* the others must wait for it */
}

static pthread_key_t key;
static int destroyed_sum;

static void destroy(void *v)
{
    __atomic_add_fetch(&destroyed_sum, (int)(intptr_t)v, __ATOMIC_RELAXED);
}

static void *once_and_key(void *arg)
{
    pthread_once(&once, once_init);
    int ok = once_runs == 1;
    pthread_setspecific(key, arg);
    usleep(5000);
    ok = ok && pthread_getspecific(key) == arg;
    return (void *)(intptr_t)ok;
}

/* ---- 6. detached threads and semaphores ---- */

static sem_t done_sem;

static void *detached_work(void *arg)
{
    (void)arg;
    sem_post(&done_sem);
    return NULL;
}

/* Lives until released: detaching it twice must find it still there (a
   thread that has ended is freed by the first detach, and the second
   would touch freed memory). */
static sem_t release_sem;

static void *held(void *arg)
{
    (void)arg;
    sem_wait(&release_sem);
    sem_post(&done_sem);
    return NULL;
}

static sem_t count_sem;

static void *poster(void *arg)
{
    (void)arg;
    for (int i = 0; i < 100; i++) {
        sem_post(&count_sem);
        if (i % 10 == 0)
            sched_yield();
    }
    return NULL;
}

/* ---- 7. rwlock, barrier, spin ---- */

static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static int rd_result, wr_result;

static void *rw_try(void *arg)
{
    (void)arg;
    rd_result = pthread_rwlock_tryrdlock(&rw);
    if (rd_result == 0)
        pthread_rwlock_unlock(&rw);
    wr_result = pthread_rwlock_trywrlock(&rw);
    if (wr_result == 0)
        pthread_rwlock_unlock(&rw);
    return NULL;
}

static pthread_barrier_t barrier;
static int serial_count, past_barrier;

static void *at_barrier(void *arg)
{
    (void)arg;
    if (pthread_barrier_wait(&barrier) == PTHREAD_BARRIER_SERIAL_THREAD)
        __atomic_add_fetch(&serial_count, 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&past_barrier, 1, __ATOMIC_RELAXED);
    return NULL;
}

static pthread_spinlock_t spin;
static int spin_counter;

static void *spin_up(void *arg)
{
    (void)arg;
    for (int i = 0; i < 3000; i++) {
        pthread_spin_lock(&spin);
        int v = spin_counter;
        if (i % 300 == 0)
            sched_yield();
        spin_counter = v + 1;
        pthread_spin_unlock(&spin);
    }
    return NULL;
}

static void *big_stack(void *arg)
{
    (void)arg;
    volatile char big[512 * 1024];
    for (size_t i = 0; i < sizeof big; i += 4096)
        big[i] = (char)i;
    return (void *)(intptr_t)(big[4096] == (char)4096);
}

static void *self_check(void *arg)
{
    pthread_t me = pthread_self();
    int ok = pthread_equal(me, *(pthread_t *)arg) && pthread_join(me, NULL) == EDEADLK;
    char name[16];
    ok = ok && pthread_setname_np(me, "worker") == 0 && pthread_getname_np(me, name, sizeof name) == 0 &&
         strcmp(name, "worker") == 0;
    /* Linux's prctl, as dav1d names its threads: a long name is cut to 15. */
    char got[16];
    ok = ok && prctl(PR_SET_NAME, "dav1d-worker-number-1") == 0 && prctl(PR_GET_NAME, got) == 0 &&
         strcmp(got, "dav1d-worker-nu") == 0 && pthread_getname_np(me, name, sizeof name) == 0 &&
         strcmp(name, got) == 0 && prctl(12345, got) == -1 && errno == EINVAL;
    return (void *)(intptr_t)ok;
}

/* Two threads, each reading its own empty pipe of the pipe service (ptyd;
   pipe() itself keeps a pipe in the process until a child gets it, so the
   service is asked directly): both reads wait in ptyd at once. When the
   bytes come -- with the main thread's write call -- each reader must get
   its own pipe's bytes: ptyd answers a waiting call later and must answer
   that thread's call, not "the process's call accepted last" (that is the
   write itself) (K8). */
struct pipe_reader {
    uint32_t handle;
    char got[8];
};

static void *read_pipe(void *arg)
{
    struct pipe_reader *pr = arg;
    int64_t n = pty_read(pr->handle, pr->got, sizeof pr->got - 1);
    pr->got[n > 0 ? n : 0] = 0;
    return NULL;
}

static int two_pipe_readers(void)
{
    uint32_t r1, w1, r2, w2;
    if (pty_pipe(&r1, &w1) < 0 || pty_pipe(&r2, &w2) < 0)
        return 0;
    struct pipe_reader a = { .handle = r1 }, b = { .handle = r2 };
    pthread_t ta, tb;
    pthread_create(&ta, NULL, read_pipe, &a);
    usleep(100 * 1000);                 /* a waits in ptyd first, */
    pthread_create(&tb, NULL, read_pipe, &b);
    usleep(100 * 1000);                 /* then b */
    int64_t w = pty_write(w1, "one", 3);    /* for a */
    usleep(100 * 1000);
    w += pty_write(w2, "two", 3);       /* for b */
    pthread_join(ta, NULL);
    pthread_join(tb, NULL);
    printf("pthreadtest: the reader of pipe 1 got \"%s\", of pipe 2 \"%s\"; the writes said %ld\n",
           a.got, b.got, (long)w);
    pty_close(r1);
    pty_close(w1);
    pty_close(r2);
    pty_close(w2);
    return !strcmp(a.got, "one") && !strcmp(b.got, "two") && w == 6;
}

int main(void)
{
    pthread_t t[8];
    void *r;

    /* 1 */
    for (int i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, count_up, NULL);
    for (int i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    check(counter == 20000, "a counter four threads raise under one mutex loses nothing");

    /* 2 */
    pthread_create(&t[0], NULL, doubler, (void *)21);
    check(pthread_join(t[0], &r) == 0 && (intptr_t)r == 42, "pthread_join gives what the thread returned");
    pthread_create(&t[0], NULL, exiter, NULL);
    check(pthread_join(t[0], &r) == 0 && (intptr_t)r == 42 && cleaned == 11,
          "pthread_exit from deep down, cleanup handlers run (pop and exit)");
    pthread_create(&t[0], NULL, self_check, &t[0]);
    pthread_join(t[0], &r);
    check(r != NULL, "pthread_self, pthread_equal, joining oneself is EDEADLK, thread names (and prctl)");

    /* 3 */
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&shared_mutex, &ma);
    int ok = pthread_mutex_lock(&shared_mutex) == 0 && pthread_mutex_lock(&shared_mutex) == 0;
    pthread_create(&t[0], NULL, try_other, NULL);
    pthread_join(t[0], NULL);
    ok = ok && other_result == EBUSY;
    pthread_mutex_unlock(&shared_mutex);
    pthread_create(&t[0], NULL, try_other, NULL);
    pthread_join(t[0], NULL);
    ok = ok && other_result == EBUSY;                   /* taken twice: still ours */
    pthread_mutex_unlock(&shared_mutex);
    pthread_create(&t[0], NULL, try_other, NULL);
    pthread_join(t[0], NULL);
    check(ok && other_result == 0, "a recursive mutex: taken twice, given back twice");
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_ERRORCHECK);
    pthread_mutex_init(&shared_mutex, &ma);
    pthread_mutex_lock(&shared_mutex);
    ok = pthread_mutex_lock(&shared_mutex) == EDEADLK;
    pthread_create(&t[0], NULL, unlock_other, NULL);
    pthread_join(t[0], NULL);
    check(ok && other_result == EPERM && pthread_mutex_unlock(&shared_mutex) == 0,
          "an error-checking mutex: EDEADLK taken twice, EPERM unlocked by another");
    pthread_mutex_t plain = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&plain);
    struct timespec t0, dl;
    clock_gettime(CLOCK_REALTIME, &t0);
    dl = in_ms(CLOCK_REALTIME, 60);
    int e = pthread_mutex_timedlock(&plain, &dl);
    long waited = ms_since(&t0, CLOCK_REALTIME);
    check(e == ETIMEDOUT && waited >= 50, "pthread_mutex_timedlock gives up at its deadline");

    /* 4 */
    pthread_create(&t[0], NULL, consumer, NULL);
    pthread_create(&t[1], NULL, producer, NULL);
    pthread_join(t[1], NULL);
    pthread_join(t[0], &r);
    check((long)r == 200 * 201 / 2, "a producer and a consumer through a queue of 4 (condition variables)");
    pthread_mutex_lock(&q_lock);
    clock_gettime(CLOCK_REALTIME, &t0);
    dl = in_ms(CLOCK_REALTIME, 100);
    e = pthread_cond_timedwait(&q_not_empty, &q_lock, &dl);
    waited = ms_since(&t0, CLOCK_REALTIME);
    pthread_mutex_unlock(&q_lock);
    check(e == ETIMEDOUT && waited >= 90, "pthread_cond_timedwait: ETIMEDOUT at a real-time deadline");
    pthread_condattr_t ca;
    pthread_cond_t mono;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&mono, &ca);
    pthread_mutex_lock(&q_lock);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    dl = in_ms(CLOCK_MONOTONIC, 50);
    e = pthread_cond_timedwait(&mono, &q_lock, &dl);
    waited = ms_since(&t0, CLOCK_MONOTONIC);
    pthread_mutex_unlock(&q_lock);
    check(e == ETIMEDOUT && waited >= 40, "... and at a CLOCK_MONOTONIC one (pthread_condattr_setclock)");

    /* 5 */
    pthread_key_create(&key, destroy);
    pthread_setspecific(key, (void *)1000);
    for (int i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, once_and_key, (void *)(intptr_t)(i + 1));
    ok = 1;
    for (int i = 0; i < 4; i++) {
        pthread_join(t[i], &r);
        ok = ok && r != NULL;
    }
    check(ok && once_runs == 1, "pthread_once runs once while four threads ask, the others wait");
    check(destroyed_sum == 1 + 2 + 3 + 4 && pthread_getspecific(key) == (void *)1000,
          "thread-specific data: each its own value, destructors at the threads' end");
    pthread_key_delete(key);

    /* 6 */
    sem_init(&done_sem, 0, 0);
    pthread_attr_t da;
    pthread_attr_init(&da);
    pthread_attr_setdetachstate(&da, PTHREAD_CREATE_DETACHED);
    ok = 1;
    for (int i = 0; i < 8; i++)
        ok = ok && pthread_create(&t[0], &da, detached_work, NULL) == 0;
    for (int i = 0; i < 8; i++)
        ok = ok && sem_wait(&done_sem) == 0;
    check(ok, "detached threads: eight run and say so through a semaphore");
    sem_init(&release_sem, 0, 0);
    pthread_create(&t[0], NULL, held, NULL);
    int twice = pthread_detach(t[0]) == 0 && pthread_detach(t[0]) == EINVAL;
    sem_post(&release_sem);
    check(twice && sem_wait(&done_sem) == 0, "pthread_detach, and EINVAL detaching twice");
    ok = 1;
    for (int i = 0; i < 100 && ok; i++)
        ok = pthread_create(&t[0], NULL, doubler, (void *)(intptr_t)i) == 0 &&
             pthread_join(t[0], &r) == 0 && (intptr_t)r == 2 * i;
    check(ok, "100 threads one after another (more than the 64 the kernel allows at once)");
    sem_init(&count_sem, 0, 0);
    for (int i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, poster, NULL);
    ok = 1;
    for (int i = 0; i < 400; i++)
        ok = ok && sem_wait(&count_sem) == 0;
    for (int i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    int v = -1;
    sem_getvalue(&count_sem, &v);
    check(ok && v == 0 && sem_trywait(&count_sem) == -1 && errno == EAGAIN,
          "a semaphore: 400 posts from four threads, 400 waits, then EAGAIN");
    clock_gettime(CLOCK_REALTIME, &t0);
    dl = in_ms(CLOCK_REALTIME, 50);
    e = sem_timedwait(&count_sem, &dl);
    check(e == -1 && errno == ETIMEDOUT && ms_since(&t0, CLOCK_REALTIME) >= 40,
          "sem_timedwait: ETIMEDOUT at its deadline");
    sem_t shared;
    check(sem_init(&shared, 1, 0) == -1 && errno == ENOSYS, "sem_init: no semaphores between processes");

    /* 7 */
    pthread_rwlock_rdlock(&rw);
    pthread_create(&t[0], NULL, rw_try, NULL);
    pthread_join(t[0], NULL);
    ok = rd_result == 0 && wr_result == EBUSY;
    pthread_rwlock_unlock(&rw);
    pthread_rwlock_wrlock(&rw);
    pthread_create(&t[0], NULL, rw_try, NULL);
    pthread_join(t[0], NULL);
    ok = ok && rd_result == EBUSY && wr_result == EBUSY;
    pthread_rwlock_unlock(&rw);
    pthread_create(&t[0], NULL, rw_try, NULL);
    pthread_join(t[0], NULL);
    check(ok && rd_result == 0 && wr_result == 0,
          "a read-write lock: readers together, a writer alone");
    pthread_barrier_init(&barrier, NULL, 4);
    for (int i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, at_barrier, NULL);
    for (int i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    check(serial_count == 1 && past_barrier == 4, "a barrier for four: all pass, one is the serial thread");
    pthread_spin_init(&spin, PTHREAD_PROCESS_PRIVATE);
    for (int i = 0; i < 3; i++)
        pthread_create(&t[i], NULL, spin_up, NULL);
    for (int i = 0; i < 3; i++)
        pthread_join(t[i], NULL);
    check(spin_counter == 9000, "a spin lock keeps a counter whole");

    /* 8 */
    pthread_attr_t sa;
    pthread_attr_init(&sa);
    size_t size = 0;
    ok = pthread_attr_setstacksize(&sa, 1024 * 1024) == 0 && pthread_attr_getstacksize(&sa, &size) == 0 &&
         size == 1024 * 1024 && pthread_attr_setstacksize(&sa, 100) == EINVAL;
    ok = ok && pthread_create(&t[0], &sa, big_stack, NULL) == 0 && pthread_join(t[0], &r) == 0 && r;
    check(ok, "a thread with a 1 MiB stack (pthread_attr_setstacksize) uses 512 KiB of it");
    check(pthread_cancel(pthread_self()) == ENOSYS, "pthread_cancel: not supported (ENOSYS)");
    check(two_pipe_readers(), "two threads waiting on two pipes: each gets its own pipe's bytes");

    if (failures)
        printf("pthreadtest: %d FAILED\n", failures);
    else
        printf("pthreadtest: PASS all\n");
    return failures ? 1 : 0;
}
