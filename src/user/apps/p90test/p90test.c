/*
 * p90test - POSIX.1-1990 (IEEE 1003.1) conformance checks, growing step
 * by step with the POSIX.1-1990 phase (docs/posix.md).
 *
 * P1, the small gaps:
 *   - the <unistd.h> announcements and sysconf's answers for them;
 *   - creat, getgroups, ctermid, ttyname, /dev/tty (in a child that has
 *     a pseudo-terminal as its controlling terminal);
 *   - pathconf and fpathconf: RatFS's limits at /, a pipe's PIPE_BUF;
 *   - line speeds, tcdrain, tcflow, tcflush, tcsendbreak on a pty;
 *   - sigsetjmp and siglongjmp: the mask saved or not, val 0, out of a
 *     signal handler, locals kept.
 *
 * P2, fork (copy-on-write):
 *   - 0 in the child, its pid in the parent, getppid, the exit status;
 *   - memory: the child sees what the parent had, and neither sees the
 *     other's writes afterwards (globals, the stack, a big heap block),
 *     whichever side writes first;
 *   - the kernel writing into a shared page: read() into the child's
 *     stack, a service's reply (stat) into it;
 *   - descriptors: a pipe made before fork, a file written by both;
 *   - signal handlers and the blocked set are inherited, pending signals
 *     are not; only the calling thread goes on in the child;
 *   - pthread_atfork's handlers run, in POSIX's order;
 *   - 30 forks of a process that writes 256 KiB: no memory lost.
 *
 * P3, shared open file descriptions:
 *   - parent and child move one offset (write, lseek) and share the
 *     flags (O_APPEND);
 *   - a close on one side leaves the other's descriptor working, also
 *     while the other is still using it;
 *   - 40 children ending (exit, _exit) give their references back: the
 *     table does not fill up;
 *   - a child's own file, shared with a grandchild.
 *
 * P4, exec (the program runs itself with --exec=<mode> and says from
 * inside, by its exit status, what it found):
 *   - the same pid, the arguments and environment, the exit status;
 *   - an open file stays open and its offset stays shared with the
 *     parent; close-on-exec descriptors are gone, and a pipe end closed
 *     that way lets the reader see the end of file;
 *   - caught signals back to their defaults, ignored ones still ignored,
 *     the blocked set kept;
 *   - a process with two threads; a #! script;
 *   - a failed exec leaves the caller as it was (ENOENT, ENOEXEC);
 *   - execvp along PATH, EACCES before ENOENT, a script without #! run by
 *     the shell; execl, execle, execlp.
 *
 * P5, record locks (fcntl; a child checks, since a process's own locks
 * are never in its way):
 *   - F_GETLK names the lock in the way, its owner and range; F_SETLK
 *     refuses with EAGAIN; ranges are half-open; read locks share;
 *   - unlocking the middle splits a lock, neighbours of one kind merge,
 *     a lock over one's own replaces it, l_len 0 reaches the end of file;
 *   - closing any descriptor for the file releases them, so does ending;
 *     a forked child has none; exec keeps them (and its close still
 *     releases them);
 *   - F_SETLKW waits for an unlock, says EDEADLK when the other waits for
 *     us, EINTR when a signal comes;
 *   - EINVAL and EBADF for what makes no sense.
 *
 * P6, FIFOs (named pipes):
 *   - mkfifo makes one (S_IFIFO, the umask applied), EEXIST over a name;
 *   - a reader and a writer meet, whichever opens first waits for the
 *     other; the end of file when the writer closes; EPIPE when the
 *     reader has gone;
 *   - O_NONBLOCK: a reader opens at once, a writer with no reader gets
 *     ENXIO; O_RDWR is refused (EINVAL); a signal ends a waiting open;
 *   - a shell writing into one (`echo > fifo`, through exec);
 *   - on an ext2 volume too; unlink removes it.
 *
 * P7, real, effective and saved IDs (a copy of this program, made
 * set-user-ID root in /tmp, is run by a child that became user 1000):
 *   - setuid as root sets all three for good; seteuid as root comes back
 *     through the saved ID;
 *   - exec and posix_spawn of a set-user-ID root file: real 1000,
 *     effective and saved 0; seteuid moves between them; setgid's file
 *     gives its group;
 *   - no set-ID from another volume (/mnt/fresh), none without the x
 *     bit (EACCES), and chown takes the bits away.
 *   - cuserid (added later) names the effective user, cut to fit
 *     L_cuserid in a caller's buffer.
 *   - gethostid (XSI; added later): /etc/machine-id's first 8 hex digits,
 *     a file init writes once, 0444, root's.
 *
 * P8, data interchange (section 10):
 *   - cpio -o writes the odc format (magic 070707, the TRAILER!!! entry);
 *     cpio -it lists it; cpio -id makes the files again: contents, modes,
 *     a directory, a symbolic link, a FIFO; -u replaces a changed file;
 *   - a name with ".." in it is refused;
 *   - tar writes ustar headers: magic "ustar" and version "00", the
 *     checksum as section 10.1.1 defines it;
 *   - every function of sections 3 to 9 is there (the program would not
 *     link otherwise), and the constants of <limits.h>, <tar.h>, <cpio.h>.
 *
 * The kernel review (2026-12-24):
 *   - sigwait into a buffer another thread unmaps meanwhile: EFAULT, not
 *     a kernel panic, and the signal stays pending;
 *   - a set-user-ID program exec'd straight through the kernel with a
 *     forged RAT_DROP believes none of it (issetugid says it was set-ID);
 *   - the grant is for the whole file: an image one byte short runs
 *     without the set-ID.
 *
 * Run with `wait` from launch.list: one "p90test: PASS/FAIL" line per
 * check lands in the kernel log.
 */

#include <cpio.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <locale.h>
#include <pwd.h>
#include <tar.h>
#include <utime.h>
#include <sys/times.h>
#include <sys/utsname.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <pty.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/termios.h>
#include <sys/wait.h>
#include <unistd.h>
#include <sys/mman.h>

#include "rat.h"
#include <rat/setid.h>
#include "review.h"

/* cuserid is POSIX.1-1990's, gone from later editions: newlib declares
   it only for _GNU_SOURCE or an old _XOPEN_SOURCE. */
#ifndef L_cuserid
#define L_cuserid 9
#endif
char *cuserid(char *s);
long gethostid(void);                   /* XSI: newlib declares it for __XSI_VISIBLE */

#define SELF "/apps/tests/bin/p90test"
#define TMP  "/tmp/p90test.txt"

static int failures;

void check(int ok, const char *what)
{
    printf("p90test: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("p90test:   (errno %d)\n", errno);
        failures++;
    }
}

/* ---- the announcements -------------------------------------------------- */

static void announcements(void)
{
#if defined(_POSIX_VERSION) && _POSIX_VERSION >= 199009L
    check(sysconf(_SC_VERSION) == _POSIX_VERSION, "_POSIX_VERSION and sysconf(_SC_VERSION) agree");
#else
    check(0, "<unistd.h> defines _POSIX_VERSION");
#endif
#if defined(_POSIX_JOB_CONTROL) && defined(_POSIX_VDISABLE) && defined(_POSIX_NO_TRUNC) \
    && defined(_POSIX_CHOWN_RESTRICTED)
    check(sysconf(_SC_JOB_CONTROL) == 1, "job control announced, and sysconf says so");
#else
    check(0, "<unistd.h> announces job control, VDISABLE, NO_TRUNC, CHOWN_RESTRICTED");
#endif
    /* The minimums of POSIX.1-1990, 2.9.2 (the _POSIX_* values). */
    check(sysconf(_SC_ARG_MAX) >= 4096 && sysconf(_SC_CHILD_MAX) >= 6 && sysconf(_SC_OPEN_MAX) >= 16
          && sysconf(_SC_NGROUPS_MAX) >= 0 && sysconf(_SC_STREAM_MAX) >= 8
          && sysconf(_SC_TZNAME_MAX) >= 3 && sysconf(_SC_CLK_TCK) > 0,
          "sysconf meets the POSIX.1-1990 minimums");
#ifdef _POSIX_SAVED_IDS
    check(sysconf(_SC_SAVED_IDS) == 1, "saved IDs announced, and sysconf says so");
#else
    check(0, "<unistd.h> announces _POSIX_SAVED_IDS");
#endif
    check(sysconf(-1) == -1 && errno == EINVAL, "sysconf of an unknown name: EINVAL");
}

/* ---- files -------------------------------------------------------------- */

static void files(void)
{
    int fd = creat(TMP, 0644);
    check(fd >= 0 && write(fd, "hello", 5) == 5, "creat makes a file to write");
    check(fd >= 0 && read(fd, (char[4]){ 0 }, 1) == -1 && errno == EBADF, "... opened write-only");
    close(fd);
    fd = creat(TMP, 0644);
    struct stat st;
    check(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == 0, "creat on a file empties it");
    close(fd);

    gid_t list[4];
    check(getgroups(4, list) == 0 && getgroups(0, NULL) == 0, "getgroups: no supplementary groups");
    check(getgroups(-1, list) == -1 && errno == EINVAL, "getgroups(-1): EINVAL");

    long name = pathconf("/", _PC_NAME_MAX), path = pathconf("/", _PC_PATH_MAX);
    check(name == 123 && path >= 255, "pathconf at / (RatFS): NAME_MAX 123, PATH_MAX");
    check(pathconf(TMP, _PC_LINK_MAX) == 1 && pathconf("/", _PC_NO_TRUNC) == 1
          && pathconf("/", _PC_CHOWN_RESTRICTED) == 1, "... LINK_MAX 1, NO_TRUNC, CHOWN_RESTRICTED");
    check(pathconf("/no/such/file", _PC_NAME_MAX) == -1 && errno == ENOENT, "pathconf of a missing file: ENOENT");
    check(pathconf("/", 9999) == -1 && errno == EINVAL, "pathconf of an unknown name: EINVAL");
    struct stat data;
    if (stat("/mnt/data", &data) == 0)
        check(pathconf("/mnt/data", _PC_NAME_MAX) == 255 && pathconf("/mnt/data", _PC_LINK_MAX) > 1,
              "pathconf on the ext2 volume: NAME_MAX 255, hard links");

    int p[2];
    check(pipe(p) == 0 && fpathconf(p[1], _PC_PIPE_BUF) >= 512, "fpathconf of a pipe: PIPE_BUF");
    close(p[0]);
    close(p[1]);
    fd = open(TMP, O_RDONLY);
    check(fd >= 0 && fpathconf(fd, _PC_NAME_MAX) == 123, "fpathconf of a RatFS file: NAME_MAX 123");
    close(fd);
    check(fpathconf(-1, _PC_NAME_MAX) == -1 && errno == EBADF, "fpathconf(-1): EBADF");
    unlink(TMP);
}

/* ---- terminals ---------------------------------------------------------- */

static void terminals(void)
{
    char buf[L_ctermid], *n = ctermid(buf);
    check(n == buf && strcmp(buf, "/dev/tty") == 0 && strcmp(ctermid(NULL), "/dev/tty") == 0,
          "ctermid: /dev/tty");

    int fd = open(SELF, O_RDONLY);
    check(fd >= 0 && ttyname(fd) == NULL && errno == ENOTTY, "ttyname of a file: NULL, ENOTTY");
    close(fd);
    /* At boot we have no controlling terminal; from a Terminal we do. */
    fd = open("/dev/tty", O_RDWR);
    check(fd >= 0 ? isatty(fd) : errno == ENXIO, "/dev/tty without one: ENXIO (with one: a tty)");
    if (fd >= 0)
        close(fd);

    int m, s;
    if (openpty(&m, &s, NULL, NULL, NULL) != 0) {
        check(0, "openpty");
        return;
    }
    struct termios t;
    check(tcgetattr(s, &t) == 0 && cfgetospeed(&t) == B38400 && cfgetispeed(&t) == B38400,
          "a new pty: 38400 baud");
    check(cfsetospeed(&t, B9600) == 0 && cfsetispeed(&t, 0) == 0 && tcsetattr(s, TCSANOW, &t) == 0,
          "cfsetospeed B9600, cfsetispeed 0 (the same), tcsetattr");
    struct termios u;
    check(tcgetattr(s, &u) == 0 && cfgetospeed(&u) == B9600 && cfgetispeed(&u) == B9600
          && (u.c_cflag & CSIZE) == CS8, "... the speed comes back, CS8 kept");
    check(cfsetospeed(&t, 12345) == -1 && errno == EINVAL, "an unknown speed: EINVAL");
    check(tcdrain(s) == 0 && tcsendbreak(s, 0) == 0 && tcflow(s, TCOOFF) == 0 && tcflow(s, TCOON) == 0,
          "tcdrain, tcsendbreak, tcflow");
    check(tcflow(s, 99) == -1 && errno == EINVAL && tcflush(s, 99) == -1 && errno == EINVAL,
          "tcflow, tcflush: unknown actions are EINVAL");
    write(m, "typed\n", 6);
    usleep(20000);
    int fl = fcntl(s, F_GETFL);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    char c;
    check(tcflush(s, TCIFLUSH) == 0 && read(s, &c, 1) == -1 && errno == EAGAIN,
          "tcflush(TCIFLUSH) drops what was typed");
    fcntl(s, F_SETFL, fl);
    check(tcdrain(m + s + 100) == -1 && errno == EBADF, "tcdrain of no descriptor: EBADF");
    fd = open(SELF, O_RDONLY);
    check(fd >= 0 && tcflush(fd, TCIFLUSH) == -1 && errno == ENOTTY, "tcflush of a file: ENOTTY");
    close(fd);
    check(ttyname(s) == NULL, "ttyname of a pty that is not ours to control: NULL");

    /* A child in its own session takes the pty: ttyname and /dev/tty. */
    fcntl(m, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, s, 0);
    posix_spawn_file_actions_adddup2(&fa, s, 1);
    posix_spawn_file_actions_adddup2(&fa, s, 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    char *args[] = { "p90test", "ctty", NULL };
    pid_t pid;
    int err = posix_spawn(&pid, SELF, &fa, &at, args, NULL);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(s);
    char out[128] = "";
    size_t got = 0;
    for (int i = 0; !err && i < 300 && !strstr(out, "via-dev-tty"); i++) {
        ssize_t r = read(m, out + got, sizeof out - 1 - got);
        if (r > 0)
            out[got += (size_t)r] = 0;
        else
            usleep(10000);              /* 3 s at most */
    }
    int st = -1;
    if (!err)
        waitpid(pid, &st, 0);
    check(!err && WIFEXITED(st) && WEXITSTATUS(st) == 0, "a session leader on a pty: ttyname is /dev/tty");
    check(strstr(out, "via-dev-tty") != NULL, "... and what it writes to /dev/tty reaches the terminal");
    close(m);
}

/* "p90test ctty": take the terminal, then name and open it. */
static int ctty_child(void)
{
    if (ioctl(0, TIOCSCTTY, 0) != 0)
        return 1;
    const char *n = ttyname(0);
    if (!n || strcmp(n, "/dev/tty") != 0)
        return 2;
    int fd = open("/dev/tty", O_RDWR);
    if (fd < 0 || !isatty(fd))
        return 3;
    if (write(fd, "via-dev-tty\n", 12) != 12)
        return 4;
    return strcmp(ttyname(fd) ? ttyname(fd) : "", "/dev/tty") == 0 ? 0 : 5;
}

/* ---- sigsetjmp, siglongjmp ---------------------------------------------- */

static sigjmp_buf env;
static volatile sig_atomic_t in_handler;

static void jump_out(int sig)
{
    (void)sig;
    in_handler = 1;
    siglongjmp(env, 7);
}

static int blocked(int sig)
{
    sigset_t now;
    sigprocmask(SIG_BLOCK, NULL, &now);
    return sigismember(&now, sig);
}

static void block(int sig, int how)
{
    sigset_t one;
    sigemptyset(&one);
    sigaddset(&one, sig);
    sigprocmask(how, &one, NULL);
}

static void jumps(void)
{
    /* The mask saved: a signal blocked after sigsetjmp is unblocked again. */
    volatile int round = 0;
    int r = sigsetjmp(env, 1);
    if (r == 0) {
        round = 1;
        block(SIGUSR1, SIG_BLOCK);
        siglongjmp(env, 5);
    }
    check(r == 5 && round == 1, "siglongjmp comes back to sigsetjmp with its value, locals kept");
    check(!blocked(SIGUSR1), "savemask 1: the mask is put back");
    block(SIGUSR1, SIG_UNBLOCK);

    /* Not saved: the mask stays as it is at the jump. */
    r = sigsetjmp(env, 0);
    if (r == 0) {
        block(SIGUSR2, SIG_BLOCK);
        siglongjmp(env, 0);
    }
    check(r == 1, "siglongjmp with 0 makes sigsetjmp return 1");
    check(blocked(SIGUSR2), "savemask 0: the mask is left as it is");
    block(SIGUSR2, SIG_UNBLOCK);

    /* Out of a handler, the classic use: the handler's signal is blocked
       while it runs; jumping out with the mask saved unblocks it. */
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_handler = jump_out;
    sigaction(SIGUSR1, &a, NULL);
    r = sigsetjmp(env, 1);
    if (r == 0) {
        raise(SIGUSR1);
        check(0, "the handler jumped out");
    }
    check(r == 7 && in_handler, "siglongjmp out of a signal handler");
    check(!blocked(SIGUSR1), "... and the handler's signal is not blocked any more");
    in_handler = 0;
    r = sigsetjmp(env, 1);
    if (r == 0)
        raise(SIGUSR1);
    check(r == 7 && in_handler, "... so the next one is caught too");
    a.sa_handler = SIG_DFL;
    sigaction(SIGUSR1, &a, NULL);
}

/* ---- fork --------------------------------------------------------------- */

static int shared_global = 1;

/* fork, run fn in the child (its result is the exit code), wait: the
   child's exit code, or -1 if it did not exit normally. */
static int in_child(int (*fn)(void))
{
    pid_t pid = fork();
    if (pid == 0)
        _exit(fn());
    if (pid < 0)
        return -1;
    int st;
    if (waitpid(pid, &st, 0) != pid || !WIFEXITED(st))
        return -1;
    return WEXITSTATUS(st);
}

static int child_global(void)
{
    if (shared_global != 5)
        return 1;
    shared_global = 6;
    return 0;
}

static unsigned char *big;
#define BIG (256 * 1024)

static int child_big(void)
{
    for (int i = 0; i < BIG; i++)
        if (big[i] != (unsigned char)i)
            return 1;
    memset(big, 0xEE, BIG);
    return 0;
}

static int child_read_stat(void)
{
    struct stat st;                     /* on the shared stack: the replies */
    char buf[64];                       /* land in copy-on-write pages */
    memset(&st, 0, sizeof st);
    if (stat(SELF, &st) != 0 || st.st_size <= 0)
        return 1;
    int fd = open(SELF, O_RDONLY);
    if (fd < 0 || read(fd, buf, 4) != 4 || memcmp(buf, "\177ELF", 4) != 0)
        return 2;
    close(fd);
    return 0;
}

static volatile sig_atomic_t usr1_hits;
static void on_usr1(int sig)
{
    (void)sig;
    usr1_hits++;
}

static int child_signals(void)
{
    if (usr1_hits != 0)
        return 1;                       /* the parent's count before the fork */
    raise(SIGUSR1);                     /* the inherited handler runs here */
    if (usr1_hits != 1)
        return 2;
    sigset_t now, pending;
    sigprocmask(SIG_BLOCK, NULL, &now);
    sigpending(&pending);
    if (!sigismember(&now, SIGUSR2))
        return 3;                       /* the blocked set came along */
    return sigismember(&pending, SIGUSR2) ? 4 : 0;   /* pending did not */
}

static void *sleeper_thread(void *arg)
{
    (void)arg;
    for (;;)
        sleep(1);
    return NULL;
}

static int child_threads(void)
{
    return 42;                          /* the only thread: it can just exit */
}

/* pthread_atfork: prepare (reverse order), then parent or child. */
static char atfork_log[8];
static void atfork_add(char c)
{
    size_t n = strlen(atfork_log);
    if (n < sizeof atfork_log - 1)
        atfork_log[n] = c;
}
static void prep1(void) { atfork_add('1'); }
static void prep2(void) { atfork_add('2'); }
static void in_parent(void) { atfork_add('P'); }
static void in_kid(void) { atfork_add('C'); }

static int child_atfork(void)
{
    return strcmp(atfork_log, "21C") == 0 ? 0 : 1;
}

static long mem_free_kib(void)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[80];
    long kib = -1;
    while (f && fgets(line, sizeof line, f))
        if (sscanf(line, "MemFree: %ld", &kib) == 1)
            break;
    if (f)
        fclose(f);
    return kib;
}

static int child_writes_big(void)
{
    memset(big, 0x55, BIG);
    return 0;
}

static void forks(void)
{
    pid_t parent = getpid();
    int p[2];
    pipe(p);
    pid_t pid = fork();
    if (pid == 0) {
        char msg[32];
        int n = snprintf(msg, sizeof msg, "%d %d", (int)getpid(), (int)getppid());
        write(p[1], msg, (size_t)n);
        _exit(getppid() == parent ? 7 : 8);
    }
    close(p[1]);
    check(pid > 0 && pid != parent, "fork gives the parent the child's pid");
    char msg[32] = "";
    ssize_t n = read(p[0], msg, sizeof msg - 1);
    close(p[0]);
    int cpid = 0, cppid = 0;
    if (n > 0)
        sscanf(msg, "%d %d", &cpid, &cppid);
    check(cpid == pid && cppid == parent, "... the child knows its pid and its parent (a pipe made before fork)");
    int st = 0;
    check(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 7,
          "... and the parent collects its exit status");

    shared_global = 5;
    check(in_child(child_global) == 0 && shared_global == 5,
          "a global: the child sees the parent's value, its write stays its own");

    big = malloc(BIG);
    for (int i = 0; i < BIG && big; i++)
        big[i] = (unsigned char)i;
    check(big && in_child(child_big) == 0 && big[1000] == (unsigned char)1000 && big[BIG - 1] == (unsigned char)(BIG - 1),
          "256 KiB of heap: copied for the child as it writes, the parent's untouched");

    /* The parent writes first; the child must still see the old value. */
    int go[2];
    pipe(go);
    volatile int local = 11;
    pid = fork();
    if (pid == 0) {
        char c;
        read(go[0], &c, 1);             /* the parent has written by now */
        _exit(local == 11 && shared_global == 5 ? 0 : 1);
    }
    local = 12;
    shared_global = 9;
    write(go[1], "x", 1);
    close(go[0]);
    close(go[1]);
    check(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0 && local == 12,
          "the parent writes first: the child keeps the old values (stack, global)");
    shared_global = 5;

    check(in_child(child_read_stat) == 0, "the kernel and a service write into the child's shared pages (read, stat)");

    int fd = open(TMP, O_RDWR | O_CREAT | O_TRUNC, 0644);
    pid = fork();
    if (pid == 0)
        _exit(write(fd, "child\n", 6) == 6 ? 0 : 1);
    check(fd >= 0 && pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "a file opened before fork: the child writes to it");
    char text[16] = "";
    lseek(fd, 0, SEEK_SET);
    check(read(fd, text, sizeof text - 1) == 6 && strncmp(text, "child\n", 6) == 0,
          "... and the parent reads what it wrote");
    close(fd);
    unlink(TMP);

    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_handler = on_usr1;
    sigaction(SIGUSR1, &a, NULL);
    block(SIGUSR2, SIG_BLOCK);
    raise(SIGUSR2);                     /* pending in the parent only */
    check(in_child(child_signals) == 0, "handlers and the blocked set are inherited, pending signals are not");
    sigset_t two;
    sigemptyset(&two);
    sigaddset(&two, SIGUSR2);
    sigwaitinfo(&two, NULL);            /* take the pending one */
    block(SIGUSR2, SIG_UNBLOCK);
    a.sa_handler = SIG_DFL;
    sigaction(SIGUSR1, &a, NULL);

    pthread_t th;
    int made = pthread_create(&th, NULL, sleeper_thread, NULL) == 0;
    check(made && in_child(child_threads) == 42, "a process with two threads forks: the child has one");

    pthread_atfork(prep1, NULL, in_kid);
    pthread_atfork(prep2, in_parent, NULL);
    check(in_child(child_atfork) == 0 && strcmp(atfork_log, "21P") == 0,
          "pthread_atfork: prepare in reverse order, then parent / child");

    long before = mem_free_kib();
    int bad = 0;
    for (int i = 0; i < 30; i++)
        bad += in_child(child_writes_big) != 0;
    long after = mem_free_kib();
    check(!bad && big[5] == 5, "30 forks, each writing 256 KiB");
    check(before > 0 && after > before - 2048, "... no memory lost (MemFree within 2 MiB)");
    if (before > 0 && after <= before - 2048)
        printf("p90test:   MemFree %ld kB before, %ld kB after\n", before, after);
    free(big);
}

/* ---- shared descriptions --------------------------------------------- */

static int shared_fd = -1;

static int child_writes_def(void)
{
    return write(shared_fd, "def", 3) == 3 ? 0 : 1;
}

static int child_seeks(void)
{
    return lseek(shared_fd, 1, SEEK_SET) == 1 ? 0 : 1;
}

static int child_appends(void)
{
    int fl = fcntl(shared_fd, F_GETFL);
    return fcntl(shared_fd, F_SETFL, fl | O_APPEND) == 0 ? 0 : 1;
}

static int child_closes(void)
{
    return close(shared_fd) == 0 ? 0 : 1;
}

static int child_nothing(void)
{
    return 0;
}

static int child_exits(void)
{
    exit(0);                            /* stdio closed, then _exit */
}

/* A file of the child's own, written by a grandchild: the child sees the
   offset move. */
static int child_grandchild(void)
{
    int fd = open(TMP ".2", O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0 || write(fd, "ab", 2) != 2)
        return 1;
    pid_t pid = fork();
    if (pid == 0)
        _exit(write(fd, "cd", 2) == 2 ? 0 : 1);
    int st;
    if (pid < 0 || waitpid(pid, &st, 0) != pid || !WIFEXITED(st) || WEXITSTATUS(st))
        return 2;
    if (lseek(fd, 0, SEEK_CUR) != 4)
        return 3;
    close(fd);
    unlink(TMP ".2");
    return 0;
}

/* posix_spawn: SELF in `mode`, with fd's number as its argument. */
static pid_t spawn_self(const char *mode, int fd, const posix_spawnattr_t *at)
{
    char num[16];
    snprintf(num, sizeof num, "%d", fd);
    char *args[] = { "p90test", (char *)mode, num, NULL };
    pid_t pid;
    return posix_spawn(&pid, SELF, NULL, at, args, NULL) ? -1 : pid;
}

static int spawn_status(pid_t pid)
{
    int st;
    return pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static int holds(int fd, const char *want)
{
    char text[32] = "";
    return pread(fd, text, sizeof text - 1, 0) == (ssize_t)strlen(want) && !strcmp(text, want);
}

/* The same through posix_spawn. */
static void spawned_descriptions(void)
{
    int fd = open(TMP ".3", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int ok = write(fd, "ab", 2) == 2 && spawn_status(spawn_self("--exec=write", fd, NULL)) == 42 &&
             spawn_status(spawn_self("--exec=write", fd, NULL)) == 42 && write(fd, "ef", 2) == 2;
    check(ok && holds(fd, "abcdcdef"), "posix_spawn: two children and we write on, one offset");

    /* Another user's program gets a copy: it starts where we are, and
       does not move us. */
    ftruncate(fd, 0);
    lseek(fd, 0, SEEK_SET);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setuser_np(&at, 1000, 100);
    ok = write(fd, "ab", 2) == 2 && spawn_status(spawn_self("--exec=write", fd, &at)) == 42;
    posix_spawnattr_destroy(&at);
    check(ok && holds(fd, "abcd") && lseek(fd, 0, SEEK_CUR) == 2,
          "posix_spawn as another user: the offset is not shared");
    close(fd);

    /* Killed children never give their references back: more of them than
       a table has slots. A descriptor of before must live through it. */
    int keep = open(TMP ".3", O_RDWR | O_TRUNC), pipes[2], bad = 0;
    pipe(pipes);
    for (int i = 0; i < 100 && !bad; i++) {
        int f = open(TMP ".3", O_RDWR);
        pid_t pid = f < 0 ? -1 : spawn_self("--exec=wait", f, NULL);
        int st = 0;
        bad = pid < 0 || kill(pid, SIGKILL) || waitpid(pid, &st, 0) != pid || !WIFSIGNALED(st) || close(f);
        if (bad)
            printf("p90test:   round %d: %s\n", i, strerror(errno));
    }
    check(!bad, "100 files passed to children that are killed: the slots come back");
    char c = 0;
    ok = write(keep, "ab", 2) == 2 && spawn_status(spawn_self("--exec=write", keep, NULL)) == 42 &&
         write(keep, "ef", 2) == 2;
    check(ok && holds(keep, "abcdef") && write(pipes[1], "x", 1) == 1 && read(pipes[0], &c, 1) == 1 && c == 'x',
          "... and an older file and pipe still work");
    close(pipes[0]);
    close(pipes[1]);
    close(keep);
    unlink(TMP ".3");
}

static void descriptions(void)
{
    spawned_descriptions();
    shared_fd = open(TMP, O_RDWR | O_CREAT | O_TRUNC, 0644);
    check(shared_fd >= 0 && write(shared_fd, "abc", 3) == 3 && in_child(child_writes_def) == 0 &&
          write(shared_fd, "ghi", 3) == 3, "parent, child, parent write through one descriptor");
    char text[16] = "";
    check(pread(shared_fd, text, sizeof text - 1, 0) == 9 && strcmp(text, "abcdefghi") == 0,
          "... one offset: abcdefghi, nothing written over");
    check(in_child(child_seeks) == 0 && lseek(shared_fd, 0, SEEK_CUR) == 1,
          "the child's lseek moves the parent's offset");
    lseek(shared_fd, 0, SEEK_END);
    check(in_child(child_appends) == 0 && (fcntl(shared_fd, F_GETFL) & O_APPEND),
          "the flags are shared too (O_APPEND set by the child)");
    fcntl(shared_fd, F_SETFL, fcntl(shared_fd, F_GETFL) & ~O_APPEND);
    check(in_child(child_closes) == 0 && write(shared_fd, "!", 1) == 1,
          "the child closes it: the parent's descriptor still works");

    /* The parent closes while the child still uses it. */
    int go[2];
    pipe(go);
    pid_t pid = fork();
    if (pid == 0) {
        char c;
        read(go[0], &c, 1);
        _exit(pwrite(shared_fd, "Z", 1, 0) == 1 ? 0 : 1);
    }
    close(shared_fd);
    write(go[1], "x", 1);
    int st = 0;
    check(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "the parent closes it: the child's descriptor still works");
    close(go[0]);
    close(go[1]);
    int fd = open(TMP, O_RDONLY);
    char c = 0;
    check(fd >= 0 && read(fd, &c, 1) == 1 && c == 'Z', "... and what the child wrote is there");
    close(fd);

    /* A new description each round, shared with a child that ends, then
       closed: a reference the child kept would keep its slot taken, and
       the 32 would run out. */
    int bad = 0;
    for (int i = 0; i < 40 && !bad; i++) {
        fd = open(TMP, O_RDONLY);
        bad += fd < 0;
        bad += in_child(i % 2 ? child_exits : child_nothing) != 0;
        close(fd);
    }
    check(!bad, "40 children end (exit, _exit): no description slot is lost");
    check(in_child(child_grandchild) == 0, "a child's own file, shared with its child");
    unlink(TMP);
}

/* ---- exec ------------------------------------------------------------- */

/* ---- record locks ----------------------------------------------------- */

static int status_of(pid_t pid);

static int set_lock(int fd, int cmd, short type, long start, long len)
{
    struct flock fl = { .l_type = type, .l_whence = SEEK_SET, .l_start = start, .l_len = len };
    return fcntl(fd, cmd, &fl);
}

/* F_GETLK for a write lock over [start, start + len): the lock in the way
   (l_type F_UNLCK: none). */
static struct flock get_lock(int fd, long start, long len)
{
    struct flock fl = { .l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = start, .l_len = len };
    if (fcntl(fd, F_GETLK, &fl) != 0)
        fl.l_type = -1;
    return fl;
}

static int lock_fd = -1;

/* In a child: is [start, start + len) free for a write lock? 1 free, 0 in
   the way, as an exit status (2: F_GETLK failed). */
static int probe_start, probe_len;
static int child_probe(void)
{
    struct flock fl = get_lock(lock_fd, probe_start, probe_len);
    return fl.l_type == F_UNLCK ? 1 : fl.l_type == F_WRLCK || fl.l_type == F_RDLCK ? 0 : 2;
}

static int is_free(long start, long len)
{
    probe_start = (int)start;
    probe_len = (int)len;
    return in_child(child_probe) == 1;
}

static void on_alarm(int sig)
{
    (void)sig;
}

static void locks(void)
{
    lock_fd = open(TMP, O_RDWR | O_CREAT | O_TRUNC, 0644);
    write(lock_fd, "0123456789", 10);

    check(set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 10) == 0, "F_SETLK: a write lock on bytes 0-9");
    pid_t me = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        struct flock fl = get_lock(lock_fd, 5, 1);
        int ok = fl.l_type == F_WRLCK && fl.l_pid == (short)me && fl.l_start == 0 &&
                 fl.l_len == 10;
        errno = 0;
        ok = ok && set_lock(lock_fd, F_SETLK, F_WRLCK, 5, 1) == -1 &&
             (errno == EAGAIN || errno == EACCES);
        ok = ok && set_lock(lock_fd, F_SETLK, F_RDLCK, 10, 10) == 0;    /* 10-19: no overlap */
        _exit(ok ? 42 : 1);
    }
    check(status_of(pid) == 42,
          "another process: F_GETLK names it (owner, 0-9), F_SETLK says EAGAIN, byte 10 is free");

    set_lock(lock_fd, F_SETLK, F_RDLCK, 0, 10);         /* over our own: replaced */
    pid = fork();
    if (pid == 0) {
        int ok = set_lock(lock_fd, F_SETLK, F_RDLCK, 0, 10) == 0;
        ok = ok && set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 1) == -1;
        _exit(ok ? 42 : 1);
    }
    check(status_of(pid) == 42, "a read lock over our write lock replaces it; read locks share");

    set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 30);
    set_lock(lock_fd, F_SETLK, F_UNLCK, 10, 10);
    check(is_free(10, 10) && !is_free(0, 10) && !is_free(20, 10) && !is_free(9, 1) &&
          !is_free(20, 1), "unlocking the middle splits the lock: 0-9 and 20-29 stay");
    pid = fork();
    if (pid == 0) {
        struct flock fl = get_lock(lock_fd, 25, 1);
        _exit(fl.l_type == F_WRLCK && fl.l_start == 20 && fl.l_len == 10 ? 42 : 1);
    }
    check(status_of(pid) == 42, "... F_GETLK reports the second piece as 20-29");

    set_lock(lock_fd, F_SETLK, F_UNLCK, 0, 0);
    set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 10);
    set_lock(lock_fd, F_SETLK, F_WRLCK, 10, 10);
    pid = fork();
    if (pid == 0) {
        struct flock fl = get_lock(lock_fd, 0, 1);
        _exit(fl.l_type == F_WRLCK && fl.l_start == 0 && fl.l_len == 20 ? 42 : 1);
    }
    check(status_of(pid) == 42, "two write locks that touch (0-9, 10-19) merge into 0-19");

    set_lock(lock_fd, F_SETLK, F_UNLCK, 0, 0);
    check(is_free(0, 10), "l_len 0 unlocks to the end of the file");
    set_lock(lock_fd, F_SETLK, F_WRLCK, 100, 0);
    pid = fork();
    if (pid == 0) {
        struct flock fl = get_lock(lock_fd, 1000000, 1);
        _exit(fl.l_type == F_WRLCK && fl.l_start == 100 && fl.l_len == 0 ? 42 : 1);
    }
    check(status_of(pid) == 42 && is_free(0, 100), "l_len 0 locks to the end, however far");

    /* Closing any descriptor for the file releases all our locks on it. */
    int other = open(TMP, O_RDONLY);
    close(other);
    check(is_free(100, 1), "closing another descriptor for the file releases our locks");

    /* A child's locks go when it ends. */
    pid = fork();
    if (pid == 0)
        _exit(set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 10) == 0 ? 42 : 1);
    int st = status_of(pid);
    check(st == 42 && set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 10) == 0,
          "a child's locks go when it ends");
    set_lock(lock_fd, F_SETLK, F_UNLCK, 0, 0);

    /* F_SETLKW waits until the lock is free. */
    int p[2];
    pipe(p);
    set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 10);
    pid = fork();
    if (pid == 0) {
        close(p[0]);
        int ok = set_lock(lock_fd, F_SETLKW, F_WRLCK, 5, 1) == 0;
        write(p[1], ok ? "g" : "x", 1);
        _exit(0);
    }
    close(p[1]);
    struct pollfd pf = { .fd = p[0], .events = POLLIN };
    int early = poll(&pf, 1, 200);              /* it must still wait */
    set_lock(lock_fd, F_SETLK, F_UNLCK, 0, 10);
    char c = 0;
    read(p[0], &c, 1);
    close(p[0]);
    status_of(pid);
    check(early == 0 && c == 'g', "F_SETLKW waits while the lock is held, then gets it");

    /* EDEADLK: we wait for the child's lock, it then asks for ours. */
    set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 1);
    pipe(p);
    pid = fork();
    if (pid == 0) {
        close(p[0]);
        set_lock(lock_fd, F_SETLK, F_WRLCK, 1, 1);
        write(p[1], "r", 1);
        usleep(200 * 1000);                     /* the parent waits by then */
        errno = 0;
        int r = set_lock(lock_fd, F_SETLKW, F_WRLCK, 0, 1);
        _exit(r == -1 && errno == EDEADLK ? 42 : 1);
    }
    close(p[1]);
    read(p[0], &c, 1);
    close(p[0]);
    int waited = set_lock(lock_fd, F_SETLKW, F_WRLCK, 1, 1);  /* free when it ends */
    check(status_of(pid) == 42 && waited == 0,
          "F_SETLKW: EDEADLK when the owner waits for us; ours is served when it ends");
    set_lock(lock_fd, F_SETLK, F_UNLCK, 0, 0);

    /* EINTR: a signal cuts the wait short. */
    set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 10);
    pid = fork();
    if (pid == 0) {
        struct sigaction a = { .sa_handler = on_alarm };   /* no SA_RESTART */
        sigaction(SIGALRM, &a, NULL);
        alarm(1);
        errno = 0;
        int r = set_lock(lock_fd, F_SETLKW, F_WRLCK, 0, 1);
        _exit(r == -1 && errno == EINTR ? 42 : 1);
    }
    check(status_of(pid) == 42, "F_SETLKW: a signal's handler cuts it short with EINTR");
    set_lock(lock_fd, F_SETLK, F_UNLCK, 0, 0);

    /* exec keeps a process's locks; its close still releases them. */
    int to[2], from[2];
    pipe(to);
    pipe(from);
    pid = fork();
    if (pid == 0) {
        char a1[16], a2[16], a3[16];
        set_lock(lock_fd, F_SETLK, F_WRLCK, 0, 10);
        snprintf(a1, sizeof a1, "%d", lock_fd);
        snprintf(a2, sizeof a2, "%d", to[0]);
        snprintf(a3, sizeof a3, "%d", from[1]);
        execl(SELF, "p90test", "--exec=lockclose", a1, a2, a3, (char *)NULL);
        _exit(99);
    }
    close(to[0]);
    close(from[1]);
    read(from[0], &c, 1);                       /* it runs, after exec */
    struct flock held = get_lock(lock_fd, 0, 1);
    write(to[1], "1", 1);
    read(from[0], &c, 1);                       /* it closed the descriptor */
    int freed = get_lock(lock_fd, 0, 1).l_type == F_UNLCK;
    write(to[1], "2", 1);
    check(status_of(pid) == 42 && held.l_type == F_WRLCK && held.l_pid == (short)pid && freed,
          "exec keeps the locks; the new program's close releases them");
    close(to[1]);
    close(from[0]);

    errno = 0;
    struct flock bad = { .l_type = F_UNLCK, .l_whence = SEEK_SET };
    check(fcntl(lock_fd, F_GETLK, &bad) == -1 && errno == EINVAL, "F_GETLK with F_UNLCK: EINVAL");
    int ro = open(TMP, O_RDONLY);
    errno = 0;
    check(set_lock(ro, F_SETLK, F_WRLCK, 0, 1) == -1 && errno == EBADF,
          "a write lock through a read-only descriptor: EBADF");
    close(ro);
    close(lock_fd);
    unlink(TMP);
}

/* Kernel review fixes (2026-12-24). The canary: a page of our own data a
   forged RAT_DROP aims at (its first int is where the description's
   count would be); the same address in the exec'd copy of ourselves. */
struct canary { int refs; char rest[4092]; };
struct canary p90_canary __attribute__((aligned(4096))) = { 5, { 0 } };

/* The program after exec: argv[1] is --exec=<mode>. 42 means "as it
   should be"; anything else says what was wrong. */
static int exec_child(int argc, char **argv)
{
    const char *mode = argv[1] + strlen("--exec=");
    if (!strcmp(mode, "buffer")) {       /* into a pipe: the printf waits for the exit */
        printf("second\n");
        return write(1, "first\n", 6) == 6 ? 0 : 1;
    }
    if (!strcmp(mode, "status"))
        return 42;
    if (!strcmp(mode, "ids")) {         /* run set-user-ID root by user 1000 */
        int ok = getuid() == 1000 && geteuid() == 0;
        ok = ok && seteuid(1000) == 0 && geteuid() == 1000 && getuid() == 1000;
        ok = ok && seteuid(0) == 0 && geteuid() == 0;   /* the saved ID */
        return ok ? 42 : 1;
    }
    if (!strcmp(mode, "gid"))           /* set-group-ID 50, run by 1000:100 */
        return getgid() == 100 && getegid() == 50 && geteuid() == 1000 ? 42 : 1;
    if (!strcmp(mode, "forged"))        /* set-user-ID root, RAT_DROP forged */
        return geteuid() == 0 && issetugid() && p90_canary.refs == 5 ? 42 : 1;
    if (!strcmp(mode, "plain"))         /* no set-ID honoured */
        return getuid() == 1000 && geteuid() == 1000 ? 42 : 1;
    if (!strcmp(mode, "pid"))           /* argv[2]: the pid fork gave */
        return argc == 3 && atoi(argv[2]) == (int)getpid() ? 42 : 1;
    if (!strcmp(mode, "args")) {
        const char *v = getenv("P90_EXEC");
        return argc == 4 && !strcmp(argv[2], "one two") && !strcmp(argv[3], "") &&
               v && !strcmp(v, "yes") && !getenv("RAT_FDS") ? 42 : 1;
    }
    if (!strcmp(mode, "write")) {       /* argv[2]: a descriptor to write to */
        int fd = atoi(argv[2]);
        return write(fd, "cd", 2) == 2 ? 42 : 1;
    }
    if (!strcmp(mode, "wait")) {        /* until a signal ends us */
        for (;;)
            pause();
    }
    if (!strcmp(mode, "closed"))        /* argv[2]: close-on-exec, so gone */
        return fcntl(atoi(argv[2]), F_GETFD) == -1 && errno == EBADF ? 42 : 1;
    if (!strcmp(mode, "eof")) {         /* argv[2]: a pipe's read end */
        alarm(10);                      /* no end of file: SIGALRM, not a hang */
        char c;
        return read(atoi(argv[2]), &c, 1) == 0 ? 42 : 1;
    }
    if (!strcmp(mode, "signals")) {
        struct sigaction a1, a2;
        sigset_t now;
        sigaction(SIGUSR1, NULL, &a1);
        sigaction(SIGUSR2, NULL, &a2);
        sigprocmask(SIG_BLOCK, NULL, &now);
        return a1.sa_handler == SIG_DFL && a2.sa_handler == SIG_IGN &&
               sigismember(&now, SIGTERM) ? 42 : 1;
    }
    if (!strcmp(mode, "lockclose") && argc == 5) {  /* the file, then the pipes */
        int fd = atoi(argv[2]), in = atoi(argv[3]), out = atoi(argv[4]);
        char c;
        write(out, "a", 1);             /* the parent looks: our lock is there */
        read(in, &c, 1);
        close(fd);                      /* releases it, after exec too */
        write(out, "b", 1);
        read(in, &c, 1);
        return 42;
    }
    if (!strcmp(mode, "script"))        /* #!SELF --exec=script: argv[2] is the script */
        return argc >= 3 && strstr(argv[2], "p90test.sh") ? 42 : 1;
    return 2;
}

static int status_of(pid_t pid)
{
    int st;
    if (pid < 0 || waitpid(pid, &st, 0) != pid)
        return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : 1000 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
}

static void *sleeper(void *arg)
{
    (void)arg;
    for (;;)
        pause();
    return NULL;
}

static void write_file(const char *path, const char *text, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        write(fd, text, strlen(text));
        close(fd);
    }
    chmod(path, mode);
}

static void execs(void)
{
    pid_t pid = fork();
    if (pid == 0) {
        execl(SELF, "p90test", "--exec=status", (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 42, "execl: the new program runs, its exit status reaches the parent");

    pid = fork();
    if (pid == 0) {
        char num[16];
        snprintf(num, sizeof num, "%d", (int)getpid());
        execl(SELF, "p90test", "--exec=pid", num, (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 42, "the same process: getpid() is what fork returned");

    pid = fork();
    if (pid == 0) {
        char *args[] = { "p90test", "--exec=args", "one two", "", NULL };
        char *env[] = { "P90_EXEC=yes", NULL };
        execve(SELF, args, env);
        _exit(99);
    }
    check(status_of(pid) == 42, "execve: the arguments (one with a space, an empty one) and envp");

    /* An open file stays open, its offset shared with us. */
    int fd = open(TMP, O_RDWR | O_CREAT | O_TRUNC, 0644);
    write(fd, "ab", 2);
    pid = fork();
    if (pid == 0) {
        char num[16];
        snprintf(num, sizeof num, "%d", fd);
        execl(SELF, "p90test", "--exec=write", num, (char *)NULL);
        _exit(99);
    }
    int ok = status_of(pid) == 42 && write(fd, "ef", 2) == 2;
    char text[16] = "";
    ok = ok && pread(fd, text, sizeof text - 1, 0) == 6 && !strcmp(text, "abcdef");
    check(ok, "an open descriptor survives exec, its offset still shared with the parent");
    close(fd);

    fd = open(TMP, O_RDONLY);
    pid = fork();
    if (pid == 0) {
        char num[16];
        snprintf(num, sizeof num, "%d", fd);
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        execl(SELF, "p90test", "--exec=closed", num, (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 42, "FD_CLOEXEC: the descriptor is gone in the new program");
    close(fd);

    int p[2];
    pipe(p);
    pid = fork();
    if (pid == 0) {
        char num[16];
        snprintf(num, sizeof num, "%d", p[0]);
        fcntl(p[1], F_SETFD, FD_CLOEXEC);   /* our write end goes at exec */
        execl(SELF, "p90test", "--exec=eof", num, (char *)NULL);
        _exit(99);
    }
    close(p[0]);
    close(p[1]);
    check(status_of(pid) == 42, "a pipe's write end closed by exec: the reader gets end of file");

    pid = fork();
    if (pid == 0) {
        signal(SIGUSR1, on_usr1);
        signal(SIGUSR2, SIG_IGN);
        sigset_t set;
        sigemptyset(&set);
        sigaddset(&set, SIGTERM);
        sigprocmask(SIG_BLOCK, &set, NULL);
        execl(SELF, "p90test", "--exec=signals", (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 42, "signals: caught -> default, ignored stays ignored, mask kept");

    pid = fork();
    if (pid == 0) {
        pthread_t t;
        if (pthread_create(&t, NULL, sleeper, NULL) != 0)
            _exit(98);
        usleep(10000);
        execl(SELF, "p90test", "--exec=status", (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 42, "exec from a process with two threads");

    write_file("/tmp/p90test.sh", "#!" SELF " --exec=script\n", 0755);
    pid = fork();
    if (pid == 0) {
        execl("/tmp/p90test.sh", "p90test.sh", (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 42, "a #! script runs its interpreter, with its path");

    /* A failed exec: we go on. */
    errno = 0;
    check(execl("/tmp/no-such-program", "x", (char *)NULL) == -1 && errno == ENOENT,
          "exec of a missing file: -1, ENOENT, and we go on");
    write_file("/tmp/p90test.dat", "just some text\n", 0755);
    errno = 0;
    check(execl("/tmp/p90test.dat", "x", (char *)NULL) == -1 && errno == ENOEXEC,
          "exec of a file that is no program: -1, ENOEXEC, and we go on");
    write_file("/tmp/p90test.dat", "just some text\n", 0644);
    errno = 0;
    check(execl("/tmp/p90test.dat", "x", (char *)NULL) == -1 && errno == EACCES,
          "exec of a file without x: -1, EACCES");

    /* execvp and execlp: PATH. */
    char *old_path = getenv("PATH") ? strdup(getenv("PATH")) : NULL;
    setenv("PATH", "/no/such/dir::/apps/tests/bin", 1);
    pid = fork();
    if (pid == 0) {
        execlp("p90test", "p90test", "--exec=status", (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 42, "execlp: found along PATH, past a missing directory");

    setenv("PATH", "/tmp", 1);
    errno = 0;
    check(execlp("p90test.dat", "p90test.dat", (char *)NULL) == -1 && errno == EACCES,
          "execvp: a file we may not run says EACCES, not ENOENT");
    setenv("PATH", "/tmp:/no/such/dir", 1);
    errno = 0;
    check(execlp("p90test.dat", "p90test.dat", (char *)NULL) == -1 && errno == EACCES,
          "... also when a later entry says ENOENT");
    errno = 0;
    check(execlp("p90-nothing", "p90-nothing", (char *)NULL) == -1 && errno == ENOENT,
          "execvp: not anywhere on PATH: ENOENT");

    write_file("/tmp/p90test.sh", "exit 7\n", 0755);  /* no #! line */
    pid = fork();
    if (pid == 0) {
        execlp("p90test.sh", "p90test.sh", (char *)NULL);
        _exit(99);
    }
    check(status_of(pid) == 7, "execvp: a script without #! is run by /bin/sh");

    pid = fork();
    if (pid == 0) {
        char *env[] = { "P90_EXEC=yes", NULL };
        execle(SELF, "p90test", "--exec=args", "one two", "", (char *)NULL, env);
        _exit(99);
    }
    check(status_of(pid) == 42, "execle: the arguments, then envp");

    if (old_path)
        setenv("PATH", old_path, 1);
    else
        unsetenv("PATH");
    free(old_path);
    unlink("/tmp/p90test.sh");
    unlink("/tmp/p90test.dat");
    unlink(TMP);
}

/* ---- FIFOs ------------------------------------------------------------- */

#define FIFO      "/tmp/p90test.fifo"
#define EXT2_FIFO "/mnt/fresh/p90test.fifo"

/* A child that opens `path` to write after `delay_ms`, writes `text` and
   ends. */
static pid_t fifo_writer(const char *path, int delay_ms, const char *text)
{
    pid_t pid = fork();
    if (pid == 0) {
        usleep((useconds_t)delay_ms * 1000);
        int fd = open(path, O_WRONLY);
        int ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
        _exit(ok ? 42 : 1);
    }
    return pid;
}

/* Open `path` to read (waiting for a writer), read it to the end. */
static int fifo_slurp(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t got = 0;
    ssize_t n;
    while (got + 1 < size && (n = read(fd, buf + got, size - 1 - got)) > 0)
        got += (size_t)n;
    buf[got] = '\0';
    close(fd);
    return (int)got;
}

static void fifos(void)
{
    unlink(FIFO);
    mode_t old = umask(022);
    int made = mkfifo(FIFO, 0666);
    umask(old);
    struct stat st;
    check(made == 0 && stat(FIFO, &st) == 0 && S_ISFIFO(st.st_mode) &&
          (st.st_mode & 0777) == 0644 && st.st_size == 0,
          "mkfifo makes a FIFO (S_IFIFO, mode 0666 less the umask 022)");
    check(mkfifo(FIFO, 0600) == -1 && errno == EEXIST, "mkfifo over an existing name: EEXIST");

    /* The reader first: it waits for the writer. */
    pid_t pid = fifo_writer(FIFO, 200, "hello through a FIFO");
    char buf[64];
    int n = fifo_slurp(FIFO, buf, sizeof buf);
    check(n == 20 && strcmp(buf, "hello through a FIFO") == 0 && status_of(pid) == 42,
          "a reader waits for the writer, reads its bytes, then the end of file");

    /* The writer first: it waits for the reader. */
    pid = fork();
    if (pid == 0) {
        usleep(200 * 1000);
        char b[16];
        int got = fifo_slurp(FIFO, b, sizeof b);
        _exit(got == 5 && memcmp(b, "early", 5) == 0 ? 42 : 1);
    }
    int fd = open(FIFO, O_WRONLY);
    int wrote = fd >= 0 && write(fd, "early", 5) == 5;
    if (fd >= 0)
        close(fd);
    check(wrote && status_of(pid) == 42, "a writer waits for the reader");

    errno = 0;
    fd = open(FIFO, O_WRONLY | O_NONBLOCK);
    check(fd == -1 && errno == ENXIO, "O_NONBLOCK: a writer with no reader gets ENXIO");
    fd = open(FIFO, O_RDONLY | O_NONBLOCK);
    check(fd >= 0 && read(fd, buf, sizeof buf) == 0 && fstat(fd, &st) == 0 && S_ISFIFO(st.st_mode),
          "O_NONBLOCK: a reader opens at once, reads the end of file, fstat says S_IFIFO");
    if (fd >= 0) {
        /* Now a writer finds a reader and need not wait. */
        int w = open(FIFO, O_WRONLY | O_NONBLOCK);
        int ok = w >= 0 && write(w, "x", 1) == 1 && read(fd, buf, 1) == 1 && buf[0] == 'x';
        close(fd);                      /* the reader goes: */
        void (*was)(int) = signal(SIGPIPE, SIG_IGN);
        errno = 0;
        ok = ok && write(w, "y", 1) == -1 && errno == EPIPE;
        signal(SIGPIPE, was);
        if (w >= 0)
            close(w);
        check(ok, "a writer that found a reader writes to it; with the reader gone, EPIPE");
    } else {
        check(0, "a writer that found a reader writes to it; with the reader gone, EPIPE");
    }
    errno = 0;
    check(open(FIFO, O_RDWR) == -1 && errno == EINVAL, "O_RDWR on a FIFO: EINVAL");

    /* In a child: it has one thread (ours has a sleeper thread since the
       fork checks, which the process's SIGALRM may go to). */
    pid = fork();
    if (pid == 0) {
        struct sigaction a = { .sa_handler = on_alarm };   /* no SA_RESTART */
        sigaction(SIGALRM, &a, NULL);
        alarm(1);
        errno = 0;
        int r = open(FIFO, O_RDONLY);
        _exit(r == -1 && errno == EINTR ? 42 : 1);
    }
    check(status_of(pid) == 42, "a signal ends an open waiting for a writer: EINTR");

    /* A shell writes into it: the end goes through exec. */
    pid_t sh;
    char *sh_argv[] = { "sh", "-c", "echo from the shell > " FIFO, NULL };
    extern char **environ;
    int spawned = posix_spawn(&sh, "/bin/sh", NULL, NULL, sh_argv, environ) == 0;
    n = spawned ? fifo_slurp(FIFO, buf, sizeof buf) : -1;
    check(spawned && n == 15 && strcmp(buf, "from the shell\n") == 0 && status_of(sh) == 0,
          "a shell's `echo > fifo` reaches the reader");

    check(unlink(FIFO) == 0 && stat(FIFO, &st) == -1 && errno == ENOENT, "unlink removes a FIFO");

    unlink(EXT2_FIFO);
    made = mkfifo(EXT2_FIFO, 0600);
    pid = made == 0 ? fifo_writer(EXT2_FIFO, 100, "ext2") : -1;
    n = made == 0 ? fifo_slurp(EXT2_FIFO, buf, sizeof buf) : -1;
    check(made == 0 && stat(EXT2_FIFO, &st) == 0 && S_ISFIFO(st.st_mode) && n == 4 &&
          strcmp(buf, "ext2") == 0 && status_of(pid) == 42 && unlink(EXT2_FIFO) == 0,
          "a FIFO on an ext2 volume (/mnt/fresh): made, met, removed");
}

/* ---- real, effective and saved IDs ------------------------------------- */

#define SETID_PROG  "/tmp/p90id"
#define SETID_OTHER "/mnt/fresh/p90id"

/* Copy this program to `to`, owned by root:gid, with `mode`. */
static int copy_self(const char *to, gid_t gid, mode_t mode)
{
    unlink(to);                         /* (left from an earlier run) */
    int in = open(SELF, O_RDONLY), out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0700);
    char buf[4096];
    ssize_t n;
    int ok = in >= 0 && out >= 0;
    while (ok && (n = read(in, buf, sizeof buf)) > 0)
        ok = write(out, buf, (size_t)n) == n;
    if (in >= 0)
        close(in);
    if (out >= 0)
        close(out);
    return ok && chown(to, 0, gid) == 0 && chmod(to, mode) == 0;
}

/* In a child that becomes user 1000 (group 100): exec `path --exec=mode`,
   or with spawn, posix_spawn it and pass on its status. */
static int run_as_user(const char *path, const char *mode, int spawn)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(100) != 0 || setuid(1000) != 0)
            _exit(2);
        char arg[32];
        snprintf(arg, sizeof arg, "--exec=%s", mode);
        if (spawn) {
            pid_t c;
            char *av[] = { (char *)path, arg, NULL };
            extern char **environ;
            if (posix_spawn(&c, path, NULL, NULL, av, environ) != 0)
                _exit(3);
            _exit(status_of(c));
        }
        execl(path, path, arg, (char *)NULL);
        _exit(errno == EACCES ? 13 : 4);
    }
    return status_of(pid);
}

/* Exec `path` (set-user-ID) as user 1000 straight through the kernel, as
   an attacker would: the image from the set-ID helper (`shorter` bytes
   cut off its end), and the environment as given, RAT_DROP and all. */
static int raw_setid_exec(const char *path, const char *mode, const char *env, uint64_t shorter)
{
    pid_t pid = fork();
    if (pid == 0) {
        if (setgid(100) != 0 || setuid(1000) != 0)
            _exit(2);
        int64_t helper = sys_lookup(SETID_SERVICE);
        struct setid_reply rp;
        if (helper < 0 || sys_call((uint64_t)helper, path, strlen(path), &rp, sizeof rp) <
                              (int64_t)sizeof rp || rp.status < 0)
            _exit(3);
        int64_t image = sys_shm_map(rp.shm);
        if (image < 0)
            _exit(4);
        static char block[512];
        char arg[32];
        snprintf(arg, sizeof arg, "--exec=%s", mode);
        size_t n = 0;
        const char *parts[3] = { path, arg, env };
        for (int i = 0; i < 3; i++) {
            size_t l = strlen(parts[i]) + 1;
            memcpy(block + n, parts[i], l);
            n += l;
        }
        struct rat_exec e = { .image = (uint64_t)image, .image_size = rp.size - shorter,
                              .name = (uint64_t)(uintptr_t)"p90id", .args = (uint64_t)(uintptr_t)block,
                              .args_size = n, .argc = 2, .envc = 1 };
        sys_exec(&e);
        _exit(5);
    }
    return status_of(pid);
}

static void *unmap_then_signal(void *page)
{
    usleep(100000);                     /* the other thread is in sigwait by now */
    munmap(page, 4096);
    kill(getpid(), SIGUSR1);
    return NULL;
}

static void review_fixes(void)
{
    /* sigwait's buffer, unmapped while it waits: EFAULT (not a kernel
       panic), and the signal still pending. In a child: our sleeper
       thread could take a process signal. */
    pid_t pid = fork();
    if (pid == 0) {
        sigset_t set, pend;
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        pthread_sigmask(SIG_BLOCK, &set, NULL);
        void *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        pthread_t th;
        if (page == MAP_FAILED || pthread_create(&th, NULL, unmap_then_signal, page) != 0)
            _exit(2);
        int64_t r = sys_sigwait((uint64_t)RAT_SIGBIT(SIGUSR1), page, ~0ull);
        pthread_join(th, NULL);
        sigpending(&pend);
        _exit(r == RAT_EFAULT && sigismember(&pend, SIGUSR1) ? 42 : 1);
    }
    check(status_of(pid) == 42, "sigwait into a buffer unmapped meanwhile: EFAULT, the signal kept");

    int made = copy_self(SETID_PROG, 0, 04755);
    char env[64];
    snprintf(env, sizeof env, "RAT_DROP=d%lu,0", (unsigned long)(uintptr_t)&p90_canary);
    check(made && raw_setid_exec(SETID_PROG, "forged", env, 0) == 42,
          "a set-user-ID program believes no forged RAT_DROP (issetugid says so)");
    check(made && raw_setid_exec(SETID_PROG, "plain", "P90=1", 1) == 42,
          "an image one byte short of the set-ID file: no set-ID");
    unlink(SETID_PROG);
}

static void ids(void)
{
    pid_t pid = fork();
    if (pid == 0) {                     /* root: setuid sets all three */
        int ok = setuid(1000) == 0 && getuid() == 1000 && geteuid() == 1000;
        errno = 0;
        ok = ok && setuid(0) == -1 && errno == EPERM && seteuid(0) == -1;
        _exit(ok ? 42 : 1);
    }
    check(status_of(pid) == 42, "setuid as root: real, effective and saved, for good (EPERM back)");
    pid = fork();
    if (pid == 0) {                     /* root: seteuid keeps the saved ID */
        int ok = seteuid(1000) == 0 && geteuid() == 1000 && getuid() == 0;
        ok = ok && seteuid(0) == 0 && geteuid() == 0;
        _exit(ok ? 42 : 1);
    }
    check(status_of(pid) == 42, "seteuid as root: effective only, back through the saved ID");
    pid = fork();
    if (pid == 0) {                     /* cuserid names the effective user */
        struct passwd *pw = getpwuid(1000);
        char want[L_cuserid], buf[L_cuserid];
        snprintf(want, sizeof want, "%s", pw ? pw->pw_name : "");
        char full[64];
        snprintf(full, sizeof full, "%s", pw ? pw->pw_name : "");
        int ok = seteuid(1000) == 0;
        char *n = cuserid(buf);
        ok = ok && (pw ? n == buf && strcmp(buf, want) == 0 && strcmp(cuserid(NULL), full) == 0
                       : n == NULL && buf[0] == 0);
        _exit(ok ? 42 : 1);
    }
    check(status_of(pid) == 42, "cuserid: the effective user's name (at most L_cuserid - 1 in a buffer)");

    {                                   /* gethostid from /etc/machine-id */
        struct stat ms;
        char id[64] = "", first[9];
        FILE *f = fopen("/etc/machine-id", "r");
        size_t n = f ? fread(id, 1, sizeof id - 1, f) : 0;
        if (f)
            fclose(f);
        int hex = n == 33 && id[32] == '\n';
        for (int i = 0; hex && i < 32; i++)
            hex = (id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f');
        check(hex && id[12] == '4' && strchr("89ab", id[16]) && stat("/etc/machine-id", &ms) == 0 &&
                  (ms.st_mode & 07777) == 0444 && ms.st_uid == 0,
              "/etc/machine-id: 32 hex digits of a version-4 UUID and a newline, 0444, root's");
        memcpy(first, id, 8);
        first[8] = 0;
        long want = (long)(int32_t)strtoul(first, NULL, 16);
        check(hex && gethostid() == want && gethostid() == want, "gethostid: its first 8 hex digits, the same each time");
    }

    struct stat st;
    int made = copy_self(SETID_PROG, 0, 04755);
    check(made && stat(SETID_PROG, &st) == 0 && (st.st_mode & 07777) == 04755,
          "chmod 4755 keeps the set-user-ID bit (RatFS)");
    check(made && run_as_user(SETID_PROG, "ids", 0) == 42,
          "exec of a set-user-ID root file by user 1000: real 1000, effective and saved 0");
    check(made && run_as_user(SETID_PROG, "ids", 1) == 42,
          "posix_spawn of it: the same");
    check(chmod(SETID_PROG, 04700) == 0 && run_as_user(SETID_PROG, "ids", 0) == 13,
          "without an x bit for the caller: EACCES");
    check(chown(SETID_PROG, 0, 0) == 0 && stat(SETID_PROG, &st) == 0 && !(st.st_mode & 06000),
          "chown takes the set-ID bits away");
    check(chown(SETID_PROG, 0, 50) == 0 && chmod(SETID_PROG, 02755) == 0 &&
          run_as_user(SETID_PROG, "gid", 0) == 42,
          "a set-group-ID file: effective group 50, real 100");
    unlink(SETID_PROG);

    made = copy_self(SETID_OTHER, 0, 04755);
    check(made && run_as_user(SETID_OTHER, "plain", 0) == 42,
          "a set-user-ID file on another volume (/mnt/fresh) runs without it");
    unlink(SETID_OTHER);
}

/* ---- cpio and tar (section 10) ------------------------------------------ */

#define CPIO_DIR "/tmp/p90cpio"

/* The whole of a small file into buf (0-terminated); its length or -1. */
static long slurp(const char *path, char *buf, size_t size)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0)
        return -1;
    long got = 0;
    ssize_t n;
    while ((size_t)got + 1 < size && (n = read(fd, buf + got, size - 1 - (size_t)got)) > 0)
        got += n;
    buf[got] = '\0';
    close(fd);
    return got;
}

static int put_file(const char *path, const char *text, mode_t mode)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    int ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    if (fd >= 0)
        close(fd);
    return ok && chmod(path, mode) == 0;
}

static void interchange(void)
{
    system("rm -r " CPIO_DIR " 2>/dev/null");
    int ok = mkdir(CPIO_DIR, 0755) == 0 && mkdir(CPIO_DIR "/src", 0755) == 0 &&
             mkdir(CPIO_DIR "/dst", 0755) == 0 && mkdir(CPIO_DIR "/src/sub", 0750) == 0 &&
             put_file(CPIO_DIR "/src/a.txt", "alpha\n", 0640) &&
             put_file(CPIO_DIR "/src/sub/b.txt", "beta\n", 0600) &&
             symlink("a.txt", CPIO_DIR "/src/l") == 0 && mkfifo(CPIO_DIR "/src/p", 0620) == 0;
    ok = ok && system("cd " CPIO_DIR "/src && printf '%s\\n' a.txt sub sub/b.txt l p"
                      " | cpio -o > ../a.cpio") == 0;
    static char buf[8192];
    long n = slurp(CPIO_DIR "/a.cpio", buf, sizeof buf);
    check(ok && n > 76 && memcmp(buf, "070707", 6) == 0 &&
          n > 87 && memcmp(buf + n - 11, "TRAILER!!!", 11) == 0,
          "cpio -o writes the odc format: 070707 headers, then TRAILER!!!");
    ok = ok && system("cd " CPIO_DIR " && cpio -it < a.cpio > list.txt") == 0;
    check(ok && slurp(CPIO_DIR "/list.txt", buf, sizeof buf) > 0 &&
          strcmp(buf, "a.txt\nsub\nsub/b.txt\nl\np\n") == 0, "cpio -it lists the names in order");

    ok = ok && system("cd " CPIO_DIR "/dst && cpio -id < ../a.cpio") == 0;
    struct stat st, sub, fifo;
    char target[16] = { 0 };
    check(ok && slurp(CPIO_DIR "/dst/a.txt", buf, sizeof buf) == 6 && !strcmp(buf, "alpha\n") &&
          stat(CPIO_DIR "/dst/a.txt", &st) == 0 && (st.st_mode & 07777) == 0640 &&
          slurp(CPIO_DIR "/dst/sub/b.txt", buf, sizeof buf) == 5 &&
          stat(CPIO_DIR "/dst/sub", &sub) == 0 && S_ISDIR(sub.st_mode) &&
          (sub.st_mode & 0777) == 0750 &&
          readlink(CPIO_DIR "/dst/l", target, sizeof target - 1) == 5 && !strcmp(target, "a.txt") &&
          stat(CPIO_DIR "/dst/p", &fifo) == 0 && S_ISFIFO(fifo.st_mode),
          "cpio -id makes them again: contents, modes, a directory, a link, a FIFO");

    put_file(CPIO_DIR "/dst/a.txt", "changed\n", 0644);
    system("cd " CPIO_DIR "/dst && cpio -i a.txt < ../a.cpio 2>/dev/null");
    int kept = slurp(CPIO_DIR "/dst/a.txt", buf, sizeof buf) == 8;
    system("cd " CPIO_DIR "/dst && cpio -iu a.txt < ../a.cpio");
    check(kept && slurp(CPIO_DIR "/dst/a.txt", buf, sizeof buf) == 6 && !strcmp(buf, "alpha\n"),
          "cpio -i leaves a file that is there; -u replaces it (and a pattern picks it)");

    /* A hand-made archive: one file named ../evil, then the trailer. */
    char evil[256];
    int len = snprintf(evil, sizeof evil,
                       "0707070000000000001006440000000000000000010000000000000000000001000000000002"
                       "../evil" "%c" "x\n"
                       "0707070000000000000000000000000000000000010000000000000000000001300000000000"
                       "TRAILER!!!%c", 0, 0);
    int fd = open(CPIO_DIR "/evil.cpio", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int wrote = fd >= 0 && write(fd, evil, (size_t)len) == len;
    if (fd >= 0)
        close(fd);
    int r = system("cd " CPIO_DIR "/dst && cpio -i < ../evil.cpio 2>/dev/null");
    check(wrote && r != 0 && stat(CPIO_DIR "/evil", &st) == -1,
          "cpio -i refuses a name with .. in it");

    /* tar's ustar header (10.1.1): magic, version, checksum. */
    ok = system("cd " CPIO_DIR "/src && tar cf ../a.tar a.txt") == 0;
    n = slurp(CPIO_DIR "/a.tar", buf, sizeof buf);
    unsigned long sum = 0, stored = strtoul(buf + 148, NULL, 8);
    for (int i = 0; i < 512 && n >= 512; i++)
        sum += (i >= 148 && i < 156) ? ' ' : (unsigned char)buf[i];
    check(ok && n >= 1024 && memcmp(buf + 257, "ustar", 6) == 0 && memcmp(buf + 263, "00", 2) == 0 &&
          !strcmp(buf, "a.txt") && sum == stored && strtoul(buf + 124, NULL, 8) == 6,
          "tar writes ustar headers: magic, version 00, name, size, checksum");
    system("rm -r " CPIO_DIR);
}

/* Every function POSIX.1-1990 names (sections 3 to 9, and the C
   language functions section 8 adds): taking their addresses makes the
   link fail if one is missing. */
static void *const p90_functions[] = {
    /* 3: processes */
    fork, execl, execv, execle, execve, execlp, execvp, wait, waitpid, _exit, kill,
    sigemptyset, sigfillset, sigaddset, sigdelset, sigismember, sigaction, sigprocmask,
    sigpending, sigsuspend, alarm, pause, sleep,
    /* 4: the process environment */
    getpid, getppid, getuid, geteuid, getgid, getegid, setuid, setgid, getgroups, getlogin,
    cuserid, getpgrp, setsid, setpgid, uname, time, times, getenv, ctermid, ttyname, isatty, sysconf,
    /* 5: files and directories */
    opendir, readdir, rewinddir, closedir, chdir, getcwd, open, creat, umask, link, mkdir,
    mkfifo, unlink, rmdir, rename, stat, fstat, access, chmod, chown, utime, pathconf,
    fpathconf,
    /* 6: input and output */
    pipe, dup, dup2, close, read, write, fcntl, lseek,
    /* 7: terminals */
    cfgetospeed, cfsetospeed, cfgetispeed, cfsetispeed, tcgetattr, tcsetattr, tcsendbreak,
    tcdrain, tcflush, tcflow, tcgetpgrp, tcsetpgrp,
    /* 8: from C, with POSIX's additions */
    setlocale, fileno, fdopen, tzset,
    /* 9: the system databases */
    getgrgid, getgrnam, getpwuid, getpwnam,
};

static void completeness(void)
{
    int all = 1;
    for (size_t i = 0; i < sizeof p90_functions / sizeof p90_functions[0]; i++)
        all = all && p90_functions[i] != NULL;
    check(all, "every function of POSIX.1-1990 sections 3-9 is there");

#if defined(_POSIX_ARG_MAX) && defined(_POSIX_CHILD_MAX) && defined(_POSIX_LINK_MAX) \
    && defined(_POSIX_MAX_CANON) && defined(_POSIX_MAX_INPUT) && defined(_POSIX_NAME_MAX) \
    && defined(_POSIX_NGROUPS_MAX) && defined(_POSIX_OPEN_MAX) && defined(_POSIX_PATH_MAX) \
    && defined(_POSIX_PIPE_BUF) && defined(_POSIX_SSIZE_MAX) && defined(_POSIX_STREAM_MAX) \
    && defined(_POSIX_TZNAME_MAX) && defined(NGROUPS_MAX)
    check(_POSIX_ARG_MAX == 4096 && _POSIX_CHILD_MAX == 6 && _POSIX_NAME_MAX == 14 &&
          _POSIX_PATH_MAX == 255 && _POSIX_PIPE_BUF == 512 && NGROUPS_MAX >= _POSIX_NGROUPS_MAX,
          "<limits.h>: the _POSIX_* minimums and NGROUPS_MAX");
#else
    check(0, "<limits.h>: the _POSIX_* minimums and NGROUPS_MAX");
#endif
    check(!strcmp(TMAGIC, "ustar") && TMAGLEN == 6 && !strcmp(TVERSION, "00") && REGTYPE == '0' &&
          DIRTYPE == '5' && FIFOTYPE == '6' && TSUID == 04000,
          "<tar.h>: the ustar magic, version, types and mode bits");
    check(!strcmp(MAGIC, "070707") && C_ISDIR == 0040000 && C_ISFIFO == 0010000 &&
          C_ISREG == 0100000 && C_ISUID == 04000,
          "<cpio.h>: the odc magic, file types and mode bits");
}

int main(int argc, char **argv)
{
    if (argc > 1 && strcmp(argv[1], "ctty") == 0)
        return ctty_child();
    if (argc > 1 && strncmp(argv[1], "--exec=", 7) == 0)
        return exec_child(argc, argv);

    announcements();
    files();
    terminals();
    jumps();
    forks();
    descriptions();
    execs();
    locks();
    fifos();
    ids();
    review_fixes();
    posix_review();
    interchange();
    completeness();

    if (failures) {
        printf("p90test: %d check(s) FAILED\n", failures);
        return 1;
    }
    printf("p90test: all POSIX.1-1990 checks passed\n");
    return 0;
}
