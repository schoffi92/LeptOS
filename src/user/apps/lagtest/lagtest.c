/*
 * lagtest - do waiting threads run in time while others compute?
 *
 * The first thread sleeps 10 ms again and again, as a window's timer or a
 * player filling its sound does, for 2 seconds each: with nobody else
 * running, with a thread computing on one processor (each in turn), on all
 * of them, and with one more thread than processors. The computing threads
 * make no system calls: one that enters the kernel now and then would hide
 * lost timer interrupts. One that sees the sleeper not run for a second
 * counts a stall and enters the kernel, which gets the timers going again.
 *
 * Then two threads wake each other through two pipes (each byte goes by way
 * of the pipe server), with one more thread computing than processors: the
 * woken ones must come before those that compute, or one round takes many
 * ticks; and those that compute must still get their share.
 *
 * Fails on any stall, and when a sleep ends more than LATE_MS late with a
 * processor to spare.
 * (In VirtualBox over Hyper-V the timers stopped whenever the last
 * processor computed: docs/smp.md, "VirtualBox".)
 * Times are the processor's own counter: the clock itself needs the timer.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the log.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define SPINNERS_MAX 33
#define SLEEP_MS 10
#define LATE_MS  100
#define TSC      __builtin_ia32_rdtsc()

static uint64_t second;                 /* TSC steps in one */
static volatile int stop, stalls;
static volatile uint64_t spins;         /* what those that compute got done */
static volatile uint64_t awake;         /* when the sleeper last ran */
static int failures;

static void sleep_ms(long ms)
{
    struct timespec w = { ms / 1000, ms % 1000 * 1000000 };
    nanosleep(&w, NULL);
}

static void *spin(void *arg)
{
    (void)arg;
    uint64_t seen = awake, since = TSC, n = 0;
    while (!stop) {
        n++;
        if (awake != seen) {
            seen = awake;
            since = TSC;
        } else if (TSC - since > second) {
            __atomic_add_fetch(&stalls, 1, __ATOMIC_RELAXED);
            sched_yield();
            since = TSC;
        }
    }
    __atomic_add_fetch(&spins, n, __ATOMIC_RELAXED);
    return NULL;
}

static int there[2], back[2];

static void *answer(void *arg)
{
    (void)arg;
    char c;
    while (read(there[0], &c, 1) == 1 && write(back[1], &c, 1) == 1)
        ;
    return NULL;
}

/* Rounds through the pipes in two seconds, beside n computing threads. */
static unsigned long rounds(int n)
{
    static pthread_t t[SPINNERS_MAX];
    pthread_t a;
    char c = 0;
    unsigned long done = 0;
    if (pipe(there) || pipe(back))
        return 0;
    pthread_create(&a, NULL, answer, NULL);
    stop = stalls = 0;
    spins = 0;
    awake = TSC;
    for (int i = 0; i < n; i++)
        pthread_create(&t[i], NULL, spin, NULL);
    for (uint64_t start = TSC; TSC - start < 2 * second; done++) {
        if (write(there[1], &c, 1) != 1 || read(back[0], &c, 1) != 1)
            break;
        awake = TSC;
    }
    stop = 1;
    for (int i = 0; i < n; i++)
        pthread_join(t[i], NULL);
    close(there[1]);
    pthread_join(a, NULL);
    close(there[0]);
    close(back[0]);
    close(back[1]);
    return done;
}

static void wakes(int cpus)
{
    /* What the computing threads get done alone: the sleeper only sleeps. */
    static pthread_t t[SPINNERS_MAX];
    stop = 0;
    spins = 0;
    for (int i = 0; i <= cpus; i++)
        pthread_create(&t[i], NULL, spin, NULL);
    for (uint64_t start = TSC; TSC - start < 2 * second; awake = TSC)
        sleep_ms(SLEEP_MS);
    stop = 1;
    for (int i = 0; i <= cpus; i++)
        pthread_join(t[i], NULL);
    uint64_t alone = spins;

    unsigned long idle = rounds(0), busy = rounds(cpus + 1);
    unsigned share = alone ? (unsigned)(spins * 100 / alone) : 0;
    int bad = busy < 500 || busy < idle / 10 || share < 15;
    failures += bad;
    printf("lagtest: %s woken before computing: %lu rounds, %lu beside %d threads, which got %u%% done\n",
           bad ? "FAIL" : "PASS", idle, busy, cpus + 1, share);
    fflush(stdout);
}

/* n threads computing, on processor `cpu` (-1: anywhere). */
static void run(const char *what, int n, int cpu, int spare)
{
    static pthread_t t[SPINNERS_MAX];
    stop = stalls = 0;
    awake = TSC;
    for (int i = 0; i < n; i++) {
        pthread_create(&t[i], NULL, spin, NULL);
        if (cpu >= 0) {
            cpu_set_t set;
            CPU_ZERO(&set);
            CPU_SET(cpu, &set);
            pthread_setaffinity_np(t[i], sizeof set, &set);
        }
    }
    uint64_t start = TSC, sum = 0, worst = 0, sleeps = 0;
    while (TSC - start < 2 * second) {
        uint64_t from = TSC;
        sleep_ms(SLEEP_MS);
        awake = TSC;
        uint64_t took = awake - from;
        sum += took;
        sleeps++;
        if (took > worst)
            worst = took;
    }
    stop = 1;
    for (int i = 0; i < n; i++)
        pthread_join(t[i], NULL);
    uint64_t ms = worst * 1000 / second;
    int bad = stalls || (spare && ms > SLEEP_MS + LATE_MS);
    failures += bad;
    printf("lagtest: %s %s: %lu sleeps of %d ms took %lu on average, %lu at most, %d stalls\n",
           bad ? "FAIL" : "PASS", what, (unsigned long)sleeps, SLEEP_MS,
           (unsigned long)(sum / sleeps * 1000 / second), (unsigned long)ms, stalls);
    fflush(stdout);
}

int main(void)
{
    uint64_t from = TSC;
    sleep_ms(500);
    second = (TSC - from) * 2;
    int cpus = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (cpus > SPINNERS_MAX - 1)
        cpus = SPINNERS_MAX - 1;
    char what[48];
    run("nobody computes", 0, -1, 1);
    for (int c = 0; c < cpus; c++) {
        snprintf(what, sizeof what, "one computes on CPU %d", c);
        run(what, 1, c, cpus > 1);
    }
    snprintf(what, sizeof what, "%d compute on %d processors", cpus, cpus);
    run(what, cpus, -1, 0);
    snprintf(what, sizeof what, "%d compute on %d processors", cpus + 1, cpus);
    run(what, cpus + 1, -1, 0);
    wakes(cpus);
    printf("lagtest: %s\n", failures ? "FAILED" : "all passed");
    return failures != 0;
}
