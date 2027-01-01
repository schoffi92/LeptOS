/*
 * posixtest - an ordinary C program, built with newlib, that exercises the
 * POSIX layer: stdio with floating point, malloc, mmap, files through
 * stdio and through file descriptors, dup2 redirection, clocks and sleep,
 * the environment, directories and the working directory, and
 * posix_spawn/waitpid with a command line, popen and system. Then users and permissions:
 * a copy of itself ("posixtest as-user") becomes user rat (1000) and
 * checks what it may and may not do. And four threads at once.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <glob.h>
#include <regex.h>
#include <grp.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <pty.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/termios.h>
#include <sys/time.h>
#include <sys/times.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#include <wchar.h>
#include <sys/random.h>

static int failures;

/* read and write as a language sees them that does not read our headers
   (Rust): the whole register, not only an int of it. */
extern long read_register(int fd, void *buf, size_t n) __asm__("read");
extern long write_register(int fd, const void *buf, size_t n) __asm__("write");

/* Signals and threads (13b): which thread a handler ran on, and what a
   thread in sigwait took. */
static pthread_t ran_on;

static double now_ms(void);

/* A pipe between threads: poll, select and read wait for the other one's
   writes, and no byte is lost or changed when both are busy. */
#define PIPE_BYTES 300000
static void *late_byte(void *fd)
{
    usleep(150000);
    return (void *)(intptr_t)(write(*(int *)fd, "x", 1) == 1);
}

static void *many_bytes(void *fd)
{
    unsigned char b[97];
    int at = 0;
    while (at < PIPE_BYTES) {
        int n = PIPE_BYTES - at < (int)sizeof b ? PIPE_BYTES - at : (int)sizeof b;
        for (int i = 0; i < n; i++) b[i] = (unsigned char)((at + i) % 251);
        if (write(*(int *)fd, b, (size_t)n) == n)
            at += n;
        else if (errno == EAGAIN)
            usleep(1000);
        else
            return NULL;
    }
    return (void *)1;
}

static int pipe_threads(int pf[2])
{
    int good = 1;
    for (int how = 0; how < 3; how++) {
        pthread_t t;
        char c = 0;
        void *wrote = NULL;
        struct pollfd p = { .fd = pf[0], .events = POLLIN };
        struct timeval four = { 4, 0 };
        fd_set in;
        FD_ZERO(&in);
        FD_SET(pf[0], &in);
        double t0 = now_ms();
        if (pthread_create(&t, NULL, late_byte, &pf[1]))
            return 0;
        int r = how == 0 ? poll(&p, 1, 4000) : how == 1 ? select(pf[0] + 1, &in, NULL, NULL, &four) : 1;
        good &= r == 1 && read(pf[0], &c, 1) == 1 && c == 'x' && now_ms() - t0 >= 100 && now_ms() - t0 < 2000;
        pthread_join(t, &wrote);
        good &= wrote != NULL;
    }
    pthread_t t;
    void *wrote = NULL;
    unsigned char b[61];
    int at = 0;
    if (pthread_create(&t, NULL, many_bytes, &pf[1]))
        return 0;
    while (at < PIPE_BYTES) {
        ssize_t n = read(pf[0], b, sizeof b);
        /* EDEADLK: the writer has ended, with everything written */
        if (n <= 0)
            break;
        for (ssize_t i = 0; i < n; i++) good &= b[i] == (unsigned char)((at + i) % 251);
        at += (int)n;
    }
    pthread_join(t, &wrote);
    return good && at == PIPE_BYTES && wrote != NULL;
}

/* A child of a process whose other thread is busy with malloc and the
   environment most of the time: it must find neither locked. */
static volatile int busy_stop;
static void *busy_malloc(void *unused)
{
    (void)unused;
    while (!busy_stop) {
        void *p = malloc(64 + (size_t)rand() % 5000);
        setenv("POSIXTEST_BUSY", "1", 1);
        free(p);
    }
    return NULL;
}

static int fork_while_busy(void)
{
    pthread_t t;
    int good = 0, tries = 60;
    busy_stop = 0;
    if (pthread_create(&t, NULL, busy_malloc, NULL))
        return 0;
    for (int i = 0; i < tries; i++) {
        pid_t pid = fork();
        if (pid == 0) {
            void *p = malloc(3000);
            _exit(p && !setenv("POSIXTEST_CHILD", "1", 1) ? 7 : 1);
        }
        int st = 0;
        pid_t got = 0;
        for (double t0 = now_ms(); pid > 0 && !got && now_ms() - t0 < 3000; usleep(1000))
            got = waitpid(pid, &st, WNOHANG);
        if (got == pid && pid > 0) {
            good += WIFEXITED(st) && WEXITSTATUS(st) == 7;
        } else if (pid > 0) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
        }
    }
    busy_stop = 1;
    pthread_join(t, NULL);
    if (good != tries)
        printf("fork: %d of %d children came to their end\n", good, tries);
    return good == tries;
}

static volatile sig_atomic_t thread_hits;
static void on_thread_signal(int sig)
{
    (void)sig;
    ran_on = pthread_self();
    thread_hits++;
}

static volatile int spin_go;
static void *spin_until_hit(void *arg)  /* arg: a set to unblock, or NULL */
{
    if (arg)
        pthread_sigmask(SIG_UNBLOCK, (sigset_t *)arg, NULL);
    spin_go = 1;
    for (int i = 0; i < 300 && !thread_hits; i++)
        usleep(10000);
    return NULL;
}

static void *raise_here(void *arg)
{
    (void)arg;
    raise(SIGUSR1);
    return (void *)(intptr_t)(pthread_equal(ran_on, pthread_self()) ? 0 : 1);
}

static void *wait_for_usr1(void *arg)
{
    sigset_t set;
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    int sig = 0;
    int err = sigwait(&set, &sig);
    *(int *)arg = err ? -err : sig;
    return NULL;
}

/* One of four threads at once: newlib's per-thread state (errno, strtok,
   the number conversions' scratch memory) must stay its own, and malloc,
   stdio and files must work while the others use them too. Returns how
   many things went wrong. */
static void *thread_work(void *arg)
{
    int n = (int)(intptr_t)arg, bad = 0;
    char line[64], name[32];
    snprintf(line, sizeof line, "t%d a,t%d b,t%d c", n, n, n);
    errno = 100 + n;
    char *tok = strtok(line, ",");
    for (int round = 0; round < 50; round++) {
        size_t size = 16 + (size_t)((n * 977 + round * 131) % 3000);
        unsigned char *p = malloc(size);
        if (!p) { bad++; break; }
        memset(p, n + round, size);
        usleep(1000);                   /* let the others run in between */
        for (size_t i = 0; i < size; i += 61)
            if (p[i] != (unsigned char)(n + round)) { bad++; break; }
        free(p);
        char num[32];
        snprintf(num, sizeof num, "%.3f", n + round / 8.0);
        if (strtod(num, NULL) != n + round / 8.0) bad++;
        if (errno != 100 + n) bad++;
    }
    char want[8];
    snprintf(want, sizeof want, "t%d b", n);
    tok = strtok(NULL, ",");
    if (!tok || strcmp(tok, want)) bad++;
    snprintf(name, sizeof name, "/thread%d.txt", n);
    FILE *f = fopen(name, "w");
    if (!f || fprintf(f, "thread %d was here\n", n) < 0 || fclose(f)) bad++;
    char back[64] = { 0 };
    int fd = open(name, O_RDONLY);
    if (fd < 0 || read(fd, back, sizeof back - 1) <= 0) bad++;
    if (fd >= 0) close(fd);
    snprintf(want, sizeof want, "%d", n);
    if (!strstr(back, "was here") || !strstr(back, want)) bad++;
    unlink(name);
    return (void *)(intptr_t)bad;
}

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAILED: %s (errno %d)\n", what, errno);
        failures++;
    }
}

/* We live in the tests pack, mounted at /apps/tests. */
#define SELF    "/apps/tests/bin/posixtest"

static int sig_count;
static void on_signal(int sig)
{
    if (sig == SIGUSR1)
        sig_count++;
}

static volatile sig_atomic_t alarms;
/* A handler that makes calls itself. */
#define STREAM (8u * 1024 * 1000)  /* long enough for 20 ticks on a fast PC */
static int tick_pipe[2];
static volatile sig_atomic_t ticks, tick_bad;
static unsigned char pattern(unsigned at) { return (unsigned char)(at * 7 + (at >> 8)); }
static void on_tick(int sig)
{
    char c = (char)('a' + ticks % 26), d = 0;
    (void)sig;
    if (write(tick_pipe[1], &c, 1) != 1 || read(tick_pipe[0], &d, 1) != 1 || c != d)
        tick_bad++;
    ticks++;
}

static void on_alarm(int sig)
{
    if (sig == SIGALRM)
        alarms++;
}

static volatile pid_t chld_pid;
static volatile int chld_code, chld_status;
static void on_chld(int sig, siginfo_t *si, void *ctx)
{
    (void)ctx;
    if (sig == SIGCHLD) {
        chld_pid = si->si_pid;
        chld_code = si->si_code;
        chld_status = si->si_status;
    }
}

/* "posixtest sleeper": waits to be signalled (30 s at most). */
static int sleeper(void)
{
    for (int i = 0; i < 30; i++)
        sleep(1);
    return 9;
}

/* "posixtest ppid N": is our parent N? */
static int ppid_child(const char *want)
{
    return getppid() == (pid_t)atoi(want) ? 0 : 1;
}

/* "posixtest setsid": a new session, led by us; a second one is refused. */
static int setsid_child(void)
{
    pid_t me = getpid();
    if (setsid() != me || getsid(0) != me || getpgrp() != me)
        return 1;
    return setsid() == -1 && errno == EPERM ? 0 : 2;
}

/* "posixtest attrs": started with SIGUSR1 blocked and SIGUSR2 back to
   its default (the parent ignores it). */
static int attrs_child(void)
{
    sigset_t now;
    struct sigaction a;
    sigprocmask(SIG_BLOCK, NULL, &now);
    sigaction(SIGUSR2, NULL, &a);
    if (!sigismember(&now, SIGUSR1))
        return 1;
    return a.sa_handler == SIG_DFL ? 0 : 2;
}

/* Terminal children: started by tty_child() in a session of their own on
   a pseudo-terminal, which they take (TIOCSCTTY); "ready" tells the
   parent they are there. */
static volatile sig_atomic_t tty_flag;
static void on_tty_signal(int sig)
{
    (void)sig;
    tty_flag = 1;
}

static int tty_take(void)
{
    if (ioctl(0, TIOCSCTTY, 0) != 0 || tcgetsid(0) != getpid() || tcgetpgrp(0) != getpgrp())
        return 0;
    return 1;
}

static int tty_mode(const char *mode)
{
    if (!tty_take())
        return 20;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_tty_signal;
    char c;
    if (!strcmp(mode, "int")) {         /* Ctrl+C: a read cut short */
        sigaction(SIGINT, &sa, NULL);
        write(1, "ready\n", 6);
        ssize_t r = read(0, &c, 1);
        return !tty_flag ? 9 : r < 0 && errno == EINTR ? 7 : 8;
    }
    if (!strcmp(mode, "winch")) {       /* a resize */
        sigaction(SIGWINCH, &sa, NULL);
        write(1, "ready\n", 6);
        for (int i = 0; i < 300 && !tty_flag; i++)
            usleep(10000);
        return tty_flag ? 0 : 1;
    }
    if (!strcmp(mode, "bg")) {          /* a background job reads: SIGTTIN */
        char *args[] = { "posixtest", "ttyread", NULL };
        posix_spawnattr_t at;
        posix_spawnattr_init(&at);
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&at, 0);
        pid_t pid;
        int st = 0, err = posix_spawn(&pid, SELF, NULL, &at, args, NULL);
        posix_spawnattr_destroy(&at);
        if (err)
            return 2;
        int ok = waitpid(pid, &st, WUNTRACED) == pid && WIFSTOPPED(st) && WSTOPSIG(st) == SIGTTIN;
        /* in front, it reads (and gets end of file below) */
        int fg = tcsetpgrp(0, pid) == 0 && tcgetpgrp(0) == pid;
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
        write(1, "ready\n", 6);
        return ok ? (fg ? 0 : 4) : 3;
    }
    write(1, "ready\n", 6);            /* "stop", "hup": wait for it */
    read(0, &c, 1);
    return 5;
}

/* Start "posixtest tty MODE" on a new pseudo-terminal; *master is ours.
   0, or -1. Waits for its "ready". */
static int tty_child(const char *mode, pid_t *pid, int *master)
{
    int m, s;
    if (openpty(&m, &s, NULL, NULL, NULL) != 0)
        return -1;
    fcntl(m, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, s, 0);
    posix_spawn_file_actions_adddup2(&fa, s, 1);
    posix_spawn_file_actions_adddup2(&fa, s, 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    char *args[] = { "posixtest", "tty", (char *)mode, NULL };
    int err = posix_spawn(pid, SELF, &fa, &at, args, NULL);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(s);
    if (err) {
        close(m);
        return -1;
    }
    *master = m;
    char buf[256];
    size_t got = 0;
    for (int i = 0; i < 500; i++) {     /* 5 s at most */
        ssize_t n = read(m, buf + got, sizeof buf - 1 - got);
        if (n > 0) {
            got += (size_t)n;
            buf[got] = '\0';
            if (strstr(buf, "ready"))
                return 0;
        } else {
            usleep(10000);
        }
    }
    return -1;
}

/* Wait (5 s at most) for a child to end or stop; its status, or -1. */
static int tty_wait(pid_t pid, int options)
{
    int st;
    for (int i = 0; i < 500; i++) {
        pid_t r = waitpid(pid, &st, options | WNOHANG);
        if (r == pid)
            return st;
        if (r < 0)
            return -1;
        usleep(10000);
    }
    return -1;
}

/* /bin/sh on a terminal of its own: types the steps, 500 ms after each
   other ("" only waits), and collects what the terminal shows in out. 0 and
   the shell's status in *st (-1: it did not end), or an error. */
static int shell_on_tty(const char *const *steps, int nsteps, char *out, size_t size, int *st)
{
    int m, s;
    *st = -1;
    out[0] = '\0';
    if (openpty(&m, &s, NULL, NULL, NULL) != 0)
        return -1;
    fcntl(m, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, s, 0);
    posix_spawn_file_actions_adddup2(&fa, s, 1);
    posix_spawn_file_actions_adddup2(&fa, s, 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
    char *args[] = { "sh", NULL };
    pid_t pid;
    int err = posix_spawn(&pid, "/bin/sh", &fa, &at, args, NULL);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(s);
    size_t got = 0;
    for (int k = 0; err == 0 && k <= nsteps; k++) {
        if (k == nsteps)
            *st = tty_wait(pid, 0);
        for (int i = 0; i < 50; i++) {      /* 500 ms of output */
            ssize_t n = read(m, out + got, size - 1 - got);
            if (n > 0)
                got += (size_t)n;
            else
                usleep(10000);
        }
        if (k < nsteps)
            write(m, steps[k], strlen(steps[k]));
    }
    out[got] = '\0';
    close(m);
    return err;
}

/* "posixtest sigpipe": writes into a pipe nobody reads: SIGPIPE ends it. */
static int sigpipe_child(void)
{
    int p[2];
    if (pipe(p) < 0)
        return 2;
    close(p[0]);
    write(p[1], "x", 1);
    return 3;                           /* not reached */
}

/* The stack grows on demand (8 MiB at most). A 512 KiB array is given to
   a system call before the program has touched it: the kernel must grow
   the stack for the call, not answer EFAULT. */
static __attribute__((noinline)) int big_stack_syscall(void)
{
    unsigned char big[512 * 1024];
    if (getrandom(big, sizeof big, 0) != (ssize_t)sizeof big)
        return 0;
    unsigned x = 0;
    for (size_t i = 0; i < sizeof big; i += 4096) x |= big[i];
    return x != 0;                      /* 128 pages of random bytes: not all 0 */
}

/* ... and a deep recursion touches page after page itself (page faults). */
static __attribute__((noinline)) unsigned deep(int n)
{
    volatile unsigned char frame[4000];
    frame[0] = (unsigned char)n;
    frame[sizeof frame - 1] = (unsigned char)(n >> 1);
    if (n == 0) return 1;
    return deep(n - 1) + frame[0] - (unsigned char)n + 1;
}

/* Copy a file to a new one with this mode (the umask applies). */
static int copy_file(const char *from, const char *to, mode_t mode)
{
    int in = open(from, O_RDONLY);
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, mode);
    char buf[4096];
    ssize_t n = 0;
    while (in >= 0 && out >= 0 && (n = read(in, buf, sizeof(buf))) > 0)
        if (write(out, buf, (size_t)n) != n)
            n = -1;
    if (in >= 0)
        close(in);
    if (out >= 0)
        close(out);
    return in >= 0 && out >= 0 && n == 0 ? 0 : -1;
}

/* Spawn and wait; the exit status, or -1 with the spawn error in *err. */
/* We and argecho live in the tests pack, mounted at /apps/tests. */
#define ARGECHO "/apps/tests/bin/argecho"

static int run(const char *path, char *const argv[], int *err)
{
    pid_t pid;
    int status = 0;
    *err = posix_spawn(&pid, path, NULL, NULL, argv, NULL);
    if (*err)
        return -1;
    waitpid(pid, &status, 0);
    return WEXITSTATUS(status);
}

/* "posixtest as-user": everything a normal user meets. */
static int as_user(void)
{
    /* The group first: once we are not root, we may not change it. */
    check(setgid(100) == 0 && setuid(1000) == 0, "becoming user jack");
    check(setuid(0) == -1 && errno == EPERM, "no way back to root");

    /* Names, from /etc/passwd and /etc/group. */
    struct passwd *pw = getpwuid(getuid());
    check(pw && !strcmp(pw->pw_name, "jack") && !strcmp(pw->pw_dir, "/home/jack") &&
          pw->pw_gid == 100, "getpwuid");
    pw = getpwnam("root");
    check(pw && pw->pw_uid == 0, "getpwnam");
    struct group *gr = getgrgid(getgid());
    check(gr && !strcmp(gr->gr_name, "users") && gr->gr_mem[0] &&
          !strcmp(gr->gr_mem[0], "jack") && gr->gr_mem[1] && !strcmp(gr->gr_mem[1], "guest") &&
          gr->gr_mem[2] && !strcmp(gr->gr_mem[2], "daisy") && !gr->gr_mem[3],
          "getgrgid and its members");
    gr = getgrnam("root");
    check(gr && gr->gr_gid == 0 && !gr->gr_mem[0], "getgrnam");
    check(getpwuid(4242) == NULL && getgrnam("nobody-here") == NULL, "unknown names");

    /* What the bits allow. */
    check(open("/rootonly.txt", O_RDONLY) == -1 && errno == EACCES, "open root's 0600 file");
    check(fopen("/rootonly.txt", "r") == NULL && errno == EACCES, "fopen it");
    check(access("/rootonly.txt", R_OK) == -1 && errno == EACCES, "access(R_OK) says no");
    check(access("/etc/passwd", R_OK) == 0, "access(R_OK) to /etc/passwd");
    check(access("/etc/passwd", W_OK) == -1 && errno == EACCES, "access(W_OK) to /etc/passwd");
    check(access(ARGECHO, X_OK) == 0, "access(X_OK) to a program");
    check(access("/no-such-file", F_OK) == -1 && errno == ENOENT, "access(F_OK)");
    check(mkdir("/mine", 0755) == -1 && errno == EACCES, "mkdir in /");
    check(mkdir("/bin", 0755) == -1 && errno == EEXIST && mkdir("/", 0755) == -1 && errno == EEXIST &&
          mkdir("/dev", 0755) == -1 && errno == EEXIST, "mkdir of what is there, in a folder not ours");
    check(symlink("x", "/bin") == -1 && errno == EEXIST && mkfifo("/bin", 0600) == -1 && errno == EEXIST,
          "symlink and mkfifo over it");

    /* umask: bits a new file does not get, passed on to children. */
    check(umask(077) == 022, "the default umask is 022");
    struct stat st;
    int fd = open("/tmp/private.txt", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    check(fd >= 0 && fstat(fd, &st) == 0 && (st.st_mode & 0777) == 0600 &&
          st.st_uid == 1000 && st.st_gid == 100, "a new file: 0666 & ~077, owned by us");
    if (fd >= 0)
        close(fd);
    char *umask_args[] = { "posixtest", "umask", NULL };
    int err;
    check(run(SELF, umask_args, &err) == 077, "a child inherits the umask");
    umask(022);

    /* chmod and chown: our own files only, and no giving away. */
    check(chmod("/tmp/private.txt", 0640) == 0 && stat("/tmp/private.txt", &st) == 0 &&
          (st.st_mode & 0777) == 0640, "chmod of our own file");
    check(chmod("/etc/passwd", 0666) == -1 && errno == EPERM, "chmod of root's file");
    check(chown("/tmp/private.txt", (uid_t)-1, 100) == 0, "chgrp to our own group");
    check(chown("/tmp/private.txt", 0, (gid_t)-1) == -1 && errno == EPERM, "giving a file away");

    /* The x bit decides what runs; the contents decide if it can. */
    char *prog_args[] = { "prog", NULL };
    check(copy_file(ARGECHO, "/tmp/prog", 0644) == 0, "copy a program");
    check(run("/tmp/prog", prog_args, &err) == -1 && err == EACCES, "no x bit: not run");
    check(chmod("/tmp/prog", 0755) == 0 && run("/tmp/prog", prog_args, &err) == 1,
          "with the x bit it runs");
    check(copy_file("/welcome.txt", "/tmp/text", 0755) == 0, "copy a text file");
    check(run("/tmp/text", prog_args, &err) == -1 && err == ENOEXEC, "x bit, but no program");
    check(unlink("/tmp/prog") == 0 && unlink("/tmp/text") == 0 &&
          unlink("/tmp/private.txt") == 0, "cleaning up /tmp");

    /* Signals: another user's process may not be signalled. */
    check(kill(1, 0) == -1 && errno == EPERM, "kill: init is root's, EPERM");

    if (failures) {
        printf("%d check(s) as user jack FAILED\n", failures);
        return 1;
    }
    printf("as user jack (1000, group users): names from /etc/passwd and /etc/group, "
           "EACCES, access(), umask (inherited), chmod/chown rules, x bit: all as expected\n");
    return 0;
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1000000.0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "as-user"))
        return as_user();
    if (argc > 1 && !strcmp(argv[1], "umask"))
        return (int)umask(0);           /* tells the parent what we got */
    if (argc > 1 && !strcmp(argv[1], "sleeper"))
        return sleeper();
    if (argc > 1 && !strcmp(argv[1], "sigpipe"))
        return sigpipe_child();
    if (argc > 2 && !strcmp(argv[1], "ppid"))
        return ppid_child(argv[2]);
    if (argc > 1 && !strcmp(argv[1], "setsid"))
        return setsid_child();
    if (argc > 1 && !strcmp(argv[1], "attrs"))
        return attrs_child();
    if (argc > 2 && !strcmp(argv[1], "tty"))
        return tty_mode(argv[2]);
    if (argc > 1 && !strcmp(argv[1], "ttyread")) {
        char c;
        return read(0, &c, 1) >= 0 ? 0 : 1;
    }

    /* 1. stdio and floating point (libm too). */
    printf("printf from newlib: %d, %s, %.5f, sqrt(2) = %.6f\n",
           42, "text", 3.14159265, sqrt(2.0));

    /* 1b. Random numbers from the kernel: two draws differ, they are not
       all zero, and the byte values spread out. arc4random (newlib's, on
       top of getentropy) works too. */
    {
        unsigned char a[64], b[64];
        check(getentropy(a, sizeof a) == 0 && getentropy(b, sizeof b) == 0, "getentropy");
        check(memcmp(a, b, sizeof a) != 0, "two getentropy draws differ");
        static unsigned char big[100000];
        check(getrandom(big, sizeof big, 0) == (ssize_t)sizeof big, "getrandom of 100000 bytes");
        unsigned counts[256] = { 0 };
        for (size_t i = 0; i < sizeof big; i++) counts[big[i]]++;
        unsigned lo = ~0u, hi = 0;
        for (int i = 0; i < 256; i++) {
            if (counts[i] < lo) lo = counts[i];
            if (counts[i] > hi) hi = counts[i];
        }
        /* 390 of each expected; a broken generator is far off, a good one
           stays within about +-80 here. */
        check(lo > 280 && hi < 500, "getrandom bytes are evenly spread");
        check(arc4random() != arc4random() || arc4random() != arc4random(), "arc4random");
        printf("random: byte counts %u..%u (390 expected), arc4random %08x\n", lo, hi,
               (unsigned)arc4random());
    }

    /* 1b2. The wall clock (from the RTC): a date after 2026, and it agrees
       with the RTC to the second or two. */
    {
        time_t now = time(NULL);
        struct tm tm;
        gmtime_r(&now, &tm);
        struct timespec mono;
        clock_gettime(CLOCK_MONOTONIC, &mono);
        check(tm.tm_year + 1900 >= 2026, "time(): a real date, not seconds since boot");
        check(now > mono.tv_sec + 1700000000, "CLOCK_MONOTONIC stays time since boot");
        printf("clock: %04d-%02d-%02d %02d:%02d:%02d UTC, %ld s since boot\n", tm.tm_year + 1900,
               tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec, (long)mono.tv_sec);
    }

    /* 1b3. CPU time (getrusage, times): 300 ms of spinning shows as most of
       300 ms of user time -- sampled per timer tick, and the CPU is shared
       with whatever else runs, so not all of it -- and never more than the
       time that passed. */
    {
        struct rusage r0, r1;
        int ok = getrusage(RUSAGE_SELF, &r0) == 0;
        double t0 = now_ms();
        volatile unsigned spin = 0;
        while (now_ms() - t0 < 300)
            spin++;
        double wall = now_ms() - t0;
        ok = ok && getrusage(RUSAGE_SELF, &r1) == 0;
        double used = (r1.ru_utime.tv_sec - r0.ru_utime.tv_sec) * 1000.0 +
                      (r1.ru_utime.tv_usec - r0.ru_utime.tv_usec) / 1000.0;
        struct tms tm;
        times(&tm);
        printf("cpu time: %.0f ms used in %.0f ms; times() %ld ticks of user time\n", used, wall,
               (long)tm.tms_utime);
        check(ok && used >= 100 && used <= wall + 20, "getrusage: spinning shows as CPU time");
        check(tm.tms_utime > 0, "times: the process's user time");
        struct rusage rc;
        check(getrusage(RUSAGE_CHILDREN, &rc) == 0 && getrusage(42, &rc) == -1 && errno == EINVAL,
              "getrusage: RUSAGE_CHILDREN, and EINVAL for anything else");
    }

    /* 1b4. sigaction: a handler stays set after it runs (newlib's raise()
       alone would reset it), unless SA_RESETHAND; the old action comes
       back; SIGKILL cannot be caught. */
    {
        struct sigaction sa, old;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_signal;
        sigfillset(&sa.sa_mask);
        sa.sa_flags = SA_RESTART;
        check(sigaction(SIGUSR1, &sa, &old) == 0 && old.sa_handler == SIG_DFL, "sigaction: set a handler");
        raise(SIGUSR1);
        raise(SIGUSR1);
        check(sig_count == 2, "sigaction: the handler runs each time");
        check(sigaction(SIGUSR1, NULL, &old) == 0 && old.sa_handler == on_signal &&
              old.sa_flags == SA_RESTART, "sigaction: reads it back");
        sa.sa_flags = SA_RESETHAND;
        sigaction(SIGUSR1, &sa, NULL);
        raise(SIGUSR1);
        check(sig_count == 3 && sigaction(SIGUSR1, NULL, &old) == 0 && old.sa_handler == SIG_DFL,
              "sigaction: SA_RESETHAND resets it after one");
        check(sigaction(SIGKILL, &sa, NULL) == -1 && errno == EINVAL, "sigaction: SIGKILL is refused");
        printf("sigaction: handler ran %d times, SA_RESETHAND reset it\n", sig_count);
    }

    /* 1b5. The kernel's signals: sets (signal n is bit n - 1), blocking
       and pending, alarm and setitimer waking pause() and nanosleep(),
       kill() of other processes, stop and continue, SIGCHLD's siginfo,
       SIGPIPE. */
    {
        sigset_t set, old, pend;
        sigemptyset(&set);
        check(sigaddset(&set, SIGUSR2) == 0 && sigismember(&set, SIGUSR2) == 1 &&
              sigismember(&set, SIGUSR1) == 0 && set == (sigset_t)1 << (SIGUSR2 - 1) &&
              sigaddset(&set, 0) == -1 && errno == EINVAL, "signal sets");
        sigfillset(&set);
        check(sigismember(&set, SIGHUP) && sigismember(&set, SIGUSR2), "sigfillset");

        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_signal;
        sigaction(SIGUSR1, &sa, NULL);
        sig_count = 0;
        sigemptyset(&set);
        sigaddset(&set, SIGUSR1);
        check(sigprocmask(SIG_BLOCK, &set, &old) == 0, "sigprocmask: block SIGUSR1");
        raise(SIGUSR1);
        check(sig_count == 0 && sigpending(&pend) == 0 && sigismember(&pend, SIGUSR1),
              "a blocked signal waits, pending");
        sigprocmask(SIG_SETMASK, &old, NULL);
        check(sig_count == 1 && sigpending(&pend) == 0 && !sigismember(&pend, SIGUSR1),
              "unblocked: its handler runs");

        sa.sa_handler = on_alarm;
        sigaction(SIGALRM, &sa, NULL);
        alarms = 0;
        /* (Again and again: on a computer that stands still for a moment the
           first may come before pause(), which would then wait for ever.) */
        struct itimerval it = { { 0, 50000 }, { 0, 50000 } };
        double t0 = now_ms();
        check(setitimer(ITIMER_REAL, &it, NULL) == 0, "setitimer: 50 ms");
        check(pause() == -1 && errno == EINTR && alarms >= 1, "pause: SIGALRM wakes it, EINTR");
        double waited = now_ms() - t0;
        check(waited >= 40 && waited < 1000, "after about 50 ms");
        it = (struct itimerval){ { 0, 0 }, { 0, 0 } };
        setitimer(ITIMER_REAL, &it, NULL);
        check(alarm(5) == 0 && alarm(0) >= 4, "alarm: what was left of the last one");
        it = (struct itimerval){ { 0, 30000 }, { 0, 30000 } };
        setitimer(ITIMER_REAL, &it, NULL);
        alarms = 0;
        while (alarms < 3 && now_ms() - t0 < 3000)
            pause();
        struct itimerval left;
        check(alarms >= 3 && getitimer(ITIMER_REAL, &left) == 0 && left.it_interval.tv_usec >= 30000,
              "setitimer with an interval: again and again");
        it = (struct itimerval){ { 0, 0 }, { 0, 0 } };
        setitimer(ITIMER_REAL, &it, NULL);
        alarm(1);
        struct timespec ts = { 5, 0 }, rem = { 0, 0 };
        t0 = now_ms();
        check(nanosleep(&ts, &rem) == -1 && errno == EINTR && rem.tv_sec >= 3 && rem.tv_sec <= 4,
              "nanosleep: cut short by SIGALRM, what was left");

        /* poll and select: a handler ends the wait, SA_RESTART or not. */
        int pw[2];
        sa.sa_flags = SA_RESTART;
        sigaction(SIGALRM, &sa, NULL);
        check(pipe(pw) == 0, "pipe");
        pid_t holder = fork();          /* so that the pipe is one between processes */
        if (holder == 0) {
            pause();
            _exit(0);
        }
        struct pollfd pin = { .fd = pw[0], .events = POLLIN };
        it = (struct itimerval){ { 0, 0 }, { 0, 100000 } };
        setitimer(ITIMER_REAL, &it, NULL);
        t0 = now_ms();
        check(poll(&pin, 1, 4000) == -1 && errno == EINTR && now_ms() - t0 < 2000, "poll: cut short by SIGALRM, EINTR");
        fd_set in;
        FD_ZERO(&in);
        FD_SET(pw[0], &in);
        struct timeval four = { 4, 0 };
        setitimer(ITIMER_REAL, &it, NULL);
        t0 = now_ms();
        check(select(pw[0] + 1, &in, NULL, NULL, &four) == -1 && errno == EINTR && now_ms() - t0 < 2000,
              "select: the same");
        it.it_interval.tv_usec = 100000;        /* (as above) */
        setitimer(ITIMER_REAL, &it, NULL);
        check(select(0, NULL, NULL, NULL, NULL) == -1 && errno == EINTR, "select without a descriptor or a time: until a signal");
        it = (struct itimerval){ { 0, 0 }, { 0, 0 } };
        setitimer(ITIMER_REAL, &it, NULL);
        t0 = now_ms();
        check(poll(NULL, 0, 100) == 0 && now_ms() - t0 >= 90, "poll without a descriptor: a sleep");
        kill(holder, SIGKILL);
        waitpid(holder, NULL, 0);

        /* A handler that reads and writes must leave the call it interrupts
           alone: a timer's writes to a pipe and reads it back, while 8 MiB
           come through another pipe and the first of it goes into a file and back. */
        int data[2];
        sa.sa_handler = on_tick;
        sa.sa_flags = SA_RESTART;
        ticks = tick_bad = 0;
        check(pipe(tick_pipe) == 0 && pipe(data) == 0, "pipe");
        pid_t feeder = fork();
        if (feeder == 0) {
            unsigned char out[1000];
            for (unsigned at = 0; at < STREAM; at += sizeof out) {
                for (unsigned i = 0; i < sizeof out; i++)
                    out[i] = pattern(at + i);
                if (write(data[1], out, sizeof out) != sizeof out)
                    _exit(1);
            }
            _exit(0);
        }
        close(data[1]);
        sigaction(SIGALRM, &sa, NULL);
        it = (struct itimerval){ { 0, 2000 }, { 0, 2000 } };
        setitimer(ITIMER_REAL, &it, NULL);
        unsigned got = 0, wrong = 0;
        int tf = open("/tmp/posixtest.sig", O_RDWR | O_CREAT | O_TRUNC, 0600);
        for (;;) {
            unsigned char in_[700];
            int n = read(data[0], in_, sizeof in_);
            if (n < 0 && errno == EINTR)
                continue;
            if (n <= 0)
                break;
            for (int i = 0; i < n; i++)
                wrong += in_[i] != pattern(got + (unsigned)i);
            got += (unsigned)n;
            if (got < STREAM / 64 && write(tf, in_, (size_t)n) != n)
                wrong++;
        }
        unsigned size = (unsigned)lseek(tf, 0, SEEK_END), back = 0;
        lseek(tf, 0, SEEK_SET);
        for (;;) {
            unsigned char in_[700];
            int n = read(tf, in_, sizeof in_);
            if (n <= 0)
                break;
            for (int i = 0; i < n; i++)
                wrong += in_[i] != pattern(back + (unsigned)i);
            back += (unsigned)n;
        }
        it = (struct itimerval){ { 0, 0 }, { 0, 0 } };
        setitimer(ITIMER_REAL, &it, NULL);
        waitpid(feeder, NULL, 0);
        printf("signals: %d handlers wrote and read during %u bytes from a pipe, %u in a file: %u wrong, %d of theirs\n",
               (int)ticks, got, back, wrong, (int)tick_bad);
        check(ticks > 20 && got >= STREAM && size == back && wrong == 0 && tick_bad == 0,
              "a handler's read and write leave the interrupted ones alone");
        close(tf);
        unlink("/tmp/posixtest.sig");
        close(data[0]);
        close(tick_pipe[0]);
        close(tick_pipe[1]);
        close(pw[0]);
        close(pw[1]);

        printf("signals: blocked SIGUSR1 pending, setitimer %.0f ms, interval x%d, nanosleep woken\n",
               waited, (int)alarms);

        /* Other processes. */
        char *sl_args[] = { "posixtest", "sleeper", NULL };
        pid_t pid;
        int status = 0;
        check(kill(999999, 0) == -1 && errno == ESRCH, "kill: no such process, ESRCH");
        int err = posix_spawn(&pid, SELF, NULL, NULL, sl_args, NULL);
        check(err == 0 && kill(pid, 0) == 0, "kill(pid, 0): it is there");
        check(kill(pid, SIGTERM) == 0 && waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
              WTERMSIG(status) == SIGTERM, "SIGTERM ends it: WIFSIGNALED, WTERMSIG");

        struct sigaction ca;
        memset(&ca, 0, sizeof ca);
        ca.sa_sigaction = on_chld;
        ca.sa_flags = SA_SIGINFO;
        check(sigaction(SIGCHLD, &ca, NULL) == 0, "a SIGCHLD handler with SA_SIGINFO");
        err = posix_spawn(&pid, SELF, NULL, NULL, sl_args, NULL);
        check(err == 0 && kill(pid, SIGSTOP) == 0 && waitpid(pid, &status, WUNTRACED) == pid &&
              WIFSTOPPED(status) && WSTOPSIG(status) == SIGSTOP, "SIGSTOP: WUNTRACED sees it stop");
        check(chld_pid == pid && chld_code == CLD_STOPPED, "SIGCHLD: CLD_STOPPED, the child's pid");
        check(kill(pid, SIGCONT) == 0 && waitpid(pid, &status, WCONTINUED) == pid &&
              WIFCONTINUED(status), "SIGCONT: WCONTINUED sees it go on");
        chld_pid = 0;
        check(kill(pid, SIGKILL) == 0 && waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
              WTERMSIG(status) == SIGKILL, "SIGKILL");
        check(chld_pid == pid && chld_code == CLD_KILLED && chld_status == SIGKILL,
              "SIGCHLD: CLD_KILLED, SIGKILL");
        ca.sa_handler = SIG_DFL;
        ca.sa_flags = 0;
        sigaction(SIGCHLD, &ca, NULL);

        char *sp_args[] = { "posixtest", "sigpipe", NULL };
        err = posix_spawn(&pid, SELF, NULL, NULL, sp_args, NULL);
        check(err == 0 && waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
              WTERMSIG(status) == SIGPIPE, "writing to a pipe nobody reads: SIGPIPE");
        printf("signals between processes: SIGTERM, SIGSTOP/SIGCONT, SIGKILL, SIGCHLD info, SIGPIPE\n");
        /* From here on EPIPE is checked as an error, so SIGPIPE is ignored. */
        signal(SIGPIPE, SIG_IGN);
    }

    /* 1b6. Process groups and sessions: a child in a group of its own and
       one joining it, a group signalled and waited for as one, setpgid
       and setsid rules, posix_spawn attributes, getppid. */
    {
        char *sl_args[] = { "posixtest", "sleeper", NULL };
        pid_t a, b, c, pid;
        int status, err, st2;
        posix_spawnattr_t at;
        check(getpgrp() == getpgid(0) && getpgid(0) > 0 && getsid(0) > 0, "getpgrp, getpgid, getsid");
        check(kill(0, 0) == 0, "kill(0, 0): our own group");

        posix_spawnattr_init(&at);
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&at, 0);
        err = posix_spawn(&a, SELF, NULL, &at, sl_args, NULL);
        check(err == 0 && getpgid(a) == a, "POSIX_SPAWN_SETPGROUP 0: a group of its own");
        posix_spawnattr_setpgroup(&at, a);
        err = posix_spawn(&b, SELF, NULL, &at, sl_args, NULL);
        check(err == 0 && getpgid(b) == a && getsid(b) == getsid(0), "... and one that joins it");
        posix_spawnattr_setpgroup(&at, 999999);
        check(posix_spawn(&c, SELF, NULL, &at, sl_args, NULL) == EPERM, "no such group: EPERM");
        posix_spawnattr_destroy(&at);
        check(kill(-a, SIGTERM) == 0, "kill(-pgid): the whole group");
        pid_t w1 = waitpid(-a, &status, 0), w2 = waitpid(-a, &st2, 0);
        check(((w1 == a && w2 == b) || (w1 == b && w2 == a)) && WIFSIGNALED(status) &&
              WTERMSIG(status) == SIGTERM && WIFSIGNALED(st2), "waitpid(-pgid): both, ended by SIGTERM");
        check(waitpid(-a, &status, WNOHANG) == -1 && errno == ECHILD, "the group is gone: ECHILD");
        check(kill(-a, 0) == -1 && errno == ESRCH, "kill(-pgid) of nothing: ESRCH");

        err = posix_spawn(&c, SELF, NULL, NULL, sl_args, NULL);
        check(err == 0 && getpgid(c) == getpgrp() && setpgid(c, c) == 0 && getpgid(c) == c,
              "setpgid of a child: a new group");
        check(setpgid(c, getpgrp()) == 0 && getpgid(c) == getpgrp(), "... and back into ours");
        check(setpgid(1, 1) == -1 && errno == ESRCH, "setpgid of a process not ours: ESRCH");
        kill(c, SIGKILL);
        waitpid(c, &status, 0);

        char *ss_args[] = { "posixtest", "setsid", NULL };
        check(run(SELF, ss_args, &err) == 0, "setsid in a child: leads a session and group, once");
        posix_spawnattr_init(&at);
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSID);
        err = posix_spawn(&c, SELF, NULL, &at, sl_args, NULL);
        posix_spawnattr_destroy(&at);
        check(err == 0 && getsid(c) == c && getpgid(c) == c, "POSIX_SPAWN_SETSID");
        check(setpgid(c, getpgrp()) == -1 && errno == EPERM, "setpgid into another session: EPERM");
        kill(c, SIGKILL);
        waitpid(c, &status, 0);

        signal(SIGUSR2, SIG_IGN);
        sigset_t m, d;
        sigemptyset(&m);
        sigaddset(&m, SIGUSR1);
        sigemptyset(&d);
        sigaddset(&d, SIGUSR2);
        posix_spawnattr_init(&at);
        posix_spawnattr_setflags(&at, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
        posix_spawnattr_setsigmask(&at, &m);
        posix_spawnattr_setsigdefault(&at, &d);
        char *at_args[] = { "posixtest", "attrs", NULL };
        err = posix_spawn(&pid, SELF, NULL, &at, at_args, NULL);
        posix_spawnattr_destroy(&at);
        check(err == 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0,
              "POSIX_SPAWN_SETSIGMASK and SETSIGDEF");
        signal(SIGUSR2, SIG_DFL);

        char me[16];
        snprintf(me, sizeof me, "%d", (int)getpid());
        char *pp_args[] = { "posixtest", "ppid", me, NULL };
        check(run(SELF, pp_args, &err) == 0, "getppid: the parent's pid");
        printf("process groups: pgid %d, sid %d; a group of two signalled and waited for, "
               "setpgid, setsid, spawn attributes, getppid\n", (int)getpgrp(), (int)getsid(0));
    }

    /* 1b7. Terminals and job control: a session leader takes its
       terminal; Ctrl+C interrupts its read (SIGINT, EINTR), Ctrl+Z stops
       it, a resize sends SIGWINCH, a background job's read stops it
       (SIGTTIN) until it is brought to the front, and closing the master
       hangs up (SIGHUP). */
    {
        pid_t pid;
        int m, st;
        check(tty_child("int", &pid, &m) == 0, "a terminal child takes its terminal");
        write(m, "\x03", 1);
        st = tty_wait(pid, 0);
        if (st == -1) {
            write(m, "x\n", 2);
            st = tty_wait(pid, 0);
        }
        check(st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 7, "Ctrl+C: SIGINT, its read cut short (EINTR)");
        close(m);

        check(tty_child("stop", &pid, &m) == 0, "a child to stop");
        write(m, "\x1a", 1);
        st = tty_wait(pid, WUNTRACED);
        check(st != -1 && WIFSTOPPED(st) && WSTOPSIG(st) == SIGTSTP, "Ctrl+Z: SIGTSTP stops it");
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
        close(m);

        check(tty_child("winch", &pid, &m) == 0, "a child for a resize");
        struct winsize ws = { 30, 100, 0, 0 };
        check(tcsetwinsize(m, &ws) == 0, "resize the terminal");
        st = tty_wait(pid, 0);
        check(st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0, "SIGWINCH to the foreground group");
        close(m);

        check(tty_child("bg", &pid, &m) == 0, "a child with a background job");
        st = tty_wait(pid, 0);
        check(st != -1 && WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "a background read: SIGTTIN stops it; tcsetpgrp brings it to the front");
        close(m);

        check(tty_child("hup", &pid, &m) == 0, "a child to hang up");
        close(m);
        st = tty_wait(pid, 0);
        check(st != -1 && WIFSIGNALED(st) && WTERMSIG(st) == SIGHUP, "the master closed: SIGHUP");
        /* The shell on a terminal: Ctrl+C ends the program it runs, and
           not the shell. */
        static char out[16384];
        /* and job control: Ctrl+Z, jobs, bg, kill %1, fg, Ctrl+C out of a
           loop, exit with a stopped job */
        const char *steps[] = { "cat\r", "\x03", "echo alive$((40+2))\r",
                                "sleep 30\r", "\x1a", "jobs\r", "bg\r", "kill %1\r",
                                "cat\r", "\x1a", "fg\r", "\x03",
                                "while true; do sleep 1; done\r", "\x03", "echo loop$((1+1))done\r",
                                "sleep 40\r", "\x1a", "exit\r", "exit\r" };
        int nsteps = (int)(sizeof steps / sizeof steps[0]);
        int err = shell_on_tty(steps, nsteps, out, sizeof out, &st);
        check(err == 0 && strstr(out, "alive42") && st != -1 && WIFEXITED(st),
              "the shell: Ctrl+C ends cat, the shell goes on");
        char want[64];
        snprintf(want, sizeof want, "[1]+  %-22s%s", "Stopped", "sleep 30");
        check(strstr(out, want) != NULL, "Ctrl+Z: the job stops, jobs lists it");
        check(strstr(out, "[1]+ sleep 30 &") != NULL, "bg: it goes on behind");
        check(strstr(out, "Killed (SIGTERM)") != NULL, "kill %1: it ends, and is reported");
        check(strstr(out, "loop2done") != NULL, "fg, then Ctrl+C: out of cat; Ctrl+C ends a loop");
        check(strstr(out, "There are stopped jobs.") != NULL, "exit with a stopped job: a warning first");
        if (!strstr(out, "loop2done") || !strstr(out, "There are stopped"))
            printf("shell said: %.2000s\n", out);

        /* sudo (root is not asked): a root shell takes the terminal and
           gives it back; Ctrl+C and Ctrl+Z reach the program and sudo; and
           the sudo service is not stopped with any of them. */
        if (getuid() == 0) {
            const char *sudo[] = { "sudo sh\r", "", "echo in$((40+3))\r", "sleep 30\r", "\x03",
                                   "echo in$((40+4))\r", "exit\r", "echo out$((40+5))\r",
                                   "sudo sleep 30\r", "", "\x03", "echo out$((40+6))\r",
                                   "sudo sleep 31\r", "", "\x1a", "jobs\r", "fg\r", "\x03",
                                   "sudo git --version\r", "", "sudo echo last$((40+7))\r", "",
                                   "exit\r" };
            err = shell_on_tty(sudo, (int)(sizeof sudo / sizeof sudo[0]), out, sizeof out, &st);
            check(err == 0 && strstr(out, "in43") && strstr(out, "in44"),
                  "sudo sh: a root shell on the terminal, with job control");
            check(strstr(out, "out45") != NULL, "... which gives the terminal back");
            check(strstr(out, "out46") != NULL, "Ctrl+C ends a program of sudo's");
            snprintf(want, sizeof want, "[1]+  %-22s%s", "Stopped", "sudo sleep 31");
            check(strstr(out, want) != NULL, "Ctrl+Z stops one");
            check(strstr(out, "git version ") != NULL, "sudo runs a program of megabytes");
            check(strstr(out, "last47") != NULL && st != -1 && WIFEXITED(st), "sudo still answers");
            if (!strstr(out, "last47") || !strstr(out, "in44"))
                printf("shell said: %.3000s\n", out);

            static char said[65536];    /* the shell draws a line anew at each key */
            const char *as[] = { "sudo sh -c 'exit 7'; echo code$?\r", "", "sudo sh -c 'kill -9 $$'; echo code$?\r", "",
                                 "sudo true && echo tr$((40+1))\r", "", "sudo nosuchprogram; echo code$?\r", "",
                                 "sudo -u daisy sh -c 'echo $USER:$HOME:$(id -u)'\r", "",
                                 "sudo -u daisy -s\r", "", "echo as$(id -u)\r", "sleep 30\r", "\x03", "exit 5\r", "",
                                 "echo was$?\r", "sudo -s\r", "", "echo as$(id -u)$HOME\r", "exit\r", "",
                                 "sudo -u nobody-here id; sudo -x id; echo end$?\r", "", "exit\r" };
            err = shell_on_tty(as, (int)(sizeof as / sizeof as[0]), said, sizeof said, &st);
            check(err == 0 && strstr(said, "code7") && strstr(said, "code137") && strstr(said, "tr41") &&
                  strstr(said, "code127"), "sudo ends with its program's exit code, or 128 + the signal");
            check(strstr(said, "daisy:/home/daisy:1002") != NULL, "sudo -u: as that user, with their home");
            check(strstr(said, "as1002") && strstr(said, "was5"), "sudo -u -s: their shell, with job control");
            check(strstr(said, "as0/") != NULL, "sudo -s: a root shell");
            check(strstr(said, "there is no user nobody-here") && strstr(said, "end2"), "an unknown user or option");
            const char *where[] = { "sudo fsck.ext2; echo sb$?\r", "", "sudo -u daisy fsck.ext2; echo us$?\r", "",
                                    "cd /bin; sudo ./echo rel$((40+8)); cd /\r", "", "exit\r" };
            static char found[16384];
            err = shell_on_tty(where, (int)(sizeof where / sizeof where[0]), found, sizeof found, &st);
            check(err == 0 && strstr(found, "sb8"), "sudo finds root's tools in /sbin");
            check(strstr(found, "us127") != NULL, "sudo -u does not look there");
            check(strstr(found, "rel48") != NULL, "sudo ./name: the one in this folder");
            if (!strstr(found, "sb8") || !strstr(found, "us127") || !strstr(found, "rel48"))
                printf("shell said: %.3000s\n", found);
            if (!strstr(said, "was5") || !strstr(said, "end2") || !strstr(said, "code137"))
                printf("shell said: %.3000s\n", said);
        }
        printf("terminals: Ctrl+C, Ctrl+Z, SIGWINCH, SIGTTIN and tcsetpgrp, SIGHUP; "
               "the shell's job control\n");
    }

    /* 1c. The stack grows on demand. */
    check(big_stack_syscall(), "a system call into an untouched 512 KiB stack array");
    check(deep(200) == 201, "a recursion 200 deep with 4 KB frames (~800 KiB of stack)");
    printf("stack: grew for a 512 KiB array (system call) and ~800 KiB of recursion\n");

    /* 1d. pipe(): both ends in this process (a program waking its own
       select loop). Writes never wait; reads with nothing there cannot. */
    {
        int pf[2];
        char buf[16];
        check(pipe(pf) == 0, "pipe");
        struct pollfd pp = { .fd = pf[0], .events = POLLIN };
        check(poll(&pp, 1, 0) == 0, "poll: an empty pipe has nothing to read");
        check(read(pf[0], buf, 1) == -1 && errno == EDEADLK, "read: nobody who could write into the pipe");
        check(pipe_threads(pf), "a pipe between two threads");
        volatile double tenth = 0.1, big = 0x1p1023, tiny = 0x1p-1074;
        volatile float third = 1.0f / 3;
        volatile long double ltenth = 0.1L;
        check(fma(tenth, 10, -1) == 0x1p-54 && fma(tenth, tenth, -(tenth * tenth)) != 0 && fma(big, 2, -big) == big &&
              fma(tiny, 0.5, tiny) == 2 * tiny && fmaf(third, 3, -1) == 0x1p-25f && fmal(ltenth, 10, -1) != 0,
              "fma: rounded once");
        check(log2(big) == 1023 && log2(tiny) == -1074 && log2(8) == 3, "log2: exact for powers of 2");
        wchar_t wide[8];
        char narrow[8];
        check(mbstowcs(NULL, "h\xe9t", 0) == 3 && mbstowcs(wide, "h\xe9t", 8) == 3 && wide[1] == 0xe9 && !wide[3],
              "mbstowcs: the length, and a letter above 127");
        check(wcstombs(NULL, L"h\xe9t", 0) == 3 && wcstombs(narrow, L"h\xe9t", 8) == 3 && !strcmp(narrow, "h\xe9t"),
              "wcstombs: the length, and a letter above 127");
        check(wcstombs(NULL, L"\x151", 0) == (size_t)-1 && wcstombs(narrow, L"a\x151", 1) == 1,
              "wcstombs: a letter there is no byte for");
        int pm, ps;
        check(openpty(&pm, &ps, NULL, NULL, NULL) == 0, "openpty");
        struct pollfd pq = { .fd = pm, .events = POLLIN };
        char pc[8];
        check(poll(&pq, 1, 50) == 0, "poll: nothing from the terminal's program yet");
        check(write(ps, "ab", 2) == 2 && poll(&pq, 1, 1000) == 1 && (pq.revents & POLLIN) &&
              read(pm, pc, sizeof pc) == 2 && pc[0] == 'a' && poll(&pq, 1, 0) == 0,
              "poll: its output, on the master side");
        close(ps);
        check(poll(&pq, 1, 1000) == 1 && read(pm, pc, sizeof pc) == 0, "poll: the program has gone");
        close(pm);
        check(write(pf[1], "hello", 5) == 5, "write into a pipe");
        int avail = 0;
        check(ioctl(pf[0], FIONREAD, &avail) == 0 && avail == 5, "FIONREAD on a pipe");
        check(poll(&pp, 1, 0) == 1 && (pp.revents & POLLIN), "poll: now there is");
        check(read(pf[0], buf, 3) == 3 && !memcmp(buf, "hel", 3) && read(pf[0], buf, 16) == 2 &&
              !memcmp(buf, "lo", 2), "read it back in pieces");
        fcntl(pf[0], F_SETFL, O_NONBLOCK);
        check(read(pf[0], buf, 1) == -1 && errno == EAGAIN, "an empty non-blocking pipe: EAGAIN");
        check((fcntl(pf[0], F_GETFL) & O_NONBLOCK) != 0, "F_GETFL shows O_NONBLOCK");
        char one;
        check(read_register(pf[0], &one, 1) == -1 && errno == EAGAIN &&
              read_register(-1, &one, 1) == -1 && write_register(-1, &one, 1) == -1,
              "read and write fail with a ssize_t of -1");
        static char lots[100000];
        memset(lots, 'z', sizeof lots);
        check(write(pf[1], lots, sizeof lots) == (ssize_t)sizeof lots, "a big write grows the pipe");
        size_t got = 0;
        ssize_t r;
        while ((r = read(pf[0], buf, sizeof buf)) > 0) got += (size_t)r;
        check(got == sizeof lots, "and all of it comes out");
        struct stat st;
        check(fstat(pf[0], &st) == 0 && S_ISFIFO(st.st_mode), "fstat: a FIFO");
        close(pf[1]);
        check(read(pf[0], buf, 1) == 0, "write end closed: end of file");
        close(pf[0]);
        check(pipe(pf) == 0, "pipe again");
        close(pf[0]);
        check(write(pf[1], "x", 1) == -1 && errno == EPIPE, "no reader: EPIPE");
        close(pf[1]);
        check(pipe(pf) == 0 && fork_while_busy(), "fork while another thread is in malloc");
        avail = 0;
        check(write(pf[1], "hello", 5) == 5 && ioctl(pf[0], FIONREAD, &avail) == 0 && avail == 5 &&
              read(pf[0], buf, 16) == 5, "FIONREAD on a pipe that children had too");
        close(pf[0]);
        close(pf[1]);
        printf("pipe: write, poll, FIONREAD, read in pieces, 100000 bytes, EAGAIN, EOF, EPIPE\n");
    }

    /* 2. malloc: small, large (the heap grows through sbrk -> mmap), realloc. */
    char *small = malloc(100);
    char *big = malloc(1 << 20);
    check(small && big, "malloc");
    memset(big, 0x5A, 1 << 20);
    big = realloc(big, 2 << 20);
    check(big && big[(1 << 20) - 1] == 0x5A, "realloc keeps the contents");
    free(small);
    free(big);
    /* More than the kernel maps in one call (RAT_MMAP_MAX, 256 MiB). */
    size_t huge = (size_t)300 << 20;
    char *more = malloc(huge);
    check(more != NULL, "malloc of 300 MiB");
    if (more)
        memset(more, 1, huge);
    free(more);

    /* 3. mmap: anonymous, zero-filled pages. */
    unsigned char *m = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    check(m != MAP_FAILED && m[0] == 0 && m[8191] == 0, "mmap gives zeroed memory");
    if (m != MAP_FAILED) {
        m[100] = 1;
        check(munmap(m, 8192) == 0, "munmap");
    }
    check(mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) == MAP_FAILED
          && errno == EACCES, "writable and executable mmap refused");
    printf("malloc: 1 MiB block grown to 2 MiB; mmap: 8 KiB, zero-filled; write with execute refused\n");

    /* 4. Files through stdio: write, read back line by line, append. */
    FILE *f = fopen("/notes.txt", "w");
    check(f != NULL, "fopen for writing");
    for (int i = 1; i <= 3; i++)
        fprintf(f, "note %d: %.1f\n", i, i * 1.5);
    fclose(f);

    char line[64];
    int lines = 0;
    f = fopen("notes.txt", "r");
    check(f != NULL, "fopen for reading");
    while (fgets(line, sizeof(line), f))
        lines++;
    fclose(f);

    f = fopen("notes.txt", "a");
    fputs("note 4: appended\n", f);
    fclose(f);
    struct stat st;
    check(stat("notes.txt", &st) == 0, "stat");
    printf("notes.txt: wrote and read %d lines, after append %ld bytes\n", lines, (long)st.st_size);
    /* "note 1: 1.5\n" is 12 bytes, "note 4: appended\n" 17. */
    check(lines == 3 && st.st_size == 3 * 12 + 17, "file contents");

    /* 5. File descriptors: lseek from the end, read the last line. */
    int fd = open("notes.txt", O_RDONLY);
    check(fd >= 0, "open");
    check(lseek(fd, -9, SEEK_END) == st.st_size - 9, "lseek SEEK_END");
    char tail[16] = { 0 };
    check(read(fd, tail, 8) == 8 && strcmp(tail, "appended") == 0, "read after lseek");

    /* ... and mapped: a private mapping holds a copy of the file, zeros
       after its end; one that would write to the file is refused. */
    char *map = mmap(NULL, 8192, PROT_READ, MAP_PRIVATE, fd, 0);
    check(map != MAP_FAILED && memcmp(map, "note 1: 1.5\n", 12) == 0 &&
          memcmp(map + st.st_size - 9, "appended\n", 9) == 0 && map[st.st_size] == 0 &&
          map[8191] == 0, "mmap of a file (private copy)");
    if (map != MAP_FAILED)
        munmap(map, 8192);
    check(mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) == MAP_FAILED &&
          errno == ENODEV, "writable shared file mapping refused");
    close(fd);

    /* 6. dup2: send stdout into a file, then bring it back. */
    int out = open("redirect.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    int saved = dup(1);
    fflush(stdout);
    dup2(out, 1);
    printf("this line went to redirect.txt\n");
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    close(out);
    f = fopen("redirect.txt", "r");
    check(f && fgets(line, sizeof(line), f), "read redirect.txt");
    fclose(f);
    line[strcspn(line, "\n")] = '\0';
    printf("dup2 redirection: redirect.txt says \"%s\"\n", line);

    /* 7. Clocks: sleep 150 ms and measure it. */
    double t0 = now_ms();
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 150 * 1000000 };
    nanosleep(&nap, NULL);
    double slept = now_ms() - t0;
    check(slept >= 140 && slept < 400, "nanosleep length");
    printf("nanosleep(150 ms) took %.0f ms (the timer ticks every 10 ms)\n", slept);

    /* 8. Environment, working directory, terminal. */
    setenv("RATKERNEL", "newlib", 1);
    char cwd[64];
    struct termios t;
    check(getenv("RATKERNEL") && !strcmp(getenv("RATKERNEL"), "newlib"), "setenv/getenv");
    check(getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, "/"), "getcwd at the start");
    check(tcgetattr(0, &t) == -1 && errno == ENOTTY, "tcgetattr without a terminal");
    printf("getenv(RATKERNEL) = %s, getcwd() = %s, tcgetattr: no terminal yet (ENOTTY)\n",
           getenv("RATKERNEL"), cwd);

    /* 9. Directories and the working directory: relative paths, "..",
          and the errors POSIX promises. */
    /* A scratch tree this test owns outright: /home and /home/rat are real
       directories in the image now (the desktop home and user rat's home), so
       the test makes its own /ptdir and removes it again. */
    check(mkdir("/ptdir", 0755) == 0 && mkdir("/ptdir/sub", 0755) == 0, "mkdir");
    check(mkdir("/ptdir", 0755) == -1 && errno == EEXIST, "mkdir of an existing directory");
    check(chdir("/ptdir/sub") == 0, "chdir");
    check(getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, "/ptdir/sub"), "getcwd after chdir");
    f = fopen("todo.txt", "w");
    check(f && fputs("feed the rat\n", f) >= 0 && fclose(f) == 0, "a file in the working directory");
    check(stat("/ptdir/sub/todo.txt", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 13,
          "the same file by its absolute path");
    check(chdir("..") == 0 && getcwd(cwd, sizeof(cwd)) && !strcmp(cwd, "/ptdir"), "chdir ..");
    check(stat("sub", &st) == 0 && S_ISDIR(st.st_mode), "stat of a directory");
    check(chdir("sub/todo.txt") == -1 && errno == ENOTDIR, "chdir into a file");
    {
        char c;
        struct stat ds;
        int dfd = open("sub", O_RDONLY | O_DIRECTORY);
        check(dfd >= 0 && fstat(dfd, &ds) == 0 && S_ISDIR(ds.st_mode), "open a directory to look at it");
        check(read(dfd, &c, 1) == -1 && errno == EISDIR, "read of a directory");
        close(dfd);
        check(open("sub", O_RDWR) == -1 && errno == EISDIR, "open a directory for writing");
        const char *others[] = { "/proc", "/dev", "/apps", "/" };
        for (int i = 0; i < 4; i++) {
            dfd = open(others[i], O_RDONLY);
            check(dfd >= 0 && read(dfd, &c, 1) == -1, others[i]);
            close(dfd);
        }
        check(open("/etc/passwd", O_RDONLY | O_DIRECTORY) == -1 && errno == ENOTDIR,
              "O_DIRECTORY on a file");
    }
    check(rmdir("sub") == -1 && errno == ENOTEMPTY, "rmdir of a full directory");
    check(unlink("sub") == -1 && errno == EISDIR, "unlink of a directory");
    check(unlink("sub/todo.txt") == 0 && rmdir("sub") == 0 && chdir("/") == 0 &&
          remove("ptdir") == 0 && access("ptdir", F_OK) != 0, "cleaning up");
    check(remove("ptdir") == -1 && errno == ENOENT, "remove of nothing");
    check(stat("/ptdir", &st) == -1 && errno == ENOENT, "gone");
    printf("directories: mkdir, chdir, getcwd, relative paths, rmdir work\n");

    /* 9b. The calls the file protocol gained for ext2, as RatFS answers
           them: sizes both ways, the modification time, no hard links,
           statvfs per filesystem, EXDEV and ENAMETOOLONG. */
    {
        const char *tp = "/pt-trunc.txt";
        int fd = open(tp, O_CREAT | O_RDWR | O_TRUNC, 0644);
        check(fd >= 0 && write(fd, "hello world", 11) == 11, "a file to truncate");
        check(ftruncate(fd, 100) == 0 && fstat(fd, &st) == 0 && st.st_size == 100,
              "ftruncate to a longer size");
        check(ftruncate(fd, 5) == 0 && fstat(fd, &st) == 0 && st.st_size == 5, "ftruncate to a shorter size");
        check(ftruncate(fd, 0) == 0 && fstat(fd, &st) == 0 && st.st_size == 0, "ftruncate to 0");
        check(truncate(tp, 20) == 0 && stat(tp, &st) == 0 && st.st_size == 20,
              "truncate by path");
        check(st.st_nlink == 1 && st.st_mtime <= time(NULL) && st.st_mtime + 60 > time(NULL),
              "RatFS stat: one link, the time of the last change");
        check(link(tp, "/pt-link.txt") == -1 && errno == EPERM, "RatFS: no hard links");
        check(utimes(tp, NULL) == 0 && utime(tp, NULL) == 0 &&
              utimensat(AT_FDCWD, tp, NULL, 0) == 0 && futimens(fd, NULL) == 0,
              "utimes, utime, utimensat, futimens");
        struct utimbuf ub = { 5, 1000000000 };
        check(utime(tp, &ub) == 0 && stat(tp, &st) == 0 && st.st_mtime == 1000000000, "utime: a time of ours");
        if (getuid() == 0) {            /* whose file it is not: now, if it may write; no other time */
            int w = -1;
            pid_t pid = fork();
            if (pid == 0) {
                if (setgid(1234) != 0 || setuid(1234) != 0) _exit(1);
                if (utime(tp, &ub) != -1 || errno != EPERM) _exit(2);
                if (utime(tp, NULL) != -1 || errno != EACCES) _exit(3);
                _exit(0);
            }
            check(waitpid(pid, &w, 0) == pid && w == 0, "utime by another user: refused");
            chmod(tp, 0666);
            pid = fork();
            if (pid == 0)
                _exit(setgid(1234) != 0 || setuid(1234) != 0 || utime(tp, NULL) != 0 || utime(tp, &ub) != -1);
            check(waitpid(pid, &w, 0) == pid && w == 0 && stat(tp, &st) == 0 && st.st_mtime > 1700000000,
                  "... but whoever may write sets it to now");
            /* The clock set an hour on: the file server follows within two seconds. */
            struct timeval tv;
            gettimeofday(&tv, NULL);
            tv.tv_sec += 3600;
            int set = settimeofday(&tv, NULL) == 0;
            sleep(3);
            int late = utime(tp, NULL) == 0 && stat(tp, &st) == 0 && st.st_mtime >= tv.tv_sec;
            gettimeofday(&tv, NULL);
            tv.tv_sec -= 3600;
            set = settimeofday(&tv, NULL) == 0 && set;      /* and back */
            sleep(3);
            check(set && late && utime(tp, NULL) == 0 && stat(tp, &st) == 0 &&
                  st.st_mtime < tv.tv_sec + 60, "a file's time follows the clock being set");
        }
        check(utimes("/pt-nothing", NULL) == -1 && errno == ENOENT, "utimes on a missing file");
        struct statvfs v, v2;
        check(statvfs("/", &v) == 0 && v.f_blocks > 0 && v.f_bfree <= v.f_blocks &&
              v.f_bsize > 0 && v.f_namemax == 255, "statvfs");
        check(fstatvfs(fd, &v2) == 0 && v2.f_blocks == v.f_blocks, "fstatvfs");
        check(rename(tp, "/dev/pt") == -1 && errno == EXDEV, "rename across filesystems");
        char lname[200];
        lname[0] = '/';
        memset(lname + 1, 'x', 150);
        lname[151] = '\0';
        check(open(lname, O_CREAT | O_WRONLY, 0644) == -1 && errno == ENAMETOOLONG,
              "RatFS: a 150-byte name");
        close(fd);
        check(unlink(tp) == 0, "cleaning up");
        printf("protocol: ftruncate both ways, truncate, utimes family, statvfs/fstatvfs, "
               "EPERM link, EXDEV, ENAMETOOLONG\n");
    }

    /* 10. posix_spawn with a command line, then waitpid; posix_spawnp
           finds programs in the folders of PATH. */
    char *args[] = { "argecho", "hello", "from posixtest", NULL };
    pid_t pid;
    int err = posix_spawn(&pid, ARGECHO, NULL, NULL, args, NULL);
    check(err == 0, "posix_spawn");
    int status = 0;
    if (err == 0)
        check(waitpid(pid, &status, 0) == pid, "waitpid");
    printf("posix_spawn(argecho): pid %d, exit status %d\n", (int)pid, WEXITSTATUS(status));
    check(WEXITSTATUS(status) == 3, "argecho's exit code is its argc");
    {
        char had[256] = "", dir[256];
        if (getenv("PATH"))
            snprintf(had, sizeof had, "%s", getenv("PATH"));
        snprintf(dir, sizeof dir, "/nowhere:%.*s", (int)(strrchr(ARGECHO, '/') - ARGECHO), ARGECHO);
        setenv("PATH", "/nowhere:/etc", 1);
        check(posix_spawnp(&pid, "argecho", NULL, NULL, args, NULL) == ENOENT, "posix_spawnp: not on PATH");
        setenv("PATH", dir, 1);
        status = 0;
        check(posix_spawnp(&pid, "argecho", NULL, NULL, args, NULL) == 0 && waitpid(pid, &status, 0) == pid &&
              WEXITSTATUS(status) == 3, "posix_spawnp looks through PATH");
        if (had[0])
            setenv("PATH", had, 1);
        else
            unsetenv("PATH");
    }
    /* No x bit: refused before anyone looks at the contents (even for
       root, who may run only what has some x bit). */
    check(copy_file("/welcome.txt", "/noexec.txt", 0644) == 0, "a file without an x bit");
    check(posix_spawn(&pid, "/noexec.txt", NULL, NULL, NULL, NULL) == EACCES,
          "a file without an x bit is not run");

    /* 11. What a child gets from its parent: the environment, the working
           directory, and descriptors changed by file actions (stdout into
           a file, stderr the same as stdout). */
    check(mkdir("/work", 0755) == 0 && chdir("/work") == 0, "a working directory for the child");
    setenv("GREETING", "hello from the parent", 1);
    posix_spawn_file_actions_t fa;
    check(posix_spawn_file_actions_init(&fa) == 0, "file actions init");
    posix_spawn_file_actions_addopen(&fa, 1, "out.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    err = posix_spawn(&pid, ARGECHO, &fa, NULL, args, environ);
    posix_spawn_file_actions_destroy(&fa);
    check(err == 0 && waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == 3,
          "spawn with file actions");
    char captured[512] = { 0 };
    int ofd = open("out.txt", O_RDONLY);
    ssize_t got = ofd >= 0 ? read(ofd, captured, sizeof(captured) - 1) : -1;
    if (ofd >= 0)
        close(ofd);
    check(got > 0 && strstr(captured, "[from posixtest]"), "the child's stdout went to out.txt");
    check(strstr(captured, "GREETING=hello from the parent") != NULL, "the child got the environment");
    check(strstr(captured, "cwd=/work") != NULL, "the child got the working directory");
    check(strstr(captured, "this went to stderr") != NULL, "the child's stderr followed (dup2)");
    check(strstr(captured, "RAT_") == NULL, "the child did not see the startup variables");
    printf("child output captured in /work/out.txt (%d bytes):\n%s", (int)got, captured);

    /* An explicit environment replaces ours. */
    char *only[] = { "PLAIN=yes", NULL };
    err = posix_spawn(&pid, ARGECHO, NULL, NULL, args, only);
    check(err == 0 && waitpid(pid, &status, 0) == pid, "spawn with its own environment");
    unlink("out.txt");
    chdir("/");
    rmdir("/work");

    /* 11b. Pipes between processes: posix_spawn moves a pipe to the pty
            service when a child gets an end. The parent's own ends are
            close-on-exec, so a child holds only the ends it was given. */
    {
        static char pbuf[110000];
        int p1[2], p2[2], p3[2];
        posix_spawn_file_actions_t pa;
        check(pipe(p1) == 0, "pipe for a child");
        check(fcntl(p1[0], F_SETFD, FD_CLOEXEC) == 0 && fcntl(p1[0], F_GETFD) == FD_CLOEXEC,
              "F_SETFD FD_CLOEXEC, F_GETFD shows it");
        char *echo_args[] = { "echo", "piped", "hello", NULL };
        posix_spawn_file_actions_init(&pa);
        posix_spawn_file_actions_adddup2(&pa, p1[1], 1);
        posix_spawn_file_actions_addclose(&pa, p1[1]);
        err = posix_spawn(&pid, "/bin/echo", &pa, NULL, echo_args, NULL);
        posix_spawn_file_actions_destroy(&pa);
        close(p1[1]);
        size_t got_p = 0;
        ssize_t r;
        while (err == 0 && (r = read(p1[0], pbuf + got_p, sizeof pbuf - got_p)) > 0)
            got_p += (size_t)r;
        check(err == 0 && got_p == 12 && !memcmp(pbuf, "piped hello\n", 12),
              "a child's stdout into a pipe, then end of file");
        struct stat pst;
        check(fstat(p1[0], &pst) == 0 && S_ISFIFO(pst.st_mode), "fstat: the shared pipe is a FIFO");
        check(waitpid(pid, &status, 0) == pid && WEXITSTATUS(status) == 0, "the child exited 0");
        close(p1[0]);

        /* echo a b c | cat | cat, read by us */
        check(pipe(p1) == 0 && pipe(p2) == 0 && pipe(p3) == 0, "three pipes");
        int all[6] = { p1[0], p1[1], p2[0], p2[1], p3[0], p3[1] };
        for (int i = 0; i < 6; i++)
            fcntl(all[i], F_SETFD, FD_CLOEXEC);
        char *abc[] = { "echo", "a", "b", "c", NULL }, *cat_args[] = { "cat", NULL };
        pid_t kids[3];
        int ins[3] = { -1, p1[0], p2[0] }, outs[3] = { p1[1], p2[1], p3[1] }, started = 0;
        for (int i = 0; i < 3; i++) {
            posix_spawn_file_actions_init(&pa);
            if (ins[i] >= 0)
                posix_spawn_file_actions_adddup2(&pa, ins[i], 0);
            posix_spawn_file_actions_adddup2(&pa, outs[i], 1);
            started += posix_spawn(&kids[i], i ? "/bin/cat" : "/bin/echo", &pa, NULL, i ? cat_args : abc,
                                   NULL) == 0;
            posix_spawn_file_actions_destroy(&pa);
        }
        for (int i = 0; i < 6; i++)
            if (all[i] != p3[0])
                close(all[i]);
        got_p = 0;
        while ((r = read(p3[0], pbuf + got_p, sizeof pbuf - got_p)) > 0)
            got_p += (size_t)r;
        check(started == 3 && got_p == 6 && !memcmp(pbuf, "a b c\n", 6), "echo a b c | cat | cat");
        int waited = 0;
        for (int i = 0; i < 3; i++)
            waited += waitpid(kids[i], &status, 0) == kids[i];
        check(waited == 3, "all three ended");
        close(p3[0]);

        /* 100000 bytes through a pipe: the writer waits while it is full */
        int bf = open("/pipe.bin", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        for (int i = 0; i < 100000; i++)
            pbuf[i] = (char)('a' + i % 26);
        check(bf >= 0 && write(bf, pbuf, 100000) == 100000, "a 100000-byte file");
        close(bf);
        check(pipe(p1) == 0, "pipe for cat");
        fcntl(p1[0], F_SETFD, FD_CLOEXEC);
        char *cat_file[] = { "cat", "/pipe.bin", NULL };
        posix_spawn_file_actions_init(&pa);
        posix_spawn_file_actions_adddup2(&pa, p1[1], 1);
        posix_spawn_file_actions_addclose(&pa, p1[1]);
        err = posix_spawn(&pid, "/bin/cat", &pa, NULL, cat_file, NULL);
        posix_spawn_file_actions_destroy(&pa);
        close(p1[1]);
        memset(pbuf, 0, sizeof pbuf);
        got_p = 0;
        while (err == 0 && (r = read(p1[0], pbuf + got_p, sizeof pbuf - got_p)) > 0)
            got_p += (size_t)r;
        int same = got_p == 100000;
        for (int i = 0; same && i < 100000; i++)
            same = pbuf[i] == (char)('a' + i % 26);
        check(same, "cat of 100000 bytes through a pipe, every byte in order");
        waitpid(pid, &status, 0);
        close(p1[0]);
        unlink("/pipe.bin");

        /* The reader goes away: EPIPE */
        check(pipe(p1) == 0, "pipe for a reader that leaves");
        fcntl(p1[1], F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_init(&pa);
        posix_spawn_file_actions_adddup2(&pa, p1[0], 0);
        err = posix_spawn(&pid, "/bin/echo", &pa, NULL, echo_args, NULL);
        posix_spawn_file_actions_destroy(&pa);
        close(p1[0]);
        check(err == 0 && waitpid(pid, &status, 0) == pid, "a child that never reads");
        check(write(p1[1], "x", 1) == -1 && errno == EPIPE, "its pipe: EPIPE once it has ended");
        close(p1[1]);
        printf("pipes between processes: a child's output, echo | cat | cat, 100000 bytes, EPIPE\n");
    }

    /* 11b2. popen, pclose, system: a command line through /bin/sh -c. */
    {
        char line[256] = { 0 };
        FILE *pr = popen("echo popen says hi; echo second line", "r");
        check(pr != NULL, "popen for reading");
        int lines = 0;
        while (pr && fgets(line, sizeof line, pr))
            if (++lines == 1)
                check(strcmp(line, "popen says hi\n") == 0, "popen: the command's first line");
        check(lines == 2, "popen: both lines, then end of file");
        int st = pr ? pclose(pr) : -1;
        check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "pclose: the exit status, 0");

        pr = popen("exit 7", "r");
        st = pr ? pclose(pr) : -1;
        check(WIFEXITED(st) && WEXITSTATUS(st) == 7, "pclose: exit 7");

        /* 50000 bytes through a pipe that holds less: cat waits for us */
        pr = popen("cat /bin/sh | wc -c", "r");
        long sh_size = -1;
        struct stat shst;
        check(pr && fscanf(pr, "%ld", &sh_size) == 1 && stat("/bin/sh", &shst) == 0 &&
              sh_size == (long)shst.st_size, "popen of a pipeline: cat | wc -c");
        if (pr)
            pclose(pr);

        FILE *pw = popen("tr a-z A-Z > /popen.txt", "w");
        check(pw != NULL, "popen for writing");
        if (pw) {
            for (int i = 0; i < 2000; i++)
                fputs("written through popen\n", pw);
            st = pclose(pw);                /* tr sees end of file, writes, exits */
            check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "pclose of a writer");
        }
        int pfd = open("/popen.txt", O_RDONLY);
        memset(line, 0, sizeof line);
        check(pfd >= 0 && read(pfd, line, 22) == 22 && !strcmp(line, "WRITTEN THROUGH POPEN\n") &&
              lseek(pfd, 0, SEEK_END) == 2000 * 22, "a popen writer: all 2000 lines reached tr");
        if (pfd >= 0)
            close(pfd);
        unlink("/popen.txt");

        errno = 0;
        check(popen("true", "x") == NULL && errno == EINVAL, "popen: a bad mode is EINVAL");
        FILE *plain = fopen("/etc/os-release", "r");
        check(plain && pclose(plain) == -1 && errno == ECHILD, "pclose of a stream popen did not open");
        if (plain)
            fclose(plain);

        check(system(NULL) != 0, "system(NULL): there is a shell");
        st = system("test -d /bin && exit 3");
        check(WIFEXITED(st) && WEXITSTATUS(st) == 3, "system: the exit status");
        st = system("no-such-command-here 2>/dev/null");
        check(WIFEXITED(st) && WEXITSTATUS(st) == 127, "system: a missing command is 127");
        printf("popen: read, a pipeline, write, exit statuses; system\n");
    }

    /* 11c. waitpid without waiting, and for any child: a cat that runs
            until we close its input. */
    {
        int wp[2];
        posix_spawn_file_actions_t wa;
        check(pipe(wp) == 0, "pipe for a cat that waits");
        fcntl(wp[1], F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_init(&wa);
        posix_spawn_file_actions_adddup2(&wa, wp[0], 0);
        posix_spawn_file_actions_addopen(&wa, 1, "/dev/null", O_WRONLY, 0);
        char *cat_args[] = { "cat", NULL };
        err = posix_spawn(&pid, "/bin/cat", &wa, NULL, cat_args, NULL);
        posix_spawn_file_actions_destroy(&wa);
        close(wp[0]);
        check(err == 0 && waitpid(pid, &status, WNOHANG) == 0, "WNOHANG: 0 while it runs");
        check(waitpid(-1, &status, WNOHANG) == 0, "WNOHANG for any child: 0 as well");
        close(wp[1]);
        check(waitpid(-1, &status, 0) == pid && WEXITSTATUS(status) == 0, "waitpid(-1) gets it once it ends");
        check(waitpid(-1, &status, WNOHANG) == -1 && errno == ECHILD, "no children left: ECHILD");
        char *t_args[] = { "cat", "/nonexistent", NULL };
        posix_spawn_file_actions_init(&wa);
        posix_spawn_file_actions_addopen(&wa, 2, "/dev/null", O_WRONLY, 0);
        err = posix_spawn(&pid, "/bin/cat", &wa, NULL, t_args, NULL);
        posix_spawn_file_actions_destroy(&wa);
        check(err == 0 && wait(&status) == pid && WEXITSTATUS(status) == 1, "wait(): any child, its status");
        printf("waitpid: WNOHANG, any child, ECHILD, wait()\n");
    }

    /* 11c. Regular expressions, fnmatch and glob (newlib's libc/posix). */
    {
        regex_t re;
        regmatch_t m[3];
        check(regcomp(&re, "^([a-z]+)-([0-9]+)$", REG_EXTENDED) == 0, "regcomp (extended)");
        check(regexec(&re, "abc-42", 3, m, 0) == 0 && m[1].rm_so == 0 && m[1].rm_eo == 3 &&
              m[2].rm_so == 4 && m[2].rm_eo == 6, "regexec with groups");
        check(regexec(&re, "abc-x", 0, NULL, 0) == REG_NOMATCH, "regexec: no match");
        regfree(&re);
        check(regcomp(&re, "a\\{2\\}b", 0) == 0 && regexec(&re, "xaab", 0, NULL, 0) == 0 &&
              regexec(&re, "xab", 0, NULL, 0) == REG_NOMATCH, "a basic expression with a count");
        regfree(&re);
        check(regcomp(&re, "hello", REG_ICASE | REG_NOSUB) == 0 &&
              regexec(&re, "Say HeLLo", 0, NULL, 0) == 0, "REG_ICASE");
        regfree(&re);
        char rerr[64];
        int bad = regcomp(&re, "a(", REG_EXTENDED);
        check(bad != 0 && regerror(bad, &re, rerr, sizeof rerr) > 0, "a bad expression, and its message");
        check(fnmatch("*.txt", "a.txt", 0) == 0 && fnmatch("*.txt", "a.c", 0) == FNM_NOMATCH &&
              fnmatch("[ab]?", "bz", 0) == 0 && fnmatch("*", "a/b", FNM_PATHNAME) == FNM_NOMATCH,
              "fnmatch");
        glob_t g;
        check(glob("/etc/os-rel*", 0, NULL, &g) == 0 && g.gl_pathc == 1 &&
              !strcmp(g.gl_pathv[0], "/etc/os-release"), "glob /etc/os-rel*");
        globfree(&g);
        check(glob("/etc/no-such-*", 0, NULL, &g) == GLOB_NOMATCH, "glob with no match");
        printf("regex, fnmatch, glob: %s\n", rerr);
    }

    /* 12. Reading a directory. */
    DIR *d = opendir("/bin");
    int programs = 0, saw_sh = 0;
    struct dirent *e;
    while (d && (e = readdir(d)) != NULL) {
        programs++;
        if (!strcmp(e->d_name, "sh") && e->d_type == DT_REG)
            saw_sh = 1;
    }
    if (d) {
        rewinddir(d);
        check(readdir(d) != NULL, "rewinddir");
        closedir(d);
    }
    check(d && programs >= 3 && saw_sh, "readdir /bin");
    check(opendir("/welcome.txt") == NULL && errno == ENOTDIR, "opendir of a file");
    printf("readdir: /bin holds %d programs\n", programs);

    /* 13. Threads (docs/threads.md). */
    pthread_t th[4];
    int started = 0, thread_bad = 0;
    errno = 7;
    for (int i = 0; i < 4; i++)
        if (pthread_create(&th[i], NULL, thread_work, (void *)(intptr_t)(i + 1)) == 0)
            started++;
        else
            break;
    check(started == 4, "four threads started");
    for (int i = 0; i < started; i++) {
        void *r = NULL;
        pthread_join(th[i], &r);
        thread_bad += (int)(intptr_t)r;
    }
    check(errno == 7, "each thread has its own errno");
    check(started == 4 && thread_bad == 0,
          "threads: their own errno and strtok; malloc, stdio and files side by side");
    printf("threads: %d ran side by side, %d problem(s)\n", started, thread_bad);

    /* 13b. Signals and threads: pthread_kill reaches the thread named,
       raise() the thread that calls it; each thread has its own blocked
       set (a new one starts with its creator's), and a signal for the
       process goes to a thread that does not block it; sigwait takes a
       blocked signal without a handler; sigtimedwait gives up. */
    {
        struct sigaction sa, old1, old2;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_thread_signal;
        sigaction(SIGUSR1, &sa, &old1);
        sigaction(SIGUSR2, &sa, &old2);
        pthread_t t;
        void *r;

        thread_hits = 0;
        spin_go = 0;
        check(pthread_create(&t, NULL, spin_until_hit, NULL) == 0, "a thread to signal");
        while (!spin_go)
            usleep(1000);
        check(pthread_kill(t, SIGUSR1) == 0, "pthread_kill");
        pthread_join(t, NULL);
        check(thread_hits == 1 && pthread_equal(ran_on, t), "pthread_kill: the handler ran on that thread");

        thread_hits = 0;
        check(pthread_create(&t, NULL, raise_here, NULL) == 0 && pthread_join(t, &r) == 0 && r == NULL,
              "raise in a thread: the handler runs on it");

        sigset_t usr2, saved;
        sigemptyset(&usr2);
        sigaddset(&usr2, SIGUSR2);
        pthread_sigmask(SIG_BLOCK, &usr2, &saved);
        thread_hits = 0;
        spin_go = 0;
        pthread_create(&t, NULL, spin_until_hit, &usr2);    /* it unblocks SIGUSR2 */
        while (!spin_go)
            usleep(1000);
        kill(getpid(), SIGUSR2);
        pthread_join(t, NULL);
        check(thread_hits == 1 && pthread_equal(ran_on, t),
              "a signal for the process: the thread that does not block it takes it");
        sigset_t now;
        pthread_sigmask(SIG_BLOCK, NULL, &now);
        check(sigismember(&now, SIGUSR2), "the thread's mask was its own: ours still blocks SIGUSR2");

        siginfo_t si;
        memset(&si, 0, sizeof si);
        raise(SIGUSR2);                 /* blocked: pending for us */
        check(sigwaitinfo(&usr2, &si) == SIGUSR2 && si.si_signo == SIGUSR2 && si.si_pid == getpid() &&
              si.si_code == SI_USER, "sigwaitinfo takes a pending signal, with who sent it");
        struct timespec ts = { 0, 60 * 1000000L };
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        int w = sigtimedwait(&usr2, NULL, &ts);
        int werr = errno;
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        check(w == -1 && werr == EAGAIN && ms >= 50, "sigtimedwait: EAGAIN when the time is up");
        pthread_sigmask(SIG_SETMASK, &saved, NULL);

        sigset_t usr1;
        sigemptyset(&usr1);
        sigaddset(&usr1, SIGUSR1);
        pthread_sigmask(SIG_BLOCK, &usr1, &saved);  /* every thread blocks it */
        int got = 0;
        thread_hits = 0;
        pthread_create(&t, NULL, wait_for_usr1, &got);
        usleep(50000);
        kill(getpid(), SIGUSR1);
        pthread_join(t, NULL);
        check(got == SIGUSR1 && thread_hits == 0, "sigwait in a thread takes it; no handler runs");
        pthread_sigmask(SIG_SETMASK, &saved, NULL);
        check(pthread_kill(pthread_self(), 0) == 0, "pthread_kill with 0: only a check");

        /* ignored by default, but blocked: it waits for sigwait (libdaemon's
           SIGCONT, a SIGCHLD loop); unblocked, it is dropped */
        sigset_t dflt;
        sigemptyset(&dflt);
        sigaddset(&dflt, SIGCONT);
        sigaddset(&dflt, SIGCHLD);
        pthread_sigmask(SIG_BLOCK, &dflt, &saved);
        kill(getpid(), SIGCONT);
        kill(getpid(), SIGCHLD);
        struct timespec zero = { 0, 0 };
        int a1 = sigtimedwait(&dflt, NULL, &zero), a2 = sigtimedwait(&dflt, NULL, &zero);
        check((a1 == SIGCONT && a2 == SIGCHLD) || (a1 == SIGCHLD && a2 == SIGCONT),
              "a blocked SIGCONT and SIGCHLD wait for sigwait (ignored only by default)");
        kill(getpid(), SIGCHLD);
        pthread_sigmask(SIG_SETMASK, &saved, NULL);
        sigset_t pend;
        sigpending(&pend);
        check(!sigismember(&pend, SIGCHLD), "... and unblocked, it is dropped");

        sigaction(SIGUSR1, &old1, NULL);
        sigaction(SIGUSR2, &old2, NULL);
        printf("signals and threads: pthread_kill, raise, per-thread masks, sigwait, "
               "sigwaitinfo, sigtimedwait\n");
    }

    /* 14. Users and permissions. Root first, then a copy of us as user
           jack, which cannot become root again (so it is another process). */
    check(getuid() == 0 && geteuid() == 0, "we started as root");
    /* A root-only 0600 file for the permission checks here and in the child,
       made fresh so the test depends on no file already on the disk. */
    int sfd = open("/rootonly.txt", O_WRONLY | O_CREAT | O_TRUNC, 0600);
    check(sfd >= 0 && write(sfd, "secret\n", 7) == 7, "a root-only 0600 file");
    if (sfd >= 0)
        close(sfd);
    check(access("/rootonly.txt", R_OK | W_OK) == 0, "root may read and write anything");
    check(access("/noexec.txt", X_OK) == -1 && errno == EACCES,
          "but run only what has an x bit");
    unlink("/noexec.txt");
    char *user_args[] = { "posixtest", "as-user", NULL };
    int user_err;
    check(run(SELF, user_args, &user_err) == 0, "the checks as user jack");
    unlink("/rootonly.txt");

    /* sudo on a terminal (root is not asked): the program is the sudo
       service's child, and sudo hands it our terminal (ptyd asks the
       kernel, RAT_PROC_JOINED), then waits for it. The Settings panels run
       their changes this way (lib/rootrun). */
    {
        int m, s2;
        pid_t sp;
        check(openpty(&m, &s2, NULL, NULL, NULL) == 0, "a terminal for sudo");
        fcntl(m, F_SETFD, FD_CLOEXEC);
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, s2, 0);
        posix_spawn_file_actions_adddup2(&fa, s2, 1);
        posix_spawn_file_actions_adddup2(&fa, s2, 2);
        char *sargs[] = { "sudo", "/bin/sh", "-c", "echo sudo-on-a-terminal in $(pwd).", NULL };
        char was[256];
        check(getcwd(was, sizeof was) && chdir("/usr/share") == 0, "into /usr/share");
        int err = posix_spawn(&sp, "/bin/sudo", &fa, NULL, sargs, NULL);
        check(chdir(was) == 0, "and back");
        posix_spawn_file_actions_destroy(&fa);
        close(s2);
        fcntl(m, F_SETFL, fcntl(m, F_GETFL) | O_NONBLOCK);
        char sbuf[512];
        size_t got = 0;
        int st = -1, ended = 0;
        for (int i = 0; i < 500 && !ended; i++) {   /* 5 s at most */
            ssize_t n = read(m, sbuf + got, sizeof sbuf - 1 - got);
            if (n > 0)
                got += (size_t)n;
            else
                usleep(10000);
            ended = !err && waitpid(sp, &st, WNOHANG) == sp;
        }
        ssize_t n;
        while (got < sizeof sbuf - 1 && (n = read(m, sbuf + got, sizeof sbuf - 1 - got)) > 0)
            got += (size_t)n;
        sbuf[got] = '\0';
        close(m);
        check(err == 0 && ended && WIFEXITED(st) && WEXITSTATUS(st) == 0,
              "sudo on a terminal: it ran the program and waited for it");
        check(strstr(sbuf, "sudo-on-a-terminal") != NULL, "... which wrote on our terminal");
        check(strstr(sbuf, "in /usr/share.") != NULL, "... in the folder sudo was run in");
        if (!strstr(sbuf, "in /usr/share."))
            printf("sudo said: %s\n", sbuf);
    }

    unlink("notes.txt");
    unlink("redirect.txt");

    if (failures) {
        printf("%d POSIX check(s) FAILED\n", failures);
        return 1;
    }
    printf("all POSIX checks passed\n");
    return 0;
}
