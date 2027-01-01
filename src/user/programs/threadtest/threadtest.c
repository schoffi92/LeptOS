/*
 * threadtest - a boot self-test for kernel threads (SYS_THREAD_CREATE and
 * friends, docs/threads.md), with nothing but the system calls: the
 * pthreads layer above them has its own checks in posixtest.
 *
 * Checks:
 *   - thread ids: the main thread's is the pid, the others are new;
 *   - four threads add to one counter under a futex lock, preempted by the
 *     timer all the while: no addition is lost;
 *   - each thread's FS base is its own;
 *   - a static program's thread-locals (__thread): the kernel made the
 *     main thread's block from the program's PT_TLS;
 *   - futex_wait: a changed word does not wait, a timeout ends the wait;
 *   - a message to the process wakes a thread blocked in receive;
 *   - two threads call one server at once, each getting its own replies,
 *     also when the server holds two calls and answers the later first
 *     (reply by pid: the call accepted last; by thread id: that call);
 *   - a thread may use the file service while the main thread waits;
 *   - a process ends with all its threads, wherever they are blocked: on
 *     exit from the main thread, on a fault in another, on kill; and when
 *     the main thread ends first, the last thread's exit code is the
 *     process's.
 *
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF      "/apps/tests/bin/threadtest"
#define IMAGE_MAX (256 * 1024)
#define STACK     (64 * 1024)
#define WORKERS   4
#define ADDS      200000
#define CALLS     300
#define KILLED_BY_PAGE_FAULT (128 + 14)

static uint8_t image[IMAGE_MAX];
static uint64_t image_size;
static int failures;

static void check(int ok, const char *what)
{
    rat_printf("threadtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

/* ---- a futex lock: 0 free, 1 taken, 2 taken and someone sleeps ---------- */

static void lock(volatile uint32_t *m)
{
    uint32_t c = 0;
    if (__atomic_compare_exchange_n(m, &c, 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED))
        return;
    if (c != 2)
        c = __atomic_exchange_n(m, 2, __ATOMIC_ACQUIRE);
    while (c != 0) {
        sys_futex_wait(m, 2, 0);
        c = __atomic_exchange_n(m, 2, __ATOMIC_ACQUIRE);
    }
}

static void unlock(volatile uint32_t *m)
{
    if (__atomic_fetch_sub(m, 1, __ATOMIC_RELEASE) != 1) {
        __atomic_store_n(m, 0, __ATOMIC_RELEASE);
        sys_futex_wake(m, 1);
    }
}

/* Wait until *flag is set (by a thread that then futex_wakes it). */
static void wait_flag(volatile uint32_t *flag)
{
    while (!__atomic_load_n(flag, __ATOMIC_ACQUIRE))
        sys_futex_wait(flag, 0, 0);
}

static void set_flag(volatile uint32_t *flag)
{
    __atomic_store_n(flag, 1, __ATOMIC_RELEASE);
    sys_futex_wake(flag, 1000);
}

/* A new thread on its own stack (mmap'd); tls is its FS base. */
static int64_t start(void (*fn)(void *), void *arg, uint64_t tls)
{
    int64_t stack = sys_mmap(0, STACK);
    if (stack < 0)
        return stack;
    return sys_thread_create(fn, (void *)(stack + STACK), arg, tls);
}

static uint64_t fs_word(void)
{
    uint64_t v;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(v));
    return v;
}

/* ---- the counter -------------------------------------------------------- */

static __thread uint64_t tls_value = 0x1234;
static __thread uint64_t tls_zero[4];

static volatile uint32_t counter_lock;
static volatile uint64_t counter;

struct worker {
    uint64_t self;              /* FS points here: fs:0 reads this */
    int index;
    int64_t tid;                /* what gettid said */
    int fs_ok;
    volatile uint32_t done;
};
static struct worker workers[WORKERS];

static void worker_main(void *arg)
{
    struct worker *w = arg;
    w->tid = sys_gettid();
    int fs_ok = fs_word() == w->self;
    for (int i = 0; i < ADDS; i++) {
        lock(&counter_lock);
        uint64_t v = counter;           /* read, then write: a lost update */
        counter = v + 1;                /* shows if two threads get in */
        unlock(&counter_lock);
        if (i % 50000 == 0 && fs_word() != w->self)
            fs_ok = 0;                  /* checked across task switches */
    }
    w->fs_ok = fs_ok && fs_word() == w->self;
    set_flag(&w->done);
    sys_thread_exit(0);
}

/* ---- a thread waiting for a message ------------------------------------- */

static volatile uint32_t msg_done;
static int64_t msg_sender;
static uint64_t msg_type;

static void receiver_main(void *arg)
{
    (void)arg;
    struct rat_message m;
    msg_sender = sys_receive_timeout(&m, 3000);
    msg_type = m.type;
    set_flag(&msg_done);
    sys_thread_exit(0);
}

/* ---- calls to a server, from two threads at once ------------------------ */

static int64_t server_pid;

struct caller {
    int index;
    int64_t tid;
    int good;                   /* replies that matched the request */
    volatile uint32_t done;
};
static struct caller callers[2];

struct echo_req {
    uint64_t tid;               /* the caller's thread id */
    uint64_t index, seq;
};

static void caller_main(void *arg)
{
    struct caller *c = arg;
    c->tid = sys_gettid();
    for (int i = 0; i < CALLS; i++) {
        struct echo_req q = { (uint64_t)c->tid, (uint64_t)c->index, (uint64_t)i }, r = { 0 };
        int64_t n = sys_call((uint64_t)server_pid, &q, sizeof q, &r, sizeof r);
        if (n == sizeof r && r.index == q.index && r.seq == q.seq)
            c->good++;
    }
    set_flag(&c->done);
    sys_thread_exit(0);
}

/* The echo server (a child: a process cannot call itself). It takes a call,
   and if a second one comes within a moment, holds both: the second is
   answered first, by the pid (the call accepted last), then the first by
   its thread id. Ends on a request with index 99. */
static int echo_server(void)
{
    for (;;) {
        struct echo_req a, b;
        uint64_t len;
        int64_t ca = sys_accept(&a, sizeof a, &len);
        if (ca < 0)
            return 1;
        if (a.index == 99) {
            sys_reply((uint64_t)ca, &a, sizeof a);
            return 0;
        }
        uint32_t uid, gid;
        int64_t cb = sys_accept_timeout(&b, sizeof b, &len, 0, &uid, &gid, 2);
        if (cb >= 0) {
            sys_reply((uint64_t)cb, &b, sizeof b);      /* by pid: b's */
            sys_reply(a.tid, &a, sizeof a);             /* by tid: a's */
        } else {
            sys_reply((uint64_t)ca, &a, sizeof a);
        }
    }
}

/* ---- a thread using the file service ------------------------------------ */

static volatile uint32_t file_done;
static int file_ok;

static void file_main(void *arg)
{
    (void)arg;
    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    uint8_t head[4] = { 0 };
    if (h >= 0) {
        file_ok = fs_read((uint32_t)h, 0, head, 4) == 4 && !memcmp(head, "\x7f" "ELF", 4) &&
                  st.size == image_size;
        fs_close((uint32_t)h);
    }
    set_flag(&file_done);
    sys_thread_exit(0);
}

/* ---- children that must end with all their threads ---------------------- */

static volatile uint32_t never;         /* nobody ever sets it */

static void blocker_main(void *arg)
{
    switch ((int)(uint64_t)arg) {
    case 0: sys_futex_wait(&never, 0, 0); break;
    case 1: { struct rat_message m; sys_receive(&m); break; }
    default: sys_sleep(60000); break;
    }
    sys_thread_exit(1);
}

static void faulter_main(void *arg)
{
    (void)arg;
    sys_sleep(30);
    *(volatile int *)0 = 1;             /* a page fault: the process dies */
    sys_thread_exit(1);
}

static void last_main(void *arg)
{
    (void)arg;
    sys_sleep(50);
    sys_thread_exit(9);                 /* the last thread: the process's code */
}

static int child(char what)
{
    if (what == 'e')                    /* echo server */
        return echo_server();
    if (what == 'm') {                  /* main ends first */
        start(last_main, NULL, 0);
        sys_thread_exit(3);             /* not the last: its code is not used */
    }
    for (int i = 0; i < 3; i++)         /* threads blocked three ways */
        start(blocker_main, (void *)(uint64_t)i, 0);
    switch (what) {
    case 'x':                           /* exit from main, others blocked */
        sys_sleep(20);
        return 7;
    case 'f':                           /* another thread faults */
        start(faulter_main, NULL, 0);
        sys_futex_wait(&never, 0, 0);
        return 1;
    case 'k':                           /* killed while blocked */
        sys_futex_wait(&never, 0, 0);
        return 1;
    }
    return 1;
}

static int read_self(void)
{
    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size > IMAGE_MAX)
        return 0;
    uint64_t n = 0;
    while (n < st.size) {
        int64_t got = fs_read((uint32_t)h, n, image + n, st.size - n);
        if (got <= 0)
            break;
        n += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    image_size = n;
    return n == st.size;
}

static int64_t spawn_child(char what)
{
    char args[16];
    memcpy(args, "threadtest", 11);
    args[11] = what;
    args[12] = 0;
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = image_size,
        .name = (uint64_t)"threadtest",
        .args = (uint64_t)args, .args_size = 13, .argc = 2,
    };
    return sys_spawn_full(&s);
}

static int64_t run_child(char what)
{
    int64_t pid = spawn_child(what);
    return pid < 0 ? pid : sys_wait((uint64_t)pid);
}

int main(int argc, char **argv)
{
    if (argc >= 2)
        return child(argv[1][0]);

    check(sys_gettid() == sys_getpid(), "the main thread's id is the pid");
    check(fs_word() && *(uint64_t *)fs_word() == fs_word() && tls_value == 0x1234 &&
          !tls_zero[0] && !tls_zero[3], "a static program's thread-locals, set up by the kernel");
    tls_value++;
    check(tls_value == 0x1235, "... and writable");
    if (!read_self()) {
        check(0, "cannot read " SELF);
        return 1;
    }

    /* The counter. */
    for (int i = 0; i < WORKERS; i++) {
        workers[i].self = 0x1000 + (uint64_t)i;
        workers[i].index = i;
    }
    int started = 0;
    for (int i = 0; i < WORKERS; i++)
        started += start(worker_main, &workers[i], (uint64_t)&workers[i].self) > 0;
    check(started == WORKERS, "four threads started");
    for (int i = 0; i < WORKERS; i++)
        wait_flag(&workers[i].done);
    rat_printf("threadtest: counter %lu of %d\n", (unsigned long)counter, WORKERS * ADDS);
    check(counter == (uint64_t)WORKERS * ADDS, "no addition lost under the futex lock");
    int distinct = 1, fs = 1;
    for (int i = 0; i < WORKERS; i++) {
        fs &= workers[i].fs_ok;
        if (workers[i].tid <= 0 || workers[i].tid == sys_getpid())
            distinct = 0;
        for (int j = 0; j < i; j++)
            if (workers[i].tid == workers[j].tid)
                distinct = 0;
    }
    check(distinct, "each thread has its own id");
    check(fs, "each thread sees its own FS base");
    check(sys_set_fs_base((uint64_t)1 << 47) == RAT_EINVAL, "an FS base in the kernel's half is refused");

    /* futex_wait's two ways out without a wake. */
    volatile uint32_t word = 5;
    check(sys_futex_wait(&word, 4, 0) == RAT_EAGAIN, "futex_wait on a changed word returns at once");
    int64_t t0 = sys_clock();
    int64_t r = sys_futex_wait(&word, 5, 60);
    int64_t ms = (sys_clock() - t0) / 1000000;
    check(r == RAT_ETIMEOUT && ms >= 50 && ms < 1000, "futex_wait ends at its timeout");
    check(sys_futex_wait((volatile uint32_t *)((uint64_t)&word + 1), 5, 0) == RAT_EINVAL,
          "an unaligned futex word is refused");

    /* A message wakes a thread in receive. */
    start(receiver_main, NULL, 0);
    sys_sleep(30);                      /* let it block first */
    struct rat_message m = { .type = 4242 };
    sys_send((uint64_t)sys_getpid(), &m);
    wait_flag(&msg_done);
    check(msg_sender == sys_getpid() && msg_type == 4242, "a message wakes a thread blocked in receive");

    /* Two threads calling one server. */
    server_pid = spawn_child('e');
    if (server_pid > 0) {
        for (int i = 0; i < 2; i++) {
            callers[i].index = i;
            start(caller_main, &callers[i], 0);
        }
        for (int i = 0; i < 2; i++)
            wait_flag(&callers[i].done);
        rat_printf("threadtest: replies %d + %d of %d\n", callers[0].good, callers[1].good, 2 * CALLS);
        check(callers[0].good == CALLS && callers[1].good == CALLS,
              "two threads' calls to one server each get their own replies");
        struct echo_req q = { 0, 99, 0 }, rr;
        sys_call((uint64_t)server_pid, &q, sizeof q, &rr, sizeof rr);
        check(sys_wait((uint64_t)server_pid) == 0, "the server saw no bad calls");
    } else {
        check(0, "cannot start the echo server");
    }

    /* The file service from a thread. */
    start(file_main, NULL, 0);
    wait_flag(&file_done);
    check(file_ok, "a thread reads a file through the file service");

    /* Ending with all threads. */
    check(run_child('x') == 7, "exit from the main thread ends its blocked threads");
    check(run_child('f') == KILLED_BY_PAGE_FAULT, "a fault in one thread ends the process");
    check(run_child('m') == 9, "the main thread may end first: the last thread's code counts");
    /* A killed process is no longer its parent's child (no wait): watch it. */
    int64_t pid = spawn_child('k');
    sys_sleep(50);
    int killed = pid > 0 && sys_watch((uint64_t)pid) == 0 && sys_kill((uint64_t)pid) == 0;
    struct rat_message ex;
    int64_t from = sys_receive_timeout(&ex, 2000);
    check(killed && from == RAT_KERNEL_PID && ex.type == RAT_MSG_EXITED &&
          sys_kill((uint64_t)pid) == RAT_ENOPROC, "kill ends a process with blocked threads");

    rat_printf("threadtest: %s\n", failures ? "FAIL" : "PASS all");
    return failures != 0;
}
