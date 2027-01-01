/*
 * jittest - a boot self-test for what JIT compilers and language runtimes
 * need from memory and signals (docs/posix.md, "Memory for JIT compilers"):
 *
 *   - reserved address space: far more than there is RAM, no access until
 *     mprotect opens a part, memory only for touched pages, MAP_FIXED over
 *     a part, MADV_DONTNEED, holes, fork;
 *   - system calls with buffers in pages not touched yet;
 *   - W^X: code written, then made executable; the same pages mapped twice
 *     (jit_map_np), with one thread running what another writes;
 *   - a SIGSEGV handler that changes the registers and goes on, and one on
 *     an alternate stack, after the thread's own stack overflowed.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

#define PAGE 4096ul
#define GIB  (1ul << 30)
#define ANON (MAP_PRIVATE | MAP_ANONYMOUS)
#define RW   (PROT_READ | PROT_WRITE)
#define RX   (PROT_READ | PROT_EXEC)

static int checks, failures;

static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        printf("jittest: FAIL %s (errno %d)\n", what, errno);
    }
}

/* ---- Faults caught ------------------------------------------------------ */

static sigjmp_buf back;
static volatile int expected;        /* `back` is set */
static volatile uintptr_t fault_at;

static void on_segv(int sig, siginfo_t *si, void *ctx)
{
    (void)sig, (void)ctx;
    fault_at = (uintptr_t)si->si_addr;
    if (!expected) {
        printf("jittest: FAIL a fault at %p nobody expected\n", si->si_addr);
        _exit(1);
    }
    siglongjmp(back, 1);
}

static void catch_segv(void (*h)(int, siginfo_t *, void *), int flags)
{
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_sigaction = h;
    a.sa_flags = SA_SIGINFO | flags;
    sigaction(SIGSEGV, &a, NULL);
}

/* Does reading (or writing) p fault, at p? */
static int faults(volatile char *p, int write)
{
    fault_at = 0;
    if (sigsetjmp(back, 1) == 0) {
        expected = 1;
        if (write)
            *p = 1;
        else
            (void)*p;
        expected = 0;
        return 0;
    }
    expected = 0;
    return fault_at == (uintptr_t)p;
}

/* ---- Reserved address space --------------------------------------------- */

static void reserved(void)
{
    char *r = mmap(NULL, 64 * GIB, PROT_NONE, ANON | MAP_NORESERVE, -1, 0);
    check(r != MAP_FAILED, "64 GiB reserved");
    if (r == MAP_FAILED)
        return;
    check(faults(r, 0) && faults(r + 40 * GIB, 1), "no access before mprotect");
    char *in = r + 40 * GIB;
    check(mprotect(in, 1 << 20, RW) == 0, "1 MiB of it opened");
    check(in[0] == 0 && in[(1 << 20) - 1] == 0, "it reads as zeros");
    memset(in, 7, 1 << 20);
    check(faults(in - 1, 1) && faults(in + (1 << 20), 1), "and nothing around it is open");
    check(mprotect(in, PAGE, PROT_NONE) == 0 && faults(in, 0), "closed again");
    check(mprotect(in, PAGE, PROT_READ) == 0 && in[5] == 7 && faults(in, 1),
          "its contents stayed; read only now");
    check(mprotect(in, PAGE, RW) == 0 && (in[5] = 8) == 8, "and writable again");
    check(madvise(in, 2 * PAGE, MADV_DONTNEED) == 0 && in[5] == 0 && in[PAGE] == 0 &&
          in[2 * PAGE] == 7, "MADV_DONTNEED empties just those pages");

    /* Buffers in pages nobody touched: for the kernel itself, and for a
       server that the kernel copies for (the file system). */
    char *fresh = r + 8 * GIB;
    check(mprotect(fresh, 8 * PAGE, RW) == 0 && getentropy(fresh + PAGE - 100, 200) == 0,
          "the kernel writes to untouched pages");
    int some = 0;
    for (int i = -100; i < 100; i++)
        some |= fresh[PAGE + i];
    check(some && getentropy(r, 100) == -1 && errno == EFAULT, "but not to closed ones: EFAULT");
    int fd = open("/tmp/jittest.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
    check(fd >= 0 && write(fd, fresh + 2 * PAGE, 2 * PAGE) == 2 * PAGE, "a file written from untouched pages");
    fresh[4 * PAGE] = 1;
    check(lseek(fd, 0, SEEK_SET) == 0 && read(fd, fresh + 4 * PAGE, 2 * PAGE) == 2 * PAGE &&
          fresh[4 * PAGE] == 0, "and read into them");
    close(fd);
    unlink("/tmp/jittest.tmp");

    check(mmap(in + PAGE, PAGE, RW, ANON | MAP_FIXED, -1, 0) == in + PAGE && in[PAGE] == 0 &&
          in[2 * PAGE] == 7, "MAP_FIXED replaces one page");
    check(mmap(in, PAGE, RW, ANON | MAP_FIXED_NOREPLACE, -1, 0) == MAP_FAILED && errno == EEXIST,
          "MAP_FIXED_NOREPLACE does not");
    check(munmap(in + 4 * PAGE, PAGE) == 0 && faults(in + 4 * PAGE, 0) && in[5 * PAGE] == 7,
          "a hole in the middle");
    check(mprotect(in + 3 * PAGE, 3 * PAGE, PROT_READ) == -1 && errno == ENOMEM &&
          (in[3 * PAGE] = 9) == 9, "mprotect across the hole refused, nothing changed");
    check(mprotect(in, PAGE, RW | PROT_EXEC) == -1 && errno == EACCES, "W^X");

    /* fork: the reservation too, private to each. */
    in[5] = 1;
    pid_t c = fork();
    if (c == 0) {
        int ok = in[5] == 1 && in[2 * PAGE] == 7;
        in[5] = 2;
        fresh[7 * PAGE] = 3;                    /* first touched in the child */
        ok = ok && mprotect(r, PAGE, RW) == 0 && r[0] == 0;
        madvise(in + 2 * PAGE, PAGE, MADV_DONTNEED);
        _exit(ok && in[2 * PAGE] == 0 ? 0 : 1);
    }
    int st = -1;
    waitpid(c, &st, 0);
    check(st == 0, "a forked child has it");
    check(in[5] == 1 && in[2 * PAGE] == 7 && fresh[7 * PAGE] == 0 && faults(r, 0),
          "and changes only its own");

    check(munmap(r, 64 * GIB) == 0 && faults(in, 0), "all of it given back");
    char *again = mmap(r, 64 * GIB, PROT_NONE, ANON | MAP_FIXED_NOREPLACE, -1, 0);
    check(again == r, "and its addresses are free");
    munmap(again, 64 * GIB);

    /* More than all addresses there are, in turns. */
    int turns = 0;
    for (; turns < 100; turns++) {
        char *t = mmap(NULL, 4096 * GIB, PROT_NONE, ANON | MAP_NORESERVE, -1, 0);
        if (t == MAP_FAILED || munmap(t, 4096 * GIB) != 0)
            break;
    }
    check(turns == 100, "4 TiB reserved and given back 100 times");

    /* Memory comes back: 128 MiB, 48 times over. */
    char *m = mmap(NULL, 512 << 20, RW, ANON, -1, 0);
    check(m != MAP_FAILED, "512 MiB in one mmap");
    int ok = m != MAP_FAILED;
    for (int i = 0; ok && i < 48; i++) {
        for (size_t o = 0; o < (128 << 20); o += PAGE)
            ok &= m[o] == 0, m[o] = 1;
        ok &= madvise(m, 128 << 20, MADV_DONTNEED) == 0;
    }
    check(ok, "6 GiB used and given back in turns");
    munmap(m, 512 << 20);

    /* Ordinary mmap memory: the same calls. */
    m = mmap(NULL, 3 * PAGE, RW, ANON, -1, 0);
    memset(m, 5, 3 * PAGE);
    check(madvise(m + PAGE, PAGE, MADV_DONTNEED) == 0 && m[PAGE] == 0 && m[0] == 5 &&
          m[2 * PAGE] == 5 && (m[PAGE] = 6) == 6, "MADV_DONTNEED on plain memory");
    check(mprotect(m, PAGE, PROT_NONE) == 0 && faults(m, 0) && mprotect(m, PAGE, RW) == 0 &&
          m[0] == 5, "PROT_NONE on plain memory");
    munmap(m, 3 * PAGE);
}

/* ---- Code --------------------------------------------------------------- */

/* "mov eax, value; ret" */
static void put_code(unsigned char *at, uint32_t value)
{
    at[0] = 0xB8;
    memcpy(at + 1, &value, 4);
    at[5] = 0xC3;
}

typedef uint32_t (*code_fn)(void);

static unsigned char *jw, *jx;
static volatile int made, stop;
static volatile unsigned wrong, ran;

static void *runner(void *arg)
{
    (void)arg;
    while (!stop) {
        int n = __atomic_load_n(&made, __ATOMIC_ACQUIRE);
        for (int i = n > 64 ? n - 64 : 0; i < n; i++, ran++)
            if (((code_fn)(uintptr_t)(jx + i * 16))() != (uint32_t)i * 3)
                wrong++;
    }
    return NULL;
}

static void code(void)
{
    unsigned char *c = mmap(NULL, PAGE, RW, ANON, -1, 0);
    int ok = 1;
    for (uint32_t i = 0; i < 100; i++) {
        put_code(c, i);
        ok &= mprotect(c, PAGE, RX) == 0 && ((code_fn)(uintptr_t)c)() == i &&
              mprotect(c, PAGE, RW) == 0;
    }
    check(ok, "code written, run and written again");
    munmap(c, PAGE);

    check(mmap(NULL, PAGE, RW | PROT_EXEC, ANON, -1, 0) == MAP_FAILED && errno == EACCES,
          "mmap: never writable and executable");
    c = mmap(NULL, PAGE, RX, ANON, -1, 0);
    check(c != MAP_FAILED && c[0] == 0 && faults((char *)c, 1), "mmap: read and execute");
    munmap(c, PAGE);

    void *w = NULL, *x = NULL;
    check(jit_map_np(1 << 20, &w, &x) == 0 && w != x, "the same pages twice");
    if (!w || !x)
        return;
    jw = w;
    jx = x;
    check(faults((char *)jx, 1), "the executable side is not writable");
    check(mprotect(jw, PAGE, RX) == -1 && mprotect(jx, PAGE, RW) == -1, "and neither side changes");
    pthread_t t[2];
    for (int i = 0; i < 2; i++)
        pthread_create(&t[i], NULL, runner, NULL);
    for (int i = 0; i < (1 << 20) / 16; i++) {
        put_code(jw + i * 16, (uint32_t)i * 3);
        __atomic_store_n(&made, i + 1, __ATOMIC_RELEASE);
    }
    while (ran < 1000)
        usleep(1000);
    stop = 1;
    for (int i = 0; i < 2; i++)
        pthread_join(t[i], NULL);
    check(wrong == 0, "two threads ran code while a third wrote more");
    check(jit_unmap_np(w, x) == 0 && faults((char *)jx, 0), "both unmapped");
}

/* ---- Signals ------------------------------------------------------------ */

/* A JIT's trap handler: the faulting load gives 42, and goes on after. */
static void step_over(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    ucontext_t *uc = ctx;
    fault_at = (uintptr_t)si->si_addr;
    uc->uc_mcontext.gregs[REG_RAX] = 42;
    uc->uc_mcontext.gregs[REG_RIP] = uc->uc_mcontext.gregs[REG_RCX];
}

static char altstack[32768] __attribute__((aligned(16)));
static volatile int on_alt;

static int in_alt(void *p)
{
    return (char *)p >= altstack && (char *)p < altstack + sizeof altstack;
}

static void overflowed(int sig, siginfo_t *si, void *ctx)
{
    (void)sig, (void)si, (void)ctx;
    int here;
    stack_t s, again = { .ss_sp = altstack, .ss_size = sizeof altstack };
    on_alt = in_alt(&here) && sigaltstack(NULL, &s) == 0 && s.ss_flags == SS_ONSTACK &&
             sigaltstack(&again, NULL) == -1 && errno == EPERM;
    siglongjmp(back, 1);
}

static __attribute__((noinline)) int deeper(int n)
{
    volatile char room[8192];
    room[0] = (char)n;
    return n == 0x7fffffff ? 0 : deeper(n + 1) + room[0];
}

static volatile int plain_on_alt, asked_on_alt;
static void where_plain(int s) { int h; (void)s; plain_on_alt = in_alt(&h); }
static void where_asked(int s) { int h; (void)s; asked_on_alt = in_alt(&h); }

static void *no_altstack(void *arg)
{
    stack_t s;
    (void)arg;
    return sigaltstack(NULL, &s) == 0 && s.ss_flags == SS_DISABLE ? "yes" : NULL;
}

static void signals(void)
{
    catch_segv(step_over, 0);
    char *none = mmap(NULL, PAGE, PROT_NONE, ANON, -1, 0);
    long got = 0;
    __asm__ volatile("lea 1f(%%rip), %%rcx\n mov (%1), %%rax\n 1:" : "=a"(got) : "r"(none)
                     : "rcx", "memory", "cc");
    check(got == 42 && fault_at == (uintptr_t)none, "a handler changed the registers");
    munmap(none, PAGE);

    stack_t s = { .ss_sp = altstack, .ss_size = 100 }, old;
    check(sigaltstack(&s, NULL) == -1 && errno == ENOMEM, "too small a stack refused");
    s.ss_size = sizeof altstack;
    check(sigaltstack(&s, &old) == 0 && (old.ss_flags & SS_DISABLE), "an alternate stack");
    check(sigaltstack(NULL, &old) == 0 && old.ss_sp == altstack && old.ss_flags == 0,
          "it is told back");
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_handler = where_plain;
    sigaction(SIGUSR1, &a, NULL);
    a.sa_handler = where_asked;
    a.sa_flags = SA_ONSTACK;
    sigaction(SIGUSR2, &a, NULL);
    raise(SIGUSR1);
    raise(SIGUSR2);
    check(!plain_on_alt && asked_on_alt, "only an SA_ONSTACK handler runs there");
    void *r = NULL;
    pthread_t t;
    pthread_create(&t, NULL, no_altstack, NULL);
    pthread_join(t, &r);
    check(r != NULL, "a new thread has none");
    pid_t c = fork();
    if (c == 0)
        _exit(sigaltstack(NULL, &old) == 0 && old.ss_sp == altstack ? 0 : 1);
    int st = -1;
    waitpid(c, &st, 0);
    check(st == 0, "a forked child keeps it");

    catch_segv(overflowed, SA_ONSTACK);
    for (int i = 0; i < 3; i++) {
        on_alt = 0;
        if (sigsetjmp(back, 1) == 0)
            deeper(0);
        check(on_alt, "a stack overflow caught on the alternate stack");
    }
    s.ss_flags = SS_DISABLE;
    check(sigaltstack(&s, NULL) == 0 && sigaltstack(NULL, &old) == 0 && old.ss_flags == SS_DISABLE,
          "and taken away");
}

/* Without a handler: SIGSEGV ends the program. */
static void child_dies(void)
{
    pid_t c = fork();
    if (c == 0) {
        signal(SIGSEGV, SIG_DFL);
        char *p = mmap(NULL, PAGE, PROT_NONE, ANON, -1, 0);
        p[0] = 1;
        _exit(0);
    }
    int st = 0;
    waitpid(c, &st, 0);
    check(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV, "a touch of closed pages is a SIGSEGV");
}

int main(void)
{
    catch_segv(on_segv, 0);
    reserved();
    catch_segv(on_segv, 0);
    code();
    signals();
    child_dies();
    if (failures) {
        printf("jittest: %d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("jittest: all %d checks passed\n", checks);
    return 0;
}
