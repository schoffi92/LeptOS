/*
 * simhost_posix.c: simhost.h on Linux.
 *
 * Unix sockets; POSIX shared memory (shm_open); programs run from an
 * in-memory file (memfd_create + fexecve), so a spawned program needs no
 * file on disk; futexes; getrandom.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysinfo.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "simhost.h"

uint64_t host_now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

void host_sleep_ms(uint64_t ms)
{
    if (!ms) {
        sched_yield();
        return;
    }
    struct timespec t = { .tv_sec = (time_t)(ms / 1000), .tv_nsec = (long)(ms % 1000) * 1000000 };
    while (nanosleep(&t, &t) < 0 && errno == EINTR)
        ;
}

/* ---- connections -------------------------------------------------------- */

static int unix_addr(const char *path, struct sockaddr_un *a)
{
    memset(a, 0, sizeof(*a));
    a->sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(a->sun_path))
        return -1;
    strcpy(a->sun_path, path);
    return 0;
}

host_sock host_listen(const char *path, const char **why)
{
    struct sockaddr_un a;
    if (unix_addr(path, &a) < 0) {
        *why = "the path is too long";
        return -1;
    }
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    unlink(path);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(s, 64) < 0) {
        *why = strerror(errno);
        if (s >= 0)
            close(s);
        return -1;
    }
    chmod(path, 0600);
    return s;
}

host_sock host_accept(host_sock listener)
{
    int s = accept4((int)listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
    return s < 0 ? -1 : s;
}

host_sock host_connect(const char *path)
{
    struct sockaddr_un a;
    if (unix_addr(path, &a) < 0)
        return -1;
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0 || connect(s, (struct sockaddr *)&a, sizeof(a)) < 0) {
        if (s >= 0)
            close(s);
        return -1;
    }
    return s;
}

void host_sock_close(host_sock s)
{
    close((int)s);
}

void host_unlink(const char *path)
{
    unlink(path);
}

long host_send(host_sock s, const void *buf, size_t len)
{
    for (;;) {
        ssize_t n = send((int)s, buf, len, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return HOST_AGAIN;
        return n < 0 ? -1 : (long)n;
    }
}

long host_recv(host_sock s, void *buf, size_t len)
{
    for (;;) {
        ssize_t n = recv((int)s, buf, len, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            return HOST_AGAIN;
        return n < 0 ? -1 : (long)n;
    }
}

int host_poll(const host_sock *s, int n, int *ready, int timeout_ms)
{
    struct pollfd local[64], *fds = n <= 64 ? local : malloc((size_t)n * sizeof(*fds));
    if (!fds)
        return -1;
    for (int i = 0; i < n; i++)
        fds[i] = (struct pollfd){ .fd = (int)s[i], .events = POLLIN };
    int r = poll(fds, (nfds_t)n, timeout_ms);
    if (r < 0 && errno == EINTR)
        r = 0;
    for (int i = 0; i < n; i++)
        ready[i] = r > 0 && fds[i].revents != 0;
    if (fds != local)
        free(fds);
    return r;
}

const char *host_runtime_dir(void)
{
    const char *dir = getenv("XDG_RUNTIME_DIR");
    return dir && access(dir, W_OK) == 0 ? dir : "/tmp";
}

/* ---- shared memory ------------------------------------------------------ */

void host_shm_name(char *out, size_t size, uint64_t kernel, uint64_t id)
{
    snprintf(out, size, "/leptos-sim-%llu-%llu", (unsigned long long)kernel,
             (unsigned long long)id);
}

int host_shm_create(const char *name, uint64_t size, intptr_t *keep)
{
    int fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0)
        return -1;
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        shm_unlink(name);
        return -1;
    }
    close(fd);                          /* the name keeps it */
    *keep = 0;
    return 0;
}

void host_shm_remove(const char *name, intptr_t keep)
{
    (void)keep;
    shm_unlink(name);                   /* the pages go with the last map */
}

void *host_shm_map(const char *name, uint64_t size, int read_only)
{
    int fd = shm_open(name, read_only ? O_RDONLY : O_RDWR, 0);
    if (fd < 0)
        return NULL;
    void *p = mmap(NULL, size, PROT_READ | (read_only ? 0 : PROT_WRITE), MAP_SHARED, fd, 0);
    close(fd);
    return p == MAP_FAILED ? NULL : p;
}

void host_shm_unmap(void *addr, uint64_t size)
{
    munmap(addr, size);
}

/* ---- programs ----------------------------------------------------------- */

int host_is_program(const uint8_t *image, size_t size)
{
    return size >= 4 && memcmp(image, "\177ELF", 4) == 0;
}

host_image host_image_make(const char *name, uint64_t tag, const uint8_t *image, size_t size)
{
    (void)tag;
    int fd = memfd_create(name, MFD_CLOEXEC);
    if (fd < 0)
        return -1;
    for (size_t done = 0; done < size;) {
        ssize_t n = write(fd, image + done, size - done);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            close(fd);
            return -1;
        }
        done += (size_t)n;
    }
    return fd;
}

void host_image_free(host_image img)
{
    if (img >= 0)
        close((int)img);
}

uint64_t host_start(host_image img, char *const argv[], char *const env[])
{
    pid_t h = fork();
    if (h == 0) {
        fexecve((int)img, argv, env);
        fprintf(stderr, "simkernel: cannot start %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    host_image_free(img);
    return h > 0 ? (uint64_t)h : 0;
}

void host_kill(uint64_t pid)
{
    if (pid)
        kill((pid_t)pid, SIGKILL);
}

/* SIGCHLD writes a byte to a pipe the kernel's poll loop watches. */
static int child_pipe[2] = { -1, -1 };

static void on_sigchld(int sig)
{
    (void)sig;
    int e = errno;
    (void)!write(child_pipe[1], "c", 1);
    errno = e;
}

host_sock host_child_events(void)
{
    if (child_pipe[0] < 0) {
        if (pipe2(child_pipe, O_CLOEXEC | O_NONBLOCK) < 0)
            return -1;
        struct sigaction sa = { .sa_handler = on_sigchld, .sa_flags = SA_RESTART | SA_NOCLDSTOP };
        sigaction(SIGCHLD, &sa, NULL);
    }
    return child_pipe[0];
}

uint64_t host_reap(uint64_t *code, int *crashed)
{
    char buf[64];
    while (read(child_pipe[0], buf, sizeof(buf)) > 0)
        ;
    int st;
    pid_t h = waitpid(-1, &st, WNOHANG);
    if (h <= 0)
        return 0;
    *code = WIFEXITED(st) ? (uint64_t)WEXITSTATUS(st) :
            WIFSIGNALED(st) ? 128 + (uint64_t)WTERMSIG(st) : 0;
    *crashed = WIFSIGNALED(st) && WTERMSIG(st) != SIGKILL;
    return (uint64_t)h;
}

uint64_t host_peer_pid(host_sock s, uint64_t claimed)
{
    (void)claimed;                      /* the kernel knows: no need to trust it */
    struct ucred cred;
    socklen_t cl = sizeof(cred);
    if (getsockopt((int)s, SOL_SOCKET, SO_PEERCRED, &cred, &cl) < 0)
        return 0;
    return (uint64_t)cred.pid;
}

/* Linux's clock ticks of user + system time, from /proc. */
uint64_t host_cpu_ticks(uint64_t pid)
{
    char path[64], buf[1024];
    snprintf(path, sizeof(path), "/proc/%llu/stat", (unsigned long long)pid);
    FILE *f = fopen(path, "r");
    if (!f)
        return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    char *s = strrchr(buf, ')');        /* the name may hold spaces */
    unsigned long long ut = 0, st = 0;
    if (s && sscanf(s + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %llu %llu",
                    &ut, &st) == 2)
        return (ut + st) * 100 / (uint64_t)sysconf(_SC_CLK_TCK);
    return 0;
}

/* Host variables a simulated program still needs (the screen opens a host
   window with SDL, sound goes to the host's sound server). */
int host_var_passes(const char *e)
{
    static const char *const vars[] = {
        "DISPLAY", "WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "XAUTHORITY", "PULSE_SERVER",
        "PULSE_RUNTIME_PATH", "DBUS_SESSION_BUS_ADDRESS", NULL,
    };
    for (int i = 0; vars[i]; i++) {
        size_t n = strlen(vars[i]);
        if (strncmp(e, vars[i], n) == 0 && e[n] == '=')
            return 1;
    }
    return strncmp(e, "SDL_", 4) == 0 || strncmp(e, "LEPTOS_SIM_", 11) == 0;
}

uint64_t host_self_pid(void)
{
    return (uint64_t)getpid();
}

int host_setenv(const char *name, const char *value)
{
    return setenv(name, value, 1);
}

void host_cleanup(void)
{
    /* The kernel kills its children itself (host_kill); memfds and shared
       memory names are gone with it or host_shm_remove. */
}

/* ---- memory, random bytes, the machine ---------------------------------- */

void *host_mem_alloc(void *hint, uint64_t size)
{
    void *p = mmap(hint, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}

int host_mem_free(void *addr, uint64_t size)
{
    return munmap(addr, size) == 0 ? 0 : -1;
}

int host_mem_protect(void *addr, uint64_t size, int write, int exec)
{
    int prot = PROT_READ | (write ? PROT_WRITE : 0) | (exec ? PROT_EXEC : 0);
    return mprotect(addr, size, prot) == 0 ? 0 : -1;
}

int host_random(void *buf, size_t len)
{
    for (size_t done = 0; done < len;) {
        ssize_t n = getrandom((uint8_t *)buf + done, len - done, 0);
        if (n < 0 && errno != EINTR)
            return -1;
        if (n > 0)
            done += (size_t)n;
    }
    return 0;
}

void host_mem_info(uint64_t *total_kib, uint64_t *free_kib)
{
    struct sysinfo si;
    sysinfo(&si);
    *total_kib = (uint64_t)si.totalram * si.mem_unit / 1024;
    *free_kib = (uint64_t)si.freeram * si.mem_unit / 1024;
}

/* ---- futexes ------------------------------------------------------------ */

int host_futex_wait(volatile uint32_t *word, uint32_t expected, uint64_t ms)
{
    struct timespec t = { .tv_sec = (time_t)(ms / 1000), .tv_nsec = (long)(ms % 1000) * 1000000 };
    long r = syscall(SYS_futex, word, FUTEX_WAIT_PRIVATE, expected, ms ? &t : NULL, NULL, 0);
    if (r == 0)
        return 0;
    if (errno == EAGAIN)
        return 1;
    if (errno == ETIMEDOUT)
        return 2;
    return 0;                           /* EINTR: a spurious wake, allowed */
}

long host_futex_wake(volatile uint32_t *word, uint64_t count)
{
    long n = syscall(SYS_futex, word, FUTEX_WAKE_PRIVATE,
                     (int)(count > 0x7FFFFFFF ? 0x7FFFFFFF : count), NULL, NULL, 0);
    return n < 0 ? 0 : n;
}

/* ---- this program ------------------------------------------------------- */

const char *host_program_name(void)
{
    return program_invocation_short_name;
}

static void (*quit_fn)(void);

static void on_quit_signal(int sig)
{
    (void)sig;
    if (quit_fn)
        quit_fn();
}

void host_on_quit(void (*fn)(void))
{
    quit_fn = fn;
    struct sigaction st = { .sa_handler = on_quit_signal };
    sigaction(SIGTERM, &st, NULL);
    sigaction(SIGINT, &st, NULL);
    signal(SIGPIPE, SIG_IGN);
}
