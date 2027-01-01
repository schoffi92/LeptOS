/*
 * pool.c - l2d_parallel: numbered pieces of work on several threads.
 *
 * The threads are started the first time there is enough to do and then
 * wait for the next time. One job runs at a time; a second canvas that
 * comes meanwhile does its work on its own thread.
 */
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

#include "l2d_internal.h"

#define MAX_THREADS 8

static pthread_mutex_t one = PTHREAD_MUTEX_INITIALIZER;         /* held during a job */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;        /* of what is below */
static pthread_cond_t start = PTHREAD_COND_INITIALIZER, done = PTHREAD_COND_INITIALIZER;
static int wanted, started, joining, busy, count;
static unsigned generation;
static int next;                        /* the piece to do next: atomic */
static void (*job)(void *, int);
static void *job_data;

void l2d_set_threads(int n)
{
    pthread_mutex_lock(&lock);
    wanted = n < 0 ? 0 : n > MAX_THREADS ? MAX_THREADS : n;
    pthread_mutex_unlock(&lock);
}

static void run_pieces(void)
{
    int i;
    while ((i = __atomic_fetch_add(&next, 1, __ATOMIC_RELAXED)) < count)
        job(job_data, i);
}

static void *worker(void *arg)
{
    unsigned seen = 0;
    (void)arg;
    pthread_mutex_lock(&lock);
    for (;;) {
        while (generation == seen || !joining)
            pthread_cond_wait(&start, &lock);
        seen = generation;
        joining--;
        pthread_mutex_unlock(&lock);
        run_pieces();
        pthread_mutex_lock(&lock);
        if (--busy == 0)
            pthread_cond_signal(&done);
    }
    return NULL;
}

void l2d_parallel(int n, int large, void (*work)(void *data, int i), void *data)
{
    pthread_mutex_lock(&lock);
    int threads = wanted ? wanted : (int)sysconf(_SC_NPROCESSORS_ONLN);
    pthread_mutex_unlock(&lock);
    threads = threads > MAX_THREADS ? MAX_THREADS : threads;
    threads = threads > n ? n : threads;
    if (!large || threads < 2 || pthread_mutex_trylock(&one) != 0) {
        for (int i = 0; i < n; i++)
            work(data, i);
        return;
    }
    pthread_mutex_lock(&lock);
    while (started < threads - 1) {
        pthread_t t;
        pthread_attr_t a;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 128 * 1024);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        int bad = pthread_create(&t, &a, worker, NULL);
        pthread_attr_destroy(&a);
        if (bad)
            break;
        started++;
    }
    job = work;
    job_data = data;
    count = n;
    __atomic_store_n(&next, 0, __ATOMIC_RELAXED);
    busy = joining = started < threads - 1 ? started : threads - 1;
    generation++;
    pthread_cond_broadcast(&start);
    pthread_mutex_unlock(&lock);
    run_pieces();
    pthread_mutex_lock(&lock);
    while (busy)
        pthread_cond_wait(&done, &lock);
    pthread_mutex_unlock(&lock);
    pthread_mutex_unlock(&one);
}
