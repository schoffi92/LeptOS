/*
 * killtest - a boot self-test for SYS_KILL.
 *
 * The parent spawns a copy of itself ("killtest child"), which blocks forever
 * in sys_receive -- the same state a GUI app is in when it waits for events.
 * The parent watches it, kills it, and checks the kernel reports it gone.
 * Run with `wait` from launch.list, so its PASS/FAIL lands in the kernel log.
 *
 * Then SYS_DETACH: a launcher that never waits must still be able to start
 * more than PROCESS_MAX_CHILDREN (16) programs. It starts 24 short-lived
 * children ("killtest exit"), detaching each; without detach the 17th spawn
 * fails with RAT_EFULL -- the "no app starts any more" bug.
 *
 * Then wait() against the end of a process (K1 of the kernel review):
 * - a child killed while its parent sleeps in wait() for it: the parent
 *   gets the killed code (137) once, then RAT_ENOPROC (the kernel used to
 *   free the child under the waiting parent, then free it again);
 * - a parent that ends while one of its threads waits: its child becomes
 *   an orphan (sys_parent 0), not a child of freed memory;
 * - wait() on a child still waiting for sys_resume: RAT_EINVAL at once,
 *   not a wait that can never end.
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF "/apps/tests/sbin/killtest"
#define IMAGE_MAX (256 * 1024)

static uint8_t image[IMAGE_MAX];

/* Start-and-forget many times over: every spawn must work. */
static int detach_test(uint64_t size)
{
    char args[] = "killtest\0exit";
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = size,
        .name = (uint64_t)"killtest",
        .args = (uint64_t)args, .args_size = sizeof args, .argc = 2,
    };
    for (int i = 0; i < 24; i++) {
        int64_t pid = sys_spawn_full(&s);
        if (pid < 0) {
            rat_printf("killtest: FAIL detach: spawn %d of 24 (%ld)\n", i + 1, (long)pid);
            return 1;
        }
        if (i % 2)
            sys_sleep(20);              /* some end before the detach, some after */
        int64_t r = sys_detach((uint64_t)pid);
        if (r < 0) {
            rat_printf("killtest: FAIL detach pid %ld (%ld)\n", (long)pid, (long)r);
            return 1;
        }
    }
    rat_printf("killtest: PASS 24 detached spawns\n");
    return 0;
}

#define KILLED_CODE 137                 /* what wait() says of a killed process */
#define MSG_PID 0x4B31                  /* "middle" tells us its child's pid */
#define THREAD_STACK (16 * 1024)

static uint64_t image_size;

static int64_t spawn_self(const char *mode, uint64_t flags)
{
    char args[32] = "killtest";
    uint64_t len = 9;
    for (const char *m = mode; *m; m++)
        args[len++] = *m;
    args[len++] = 0;
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = image_size,
        .name = (uint64_t)"killtest",
        .args = (uint64_t)args, .args_size = len, .argc = 2,
        .flags = flags,
    };
    return sys_spawn_full(&s);
}

static int64_t start_thread(void (*fn)(void *), void *arg)
{
    int64_t stack = sys_mmap(0, THREAD_STACK);
    if (stack < 0)
        return stack;
    return sys_thread_create(fn, (void *)(stack + THREAD_STACK), arg, 0);
}

/* Read our own ELF, so we can spawn copies of it. */
static int read_self(void)
{
    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size > IMAGE_MAX) {
        rat_printf("killtest: FAIL cannot read %s (%ld)\n", SELF, (long)h);
        return 1;
    }
    uint64_t n = 0;
    while (n < st.size) {
        int64_t got = fs_read((uint32_t)h, n, image + n, st.size - n);
        if (got <= 0)
            break;
        n += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    if (n != st.size) {
        rat_printf("killtest: FAIL short read %lu/%lu\n", (unsigned long)n,
                   (unsigned long)st.size);
        return 1;
    }
    image_size = n;
    return 0;
}

/* A thread that kills a pid after a while. */
static void killer(void *arg)
{
    sys_sleep(200);                     /* the main thread is in wait() by then */
    sys_kill((uint64_t)arg);
    sys_thread_exit(0);
}

/* A thread that waits for a pid and records what wait() said. */
static volatile int64_t waited = 1;
static void waiter(void *arg)
{
    waited = sys_wait((uint64_t)arg);
    sys_thread_exit(0);
}

/* "killtest middle": start a child that blocks, tell the test its pid,
   wait for it on a thread, and end while that thread still waits. */
static int middle(void)
{
    if (read_self())
        return 1;
    int64_t child = spawn_self("child", 0);
    if (child < 0)
        return 2;
    struct rat_message msg = { .type = MSG_PID };
    memcpy(msg.data, &child, sizeof child);
    sys_send((uint64_t)sys_parent((uint64_t)sys_getpid()), &msg);
    if (start_thread(waiter, (void *)child) < 0)
        return 3;
    sys_sleep(200);                     /* the waiter is asleep in wait() */
    return 0;                           /* ...and we end under it */
}

/* Wait (up to 5 s) for the exit notice of a watched pid. */
static int exit_notice(int64_t pid)
{
    for (int tries = 0; tries < 50; tries++) {
        struct rat_message msg;
        int64_t from = sys_receive_timeout(&msg, 100);
        if (from == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED) {
            uint64_t dead;
            memcpy(&dead, msg.data, sizeof dead);
            if (dead == (uint64_t)pid)
                return 1;
        }
    }
    return 0;
}

static int lifecycle_test(void)
{
    int failures = 0;

    /* 1. Killed while we wait for it. */
    int64_t pid = spawn_self("child", 0);
    if (pid < 0 || start_thread(killer, (void *)pid) < 0) {
        rat_printf("killtest: FAIL wait/kill: spawn (%ld)\n", (long)pid);
        return 1;
    }
    int64_t code = sys_wait((uint64_t)pid);
    int64_t again = sys_wait((uint64_t)pid);
    if (code == KILLED_CODE && again == RAT_ENOPROC)
        rat_printf("killtest: PASS wait() for a child killed meanwhile: %ld, then no such child\n",
                   (long)code);
    else {
        rat_printf("killtest: FAIL wait() for a killed child: %ld (want %d), then %ld (want %d)\n",
                   (long)code, KILLED_CODE, (long)again, (int)RAT_ENOPROC);
        failures++;
    }

    /* 2. A parent that ends while one of its threads waits. */
    int64_t mid = spawn_self("middle", 0);
    int64_t orphan = -1;
    for (int tries = 0; mid >= 0 && tries < 50 && orphan < 0; tries++) {
        struct rat_message msg;
        if (sys_receive_timeout(&msg, 100) == mid && msg.type == MSG_PID)
            memcpy(&orphan, msg.data, sizeof orphan);
    }
    int64_t mid_code = mid >= 0 ? sys_wait((uint64_t)mid) : mid;
    if (orphan < 0 || mid_code != 0) {
        rat_printf("killtest: FAIL middle: pid %ld, its child %ld, exit %ld\n",
                   (long)mid, (long)orphan, (long)mid_code);
        failures++;
    } else {
        int64_t parent = sys_parent((uint64_t)orphan);
        if (parent == 0)
            rat_printf("killtest: PASS a parent ended while waiting: its child is an orphan\n");
        else {
            rat_printf("killtest: FAIL the child of an ended parent says its parent is %ld (want 0; %ld was freed)\n",
                       (long)parent, (long)mid);
            failures++;
        }
        sys_watch((uint64_t)orphan);
        if (sys_kill((uint64_t)orphan) < 0 || !exit_notice(orphan)) {
            rat_printf("killtest: FAIL the orphan %ld could not be killed\n", (long)orphan);
            failures++;
        }
    }

    /* 3. wait() on a child that was never resumed. Waited for on a
       thread: the old kernel never returned from that wait. */
    int64_t susp = spawn_self("exit", RAT_SPAWN_SUSPENDED);
    waited = 1;
    if (susp < 0 || start_thread(waiter, (void *)susp) < 0) {
        rat_printf("killtest: FAIL suspended: spawn (%ld)\n", (long)susp);
        return failures + 1;
    }
    for (int i = 0; i < 50 && waited == 1; i++)
        sys_sleep(10);
    int64_t first = waited;
    int64_t resumed = sys_resume((uint64_t)susp);
    int64_t done = resumed == 0 ? sys_wait((uint64_t)susp) : resumed;
    if (first == RAT_EINVAL && done == 0)
        rat_printf("killtest: PASS wait() on a suspended child: RAT_EINVAL; resumed, it ran\n");
    else {
        rat_printf("killtest: FAIL wait() on a suspended child: %s%ld (want %d), then resume+wait %ld (want 0)\n",
                   first == 1 ? "no answer in 500 ms, " : "", (long)first,
                   (int)RAT_EINVAL, (long)done);
        failures++;
    }
    return failures;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && argv[1][0] == 'e')     /* child: "exit" at once */
        return 0;
    if (argc >= 2 && argv[1][0] == 'm')     /* "middle": see lifecycle_test */
        return middle();
    if (argc >= 2) {                        /* child: block in IPC, forever */
        struct rat_message msg;
        for (;;)
            sys_receive(&msg);
    }

    /* Parent: read our own ELF so we can spawn a second copy of it. */
    if (read_self())
        return 1;
    uint64_t n = image_size;

    char args[] = "killtest\0child";        /* argv[0], argv[1] */
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = (uint64_t)n,
        .name = (uint64_t)"killtest",
        .args = (uint64_t)args, .args_size = sizeof args, .argc = 2,
    };
    int64_t pid = sys_spawn_full(&s);
    if (pid < 0) {
        rat_printf("killtest: FAIL spawn (%ld)\n", (long)pid);
        return 1;
    }

    sys_watch((uint64_t)pid);
    sys_sleep(200);                         /* let the child reach sys_receive */

    int64_t r = sys_kill((uint64_t)pid);
    if (r < 0) {
        rat_printf("killtest: FAIL kill (%ld)\n", (long)r);
        return 1;
    }

    /* The watch must now fire for exactly this pid. */
    for (int tries = 0; tries < 50; tries++) {
        struct rat_message msg;
        int64_t from = sys_receive_timeout(&msg, 100);
        if (from == RAT_ETIMEOUT)
            continue;
        if (from == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED) {
            uint64_t dead;
            memcpy(&dead, msg.data, sizeof dead);
            if (dead == (uint64_t)pid) {
                rat_printf("killtest: PASS killed pid %ld\n", (long)pid);
                int failures = detach_test(n) + lifecycle_test();
                if (!failures)
                    rat_printf("killtest: all passed\n");
                return failures ? 1 : 0;
            }
        }
    }
    rat_printf("killtest: FAIL no exit notice for pid %ld\n", (long)pid);
    return 1;
}
