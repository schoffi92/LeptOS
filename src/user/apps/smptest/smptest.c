/*
 * smptest - checks of the processors at boot (docs/smp.md).
 *
 *   1. sysconf: _SC_NPROCESSORS_ONLN at least 1, at most _SC_NPROCESSORS_CONF
 *   2. SYS_CPUINFO: each processor's record, its number, distinct APIC IDs,
 *      processor 0 running, nothing past the last
 *   3. /proc/cpuinfo: one paragraph per processor, as many "online : yes"
 *      as are running
 *   4. without ncpus= on the kernel command line, every processor the
 *      firmware lists is running
 *   5. threads on several processors (X7, the big kernel lock): as many
 *      threads as processors finish in much less time than one after
 *      another; atomic and mutex counters come out exact
 *   6. copy-on-write across processors: a fork while another thread keeps
 *      writing; the child's copy does not change afterwards (the TLB
 *      shootdown reached the writer's processor)
 *   7. ending threads running on other processors: exit, exec and SIGKILL
 *      of a process whose threads spin; the parent sees each end
 *   8. affinity (X8): a thread's processors are every running one at
 *      first; pinned to each in turn, sched_getcpu says that one; another
 *      thread moved while it spins; an empty set or one of no running
 *      processor is refused; a thread that is gone is ESRCH
 *   9. spreading (X8): as many spinning threads as processors are seen on
 *      every processor
 *  10. a stress run (X8): rounds of short threads that sleep, yield and
 *      lock, with children forking and exiting meanwhile; counters exact
 *  11. interrupts (X9): SYS_IRQINFO lists the timer; /proc/interrupts has
 *      a column per running processor and the LOC/RES/TLB rows; the
 *      other processors took reschedule IPIs; with several running, the
 *      MSIs are not all sent to CPU 0
 *  12. time across processors (X9): every processor has a TSC offset
 *      measured; two threads pinned to different processors read
 *      CLOCK_MONOTONIC in turn and never see it go back
 *
 * It prints how many there are, so a boot log says it: QEMU with -smp 4
 * must show 4 running.
 */

#define _GNU_SOURCE                     /* cpu_set_t, sched_getcpu */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "rat.h"

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    printf("smptest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

/* The whole of a small file into buf; its length, or -1. */
static long slurp(const char *path, char *buf, size_t size)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    size_t n = fread(buf, 1, size - 1, f);
    fclose(f);
    buf[n] = '\0';
    return (long)n;
}

static int count_lines(const char *text, const char *start)
{
    int n = 0;
    size_t len = strlen(start);
    for (const char *p = text; p && *p; p = strchr(p, '\n'), p = p ? p + 1 : NULL)
        if (!strncmp(p, start, len))
            n++;
    return n;
}

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* ---- 5. threads on several processors ----------------------------------- */

static volatile uint64_t spin_loops;

static void *spin(void *arg)
{
    (void)arg;
    for (volatile uint64_t i = 0; i < spin_loops; i++)
        ;
    return NULL;
}

/* Wall time of n threads each running spin(). */
static uint64_t run_spinners(int n)
{
    pthread_t t[8];
    uint64_t t0 = now_ns();
    for (int i = 0; i < n; i++)
        pthread_create(&t[i], NULL, spin, NULL);
    for (int i = 0; i < n; i++)
        pthread_join(t[i], NULL);
    return now_ns() - t0;
}

#define COUNT_EACH 200000
static volatile uint64_t atomic_count, mutex_count;
static pthread_mutex_t count_lock = PTHREAD_MUTEX_INITIALIZER;

static void *count(void *arg)
{
    (void)arg;
    for (int i = 0; i < COUNT_EACH; i++) {
        __atomic_fetch_add(&atomic_count, 1, __ATOMIC_RELAXED);
        if (i % 16 == 0) {
            pthread_mutex_lock(&count_lock);
            mutex_count++;
            pthread_mutex_unlock(&count_lock);
        }
    }
    return NULL;
}

static void test_parallel(long onln)
{
    int n = onln > 4 ? 4 : (int)onln;
    /* A loop long enough to measure: doubled until one thread takes
       0.2 s at least. */
    spin_loops = 1000000;
    uint64_t one;
    while ((one = run_spinners(1)) < 200000000ull && spin_loops < (1ull << 36))
        spin_loops *= 2;
    uint64_t all = run_spinners(n);
    printf("smptest: one thread %lu ms, %d threads %lu ms\n", (unsigned long)(one / 1000000), n,
           (unsigned long)(all / 1000000));
    if (n >= 2)
        check(all * 4 < one * (uint64_t)n * 3, "threads run at once on several processors");
    else
        check(1, "threads run at once on several processors (one processor: nothing to see)");

    pthread_t t[8];
    int threads = n < 2 ? 2 : n * 2;
    for (int i = 0; i < threads; i++)
        pthread_create(&t[i], NULL, count, NULL);
    for (int i = 0; i < threads; i++)
        pthread_join(t[i], NULL);
    check(atomic_count == (uint64_t)threads * COUNT_EACH &&
          mutex_count == (uint64_t)threads * (COUNT_EACH / 16),
          "atomic and mutex counters exact across processors");
}

/* ---- 6. copy-on-write while another thread writes ----------------------- */

static volatile uint64_t cow_page[512] __attribute__((aligned(4096)));
static volatile int cow_stop;

static void *cow_writer(void *arg)
{
    (void)arg;
    while (!cow_stop)
        cow_page[0]++;
    return NULL;
}

static void test_cow(void)
{
    pthread_t w;
    pthread_create(&w, NULL, cow_writer, NULL);
    while (cow_page[0] < 1000)
        ;
    pid_t pid = fork();
    if (pid == 0) {
        /* The writer stays behind in the parent: our copy must hold
           still, now and 0.1 s later. */
        uint64_t a = cow_page[0];
        usleep(100000);
        uint64_t b = cow_page[0];
        _exit(a == b ? 0 : 1);
    }
    int st = -1;
    waitpid(pid, &st, 0);
    cow_stop = 1;
    pthread_join(w, NULL);
    check(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "fork while a thread writes: the child's copy holds still");
}

/* ---- 7. ending threads that run elsewhere ------------------------------- */

static void *forever(void *arg)
{
    (void)arg;
    for (;;)
        ;
    return NULL;
}

/* A child with three spinning threads, then `how`: 'x' exit(7), 'e' exec
   ourselves with --exit3, 'k' wait to be killed. */
static pid_t spinning_child(char how, const char *self)
{
    pid_t pid = fork();
    if (pid != 0)
        return pid;
    pthread_t t;
    for (int i = 0; i < 3; i++)
        pthread_create(&t, NULL, forever, NULL);
    usleep(50000);                      /* let them get going */
    if (how == 'x')
        exit(7);
    if (how == 'e') {
        char *argv[] = { (char *)self, (char *)"--exit3", NULL };
        execv(self, argv);
        _exit(99);
    }
    for (;;)
        pause();
}

static int wait_for(pid_t pid, int *st)
{
    /* At most 10 s: a thread that is never stopped would hang the boot. */
    for (int i = 0; i < 1000; i++) {
        pid_t r = waitpid(pid, st, WNOHANG);
        if (r == pid)
            return 1;
        usleep(10000);
    }
    kill(pid, SIGKILL);
    waitpid(pid, st, 0);
    return 0;
}

static void test_endings(const char *self)
{
    int st = 0;
    pid_t p = spinning_child('x', self);
    check(wait_for(p, &st) && WIFEXITED(st) && WEXITSTATUS(st) == 7,
          "exit with threads spinning on other processors");
    p = spinning_child('e', self);
    check(wait_for(p, &st) && WIFEXITED(st) && WEXITSTATUS(st) == 3,
          "exec with threads spinning on other processors");
    p = spinning_child('k', self);
    usleep(100000);
    kill(p, SIGKILL);
    check(wait_for(p, &st) && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL,
          "SIGKILL of a process whose threads spin");
}

/* ---- Affinity ------------------------------------------------------------- */

static void only(cpu_set_t *set, int cpu)
{
    CPU_ZERO(set);
    CPU_SET(cpu, set);
}

static volatile int follow_stop;
static volatile int follow_cpu = -1;

/* Spins, saying where it is. */
static void *follower(void *arg)
{
    (void)arg;
    while (!follow_stop)
        follow_cpu = sched_getcpu();
    return NULL;
}

static void test_affinity(long onln)
{
    cpu_set_t all, set;
    int ok = sched_getaffinity(0, sizeof all, &all) == 0;
    check(ok && CPU_COUNT(&all) == onln && CPU_ISSET(0, &all),
          "affinity: every running processor at first");

    ok = 1;
    for (int i = 0; i < onln && ok; i++) {
        only(&set, i);
        if (sched_setaffinity(0, sizeof set, &set) != 0)
            ok = 0;
        for (volatile int k = 0; k < 100000; k++)
            ;
        if (sched_getcpu() != i)
            ok = 0;
        cpu_set_t back;
        if (sched_getaffinity(0, sizeof back, &back) != 0 || CPU_COUNT(&back) != 1 ||
            !CPU_ISSET(i, &back))
            ok = 0;
    }
    sched_setaffinity(0, sizeof all, &all);
    check(ok, "affinity: pinned to each processor in turn, sched_getcpu says it");

    /* Another thread, moved while it spins. */
    pthread_t t;
    follow_stop = 0;
    pthread_create(&t, NULL, follower, NULL);
    int last = (int)onln - 1;
    only(&set, last);
    int moved = pthread_setaffinity_np(t, sizeof set, &set) == 0;
    uint64_t until = now_ns() + 2000000000ull;          /* 2 s */
    while (moved && follow_cpu != last && now_ns() < until)
        sched_yield();
    usleep(50 * 1000);
    int stayed = follow_cpu == last;
    cpu_set_t got;
    int asked = pthread_getaffinity_np(t, sizeof got, &got) == 0 && CPU_COUNT(&got) == 1 &&
                CPU_ISSET(last, &got);
    follow_stop = 1;
    pthread_join(t, NULL);
    check(moved && stayed && asked, "affinity: another thread moved while it spins");

    CPU_ZERO(&set);
    int empty = sched_setaffinity(0, sizeof set, &set) == -1 && errno == EINVAL;
    int none = 1;
    if (onln < 32) {
        only(&set, 31);
        none = sched_setaffinity(0, sizeof set, &set) == -1 && errno == EINVAL;
    }
    int gone = sched_getaffinity(999999, sizeof set, &set) == -1 && errno == ESRCH;
    cpu_set_t now;
    int kept = sched_getaffinity(0, sizeof now, &now) == 0 && CPU_COUNT(&now) == onln;
    check(empty && none && gone && kept,
          "affinity: no running processor refused, a gone thread ESRCH, the set kept");
}

/* ---- Spreading ------------------------------------------------------------ */

static volatile uint32_t seen_cpus;
static volatile int spread_stop;

static void *spreader(void *arg)
{
    (void)arg;
    while (!spread_stop)
        __atomic_or_fetch(&seen_cpus, 1u << (sched_getcpu() & 31), __ATOMIC_RELAXED);
    return NULL;
}

static void test_spread(long onln)
{
    int n = onln < 8 ? (int)onln : 8;
    pthread_t t[8];
    seen_cpus = 0;
    spread_stop = 0;
    for (int i = 0; i < n; i++)
        pthread_create(&t[i], NULL, spreader, NULL);
    uint32_t want = n >= 32 ? 0xFFFFFFFFu : (1u << n) - 1;
    uint64_t until = now_ns() + 3000000000ull;          /* 3 s */
    while ((seen_cpus & want) != want && now_ns() < until)
        usleep(10 * 1000);
    spread_stop = 1;
    for (int i = 0; i < n; i++)
        pthread_join(t[i], NULL);
    printf("smptest: %d spinning threads seen on processors 0x%x\n", n, (unsigned)seen_cpus);
    check((seen_cpus & want) == want, "as many spinning threads as processors run on every one");
}

/* ---- Stress --------------------------------------------------------------- */

#define STRESS_ROUNDS 6
#define STRESS_THREADS 12
#define STRESS_EACH 2000
static volatile uint64_t stress_atomic, stress_locked;
static pthread_mutex_t stress_lock = PTHREAD_MUTEX_INITIALIZER;

static void *stresser(void *arg)
{
    uintptr_t k = (uintptr_t)arg;
    for (int i = 0; i < STRESS_EACH; i++) {
        __atomic_add_fetch(&stress_atomic, 1, __ATOMIC_RELAXED);
        pthread_mutex_lock(&stress_lock);
        stress_locked++;
        pthread_mutex_unlock(&stress_lock);
        if (i % 500 == (int)(k % 500))
            usleep(1000);
        else if (i % 97 == 0)
            sched_yield();
    }
    return NULL;
}

static void test_stress(void)
{
    stress_atomic = stress_locked = 0;
    int children_ok = 1;
    uint64_t t0 = now_ns();
    for (int r = 0; r < STRESS_ROUNDS; r++) {
        pthread_t t[STRESS_THREADS];
        for (int i = 0; i < STRESS_THREADS; i++)
            pthread_create(&t[i], NULL, stresser, (void *)(uintptr_t)(i * 37 + r));
        pid_t kids[3];
        for (int k = 0; k < 3; k++) {
            kids[k] = fork();
            if (kids[k] == 0) {
                for (volatile int x = 0; x < 200000; x++)
                    ;
                _exit(10 + k);
            }
        }
        for (int k = 0; k < 3; k++) {
            int st;
            if (kids[k] < 0 || !wait_for(kids[k], &st) || !WIFEXITED(st) ||
                WEXITSTATUS(st) != 10 + k)
                children_ok = 0;
        }
        for (int i = 0; i < STRESS_THREADS; i++)
            pthread_join(t[i], NULL);
    }
    uint64_t want = (uint64_t)STRESS_ROUNDS * STRESS_THREADS * STRESS_EACH;
    printf("smptest: stress run %llu ms\n", (unsigned long long)((now_ns() - t0) / 1000000));
    check(children_ok && stress_atomic == want && stress_locked == want,
          "stress: short threads, forks and exits at once; counters exact");
}

/* ---- Interrupts ----------------------------------------------------------- */

static void test_interrupts(long onln)
{
    struct rat_irq q;
    int timer = 0, msis = 0, msis_elsewhere = 0;
    uint64_t total = 0;
    for (uint64_t i = 0; sys_irqinfo(i, &q) == 0; i++) {
        if (strstr(q.name, "timer"))
            timer = 1;
        if (q.kind == RAT_IRQ_MSI) {
            msis++;
            if (q.cpu != 0)
                msis_elsewhere++;
        }
        for (int k = 0; k < RAT_IRQ_CPUS; k++)
            total += q.counts[k];
    }
    check(timer && total > 0, "SYS_IRQINFO: the timer among the interrupts, and they come");

    static char text[8192];
    long len = slurp("/proc/interrupts", text, sizeof text);
    printf("smptest: /proc/interrupts:\n%s", len > 0 ? text : "(not read)\n");
    int cols = 0;                       /* "CPUn" in the first line */
    const char *eol = strchr(text, '\n');
    for (const char *p = text; eol && (p = strstr(p, "CPU")) && p < eol; p += 3)
        cols++;
    check(len > 0 && cols == onln && strstr(text, "LOC:") && strstr(text, "RES:") &&
          strstr(text, "TLB:"), "/proc/interrupts: a column per processor, LOC, RES and TLB");

    uint64_t ipis = 0, irqs_elsewhere = 0;
    struct rat_cpu c;
    for (long i = 1; i < onln && sys_cpuinfo((uint64_t)i, &c) == 0; i++) {
        ipis += c.resched_ipis;
        irqs_elsewhere += c.irqs;
    }
    printf("smptest: %d MSI%s, %d sent elsewhere than CPU 0; %llu device interrupts and "
           "%llu reschedule IPIs on the others\n", msis, msis == 1 ? "" : "s", msis_elsewhere,
           (unsigned long long)irqs_elsewhere, (unsigned long long)ipis);
    check(onln == 1 || ipis > 0, "the other processors took reschedule IPIs");
    /* irq_spread deals CPU 1 first: even one MSI leaves CPU 0. */
    check(onln == 1 || msis == 0 || msis_elsewhere > 0, "MSIs spread over the processors");
}

/* ---- Time across processors ---------------------------------------------- */

static volatile uint64_t last_seen_ns;
static volatile int went_back, clock_stop;

static uint64_t mono_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Reads the shared latest time first, then the clock: the clock must not
   be behind what another processor saw before. */
static void *clock_reader(void *arg)
{
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET((int)(intptr_t)arg, &set);
    sched_setaffinity(0, sizeof set, &set);
    while (!clock_stop) {
        uint64_t before = __atomic_load_n(&last_seen_ns, __ATOMIC_ACQUIRE);
        uint64_t now = mono_ns();
        if (now < before)
            went_back = 1;
        uint64_t cur = before;
        while (now > cur && !__atomic_compare_exchange_n(&last_seen_ns, &cur, now, 0,
                                                         __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
            ;
    }
    return NULL;
}

static void test_time(long onln)
{
    struct rat_cpu c;
    int measured = 1;
    long long worst = 0;
    for (long i = 0; i < onln && sys_cpuinfo((uint64_t)i, &c) == 0; i++) {
        long long o = c.tsc_offset_ns < 0 ? -c.tsc_offset_ns : c.tsc_offset_ns;
        if (o > worst)
            worst = o;
        if (i > 0 && c.tsc_hz && !c.tsc_error_ns)
            measured = 0;               /* a round trip of 0 ns: not measured */
        if (i == 0 && c.tsc_offset_ns != 0)
            measured = 0;
    }
    printf("smptest: TSC %llu MHz, the farthest core %lld ns from CPU 0\n",
           (unsigned long long)(c.tsc_hz / 1000000), worst);
    check(measured, "each processor's TSC measured against CPU 0's");

    pthread_t a, b;
    last_seen_ns = 0;
    went_back = clock_stop = 0;
    pthread_create(&a, NULL, clock_reader, (void *)0);
    pthread_create(&b, NULL, clock_reader, (void *)(intptr_t)(onln - 1));
    usleep(300 * 1000);
    clock_stop = 1;
    pthread_join(a, NULL);
    pthread_join(b, NULL);
    check(!went_back, "CLOCK_MONOTONIC never goes back between processors");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--exit3"))
        return 3;                       /* the exec test's new program */

    long conf = sysconf(_SC_NPROCESSORS_CONF), onln = sysconf(_SC_NPROCESSORS_ONLN);
    printf("smptest: %ld processor%s listed, %ld running\n", conf, conf == 1 ? "" : "s", onln);
    check(onln >= 1 && onln <= conf, "sysconf: 1 <= running <= listed");

    struct rat_cpu c;
    int ok = 1, running = 0;
    uint32_t ids[64];
    long n = conf < 64 ? conf : 64;
    for (long i = 0; i < n; i++) {
        if (sys_cpuinfo((uint64_t)i, &c) != 0 || c.index != (uint32_t)i ||
            c.count != (uint32_t)conf || c.count_online != (uint32_t)onln ||
            (c.online && !c.vendor[0])) {
            ok = 0;
            break;
        }
        ids[i] = c.apic_id;
        for (long j = 0; j < i; j++)
            if (ids[j] == c.apic_id)
                ok = 0;
        if (c.online)
            running++;
        if (i == 0 && !c.online)
            ok = 0;
    }
    check(ok && running == onln, "SYS_CPUINFO: every record, distinct APIC IDs, CPU 0 running");
    check(sys_cpuinfo((uint64_t)conf, &c) == RAT_ENOENT, "SYS_CPUINFO: nothing past the last");

    static char text[8192];
    long len = slurp("/proc/cpuinfo", text, sizeof text);
    check(len > 0 && count_lines(text, "processor") == conf &&
          count_lines(text, "online\t\t: yes") == onln,
          "/proc/cpuinfo: a paragraph per processor, the running ones marked");

    char cmdline[512];
    int limited = slurp("/proc/boot/cmdline", cmdline, sizeof cmdline) > 0 && strstr(cmdline, "ncpus=");
    /* In VirtualBox the last one stays off (docs/smp.md). */
    int in_vbox = system("ps | grep -q vmmdevd") == 0;
    check(limited || onln == conf || (in_vbox && onln == conf - 1),
          "without ncpus=, every listed processor runs (in VirtualBox all but the last)");

    test_parallel(onln);
    test_cow();
    test_endings("/apps/tests/bin/smptest");
    test_affinity(onln);
    test_spread(onln);
    test_stress();
    test_interrupts(onln);
    test_time(onln);

    printf("smptest: %s (%d checks)\n", failures ? "FAIL" : "all passed", checks);
    return failures ? 1 : 0;
}
