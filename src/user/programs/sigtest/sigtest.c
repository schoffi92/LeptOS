/*
 * sigtest - a boot self-test for the kernel's signals (rat/signal.h,
 * docs/signals.md), with nothing but the system calls: the C library's
 * signal functions have their own checks in posixtest.
 *
 * Checks:
 *   - a handler runs before the system call that sent the signal returns,
 *     gets the sender in its info, and has the signal blocked meanwhile;
 *   - registers and the FPU state come back after a handler;
 *   - a blocked signal waits (sigpending) and runs when unblocked;
 *   - ignored signals, and those whose default is to be ignored, do nothing;
 *   - SA_RESETHAND: the action is the default again after one;
 *   - the actions of SIGKILL and SIGSTOP cannot change; bad numbers;
 *   - a child ended by a signal: its wait status, and the old exit code
 *     (128 + signal); a child that catches SIGTERM and exits by itself;
 *   - receive, sleep and futex_wait are cut short (RAT_EINTR) by a signal
 *     with a handler;
 *   - SIGSTOP stops a child (wait reports it), SIGCONT continues it,
 *     SIGKILL ends it;
 *   - a page fault with a SIGSEGV handler: the handler changes the saved
 *     rip and the program goes on;
 *   - SIGCHLD with the child's pid and status;
 *   - sigsuspend waits for a signal and puts the blocked set back;
 *   - the ignored signals and the blocked set pass to a spawned child.
 *
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 */

#include <rat/abi.h>
#include <rat/signal.h>

#include "rat.h"
#include "fs.h"

#define SELF      "/apps/tests/bin/sigtest"
#define IMAGE_MAX (256 * 1024)
#define BIT(s)    RAT_SIGBIT(s)

RAT_SIGRESTORER(restorer);

static uint8_t image[IMAGE_MAX];
static uint64_t image_size;
static int failures;

static void check(int ok, const char *what)
{
    rat_printf("sigtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static int handle(int sig, void *fn, uint64_t flags, uint64_t mask)
{
    struct rat_sigaction a = { (uint64_t)fn, flags, mask, (uint64_t)restorer };
    return (int)sys_sigaction((uint64_t)sig, &a, 0);
}

static int set_handler(int sig, uint64_t h)
{
    struct rat_sigaction a = { h, 0, 0, (uint64_t)restorer };
    return (int)sys_sigaction((uint64_t)sig, &a, 0);
}

/* ---- handlers ----------------------------------------------------------- */

static volatile int got_sig, got_count;
static volatile uint64_t got_pid, got_blocked;
static volatile int32_t got_status;

static void on_signal(int sig, struct rat_siginfo *info, void *context)
{
    (void)context;
    got_sig = sig;
    got_count++;
    got_pid = info->pid;
    got_status = info->status;
    got_blocked = (uint64_t)sys_sigprocmask(RAT_SIG_BLOCK, 0);
    /* Clobber what a handler may: the program must not notice. */
    volatile double x = 1.0;
    for (int i = 0; i < 10; i++)
        x = x * 3.25 + 0.5;
    (void)x;
}

static void on_segv(int sig, struct rat_siginfo *info, struct rat_sigcontext *c);

/* ---- children ----------------------------------------------------------- */

static volatile uint32_t never;

static void fault_resumed(void)
{
    sys_exit(5);
}

static void on_segv(int sig, struct rat_siginfo *info, struct rat_sigcontext *c)
{
    if (sig == RAT_SIGSEGV && info->addr == 0x10 && info->trapno == 14)
        c->regs.rip = (uint64_t)fault_resumed;  /* go on somewhere else */
}

static void on_term_exit(int sig)
{
    sys_exit(sig == RAT_SIGTERM ? 7 : 99);
}

static int child(char what)
{
    switch (what) {
    case 'l':                           /* loops until a signal ends it */
        for (;;)
            sys_sleep(5);
    case 't':                           /* catches SIGTERM, exits 7 */
        set_handler(RAT_SIGTERM, (uint64_t)on_term_exit);
        for (;;)
            sys_sleep(5);
    case 'r': {                         /* receive cut short: 3 */
        handle(RAT_SIGUSR1, on_signal, RAT_SA_SIGINFO, 0);
        struct rat_message m;
        int64_t r = sys_receive(&m);
        return r == RAT_EINTR && got_sig == RAT_SIGUSR1 ? 3 : 90;
    }
    case 's': {                         /* sleep cut short: 4 */
        handle(RAT_SIGUSR1, on_signal, RAT_SA_SIGINFO, 0);
        int64_t r = sys_sleep(60000);
        return r == RAT_EINTR && got_sig == RAT_SIGUSR1 ? 4 : 91;
    }
    case 'f': {                         /* futex_wait cut short: 6 */
        handle(RAT_SIGUSR1, on_signal, RAT_SA_SIGINFO, 0);
        int64_t r = sys_futex_wait(&never, 0, 0);
        return r == RAT_EINTR && got_sig == RAT_SIGUSR1 ? 6 : 92;
    }
    case 'p':                           /* page fault, handled: 5 */
        handle(RAT_SIGSEGV, on_segv, RAT_SA_SIGINFO, 0);
        *(volatile int *)0x10 = 1;
        return 93;
    case 'i': {                         /* what it inherited: 8 */
        struct rat_sigaction old;
        sys_sigaction(RAT_SIGUSR2, 0, &old);
        uint64_t mask = (uint64_t)sys_sigprocmask(RAT_SIG_BLOCK, 0);
        return old.handler == RAT_SIG_IGN && (mask & BIT(RAT_SIGUSR1)) ? 8 : 94;
    }
    case 'k': {                         /* signals its parent, then exits 0 */
        sys_sleep(50);
        sys_sigsend((uint64_t)sys_parent((uint64_t)sys_getpid()), RAT_SIGUSR1);
        return 0;
    }
    }
    return 95;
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
    memcpy(args, "sigtest", 8);
    args[8] = what;
    args[9] = 0;
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = image_size,
        .name = (uint64_t)"sigtest",
        .args = (uint64_t)args, .args_size = 10, .argc = 2,
    };
    return sys_spawn_full(&s);
}

/* Spawn, let it get going, send sig, and return its wait status. */
static int64_t signalled_status(char what, int sig)
{
    int64_t pid = spawn_child(what);
    if (pid < 0)
        return pid;
    sys_sleep(60);
    sys_sigsend((uint64_t)pid, (uint64_t)sig);
    return sys_wait_flags((uint64_t)pid, RAT_WAIT_STATUS);
}

int main(int argc, char **argv)
{
    if (argc >= 2)
        return child(argv[1][0]);
    if (!read_self()) {
        check(0, "cannot read " SELF);
        return 1;
    }
    uint64_t me = (uint64_t)sys_getpid();

    /* A handler, from a signal to ourselves. */
    check(handle(RAT_SIGUSR1, on_signal, RAT_SA_SIGINFO, 0) == 0, "sigaction sets a handler");
    register uint64_t keep_rbx __asm__("rbx") = 0x1122334455667788ull;
    volatile double d = 2.5;
    int64_t r = sys_sigsend(me, RAT_SIGUSR1);
    uint64_t rbx_after = keep_rbx;
    check(r == 0 && got_sig == RAT_SIGUSR1 && got_count == 1,
          "the handler ran before sigsend returned");
    check(got_pid == me, "its info names the sender");
    check((got_blocked & BIT(RAT_SIGUSR1)) != 0, "the signal is blocked inside its handler");
    check((sys_sigprocmask(RAT_SIG_BLOCK, 0) & BIT(RAT_SIGUSR1)) == 0,
          "... and not after it");
    check(rbx_after == 0x1122334455667788ull && d == 2.5,
          "registers and the FPU state come back after a handler");

    /* Blocked: it waits. */
    sys_sigprocmask(RAT_SIG_BLOCK, BIT(RAT_SIGUSR1));
    got_count = 0;
    sys_sigsend(me, RAT_SIGUSR1);
    check(got_count == 0 && (sys_sigpending() & BIT(RAT_SIGUSR1)),
          "a blocked signal waits in sigpending");
    sys_sigprocmask(RAT_SIG_UNBLOCK, BIT(RAT_SIGUSR1));
    check(got_count == 1 && !(sys_sigpending() & BIT(RAT_SIGUSR1)),
          "... and runs once unblocked");

    /* Ignored. */
    set_handler(RAT_SIGUSR2, RAT_SIG_IGN);
    check(sys_sigsend(me, RAT_SIGUSR2) == 0, "an ignored signal does nothing");
    check(sys_sigsend(me, RAT_SIGWINCH) == 0 && sys_sigsend(me, RAT_SIGCHLD) == 0,
          "SIGWINCH and SIGCHLD are ignored by default");
    set_handler(RAT_SIGUSR2, RAT_SIG_DFL);

    /* SA_RESETHAND. */
    handle(RAT_SIGURG, on_signal, RAT_SA_SIGINFO | RAT_SA_RESETHAND, 0);
    got_sig = 0;
    sys_sigsend(me, RAT_SIGURG);
    struct rat_sigaction old;
    sys_sigaction(RAT_SIGURG, 0, &old);
    check(got_sig == RAT_SIGURG && old.handler == RAT_SIG_DFL,
          "SA_RESETHAND: the default again after one");

    /* Refusals. */
    check(set_handler(RAT_SIGKILL, RAT_SIG_IGN) == RAT_EINVAL &&
          set_handler(RAT_SIGSTOP, RAT_SIG_IGN) == RAT_EINVAL,
          "SIGKILL and SIGSTOP keep their actions");
    check(sys_sigsend(me, 0) == 0 && sys_sigsend(me, 99) == RAT_EINVAL &&
          sys_sigsend(999999, RAT_SIGUSR1) == RAT_ENOPROC,
          "sigsend: 0 checks, a bad number or pid is refused");
    struct rat_sigaction noret = { (uint64_t)on_signal, 0, 0, 0 };
    check(sys_sigaction(RAT_SIGUSR2, &noret, 0) == RAT_EINVAL, "a handler without a restorer is refused");

    /* Children ended by signals. */
    int64_t st = signalled_status('l', RAT_SIGTERM);
    check(st == RAT_SIGTERM, "SIGTERM ends a child: its wait status says so");
    int64_t pid = spawn_child('l');
    sys_sleep(60);
    sys_sigsend((uint64_t)pid, RAT_SIGINT);
    check(sys_wait((uint64_t)pid) == 128 + RAT_SIGINT, "... and its exit code is 128 + the signal");
    st = signalled_status('t', RAT_SIGTERM);
    check(st == 7 << 8, "a child that catches SIGTERM exits by itself");

    /* Waits cut short. */
    check(signalled_status('r', RAT_SIGUSR1) == 3 << 8, "a signal cuts receive short (RAT_EINTR)");
    check(signalled_status('s', RAT_SIGUSR1) == 4 << 8, "... and sleep");
    check(signalled_status('f', RAT_SIGUSR1) == 6 << 8, "... and futex_wait");

    /* Stop, continue, kill. */
    pid = spawn_child('l');
    sys_sleep(60);
    sys_sigsend((uint64_t)pid, RAT_SIGSTOP);
    st = sys_wait_flags((uint64_t)pid, RAT_WAIT_STATUS | RAT_WAIT_UNTRACED);
    check(st == (0x7f | RAT_SIGSTOP << 8), "SIGSTOP stops a child; wait reports it");
    sys_sigsend((uint64_t)pid, RAT_SIGCONT);
    st = sys_wait_flags((uint64_t)pid, RAT_WAIT_STATUS | RAT_WAIT_CONTINUED);
    check(st == 0xffff, "SIGCONT continues it; wait reports that");
    sys_sigsend((uint64_t)pid, RAT_SIGKILL);
    check(sys_wait_flags((uint64_t)pid, RAT_WAIT_STATUS) == RAT_SIGKILL, "SIGKILL ends it");

    /* A handled page fault. */
    pid = spawn_child('p');
    check(pid > 0 && sys_wait_flags((uint64_t)pid, RAT_WAIT_STATUS) == 5 << 8,
          "a SIGSEGV handler moves the program on past a page fault");

    /* SIGCHLD. */
    handle(RAT_SIGCHLD, on_signal, RAT_SA_SIGINFO, 0);
    got_sig = 0;
    pid = spawn_child('z');            /* exits 95 */
    for (int i = 0; i < 100 && got_sig != RAT_SIGCHLD; i++)
        sys_sleep(10);
    check(got_sig == RAT_SIGCHLD && got_pid == (uint64_t)pid && got_status == 95 << 8,
          "SIGCHLD names the child that ended and its status");
    sys_wait((uint64_t)pid);
    set_handler(RAT_SIGCHLD, RAT_SIG_DFL);

    /* sigsuspend. */
    sys_sigprocmask(RAT_SIG_BLOCK, BIT(RAT_SIGUSR1));
    got_count = 0;
    pid = spawn_child('k');
    r = sys_sigsuspend(0);
    check(r == RAT_EINTR && got_count == 1, "sigsuspend waits for a signal and its handler");
    check((sys_sigprocmask(RAT_SIG_BLOCK, 0) & BIT(RAT_SIGUSR1)) != 0,
          "... and puts the blocked set back");
    sys_wait((uint64_t)pid);

    /* Inherited by a child: ignored signals, the blocked set. */
    set_handler(RAT_SIGUSR2, RAT_SIG_IGN);
    pid = spawn_child('i');
    check(sys_wait_flags((uint64_t)pid, RAT_WAIT_STATUS) == 8 << 8,
          "a child inherits the ignored signals and the blocked set");
    set_handler(RAT_SIGUSR2, RAT_SIG_DFL);
    sys_sigprocmask(RAT_SIG_SETMASK, 0);

    rat_printf("sigtest: %s (%d failures)\n", failures ? "FAILED" : "all passed", failures);
    return failures ? 1 : 0;
}
