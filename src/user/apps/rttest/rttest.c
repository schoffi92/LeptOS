/*
 * rttest - checks of urgent threads at boot (docs/smp.md, "Urgent threads").
 *
 *   rttest            as root: priorities given and taken, an urgent thread
 *                     does not wait behind busy ones, one that never stops
 *                     leaves time to the others; a big mmap lets an urgent
 *                     one in, and stays right with several at once
 *   rttest stranger   as anybody else: refused
 *
 * Everything runs on one processor, whatever the computer has.
 */
#define _GNU_SOURCE                     /* cpu_set_t */
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "rat.h"

static int failures;

static void check(int ok, const char *what, long got)
{
    printf("rttest: %s %s (got %ld)\n", ok ? "PASS" : "FAIL", what, got);
    fflush(stdout);
    failures += !ok;
}

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int set(uint64_t level)
{
    return (int)sys_procctl(RAT_PROC_SETRT, 0, level);
}

static volatile int stop;
static volatile uint64_t turns[4];      /* how much each busy thread got done */

static void *busy(void *arg)
{
    volatile uint64_t *mine = arg;
    while (!stop)
        (*mine)++;
    return NULL;
}

/* ---- Waking ------------------------------------------------------------------ */

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t bell = PTHREAD_COND_INITIALIZER;
static int64_t rung;                    /* when; 0: not */
static int64_t waited[2][50];           /* until the sleeper ran: ordinary, urgent */

static void *sleeper(void *arg)
{
    int urgent = (int)(intptr_t)arg;
    if (urgent && set(1) != 0)
        return NULL;
    for (int i = 0; i < 50; i++) {
        pthread_mutex_lock(&lock);
        while (!rung)
            pthread_cond_wait(&bell, &lock);
        waited[urgent][i] = now_us() - rung;
        rung = 0;
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static int64_t median(int64_t *v)
{
    for (int i = 1; i < 50; i++)
        for (int k = i; k > 0 && v[k] < v[k - 1]; k--) {
            int64_t t = v[k];
            v[k] = v[k - 1];
            v[k - 1] = t;
        }
    return v[25];
}

static void waking(int urgent)
{
    pthread_t t;
    pthread_create(&t, NULL, sleeper, (void *)(intptr_t)urgent);
    for (int i = 0; i < 50; i++) {
        usleep(20000);
        pthread_mutex_lock(&lock);
        rung = now_us();
        pthread_mutex_unlock(&lock);
        pthread_cond_signal(&bell);
        for (;;) {                      /* until it has heard */
            pthread_mutex_lock(&lock);
            int64_t r = rung;
            pthread_mutex_unlock(&lock);
            if (!r)
                break;
            usleep(1000);
        }
    }
    pthread_join(t, NULL);
}

/* ---- The limit ------------------------------------------------------------------ */

static void *never_stops(void *arg)
{
    if (set(RAT_RT_MAX) != 0)
        return NULL;
    return busy(arg);
}

/* Two seconds of `urgent` urgent threads and an ordinary one, none of which
   ever waits: what the ordinary one got, in per cent. */
static long share(int urgent)
{
    pthread_t t[4];
    stop = 0;
    for (int i = 0; i <= urgent; i++)
        turns[i] = 0;
    set(RAT_RT_MAX);                    /* so that this thread sees the end */
    pthread_create(&t[0], NULL, busy, (void *)&turns[0]);
    for (int i = 1; i <= urgent; i++)
        pthread_create(&t[i], NULL, never_stops, (void *)&turns[i]);
    sleep(2);
    stop = 1;
    set(0);
    uint64_t all = 0;
    for (int i = 0; i <= urgent; i++) {
        pthread_join(t[i], NULL);
        all += turns[i];
    }
    return all ? (long)(turns[0] * 100 / all) : -1;
}

/* ---- A big mmap ------------------------------------------------------------------ */

#define BIG (64u << 20)

static int64_t late[50];                /* how much later than asked it woke */

static void *ticker(void *arg)
{
    (void)arg;
    if (set(1) != 0)
        return NULL;
    for (int i = 0; i < 50; i++) {
        int64_t t = now_us();
        usleep(10000);
        late[i] = now_us() - t - 10000;
    }
    stop = 1;
    return NULL;
}

static volatile int wrong;

/* Maps, looks whether all is zero, writes its own number, and looks again
   whether it is still there: nobody else got the same pages. */
static void *mapper(void *arg)
{
    unsigned char mine = (unsigned char)(intptr_t)arg;
    for (int i = 0; i < 40; i++) {
        size_t len = (size_t)(17 + i * 5 % 90) * 4096;
        unsigned char *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) {
            wrong++;
            continue;
        }
        for (size_t k = 0; k < len; k += 8)
            wrong += *(uint64_t *)(m + k) != 0;
        memset(m, mine, len);
        sched_yield();
        for (size_t k = 0; k < len; k += 4096)
            wrong += m[k] != mine || m[k + 4095] != mine;
        munmap(m, len);
    }
    return NULL;
}

/* KiB of free memory, from /proc/meminfo. */
static long free_kib(void)
{
    char line[128];
    long kib = -1;
    FILE *f = fopen("/proc/meminfo", "r");
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "MemFree: %ld", &kib) == 1)
            break;
    if (f)
        fclose(f);
    return kib;
}

static void mapping(void)
{
    pthread_t t[4];
    stop = 0;
    pthread_create(&t[0], NULL, ticker, NULL);
    int maps = 0;
    while (!stop) {
        void *m = mmap(NULL, BIG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED)
            break;
        munmap(m, BIG);
        maps++;
    }
    pthread_join(t[0], NULL);
    int64_t most = 0;
    for (int i = 0; i < 50; i++)
        if (late[i] > most)
            most = late[i];
    long mid = (long)median(late);
    printf("rttest: beside %d mmaps of 64 MiB: late %ld us, at most %ld us\n", maps, mid, (long)most);
    /* usleep itself is up to two ticks late, 20 ms; the mmap takes longer. */
    check(maps > 0 && mid < 30000, "an urgent thread runs in the middle of a big mmap (us)", mid);

    for (intptr_t i = 0; i < 4; i++)
        pthread_create(&t[i], NULL, mapper, (void *)(i + 1));
    for (int i = 0; i < 4; i++)
        pthread_join(t[i], NULL);
    check(!wrong, "four threads map at once: zeroed, and each its own", wrong);

    long before = free_kib();
    for (int i = 0; i < 20; i++) {      /* killed in the middle of one */
        pid_t child = fork();
        if (child == 0)
            for (;;) {
                void *m = mmap(NULL, BIG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (m != MAP_FAILED)
                    munmap(m, BIG);
            }
        usleep(15000 + i * 1000);
        kill(child, SIGKILL);
        waitpid(child, NULL, 0);
    }
    usleep(100000);
    long lost = before - free_kib();
    check(before > 0 && lost < 8192, "ended in the middle of one 20 times: the memory is back (KiB)", lost);
}

int main(int argc, char **argv)
{
    (void)argv;
    if (argc > 1) {
        check(set(1) == RAT_EPERM, "only root may make a thread urgent", set(1));
        check(set(0) == RAT_EPERM, "... or change that at all", set(0));
        check(sys_procctl(RAT_PROC_GETRT, 0, 0) == 0, "everybody may ask", 0);
    } else {
        cpu_set_t one;
        CPU_ZERO(&one);
        CPU_SET(0, &one);
        check(sched_setaffinity(0, sizeof one, &one) == 0, "on one processor", 0);
        check(set(RAT_RT_MAX + 1) == RAT_EINVAL, "no such level", 0);
        check(sys_procctl(RAT_PROC_SETRT, 99999999, 1) == RAT_ENOPROC, "no such thread", 0);
        int r = set(2);
        check(r == 0 && sys_procctl(RAT_PROC_GETRT, 0, 0) == 2, "a level given", r);
        pid_t child = fork();
        if (child == 0)
            _exit((int)sys_procctl(RAT_PROC_GETRT, 0, 0));
        int st = -1;
        waitpid(child, &st, 0);
        check(st == 0, "a child does not get it", st);
        r = set(0);
        check(r == 0 && sys_procctl(RAT_PROC_GETRT, 0, 0) == 0, "... and taken", r);

        pthread_t t[2];
        for (int i = 0; i < 2; i++)
            pthread_create(&t[i], NULL, busy, (void *)&turns[i]);
        waking(0);
        waking(1);
        stop = 1;
        for (int i = 0; i < 2; i++)
            pthread_join(t[i], NULL);
        long ordinary = (long)median(waited[0]), urgent = (long)median(waited[1]);
        printf("rttest: woken beside two busy threads: ordinary %ld us, urgent %ld us\n", ordinary, urgent);
        check(urgent < 2000, "an urgent thread runs at once (us)", urgent);
        /* (An ordinary one that slept comes first too, since the run queues of
           docs/smp.md: about as fast here, so there is no "faster" to ask for.) */
        check(urgent < ordinary + 1000, "... no later than an ordinary one (us)", ordinary);

        long s = share(1);
        check(s >= 10 && s <= 50, "one urgent thread that never stops leaves time (per cent)", s);
        s = share(3);
        check(s >= 5 && s <= 45, "three leave some too", s);
        mapping();
    }
    printf("rttest: %s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
