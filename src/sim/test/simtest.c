/*
 * simtest: the LeptOS simulator's kernel, tested through rat.h.
 *
 *   simkernel simtest          (make sim-check)
 *
 * Runs as pid 1 and starts copies of itself: a server ("simecho") and a
 * program acting for another user. Every check prints PASS or FAIL, as the
 * LeptOS boot tests do; the exit code is the number of failures.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rat.h"
#include <rat/signal.h>
#ifndef _WIN32
#include <unistd.h>
#else
#include <windows.h>
#endif

static int failures;

static void check(int ok, const char *what)
{
    printf("%s simtest: %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok)
        failures++;
}

/* Our own program, to start copies of it (on LeptOS: read from /bin). */
static uint8_t *image;
static size_t image_size;

static void load_self(void)
{
#ifdef _WIN32
    char self[1024];
    DWORD n = GetModuleFileNameA(NULL, self, sizeof(self) - 1);
    self[n < sizeof(self) ? n : 0] = 0;
    FILE *f = fopen(self, "rb");
#else
    FILE *f = fopen("/proc/self/exe", "rb");
#endif
    image = malloc(64 << 20);
    image_size = f ? fread(image, 1, 64 << 20, f) : 0;
    if (f)
        fclose(f);
}

/* Start a copy with a command line (argv[0] included), as `uid` if not 0. */
static int64_t start(const char *const *args, int argc, uint64_t flags, uint32_t uid)
{
    char block[512];
    size_t at = 0;
    for (int i = 0; i < argc; i++) {
        size_t n = strlen(args[i]) + 1;
        memcpy(block + at, args[i], n);
        at += n;
    }
    struct rat_spawn s = {
        .image = (uint64_t)(uintptr_t)image, .image_size = image_size,
        .name = (uint64_t)(uintptr_t)"simtest", .args = (uint64_t)(uintptr_t)block,
        .args_size = at, .argc = (uint64_t)argc, .flags = flags, .uid = uid, .gid = uid,
    };
    return sys_spawn_full(&s);
}

/* ---------------------------------------------------------------------- */
/* The server: calls and messages                                         */
/* ---------------------------------------------------------------------- */

enum {
    M_ECHO = 42, M_ECHOED, M_SHM, M_SHM_DONE, M_SHM_RO, M_SHM_RO_DONE, M_TIMEOUT,
    M_TIMEOUT_DONE, M_THREAD_DONE, M_FUTEX_DONE,
};

static void reply_msg(uint64_t to, uint64_t type, int64_t value)
{
    struct rat_message m = { .type = type };
    memcpy(m.data, &value, sizeof(value));
    sys_send(to, &m);
}

static int server(void)
{
    if (sys_register("simecho") != 0)
        return 1;
    static uint8_t buf[RAT_CALL_MAX];
    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(buf, sizeof(buf), &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
            struct rat_message m;
            int64_t from = sys_receive(&m);
            uint64_t id;
            memcpy(&id, m.data, sizeof(id));
            if (m.type == M_ECHO) {
                m.type = M_ECHOED;
                sys_send((uint64_t)from, &m);
            } else if (m.type == M_SHM) {
                /* Map it writable, check what the creator wrote, answer. */
                struct rat_shm info;
                int64_t a = sys_shm_map_info(id | RAT_SHM_WRITABLE, &info);
                int64_t ok = a > 0 && info.size == 12288;
                for (int i = 0; ok && i < 10000; i++)
                    ok = ((uint8_t *)(uintptr_t)a)[i] == (uint8_t)i;
                if (a > 0) {
                    ((uint8_t *)(uintptr_t)a)[0] = 0xAB;
                    ok = ok && sys_shm_unmap((uint64_t)a) == 0;
                }
                reply_msg((uint64_t)from, M_SHM_DONE, ok);
            } else if (m.type == M_SHM_RO) {
                /* Granted read-only: writable is refused, readable is not. */
                int64_t w = sys_shm_map(id | RAT_SHM_WRITABLE);
                int64_t r = sys_shm_map(id);
                int64_t ok = w == RAT_EPERM && r > 0 && ((uint8_t *)(uintptr_t)r)[0] == 0xAB;
                if (r > 0)
                    sys_shm_unmap((uint64_t)r);
                reply_msg((uint64_t)from, M_SHM_RO_DONE, ok);
            } else if (m.type == M_TIMEOUT) {
                uint64_t t0 = (uint64_t)sys_clock();
                int64_t r = sys_accept_timeout(buf, sizeof(buf), &len, 0, &uid, &gid, 30);
                uint64_t ms = ((uint64_t)sys_clock() - t0) / 1000000;
                reply_msg((uint64_t)from, M_TIMEOUT_DONE, r == RAT_ETIMEOUT && ms >= 25);
            }
            continue;
        }
        if (client < 0)
            continue;
        /* 'U' text: upper case; 'C': who called; 'B' n bytes: reversed. */
        if (buf[0] == 'U') {
            for (uint64_t i = 1; i < len; i++)
                if (buf[i] >= 'a' && buf[i] <= 'z')
                    buf[i] -= 32;
            sys_reply((uint64_t)client, buf + 1, len - 1);
        } else if (buf[0] == 'C') {
            uint32_t who[2] = { uid, gid };
            sys_reply((uint64_t)client, who, sizeof(who));
        } else if (buf[0] == 'B') {
            for (uint64_t i = 0; i < len / 2; i++) {
                uint8_t t = buf[i];
                buf[i] = buf[len - 1 - i];
                buf[len - 1 - i] = t;
            }
            sys_reply((uint64_t)client, buf, len);
        } else {
            sys_reply((uint64_t)client, NULL, 0);
        }
    }
}

/* ---------------------------------------------------------------------- */
/* Another user: what it may not do                                       */
/* ---------------------------------------------------------------------- */

static int other_user(uint64_t shm_id)
{
    int bad = 0;
    bad |= (sys_register("simother") != RAT_EPERM) << 6;    /* system names are root's */
    bad |= (sys_register("@simother") != 0) << 7;
    uint32_t uid, gid;
    sys_getcred(&uid, &gid);
    bad |= (uid != 1000 || gid != 1000) << 0;
    int64_t echo = sys_lookup("simecho");
    uint32_t who[2] = { 0, 0 };
    bad |= (sys_call((uint64_t)echo, "C", 1, who, sizeof(who)) != 8 || who[0] != 1000) << 1;
    bad |= (sys_setcred(0, 0) != RAT_EPERM) << 2;
    bad |= (sys_kill(1) != RAT_EPERM) << 3;
    bad |= (sys_shm_map(shm_id) != RAT_EPERM) << 4;   /* never granted */
    bad |= (sys_setcred(1000, 1000) != 0) << 5;             /* what it is: fine */
    return bad;
}

/* ---------------------------------------------------------------------- */
/* pid 1: the tests                                                       */
/* ---------------------------------------------------------------------- */

static int64_t echo_pid;

static void *thread_call(void *arg)
{
    (void)arg;
    char out[16] = "";
    int64_t n = sys_call((uint64_t)echo_pid, "Uthread", 7, out, sizeof(out));
    int ok = n == 6 && memcmp(out, "THREAD", 6) == 0 && sys_gettid() != sys_getpid();
    reply_msg((uint64_t)sys_getpid(), M_THREAD_DONE, ok);
    return NULL;
}

static volatile uint32_t futex_word;

static void *thread_futex(void *arg)
{
    (void)arg;
    int64_t r = sys_futex_wait(&futex_word, 0, 2000);
    reply_msg((uint64_t)sys_getpid(), M_FUTEX_DONE, r == 0 && futex_word == 1);
    return NULL;
}

/* The next message of `type` (others are dropped), or -1 after 2 s. */
static int64_t expect(uint64_t type, struct rat_message *m)
{
    for (int i = 0; i < 20; i++) {
        int64_t from = sys_receive_timeout(m, 100);
        if (from >= 0 && m->type == type)
            return from;
    }
    return -1;
}

static int64_t value(const struct rat_message *m)
{
    int64_t v;
    memcpy(&v, m->data, sizeof(v));
    return v;
}

/* simkernel's CPU time, 1/100 s (0 where /proc is not there to say). */
static long kernel_cpu(void)
{
    unsigned long user = 0, system = 0;
#ifndef _WIN32
    char path[40], line[512] = "";
    snprintf(path, sizeof path, "/proc/%d/stat", (int)getppid());
    FILE *f = fopen(path, "r");
    if (f) {
        if (fgets(line, sizeof line, f) && strrchr(line, ')'))
            sscanf(strrchr(line, ')') + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu",
                   &user, &system);
        fclose(f);
    }
#endif
    return (long)(user + system);
}

static void slow_server(void)
{
    sys_register("simslow");
    for (;;) {
        char buf[16];
        uint64_t len;
        uint32_t uid, gid;
        int64_t client = sys_accept_cred(buf, sizeof(buf), &len, 0, &uid, &gid);
        if (client < 0)
            continue;
        sys_sleep(1000);
        sys_reply((uint64_t)client, NULL, 0);
    }
}

static void tests(void)
{
    uint32_t uid = 9, gid = 9;
    sys_getcred(&uid, &gid);
    check(sys_getpid() == 1 && uid == 0 && gid == 0, "pid 1 runs as root");
    check(sys_clock() > 0, "clock counts from boot");

    /* Names */
    check(sys_register("simtest") == 0 && sys_register("simtest") == RAT_EEXIST,
          "register; a name is taken once");
    check(sys_register("a-name-too-long-x") == RAT_EINVAL, "names are at most 15 characters");
    check(sys_lookup("simtest") == 1 && sys_lookup("nobody") == RAT_ENOENT, "lookup");

    /* Spawn the server; find it by name. */
    const char *srv[] = { "simtest", "server" };
    int64_t spid = start(srv, 2, 0, 0);
    for (int i = 0; i < 200 && (echo_pid = sys_lookup("simecho")) < 0; i++)
        sys_sleep(10);
    check(spid > 1 && echo_pid == spid, "spawn a server; it registers");

    /* Calls */
    char out[RAT_CALL_MAX];
    int64_t n = sys_call((uint64_t)echo_pid, "Uhello", 6, out, sizeof(out));
    check(n == 5 && memcmp(out, "HELLO", 5) == 0, "call and reply");
    n = sys_call((uint64_t)echo_pid, "Uhello", 6, out, 3);
    check(n == 3 && memcmp(out, "HEL", 3) == 0, "a reply is cut to the room for it");
    static uint8_t big[RAT_CALL_MAX];
    big[0] = 'B';
    for (int i = 1; i < RAT_CALL_MAX; i++)
        big[i] = (uint8_t)(i * 7);
    n = sys_call((uint64_t)echo_pid, big, sizeof(big), out, sizeof(out));
    check(n == RAT_CALL_MAX && (uint8_t)out[RAT_CALL_MAX - 1] == 'B' &&
          (uint8_t)out[0] == big[RAT_CALL_MAX - 1], "a 16 KiB call");
    check(sys_call((uint64_t)echo_pid, big, RAT_CALL_MAX + 1, out, 1) == RAT_EINVAL,
          "a call over 16 KiB is refused");
    check(sys_call(1, "x", 1, out, 1) == RAT_EINVAL, "a process cannot call itself");
    check(sys_call(9999, "x", 1, out, 1) == RAT_ENOPROC, "a call to nobody");
    uint32_t who[2] = { 9, 9 };
    check(sys_call((uint64_t)echo_pid, "C", 1, who, sizeof(who)) == 8 && who[0] == 0,
          "the server sees the caller's user");
    check(sys_reply((uint64_t)echo_pid, "x", 1) == RAT_EPERM, "reply without a call");

    /* Messages */
    struct rat_message m = { .type = M_ECHO, .sender = 777 };
    memcpy(m.data, "ping", 5);
    sys_send((uint64_t)echo_pid, &m);
    memset(&m, 0, sizeof(m));
    int64_t from = expect(M_ECHOED, &m);
    check(from == echo_pid && m.sender == (uint64_t)echo_pid && strcmp((char *)m.data, "ping") == 0,
          "messages: send, receive, the kernel names the sender");
    check(sys_receive_poll(&m) == RAT_ETIMEOUT, "an empty mailbox polls empty");
    uint64_t t0 = (uint64_t)sys_clock();
    int64_t r = sys_receive_timeout(&m, 60);
    uint64_t waited = ((uint64_t)sys_clock() - t0) / 1000000;
    check(r == RAT_ETIMEOUT && waited >= 55 && waited < 1000, "receive gives up after its time");
    int full = 0;
    for (int i = 0; i < 17; i++) {
        struct rat_message x = { .type = 1 };
        full = (int)sys_send(1, &x);
    }
    check(full == RAT_EFULL, "a mailbox holds 16 messages");
    while (sys_receive_poll(&m) >= 0)
        ;
    reply_msg((uint64_t)echo_pid, M_TIMEOUT, 0);
    check(expect(M_TIMEOUT_DONE, &m) == echo_pid && value(&m) == 1, "accept gives up after its time");

    /* Shared memory */
    struct rat_shm shm;
    check(sys_shm_create(10000, &shm) == 0 && shm.size == 12288 && shm.address, "shm_create");
    uint8_t *mem = (uint8_t *)(uintptr_t)shm.address;
    for (int i = 0; i < 10000; i++)
        mem[i] = (uint8_t)i;
    check(sys_shm_grant(shm.id, (uint64_t)echo_pid, 0) == 0, "shm_grant");
    reply_msg((uint64_t)echo_pid, M_SHM, (int64_t)shm.id);
    check(expect(M_SHM_DONE, &m) == echo_pid && value(&m) == 1 && mem[0] == 0xAB,
          "another process maps it, sees and writes the same memory");
    check(sys_shm_grant(shm.id, (uint64_t)echo_pid, 1) == 0, "a grant turned read-only");
    reply_msg((uint64_t)echo_pid, M_SHM_RO, (int64_t)shm.id);
    check(expect(M_SHM_RO_DONE, &m) == echo_pid && value(&m) == 1,
          "read-only: mapping writable is refused");
    check(sys_shm_create(0, &shm) == RAT_EINVAL, "an empty object is refused");

    /* Another user */
    char idarg[24];
    snprintf(idarg, sizeof(idarg), "%llu", (unsigned long long)shm.id);
    const char *usr[] = { "simtest", "user", idarg };
    int64_t upid = start(usr, 3, RAT_SPAWN_AS, 1000);
    int64_t code = sys_wait((uint64_t)upid);
    check(code == 0, "spawn as user 1000: may not become root, kill root, map ungranted memory");
    if (code)
        printf("  (bits %lld)\n", (long long)code);
    check(sys_shm_unmap(shm.address) == 0 && sys_shm_unmap(shm.address) == RAT_EINVAL,
          "shm_unmap, once");

    /* Threads: their own connections, their own calls */
    pthread_t th;
    pthread_create(&th, NULL, thread_call, NULL);
    check(expect(M_THREAD_DONE, &m) == 1 && value(&m) == 1, "a second thread calls the server");
    pthread_join(th, NULL);
    pthread_create(&th, NULL, thread_futex, NULL);
    sys_sleep(50);
    futex_word = 1;
    sys_futex_wake(&futex_word, 1);
    check(expect(M_FUTEX_DONE, &m) == 1 && value(&m) == 1, "futex wait and wake");
    pthread_join(th, NULL);

    /* Children: exit codes, wait, suspended, detached */
    const char *ex7[] = { "simtest", "exit", "7" };
    int64_t c7 = start(ex7, 3, 0, 0);
    check(sys_wait((uint64_t)c7) == 7, "wait gets the exit code");
    check(sys_wait((uint64_t)c7) == RAT_ENOPROC, "a child is waited for once");
    int64_t cs = start(ex7, 3, RAT_SPAWN_SUSPENDED, 0);
    struct rat_procinfo procs[32];
    struct rat_procstat ps = { .buffer = (uint64_t)(uintptr_t)procs, .max = 32 };
    int64_t np = sys_procstat(&ps);
    int suspended = 0, names = 0;
    for (int i = 0; i < np; i++) {
        if (procs[i].pid == (uint64_t)cs && (procs[i].flags & RAT_PROC_SUSPENDED))
            suspended = 1;
        names += strcmp(procs[i].name, "simtest") == 0;
    }
    check(np >= 3 && ps.total == (uint64_t)np && names >= 3 && ps.uptime_ns && ps.tick_hz,
          "procstat lists the processes");
    check(suspended, "a suspended child shows as one");
    check(sys_detach((uint64_t)cs) == RAT_EINVAL, "a suspended child cannot be detached");
    check(sys_resume((uint64_t)cs) == 0 && sys_resume((uint64_t)cs) == RAT_EINVAL, "resume, once");
    check(sys_wait((uint64_t)cs) == 7, "the resumed child runs");
    const char *sl[] = { "simtest", "sleep", "300" };
    int64_t cl = start(sl, 3, 0, 0);
    check(sys_wait_flags(0, RAT_WAIT_NOHANG) == RAT_EAGAIN, "wait without hanging: still running");
    r = sys_wait_flags(0, 0);
    check(r == (cl << 8 | 3), "wait for any child: pid and code");
    int64_t cd = start(sl, 3, 0, 0);
    check(sys_detach((uint64_t)cd) == 0 && sys_wait((uint64_t)cd) == RAT_ENOPROC,
          "a detached child cannot be waited for");
    uint8_t junk[8] = "notaprog";
    struct rat_spawn bad = { .image = (uint64_t)(uintptr_t)junk, .image_size = 8,
                             .name = (uint64_t)(uintptr_t)"junk" };
    check(sys_spawn_full(&bad) == RAT_EINVAL, "spawn refuses what is not a program");

    /* Watch and kill */
    check(sys_watch((uint64_t)echo_pid) == 0, "watch");
    check(sys_kill((uint64_t)echo_pid) == 0, "kill");
    from = expect(RAT_MSG_EXITED, &m);
    uint64_t gone = 0;
    memcpy(&gone, m.data, sizeof(gone));
    check(from == RAT_KERNEL_PID && gone == (uint64_t)echo_pid, "the watcher hears it ended");
    check(sys_lookup("simecho") == RAT_ENOENT, "its name is free again");
    check(sys_call((uint64_t)echo_pid, "x", 1, out, 1) == RAT_ENOPROC, "calls to it fail");
    check(sys_wait((uint64_t)echo_pid) == 137, "a wait for it gets the killed code");
    check(sys_kill(9999) == RAT_ENOPROC, "kill nobody");
    int64_t ck = start(sl, 3, 0, 0);
    sys_kill((uint64_t)ck);
    check(sys_wait_flags((uint64_t)ck, RAT_WAIT_STATUS) == RAT_SIGKILL, "and its POSIX status is the signal");

    /* A parent that ends before it resumes its child: the child never runs */
    const char *orph[] = { "simtest", "orphan" };
    sys_wait((uint64_t)start(orph, 2, 0, 0));
    check(sys_receive_timeout(&m, 300) == RAT_ETIMEOUT, "a suspended child ends with its parent");
    int64_t cu = start(sl, 3, RAT_SPAWN_SUSPENDED, 0);
    check(sys_wait((uint64_t)cu) == RAT_EINVAL, "a wait for a suspended child is refused");
    sys_kill((uint64_t)cu);
    check(sys_wait((uint64_t)cu) == 137, "and it can be killed");

    /* More ends than the mailbox holds: none is lost */
    int64_t many[30];
    int started = 0, ended = 0;
    const char *nap[] = { "simtest", "sleep", "500" };
    for (int i = 0; i < 30; i++) {
        many[i] = start(nap, 3, 0, 0);
        started += many[i] > 0 && sys_watch((uint64_t)many[i]) == 0;
    }
    check(started == 30, "30 children at once");
    for (int i = 0; i < 16; i++) {
        struct rat_message x = { .type = 1 };
        sys_send(1, &x);
    }
    for (int i = 0; i < 30; i++)
        sys_wait((uint64_t)many[i]);
    while (sys_receive_poll(&m) >= 0)
        ended += m.type == RAT_MSG_EXITED;
    check(ended == started, "a full mailbox loses no exit notice");
    const char *wat[] = { "simtest", "watch" };
    int watching = 0;
    for (int i = 0; i < 24; i++)
        many[i] = start(wat, 2, 0, 0);
    for (int i = 0; i < 24; i++)
        watching += sys_wait((uint64_t)many[i]) == 0;
    check(watching == 24, "24 programs may watch one");

    /* A call after a receive with a time: simkernel waits, it does not spin */
    const char *slow[] = { "simtest", "slow" };
    int64_t ws = start(slow, 2, 0, 0);
    for (int i = 0; i < 200 && sys_lookup("simslow") < 0; i++)
        sys_sleep(10);
    sys_receive_poll(&m);
    long busy = kernel_cpu();
    n = sys_call((uint64_t)ws, "x", 1, out, 1);
    busy = kernel_cpu() - busy;
    check(n == 0 && busy < 50, "a long call costs the kernel nothing");
    sys_kill((uint64_t)ws);
    sys_wait((uint64_t)ws);
    check(sys_wait_flags(0, RAT_WAIT_NOHANG) == RAT_ENOPROC, "no children left");

    /* The kernel log and the rest */
    sys_write("simtest: a line for the log\n", 28);
    char logbuf[RAT_KLOG_READ_MAX + 1];
    struct rat_klog_read kr = { .buffer = (uint64_t)(uintptr_t)logbuf, .length = RAT_KLOG_READ_MAX };
    n = sys_klog_read(&kr);
    logbuf[n > 0 ? n : 0] = 0;
    check(n > 0 && strstr(logbuf, "a line for the log") && kr.next_offset == (uint64_t)n,
          "the kernel log keeps what was written");
    uint8_t rnd[64] = { 0 };
    int nz = 0;
    check(sys_getrandom(rnd, sizeof(rnd)) == 64, "getrandom");
    for (int i = 0; i < 64; i++)
        nz += rnd[i] != 0;
    check(nz > 32 && sys_getrandom(rnd, RAT_GETRANDOM_MAX + 1) == RAT_EINVAL, "random bytes");
    int64_t a = sys_mmap(0, 1 << 20);
    check(a > 0 && sys_munmap((uint64_t)a, 1 << 20) == 0, "mmap, munmap");
    check(sys_thread_create(NULL, NULL, NULL, 0) == RAT_EINVAL, "LeptOS threads: pthreads instead");
    check(sys_irq_ack(1) == RAT_EPERM, "no hardware");
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "server") == 0)
        return server();
    if (argc >= 3 && strcmp(argv[1], "user") == 0)
        return other_user(strtoull(argv[2], NULL, 10));
    if (argc >= 3 && strcmp(argv[1], "exit") == 0)
        return atoi(argv[2]);
    if (argc >= 3 && strcmp(argv[1], "sleep") == 0) {
        sys_sleep((uint64_t)atoi(argv[2]));
        return 3;
    }
    if (argc >= 2 && strcmp(argv[1], "slow") == 0)
        slow_server();
    if (argc >= 2 && strcmp(argv[1], "watch") == 0) {
        int ok = sys_watch(1) == 0;
        sys_sleep(1500);                /* all of them at once */
        return !ok;
    }
    if (argc >= 2 && strcmp(argv[1], "ran") == 0) {
        reply_msg(1, M_ECHOED, 0);
        return 0;
    }
    load_self();
    if (argc >= 2 && strcmp(argv[1], "orphan") == 0) {
        const char *ran[] = { "simtest", "ran" };
        start(ran, 2, RAT_SPAWN_SUSPENDED, 0);
        return 0;
    }
    tests();
    printf("simtest: %d failed\n", failures);
    return failures;
}
