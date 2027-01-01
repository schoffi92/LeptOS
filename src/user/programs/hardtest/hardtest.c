/*
 * hardtest - the small hardening fixes of the kernel review (K12).
 *
 * - mprotect with no rights at all (prot 0) is refused: it used to be
 *   taken, and the pages stayed readable;
 * - futex_wake(0) is refused: key 0 meant "every waiter";
 * - a huge timeout waits (it wrapped round to a tiny one, at once);
 * - a child spawned suspended whose parent ends before resume() never runs:
 *   it used to be started, half set up;
 * - from the review before 2027.1: the last page below 2^47 cannot be mapped
 *   (a system call at its end came back to no address: a panic); an ELF file
 *   that asks for terabytes is refused at once (the machine stood still); its
 *   headers may change while it is loaded (that read the kernel's memory:
 *   needs two processors to show); a stack page without rights is not
 *   replaced; no exit notice is lost when many processes end at once; timers
 *   of processes that ended are free again; ordinary users' watches leave
 *   room for root's; one user has at most 256 processes;
 * - with UMIP on (the CPU has it), sidt in a program is a fault.
 * Run with `wait` from launch.list (as root: it reads the kernel log).
 */

#include <rat/abi.h>

#include "rat.h"
#include "fs.h"

#define SELF "/apps/tests/bin/hardtest"
#define IMAGE_MAX (256 * 1024)
#define MSG_LATE 0x4C41                 /* the helper thread's message */
#define MSG_PID 0x5049                  /* the middle process: its child's pid */
#define MSG_RAN 0x5241                  /* the suspended child ran (it must not) */

static uint8_t image[IMAGE_MAX];
static uint64_t image_size;
static int failures;

static void check(int ok, const char *what)
{
    rat_printf("hardtest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static int read_self(void)
{
    struct fs_stat st;
    int64_t h = fs_open(SELF, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.size > IMAGE_MAX)
        return 1;
    while (image_size < st.size) {
        int64_t got = fs_read((uint32_t)h, image_size, image + image_size, st.size - image_size);
        if (got <= 0)
            break;
        image_size += (uint64_t)got;
    }
    fs_close((uint32_t)h);
    return image_size != st.size;
}

static uint64_t parse(const char *s)
{
    uint64_t v = 0;
    for (; *s >= '0' && *s <= '9'; s++)
        v = v * 10 + (uint64_t)(*s - '0');
    return v;
}

/* hardtest <mode> [<pid>] */
static int64_t spawn_self(const char *mode, uint64_t pid, uint64_t flags)
{
    char args[48] = "hardtest";
    uint64_t len = 9;
    int argc = 2;
    while (*mode)
        args[len++] = *mode++;
    args[len++] = 0;
    if (pid) {
        char digits[24];
        int n = 0;
        do
            digits[n++] = (char)('0' + pid % 10);
        while ((pid /= 10) != 0);
        while (n)
            args[len++] = digits[--n];
        args[len++] = 0;
        argc = 3;
    }
    struct rat_spawn s = {
        .image = (uint64_t)image, .image_size = image_size, .name = (uint64_t)"hardtest",
        .args = (uint64_t)args, .args_size = len, .argc = (uint64_t)argc, .flags = flags,
    };
    return sys_spawn_full(&s);
}

static void send_type(uint64_t to, uint64_t type, uint64_t value)
{
    struct rat_message m = { .type = type };
    memcpy(m.data, &value, sizeof value);
    sys_send(to, &m);
}

static void late_sender(void *arg)
{
    (void)arg;
    sys_sleep(200);
    send_type((uint64_t)sys_getpid(), MSG_LATE, 0);
    sys_thread_exit(0);
}

/* ---- the review before 2027.1 ---- */

#define MSG_COUNT 0x434F                /* a helper's result */
#define USER 1234

struct phdr { uint32_t type, flags; uint64_t offset, vaddr, paddr, filesz, memsz, align; };
static struct phdr *first_load(void)
{
    struct phdr *ph = (struct phdr *)(image + *(uint64_t *)(image + 32));
    while (ph->type != 1)
        ph++;
    return ph;
}

static volatile int flipping, flips;

static void flipper(void *arg)
{
    struct phdr *ph = first_load();
    uint64_t good = ph->offset, bad = 0xFFFF900000000000ull - (uint64_t)image;
    (void)arg;
    while (flipping) {
        __atomic_store_n(&ph->offset, bad, __ATOMIC_SEQ_CST);
        __atomic_store_n(&ph->offset, good, __ATOMIC_SEQ_CST);
        flips++;
    }
    flipping = -1;
    sys_thread_exit(0);
}

static void spawns(void)
{
    struct phdr *ph = first_load();
    uint64_t memsz = ph->memsz;
    int64_t t0 = sys_clock();
    ph->memsz = (uint64_t)1 << 40;
    int64_t r = spawn_self("z", 0, 0);
    ph->memsz = memsz;
    check(r < 0 && sys_clock() - t0 < 200000000,
          "a program asking for 1 TiB is refused, and at once");
    uint16_t *phnum = (uint16_t *)(image + 56), n = *phnum;
    *phnum = 2000;
    r = spawn_self("z", 0, 0);
    *phnum = n;
    check(r < 0, "a program with 2000 program headers is refused");

    int64_t stack = sys_mmap(0, 16384);
    flipping = 1;
    int started = 0, refused = 0;
    if (stack > 0 && sys_thread_create(flipper, (void *)(stack + 16384), 0, 0) > 0) {
        for (int i = 0; i < 400; i++) {
            int64_t pid = spawn_self("q", 0, 0);
            if (pid >= 0) {
                started++;
                sys_wait((uint64_t)pid);
            } else {
                refused++;
            }
        }
        flipping = 0;
        while (flipping == 0)
            sys_sleep(1);
    }
    rat_printf("hardtest: %d started, %d refused, the header changed %d times\n", started, refused, flips);
    check(started + refused == 400 && flips > 0,
          "a program's headers changing while it is loaded: the kernel stands");
}

static void stack_page(void)
{
    volatile char big[128 * 1024];
    big[0] = big[sizeof big - 1] = 1;
    uint64_t page = ((uint64_t)big + 65536) & ~4095ull;
    *(volatile uint32_t *)page = 0x1234;
    struct rat_message m = { 0 };
    int64_t p = syscall4(SYS_VM, RAT_VM_PROTECT, page, 4096, 0);
    int64_t s = sys_send((uint64_t)sys_getpid(), (struct rat_message *)page);
    int64_t q = syscall4(SYS_VM, RAT_VM_PROTECT, page, 4096, RAT_PROT_READ | RAT_PROT_WRITE);
    check(p == 0 && s == RAT_EFAULT && q == 0 && *(volatile uint32_t *)page == 0x1234,
          "a stack page without rights: the kernel does not replace it");
    while (sys_receive_timeout(&m, RAT_RECEIVE_POLL) >= 0)
        ;
}

static int64_t helper_says(void)
{
    struct rat_message m;
    int64_t v = -1;
    while (sys_receive_timeout(&m, 20000) >= 0)
        if (m.type == MSG_COUNT) {
            memcpy(&v, m.data, sizeof v);
            break;
        }
    return v;
}

static void exits_and_watches(void)
{
    struct rat_message m;
    uint64_t pids[40];
    int n = 0, told = 0;
    for (; n < 40; n++) {
        int64_t pid = spawn_self("z", 0, 0);
        if (pid < 0 || sys_watch((uint64_t)pid) < 0)
            break;
        pids[n] = (uint64_t)pid;
    }
    for (int i = 0; i < n; i++)
        sys_kill(pids[i]);
    for (int i = 0; i < n; i++)
        sys_wait(pids[i]);
    uint64_t last = 0;
    int order = 1;
    while (sys_receive_timeout(&m, RAT_RECEIVE_POLL) >= 0)
        if (m.sender == RAT_KERNEL_PID && m.type == RAT_MSG_EXITED) {
            uint64_t pid;
            memcpy(&pid, m.data, sizeof pid);
            order &= pid > last;
            last = pid;
            told++;
        }
    rat_printf("hardtest: %d processes ended, %d notices\n", n, told);
    check(n == 40 && told == 40 && order, "40 processes end while nobody listens: 40 notices, in order");

    int64_t target = spawn_self("z", 0, 0);
    int got = 0;
    uint64_t w[9];
    for (int i = 0; i < 9; i++) {
        w[i] = (uint64_t)spawn_self("w", (uint64_t)target << 32 | (uint64_t)sys_getpid(), 0);
        got += helper_says() == 0;
    }
    check(target > 0 && got == 8 && sys_watch((uint64_t)target) == 0,
          "8 watchers that are not root's; the 9th is refused, root's is not");
    for (int i = 0; i < 9; i++) {
        sys_kill(w[i]);
        sys_wait(w[i]);
    }
    sys_kill((uint64_t)target);
    sys_wait((uint64_t)target);
    while (sys_receive_timeout(&m, RAT_RECEIVE_POLL) >= 0)
        ;
}

static void timers_and_limit(void)
{
    int ran = 0;
    for (int i = 0; i < 260; i++) {
        int64_t pid = spawn_self("t", 0, 0);
        ran += pid > 0 && sys_wait((uint64_t)pid) == 0;
    }
    struct rat_itimer t = { 3600000000ull, 0 }, off = { 0, 0 };
    check(ran == 260 && syscall3(SYS_ITIMER, (uint64_t)&t, 0, 0) == 0,
          "260 processes set a timer and end: there is one for the next");
    syscall3(SYS_ITIMER, (uint64_t)&off, 0, 0);

    int64_t boss = spawn_self("b", (uint64_t)sys_getpid(), 0);
    int64_t made = 0;
    for (int i = 0; i < 5; i++)
        made += helper_says();
    sys_wait((uint64_t)boss);
    rat_printf("hardtest: one user's 6 programs started %ld of 300\n", (long)made);
    check(made >= 200 && made <= 250, "one user has at most 256 processes");
}

/* The helpers. "q": end at once; "z": stay a while; "t": a long timer; "w pid":
   an ordinary user's watch (of the upper half, the lower one is told); "b pid": 5 times "B pid" as an
   ordinary user, each starting 60 "z". */
static int helper(char mode, uint64_t pid)
{
    struct rat_itimer t = { 3600000000ull, 0 };
    struct rat_message m;
    if (mode == 'q')
        return 0;
    if (mode == 't')
        return syscall3(SYS_ITIMER, (uint64_t)&t, 0, 0) == 0 ? 0 : 1;
    if (mode == 'z') {
        sys_sleep(8000);
        return 0;
    }
    if (mode == 'w') {
        sys_setcred(USER, USER);
        send_type(pid & 0xFFFFFFFF, MSG_COUNT, (uint64_t)sys_watch(pid >> 32));
        while (sys_receive(&m) >= 0)
            ;
        return 0;
    }
    if (read_self())
        return 2;
    uint64_t kids[60];
    int n = 0;
    if (mode == 'b') {
        sys_setcred(USER, USER);
        for (int i = 0; i < 5; i++)
            kids[n++] = (uint64_t)spawn_self("B", pid, 0);
        while (n)
            sys_wait(kids[--n]);
        return 0;
    }
    for (int i = 0; i < 60; i++) {
        int64_t k = spawn_self("z", 0, 0);
        if (k > 0)
            kids[n++] = (uint64_t)k;
    }
    uint64_t made = (uint64_t)n;
    sys_sleep(1500);                    /* till the others have tried too */
    while (n) {
        sys_kill(kids[--n]);
        sys_wait(kids[n]);
    }
    send_type(pid, MSG_COUNT, made);
    return 0;
}

static char log[8193];

static void read_log(void)
{
    struct rat_klog_read r = { .offset = ~(uint64_t)0, .buffer = (uint64_t)log, .length = 1 };
    sys_klog_read(&r);
    uint64_t end = r.next_offset, got = 0;
    uint64_t pos = 0;                   /* the start of the log: the boot lines */
    while (pos < end && got < 8192) {
        r = (struct rat_klog_read){ .offset = pos, .buffer = (uint64_t)(log + got),
                                    .length = 8192 - got < RAT_KLOG_READ_MAX ? 8192 - got
                                                                             : RAT_KLOG_READ_MAX };
        int64_t n = sys_klog_read(&r);
        if (n <= 0)
            break;
        got += (uint64_t)n;
        pos = r.next_offset;
    }
    log[got] = 0;
}

static const char *find_text(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++)
        if (!memcmp(hay, needle, n))
            return hay;
    return 0;
}

static uint64_t free_kib(void)
{
    struct rat_procstat st = { .buffer = 0, .max = 0 };
    return sys_procstat(&st) < 0 ? 0 : st.mem_free_kib;
}

/* Each mapping comes at a new address. The page tables left behind were kept
   until the program ended: 4 KiB for every 2 MiB, so 8 KiB each time here. */
static void map_and_unmap(void)
{
    const uint64_t size = 4 << 20;
    int bad = 0;
    uint64_t before = free_kib();
    for (int i = 0; i < 600; i++) {
        int64_t at;
        if (i % 2) {
            struct rat_shm shm;
            bad += sys_shm_create(size, &shm) < 0;
            at = (int64_t)shm.address;
        } else {
            at = sys_mmap(0, size);
            bad += at <= 0;
        }
        if (bad)
            break;
        *(volatile char *)(at + size - 1) = 1;
        bad += (i % 2 ? sys_shm_unmap((uint64_t)at) : sys_munmap((uint64_t)at, size)) < 0;
    }
    uint64_t after = free_kib();
    rat_printf("hardtest: 600 times 4 MiB mapped and unmapped: %lu KiB free before, %lu after\n",
               (unsigned long)before, (unsigned long)after);
    check(!bad && before && after + 2048 > before, "memory mapped and unmapped leaves no page tables behind");
}

int main(int argc, char **argv)
{
    if (argc >= 3 && argv[1][0] == 'g') {   /* the suspended child: tell, if it ever runs */
        send_type(parse(argv[2]), MSG_RAN, (uint64_t)sys_getpid());
        return 0;
    }
    if (argc >= 3 && argv[1][0] == 'm') {   /* the middle: a suspended child, then end */
        if (read_self())
            return 2;
        int64_t g = spawn_self("g", parse(argv[2]), RAT_SPAWN_SUSPENDED);
        send_type(parse(argv[2]), MSG_PID, (uint64_t)g);
        return g < 0 ? 3 : 0;               /* ...without resume() */
    }
    if (argc >= 2 && argv[1][0] == 's') {   /* sidt: a fault under UMIP */
        struct { uint16_t limit; uint64_t base; } __attribute__((packed)) idt;
        __asm__ volatile("sidt %0" : "=m"(idt));
        return 0;
    }

    if (argc >= 2 && argv[1][0] != 's')
        return helper(argv[1][0], argc >= 3 ? parse(argv[2]) : 0);

    if (read_self()) {
        rat_printf("hardtest: FAIL cannot read %s\n", SELF);
        return 1;
    }

    int64_t page = sys_mmap(0, 4096);
    check(page > 0 && sys_mprotect((uint64_t)page, 4096, 0) == RAT_EINVAL &&
              sys_mprotect((uint64_t)page, 4096, RAT_PROT_READ) == 0,
          "mprotect with no rights (prot 0) is refused: RAT_EINVAL");

    check(sys_futex_wake((volatile uint32_t *)0, 1) == RAT_EINVAL,
          "futex_wake(0) is refused: RAT_EINVAL");

    /* 2^64 / 100 + 1 ms: times the 100 Hz clock it wrapped round to 84,
       one tick: the call timed out at once. */
    int64_t stack = sys_mmap(0, 16384);
    int64_t t0 = sys_clock();
    int64_t tid = stack > 0 ? sys_thread_create(late_sender, (void *)(stack + 16384), 0, 0) : -1;
    struct rat_message m = { 0 };
    int64_t r = tid > 0 ? sys_receive_timeout(&m, 184467440737095517ull) : -1;
    uint64_t waited = (uint64_t)(sys_clock() - t0) / 1000000;
    rat_printf("hardtest: a huge timeout: receive gave %ld after %lu ms\n", (long)r, (unsigned long)waited);
    check(r >= 0 && m.type == MSG_LATE, "a huge timeout waits for the message (it timed out at once)");

    int64_t mid = spawn_self("m", (uint64_t)sys_getpid(), 0);
    int64_t child = -1;
    for (int i = 0; mid >= 0 && i < 50 && child < 0; i++)
        if (sys_receive_timeout(&m, 100) >= 0 && m.type == MSG_PID)
            memcpy(&child, m.data, sizeof child);
    if (mid >= 0)
        sys_wait((uint64_t)mid);
    int ran = 0;
    while (sys_receive_timeout(&m, 500) >= 0)
        ran |= m.type == MSG_RAN;
    check(child > 0 && !ran && sys_kill((uint64_t)child) == RAT_ENOPROC,
          "a suspended child whose parent ended never runs, and is gone");

    read_log();
    const char *line = find_text(log, "CPU protections: ");
    int umip = line && find_text(line, "UMIP on") && find_text(line, "UMIP on") < find_text(line, "\n");
    int64_t s = spawn_self("s", 0, 0);
    int64_t code = s >= 0 ? sys_wait((uint64_t)s) : -1;
    if (!line)
        check(0, "the kernel says which CPU protections it turned on");
    else if (umip)
        check(code == 128 + 13, "UMIP on: sidt in a program is a fault (exit 141)");
    else
        rat_printf("hardtest: SKIP UMIP not offered by this CPU (sidt exited %ld)\n", (long)code);

    check(sys_mmap(0x7FFFFFFFF000ull, 4096) < 0 &&
              syscall4(SYS_VM, RAT_VM_RESERVE, 0x7FFFFFFFF000ull, 4096, RAT_PROT_READ) < 0,
          "the last page below 2^47 cannot be mapped");
    stack_page();
    spawns();
    exits_and_watches();
    timers_and_limit();
    map_and_unmap();

    if (!failures)
        rat_printf("hardtest: all passed\n");
    return failures ? 1 : 0;
}
