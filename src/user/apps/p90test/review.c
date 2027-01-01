/*
 * review.c - what the review of the C library found (2026-12-31): threads
 * together with fork, files several processes write, signals that come at a
 * bad moment, pipes that are full. Part of p90test.
 *
 * Several of these used to hang, so each runs in a process of its own with a
 * time limit. It returns 0 if all is well, or the number of what was not.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <pty.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

#include "review.h"

#define F "/tmp/p90review.txt"

static volatile sig_atomic_t came;
static void note(int sig) { (void)sig; came++; }

static void on_signal(int sig, void (*handler)(int), int flags)
{
    struct sigaction a;
    memset(&a, 0, sizeof a);
    a.sa_handler = handler;
    a.sa_flags = flags;
    sigaction(sig, &a, NULL);
}

static void every_ms(long ms)
{
    struct itimerval it = { { 0, ms * 1000 }, { 0, ms * 1000 } };
    setitimer(ITIMER_REAL, &it, NULL);
}

/* ---- descriptors and files --------------------------------------------- */

#define BIG (1 << 20)
static int shared_fd;

static void *write_big(void *arg)
{
    char *b = malloc(BIG);
    memset(b, 'A', BIG);
    ssize_t n = write(shared_fd, b, BIG);
    n += write(shared_fd, "TAIL", 4);
    free(b);
    return n == BIG + 4 ? arg : NULL;
}

/* The first fork used to move the open files' table under the writer. */
static int fork_while_writing(void)
{
    shared_fd = open(F, O_RDWR | O_CREAT | O_TRUNC, 0644);
    pthread_t t;
    if (shared_fd < 0 || pthread_create(&t, NULL, write_big, NULL)) return 1;
    usleep(3000);
    pid_t p = fork();
    if (!p) _exit(0);
    waitpid(p, NULL, 0);
    pthread_join(t, NULL);
    struct stat st;
    char tail[4];
    if (fstat(shared_fd, &st) || st.st_size != BIG + 4) return 2;
    return pread(shared_fd, tail, 4, BIG) == 4 && !memcmp(tail, "TAIL", 4) ? 0 : 3;
}

/* Four processes write through one description: nothing overwritten. */
static int write_together(void)
{
    int fd = open(F, O_RDWR | O_CREAT | O_TRUNC, 0644);
    for (int k = 0; k < 4; k++)
        if (!fork()) {
            char b[10];
            memset(b, 'a' + k, sizeof b);
            for (int i = 0; i < 250; i++)
                if (write(fd, b, sizeof b) != sizeof b) _exit(1);
            _exit(0);
        }
    while (wait(NULL) > 0)
        ;
    static char all[10001];
    if (pread(fd, all, sizeof all, 0) != 10000) return 1;
    int n[4] = { 0 };
    for (int i = 0; i < 10000; i++)
        if (all[i] >= 'a' && all[i] <= 'd') n[all[i] - 'a']++;
    return n[0] == 2500 && n[1] == 2500 && n[2] == 2500 && n[3] == 2500 ? 0 : 2;
}

static int append_position(void)
{
    int fd = open(F, O_RDWR | O_CREAT | O_TRUNC | O_APPEND, 0644);
    if (write(fd, "0123456789", 10) != 10 || lseek(fd, 0, SEEK_CUR) != 10) return 1;
    FILE *f = fopen(F, "a");
    fputs("xx", f);
    fflush(f);
    return ftell(f) == 12 ? 0 : 2;
}

static char at_byte(long i) { return (char)(i * 7 + i / 251 + 1); }

/* The file cut to `size` and grown again: what is before stays, what is
   behind reads as zeros. */
static int cut_to(int fd, long size, const long *pieces, int n, long len)
{
    static char b[8192];
    struct stat st;
    if (ftruncate(fd, size) || fstat(fd, &st) || st.st_size != size) return 1;
    if (ftruncate(fd, size + 20000)) return 2;
    if (pread(fd, b, sizeof b, size) != sizeof b) return 3;
    for (unsigned i = 0; i < sizeof b; i++)
        if (b[i]) return 4;
    if (ftruncate(fd, size)) return 5;
    for (int k = 0; k < n; k++) {
        ssize_t want = pieces[k] >= size ? 0 : pieces[k] + len > size ? size - pieces[k] : len;
        if (pread(fd, b, len, pieces[k]) != want) return 6;
        for (ssize_t i = 0; i < want; i++)
            if (b[i] != at_byte(pieces[k] + i)) return 7;
    }
    return 0;
}

/* RatFS could only empty a file. Pieces in every kind of block: direct, and
   in the indirect and double-indirect trees; the blocks must come back. */
static int shorten(void)
{
    static const long pieces[] = { 0, 40000, 60000, 300000, 4100000, 4300000, 9000000 };
    static const long sizes[] = { 9000001, 4300000, 4202497, 4202496, 4101000, 300010, 53248, 49152,
                                  49151, 4096, 5 };
    enum { N = sizeof pieces / sizeof *pieces, LEN = 5000 };
    int fd = open("/p90review.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return 1;
    struct statvfs before, after;
    if (fstatvfs(fd, &before)) return 2;
    int r = 0;
    for (int k = 0; k < N && !r; k++) {
        char b[LEN];
        for (int i = 0; i < LEN; i++) b[i] = at_byte(pieces[k] + i);
        if (pwrite(fd, b, LEN, pieces[k]) != LEN) r = 3;
    }
    for (unsigned s = 0; s < sizeof sizes / sizeof *sizes && !r; s++) {
        r = cut_to(fd, sizes[s], pieces, N, LEN);
        if (r) r += 10 * (int)(s + 1);
    }
    if (!r && (ftruncate(fd, 0) || fstatvfs(fd, &after) || after.f_bfree != before.f_bfree)) r = 9;
    close(fd);
    unlink("/p90review.dat");
    return r;
}

/* ---- signals ------------------------------------------------------------- */

static void stat_in_handler(int sig)
{
    struct stat st;
    (void)sig;
    came++;
    stat("/tmp", &st);
}

/* stat() in a handler that interrupted stat() waited for its own lock. */
static int stat_and_signals(void)
{
    struct stat st;
    on_signal(SIGALRM, stat_in_handler, SA_RESTART);
    every_ms(1);
    for (int i = 0; i < 4000; i++)
        if (stat("/tmp", &st)) return 1;
    every_ms(0);
    return came > 3 ? 0 : 2;
}

/* A handler without SA_RESTART: calls on files do not fail for it. */
static int files_and_signals(void)
{
    on_signal(SIGALRM, note, 0);
    every_ms(1);
    int bad = 0;
    for (int i = 0; i < 400; i++) {
        int fd = open(F, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) || st.st_size || write(fd, "0123456789", 10) != 10 || close(fd))
            bad++;
    }
    every_ms(0);
    return bad ? 1 : 0;
}

static volatile int stop;
static void *stat_all_the_time(void *arg)
{
    struct stat st;
    while (!stop) stat("/tmp", &st);
    return arg;
}

/* The child of a fork made while another thread was in stat(). */
static int fork_and_stat(void)
{
    pthread_t t;
    struct stat st;
    pthread_create(&t, NULL, stat_all_the_time, NULL);
    for (int i = 0; i < 60; i++) {
        pid_t p = fork();
        if (!p) _exit(stat("/tmp", &st) != 0);
        int w = -1;
        if (waitpid(p, &w, 0) != p || w) return 1;
    }
    stop = 1;
    pthread_join(t, NULL);
    return 0;
}

static int wait_and_sigchld(void)
{
    on_signal(SIGCHLD, note, 0);
    for (int i = 0; i < 20; i++) {
        pid_t p = fork();
        if (!p) { usleep(3000); _exit(4); }
        int w = 0;
        if (waitpid(p, &w, 0) != p || !WIFEXITED(w) || WEXITSTATUS(w) != 4) return 1;
    }
    return 0;
}

static void collect(int sig)
{
    int w;
    (void)sig;
    while (waitpid(-1, &w, WNOHANG) > 0) came++;
}

/* The usual handler: at its SIGCHLD the child can be collected already. */
static int collect_in_handler(void)
{
    on_signal(SIGCHLD, collect, SA_RESTART);
    for (int i = 1; i <= 10; i++) {
        pid_t p = fork();
        if (!p) { pause(); _exit(0); }
        usleep(3000);
        kill(p, SIGKILL);
        for (int k = 0; k < 100 && came < i; k++) usleep(5000);
        if (came != i) return i;
    }
    return 0;
}

/* SIGCHLD ignored: children go by themselves (64 is all there is room for). */
static int nobody_waits(void)
{
    signal(SIGCHLD, SIG_IGN);
    for (int i = 0; i < 100; i++) {
        pid_t p = fork();
        for (int k = 0; p < 0 && k < 50; k++) { usleep(10000); p = fork(); }
        if (p < 0) return 1;
        if (!p) _exit(0);
    }
    return wait(NULL) == -1 && errno == ECHILD ? 0 : 2;
}

static int abort_is_a_signal(void)
{
    for (int how = 0; how < 3; how++) {
        pid_t p = fork();
        if (!p) {
            sigset_t s;
            sigemptyset(&s);
            sigaddset(&s, SIGABRT);
            if (how == 0) signal(SIGABRT, note);
            if (how == 1) signal(SIGABRT, SIG_IGN);
            if (how == 2) sigprocmask(SIG_BLOCK, &s, NULL);
            abort();
        }
        int w = 0;
        waitpid(p, &w, 0);
        if (!WIFSIGNALED(w) || WTERMSIG(w) != SIGABRT) return how + 1;
    }
    return 0;
}

static int sem_and_signal(void)
{
    sem_t s;
    sem_init(&s, 0, 0);
    on_signal(SIGALRM, note, 0);
    alarm(1);
    return sem_wait(&s) == -1 && errno == EINTR ? 0 : 1;
}

/* ---- pipes, terminals, memory --------------------------------------------- */

static void *open_to_read(void *arg)
{
    char c;
    int fd = open(arg, O_RDONLY);
    return fd >= 0 && read(fd, &c, 1) == 1 ? arg : NULL;
}

/* One thread opens a FIFO to read, another to write: they met never. */
static int fifo_in_threads(void)
{
    static char name[] = "/tmp/p90review.fifo";
    unlink(name);
    if (mkfifo(name, 0600)) return 1;
    pthread_t t;
    void *got = NULL;
    pthread_create(&t, NULL, open_to_read, name);
    usleep(50000);
    int fd = open(name, O_WRONLY);
    if (fd < 0 || write(fd, "x", 1) != 1) return 2;
    pthread_join(t, &got);
    unlink(name);
    return got ? 0 : 3;
}

/* A full pipe between two processes, with O_NONBLOCK: EAGAIN, and poll()
   knows it; room again when the other side reads. */
static int full_pipe(void)
{
    int p[2], go[2];
    if (pipe(p) || pipe(go)) return 1;
    pid_t c = fork();
    if (!c) {
        char b[4096];
        ssize_t n, all = 0;
        close(p[1]);
        close(go[1]);
        if (read(go[0], b, 1) != 1) _exit(1);
        while (all < 5000 && (n = read(p[0], b, sizeof b)) > 0) all += n;
        read(go[0], b, 1);
        _exit(0);
    }
    close(p[0]);
    close(go[0]);
    fcntl(p[1], F_SETFL, O_NONBLOCK);
    static const char b[1000];
    long all = 0;
    ssize_t n;
    while ((n = write(p[1], b, sizeof b)) > 0 && all < 2000000) all += n;
    if (n != -1 || errno != EAGAIN) return 2;
    struct pollfd q = { p[1], POLLOUT, 0 };
    if (poll(&q, 1, 0) != 0) return 3;
    if (write(go[1], "g", 1) != 1) return 4;
    if (poll(&q, 1, 3000) != 1 || !(q.revents & POLLOUT)) return 5;
    if (write(p[1], b, sizeof b) != sizeof b) return 6;
    if (write(go[1], "g", 1) != 1) return 7;
    waitpid(c, NULL, 0);
    signal(SIGPIPE, SIG_IGN);
    return poll(&q, 1, 0) == 1 && (q.revents & POLLERR) ? 0 : 8;
}

/* readv with bytes for its first buffer only: those, and no waiting. */
static int readv_does_not_wait(void)
{
    int p[2];
    char x[4], y[100];
    struct iovec v[2] = { { x, 4 }, { y, 100 } };
    if (pipe(p) || write(p[1], "abcd", 4) != 4) return 1;
    pid_t c = fork();                   /* (it holds the write end open) */
    if (!c) { sleep(5); _exit(0); }
    if (readv(p[0], v, 2) != 4) return 2;
    if (write(p[1], "efghijk", 7) != 7 || readv(p[0], v, 2) != 7 || memcmp(y, "ijk", 3)) return 3;
    kill(c, SIGKILL);
    return 0;
}

/* Ctrl-D, seen by poll() first: read() still has to give the 0, once. */
static int end_of_file_and_poll(void)
{
    int m, s;
    char b[16];
    if (openpty(&m, &s, NULL, NULL, NULL)) return 1;
    struct pollfd q = { s, POLLIN, 0 };
    if (write(m, "\4", 1) != 1) return 2;
    if (poll(&q, 1, 2000) != 1 || q.revents != POLLIN) return 3;
    if (read(s, b, sizeof b) != 0) return 4;
    if (poll(&q, 1, 50) != 0) return 5;
    if (write(m, "hi\n", 3) != 3 || poll(&q, 1, 2000) != 1) return 6;
    return read(s, b, sizeof b) == 3 ? 0 : 7;
}

static int shared_memory(void)
{
    int *m = mmap(NULL, 5000, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED || m[0] || m[1100]) return 1;
    pid_t p = fork();
    if (!p) {
        m[1100] = 5;
        _exit(0);
    }
    waitpid(p, NULL, 0);
    if (m[1100] != 5 || munmap(m, 5000)) return 2;
    /* The descriptor of an anonymous one means nothing. */
    void *a = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, 0, 0);
    return a != MAP_FAILED && !munmap(a, 4096) ? 0 : 3;
}

/* access() asks for the real user, open() for the effective one. */
static int access_real_user(void)
{
    if (getuid()) return 0;
    int fd = open(F, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0 || chmod(F, 0600) || seteuid(1234)) return 1;
    return access(F, R_OK) == 0 && open(F, O_RDONLY) == -1 && errno == EACCES ? 0 : 2;
}

static int file_numbers(void)
{
    struct stat st;
    return sizeof st.st_ino == 8 && sizeof st.st_dev == 8 ? 0 : 1;
}

/* Page tables that became empty are freed: not while another thread, perhaps
   on another processor, puts something into the same one. */
static void *map_all_the_time(void *arg)
{
    unsigned r = (unsigned)(size_t)arg * 7919 + 1;
    for (int i = 0; i < 3000; i++) {
        r = r * 1103515245 + 12345;
        size_t pages = 1 + (r >> 16) % (i % 16 ? 8 : 700);
        unsigned *m = mmap(NULL, pages * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (m == MAP_FAILED) return "mmap";
        for (size_t p = 0; p < pages; p++)
            if (m[p * 1024]) return "not zero";
            else m[p * 1024] = r + (unsigned)p;
        for (size_t p = 0; p < pages; p++)
            if (m[p * 1024] != r + (unsigned)p) return "another's page";
        if (munmap(m, pages * 4096)) return "munmap";
    }
    return NULL;
}

static int map_in_threads(void)
{
    pthread_t t[4];
    int bad = 0;
    for (size_t i = 0; i < 4; i++)
        if (pthread_create(&t[i], NULL, map_all_the_time, (void *)i)) return 1;
    for (int i = 0; i < 4; i++) {
        void *what = NULL;
        pthread_join(t[i], &what);
        if (what) bad = printf("p90test:   %s\n", (char *)what);
    }
    return bad ? 2 : 0;
}

/* Each line its own write made "seq 60000 | sort" take seconds. */
static int stdout_in_blocks(void)
{
    char got[32] = "";
    FILE *p = popen("/apps/tests/bin/p90test --exec=buffer", "r");
    if (!p) return 1;
    size_t n = fread(got, 1, sizeof got - 1, p);
    got[n] = 0;
    if (pclose(p)) return 2;
    return strcmp(got, "first\nsecond\n") ? 3 : 0;
}

/* ------------------------------------------------------------------------- */

static void run(int (*f)(void), const char *what)
{
    fflush(stdout);
    pid_t p = fork();
    if (!p) {
        setpgid(0, 0);
        _exit(f());
    }
    int w = 0, k = 0;
    while (waitpid(p, &w, WNOHANG) == 0 && k++ < 1500) usleep(10000);
    if (k > 1500) {                     /* 15 s */
        kill(-p, SIGKILL);
        waitpid(p, &w, 0);
        printf("p90test:   it hung\n");
    } else if (w) {
        printf("p90test:   it said %d (signal %d)\n", WEXITSTATUS(w), WIFSIGNALED(w) ? WTERMSIG(w) : 0);
    }
    check(w == 0, what);
}

void posix_review(void)
{
    run(fork_while_writing, "a thread writes while another forks for the first time: nothing lost");
    run(write_together, "four processes write to one open file: no byte overwritten");
    run(append_position, "O_APPEND: the position after a write is the end; ftell knows it");
    run(shorten, "ftruncate to a shorter size, through every kind of block; the space comes back");
    run(stdout_in_blocks, "stdout into a pipe goes in blocks, not line by line");
    run(file_numbers, "st_ino and st_dev have 64 bits");
    run(access_real_user, "access() asks for the real user");
    run(stat_and_signals, "stat() in the handler that interrupted a stat()");
    run(files_and_signals, "open, write, close under a fast timer: no EINTR, nothing half done");
    run(fork_and_stat, "stat() in the child, forked while a thread was in stat()");
    run(wait_and_sigchld, "waitpid with a SIGCHLD handler: the child, not EINTR");
    run(collect_in_handler, "waitpid(WNOHANG) in the SIGCHLD handler finds the child");
    run(nobody_waits, "SIGCHLD ignored: 100 children, nobody waits, room for all");
    run(abort_is_a_signal, "abort(): SIGABRT, though caught, ignored or blocked");
    run(sem_and_signal, "sem_wait and a signal: EINTR");
    run(fifo_in_threads, "a FIFO opened at both ends by two threads");
    run(full_pipe, "a full pipe with O_NONBLOCK: EAGAIN, poll() waits for room, POLLERR at the end");
    run(readv_does_not_wait, "readv returns what there is");
    run(end_of_file_and_poll, "Ctrl-D after a poll(): read gives 0, once");
    run(map_in_threads, "four threads map and unmap: each keeps its own pages");
    run(shared_memory, "mmap: memory shared with a child");
    unlink(F);
}
