/*
 * srvtest - what the services must refuse, or do for one program without
 * harm to the next. Runs as root; parts of it in children that are the user
 * USER.
 *
 *   - ptyd: a terminal's session is given only to the caller's own child, its
 *     foreground only to a group of that session; a read that waits ends when
 *     another thread closes the terminal.
 *   - the display: who may open a desktop window, one only, and windows at
 *     the far ends of the numbers.
 *   - fs: one user cannot use up the open files of everybody.
 *   - files passed to a new program after a disk was unmounted and another
 *     mounted: the same file.
 *
 * srvtest files: only the last two.
 */

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "rat.h"
#include "fs.h"
#include "pty_client.h"
#include <rat/pty.h>
#include <rat/window.h>

#define USER 1000
#define PACK "/hello.lapp"

extern char **environ;
static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAILED: %s\n", what);
        fflush(stdout);
        failures++;
    }
}

/* f as the user USER, in a child: its failures count. */
static void as_user(int (*f)(void))
{
    fflush(stdout);
    pid_t p = fork();
    if (p == 0) {
        failures = 0;
        if (setgid(USER) || setuid(USER))
            _exit(99);
        f();
        fflush(stdout);
        _exit(failures);
    }
    int st = -1;
    check(p > 0 && waitpid(p, &st, 0) == p && WIFEXITED(st), "a child as a user ran");
    failures += WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

/* ---- terminals ------------------------------------------------------------ */

static uint32_t waiting_slave;
static volatile int64_t read_said = 1;

static void *reader(void *arg)
{
    char c[16];
    read_said = pty_read(waiting_slave, c, sizeof c);
    return arg;
}

static int terminals(void)
{
    uint32_t m = 0, s = 0;
    check(pty_create(&m, &s) >= 0, "a terminal");

    /* A leader of a session that is no child of ours: our child's child. */
    pid_t other = fork();
    if (other == 0) {
        setsid();
        pid_t in = fork();
        if (in == 0) {
            setsid();
            sleep(3);
            _exit(0);
        }
        usleep(100000);                 /* (it is a leader by now) */
        _exit(0);
    }
    int st;
    waitpid(other, &st, 0);
    uint64_t foreign = 0;
    for (uint64_t p = (uint64_t)other + 1; p < (uint64_t)other + 50 && !foreign; p++)
        if (sys_procctl(RAT_PROC_GETSID, p, 0) == (int64_t)p && sys_parent(p) != (int64_t)getpid())
            foreign = p;
    check(foreign != 0, "a session of somebody else to try with");
    check(pty_ctl(PTY_SESSION, m, foreign, 0) == RAT_EPERM, "a terminal is not given to a session of others");

    pid_t child = fork();
    if (child == 0) {
        setsid();
        for (;;)
            pause();
    }
    for (int i = 0; i < 200 && sys_procctl(RAT_PROC_GETSID, (uint64_t)child, 0) != child; i++)
        usleep(10000);
    check(pty_ctl(PTY_SESSION, m, (uint64_t)child, 0) >= 0, "... to our own child it is");
    check(sys_procctl(RAT_PROC_INSESSION, (uint64_t)child, (uint64_t)child) == 0 &&
              sys_procctl(RAT_PROC_INSESSION, (uint64_t)getpgrp(), (uint64_t)child) < 0,
          "the kernel knows which groups a session has");
    check(sys_procctl(RAT_PROC_JOINED, (uint64_t)child, 0) == RAT_ENOENT, "nobody joined it to us");
    kill(child, SIGKILL);
    waitpid(child, &st, 0);
    pty_close(m);
    pty_close(s);

    /* A thread waits for input; the terminal is closed under it. */
    check(pty_create(&m, &s) >= 0, "another terminal");
    waiting_slave = s;
    pthread_t t;
    check(pthread_create(&t, NULL, reader, NULL) == 0, "a thread that reads it");
    usleep(200000);
    check(read_said == 1, "... waits");
    pty_close(s);
    for (int i = 0; i < 100 && read_said == 1; i++)
        usleep(10000);
    check(read_said == RAT_EBADF, "closed by another thread: the read ends");
    if (read_said != 1)
        pthread_join(t, NULL);
    pty_close(m);
    return 0;
}

/* ---- windows -------------------------------------------------------------- */

static int64_t display;

static int64_t window(uint32_t style, int w, int h, int x, int y, struct win_create_reply *rp)
{
    struct rat_shm shm;
    struct win_create_request rq = { .op = WIN_CREATE, .width = w, .height = h, .x = x, .y = y,
                                     .style = style, .title = "srvtest" };
    memset(rp, 0, sizeof *rp);
    int64_t r = sys_shm_create((uint64_t)w * (uint64_t)h * 4, &shm);
    if (r < 0)
        return r;
    sys_shm_grant(shm.id, (uint64_t)display, 0);
    rq.shm_id = shm.id;
    r = sys_call((uint64_t)display, &rq, sizeof rq, rp, sizeof *rp);
    sys_shm_unmap(shm.address);
    return r < 0 ? r : rp->status;
}

static int windows(void)
{
    struct win_create_reply rp;


    static const int far[] = { INT_MAX, INT_MAX - 100, INT_MIN, INT_MIN + 1, -1 };
    for (unsigned i = 0; i < sizeof far / sizeof *far; i++) {
        int64_t r = window(i & 1 ? WIN_STYLE_PLAIN : WIN_STYLE_DIALOG, 64, 48, far[i], far[i], &rp);
        check(r == 0 && rp.x >= 0 && rp.y >= 0 && rp.x < 8192 && rp.y < 8192,
              "a window wished far outside is on the screen");
        r = window(i & 1 ? WIN_STYLE_DIALOG : WIN_STYLE_PLAIN, 64, 48, far[i], far[i], &rp);
        check(r == 0 && rp.x >= 0 && rp.y >= 0 && rp.x < 8192 && rp.y < 8192, "... of the other kind too");
    }
    return 0;
}

static int user_windows(void)
{
    struct win_create_reply rp;
    struct win_login_request lq = { .op = WIN_LOGIN, .uid = USER };
    struct win_login_reply lr = { .status = 0 };
    check(sys_call((uint64_t)display, &lq, sizeof lq, &lr, sizeof lr) >= 0 && lr.status == RAT_EPERM,
          "a user does not say whose session it is");
    struct win_screen_request sq = { .op = WIN_SCREEN };
    struct win_screen_reply sr;
    check(sys_call((uint64_t)display, &sq, sizeof sq, &sr, sizeof sr) >= 0, "the size of the screen");
    check(window(WIN_STYLE_DESKTOP, sr.width, sr.height, 0, 0, &rp) == RAT_EPERM,
          "a user who has not logged in opens no desktop");
    int n = 0;
    int64_t r = 0;
    while (n < 64 && (r = window(WIN_STYLE_PLAIN, 32, 32, 100, 100, &rp)) == 0)
        n++;
    check(r == RAT_EFULL && n >= 16, "a user's windows end somewhere");
    fflush(stdout);
    /* ... while root still opens one: windows() again, in the parent. */
    return 0;
}

/* The user's windows stay until told: a child holds them meanwhile. */
static void root_has_room(void)
{
    int up[2], down[2];
    char c;
    check(pipe(up) == 0 && pipe(down) == 0, "pipes");
    pid_t p = fork();
    if (p == 0) {
        struct win_create_reply rp;
        if (setgid(USER) || setuid(USER))
            _exit(99);
        for (int i = 0; i < 64 && window(WIN_STYLE_PLAIN, 32, 32, 100, 100, &rp) == 0; i++)
            ;
        write(up[1], "x", 1);
        read(down[0], &c, 1);
        _exit(0);
    }
    struct win_create_reply rp;
    read(up[0], &c, 1);
    check(window(WIN_STYLE_PLAIN, 32, 32, 100, 100, &rp) == 0, "with a user's windows everywhere, root opens one");
    write(down[1], "x", 1);
    int st;
    waitpid(p, &st, 0);
    close(up[0]), close(up[1]), close(down[0]), close(down[1]);
}

/* ---- open files ----------------------------------------------------------- */

#define HOLDERS 18                      /* x 64 a program: more than the table has */

static void open_files(void)
{
    int up[2], down[2], total = 0;
    char c = 0;
    pid_t p[HOLDERS];
    check(pipe(up) == 0 && pipe(down) == 0, "pipes");
    fflush(stdout);
    for (int i = 0; i < HOLDERS; i++) {
        p[i] = fork();
        if (p[i] == 0) {
            int n = 0;
            if (setgid(USER) || setuid(USER))
                _exit(99);
            while (n < FS_HANDLES_PER_PROCESS && fs_open("/etc/os-release", FS_READ_ACCESS, 0, NULL) >= 0)
                n++;
            c = (char)n;
            write(up[1], &c, 1);
            read(down[0], &c, 1);
            _exit(0);
        }
    }
    for (int i = 0; i < HOLDERS; i++) {
        read(up[0], &c, 1);
        total += c;
    }
    check(total >= 256 && total <= FS_HANDLES_PER_USER, "a user's programs have many files open, but not all");
    int64_t h = fs_open("/etc/os-release", FS_READ_ACCESS, 0, NULL);
    check(h >= 0, "... and root still opens one");
    if (h >= 0)
        fs_close((uint32_t)h);
    for (int i = 0; i < HOLDERS; i++)
        write(down[1], "x", 1);
    int st;
    for (int i = 0; i < HOLDERS; i++)
        waitpid(p[i], &st, 0);
    close(up[0]), close(up[1]), close(down[0]), close(down[1]);
}

/* ---- a file passed on after a remount ------------------------------------- */

static pid_t serve(const char *name)
{
    pid_t p = -1;
    char *args[] = { "packfs", PACK, (char *)name, NULL };
    if (posix_spawn(&p, "/sbin/packfs", NULL, NULL, args, environ))
        return -1;
    for (int i = 0; i < 300 && sys_lookup(name) < 0; i++)
        usleep(10000);
    return fs_mount("/mnt/srvtest", name) < 0 ? -1 : p;
}

static void unserve(pid_t p)
{
    int st;
    fs_umount("/mnt/srvtest");
    kill(p, SIGKILL);
    waitpid(p, &st, 0);
}

static void passed_on(void)
{
    struct stat sb;
    pid_t a = serve("srvtest.1");
    check(a > 0 && access("/mnt/srvtest/manifest.json", R_OK) == 0, "a first disk");
    unserve(a);
    a = serve("srvtest.2");
    check(a > 0 && stat("/mnt/srvtest/manifest.json", &sb) == 0, "another in its place");

    static char want[8192], got[8192];
    int fd = open("/mnt/srvtest/manifest.json", O_RDONLY);
    ssize_t n = read(fd, want, sizeof want);
    static const char *const how[] = { "a file of it passed to a new program", "... and through exec" };
    for (int i = 0; i < 2; i++) {
        lseek(fd, 0, SEEK_SET);
        int p[2], st = -1;
        pid_t c = -1;
        if (pipe(p)) break;
        char *args[] = { "cat", NULL };
        if (i == 0) {
            posix_spawn_file_actions_t fa;
            posix_spawn_file_actions_init(&fa);
            posix_spawn_file_actions_adddup2(&fa, fd, 0);
            posix_spawn_file_actions_adddup2(&fa, p[1], 1);
            posix_spawn(&c, "/bin/cat", &fa, NULL, args, environ);
            posix_spawn_file_actions_destroy(&fa);
        } else if ((c = fork()) == 0) {
            dup2(fd, 0);
            dup2(p[1], 1);
            close(p[0]);
            execv("/bin/cat", args);
            _exit(98);
        }
        close(p[1]);
        ssize_t g = 0, r;
        while (g < (ssize_t)sizeof got && (r = read(p[0], got + g, sizeof got - (size_t)g)) > 0)
            g += r;
        close(p[0]);
        waitpid(c, &st, 0);
        check(n > 0 && g == n && !memcmp(want, got, (size_t)n), how[i]);
    }
    close(fd);
    unserve(a);
}

int main(int argc, char **argv)
{
    if (getuid() != 0) {
        fprintf(stderr, "srvtest: needs root\n");
        return 2;
    }
    for (int i = 0; i < 300 && (display = sys_lookup("display")) < 0; i++)
        usleep(10000);
    int files_only = argc > 1 && !strcmp(argv[1], "files");
    if (!files_only)
        terminals();
    if (display >= 0 && !files_only) {
        fflush(stdout);
        pid_t p = fork();               /* its windows go with it */
        if (p == 0) {
            failures = 0;
            windows();
            fflush(stdout);
            _exit(failures);
        }
        int st = 1;
        waitpid(p, &st, 0);
        failures += WIFEXITED(st) ? WEXITSTATUS(st) : 1;
        as_user(user_windows);
        root_has_room();
    }
    open_files();
    passed_on();
    if (failures) {
        printf("%d check(s) of the services FAILED\n", failures);
        return 1;
    }
    printf("the services refuse what they must: all checks passed\n");
    return 0;
}
