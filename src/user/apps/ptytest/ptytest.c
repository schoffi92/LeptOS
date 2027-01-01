/*
 * ptytest - checks of the pseudo-terminal service through the POSIX
 * functions (openpty, tcgetattr, read, write, posix_spawn).
 *
 * The test is both ends: it writes "keys" into the master and reads what
 * a program would get from the slave, and the echo back from the master.
 * Then it starts itself ("ptytest child") with the slave as stdin, stdout
 * and stderr, to check what needs two processes: a read that waits for a
 * key, a write that waits for the master to make room, end of file.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <pty.h>
#include <spawn.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/termios.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#define CHILD_XS 6000               /* more than the service's buffer */

static int failures;

static volatile int winched;            /* SIGWINCH handler calls */
static void on_winch(int sig)
{
    if (sig == SIGWINCH)
        winched++;
}

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAILED: %s (errno %d)\n", what, errno);
        failures++;
    }
}

/* Read what the slave gets: exactly `want`? */
static int slave_gets(int s, const char *want)
{
    char buf[128];
    ssize_t n = read(s, buf, sizeof(buf));
    return n == (ssize_t)strlen(want) && !memcmp(buf, want, (size_t)n);
}

/* Everything the master can read now, and nothing more: exactly `want`? */
static int master_shows(int m, const char *want)
{
    char buf[256];
    size_t len = 0;
    for (;;) {
        ssize_t n = read(m, buf + len, sizeof(buf) - len);
        if (n <= 0)
            break;
        len += (size_t)n;
    }
    return errno == EAGAIN && len == strlen(want) && !memcmp(buf, want, len);
}

static void keys(int m, const char *s)
{
    write(m, s, strlen(s));
}

/* ------------------------------------------------------------------------ */
/* The child: runs on the slave end                                         */
/* ------------------------------------------------------------------------ */

static int child(void)
{
    struct termios t;
    char buf[64];
    if (!isatty(0) || !isatty(1) || tcgetattr(0, &t) != 0 || !(t.c_lflag & ICANON))
        return 10;
    ssize_t n = read(0, buf, sizeof(buf) - 1);  /* waits for the parent's "ping" */
    if (n <= 0)
        return 11;
    buf[n] = '\0';
    char line[80];
    int len = snprintf(line, sizeof(line), "got: %s", buf);
    write(1, line, (size_t)len);

    static char xs[CHILD_XS];
    memset(xs, 'x', sizeof(xs));
    if (write(1, xs, sizeof(xs)) != (ssize_t)sizeof(xs))   /* waits for room */
        return 12;
    if (read(0, buf, sizeof(buf)) != 0)                     /* Ctrl-D */
        return 13;
    write(1, "eof ok\n", 7);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* The parent                                                               */
/* ------------------------------------------------------------------------ */

static void with_child(int m, int s)
{
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, s, 0);
    posix_spawn_file_actions_adddup2(&fa, s, 1);
    posix_spawn_file_actions_adddup2(&fa, s, 2);
    posix_spawn_file_actions_addclose(&fa, s);
    posix_spawn_file_actions_addclose(&fa, m);
    char *argv[] = { "ptytest", "child", NULL };
    pid_t pid;
    int err = posix_spawn(&pid, "/apps/tests/bin/ptytest", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    check(err == 0, "posix_spawn on the slave end");
    if (err)
        return;
    close(s);                       /* only the child has the slave now */

    usleep(100000);                 /* the child is now waiting in read */
    keys(m, "ping\r");

    static char out[CHILD_XS + 256];
    size_t len = 0;
    int sent_eof = 0, idle = 0;
    while (idle < 2000) {
        ssize_t n = read(m, out + len, sizeof(out) - 1 - len);
        if (n == 0)
            break;                  /* the child is gone: end of file */
        if (n < 0) {
            check(errno == EAGAIN, "a master read with nothing there: EAGAIN");
            idle++;
            usleep(5000);
            continue;
        }
        len += (size_t)n;
        out[len] = '\0';
        if (!sent_eof && len >= CHILD_XS && strstr(out, "xxxxx") &&
            strspn(strstr(out, "xxxxx"), "x") == CHILD_XS) {
            keys(m, "\x04");        /* Ctrl-D: the child's next read is 0 */
            sent_eof = 1;
        }
    }
    int status = -1;
    waitpid(pid, &status, 0);
    check(WIFEXITED(status) && WEXITSTATUS(status) == 0, "the child's checks");
    check(!strncmp(out, "ping\r\ngot: ping\r\n", 17), "the child read a line, the echo first");
    check(sent_eof && strstr(out, "eof ok\r\n") != NULL,
          "a write bigger than the buffer, then end of file");
    printf("child: read a line it waited for, wrote %d bytes in pieces, saw end of file, "
           "master read 0 after it ended\n", CHILD_XS);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "child"))
        return child();

    int m, s;
    struct termios t, saved;
    struct winsize ws;
    check(openpty(&m, &s, NULL, NULL, NULL) == 0, "openpty");
    check(isatty(s) && isatty(m), "both ends are terminals");
    check(tcgetattr(s, &t) == 0 && (t.c_lflag & (ICANON | ECHO)) == (ICANON | ECHO) &&
              (t.c_oflag & ONLCR), "canonical mode with echo at the start");
    check(tcgetwinsize(s, &ws) == 0 && ws.ws_row == 25 && ws.ws_col == 80, "80x25 at the start");

    /* A resize: the slave end sees the new size. SIGWINCH goes to the
       foreground group of the terminal's session, and this one has none
       (posixtest checks that), so the handler is not called. */
    struct pollfd pw = { .fd = s, .events = POLLIN };
    signal(SIGWINCH, on_winch);
    struct winsize big = { .ws_row = 40, .ws_col = 100 };
    check(tcsetwinsize(m, &big) == 0, "the master end sets 100x40");
    poll(&pw, 1, 0);
    check(tcgetwinsize(s, &ws) == 0 && ws.ws_row == 40 && ws.ws_col == 100, "the slave end sees 100x40");
    check(winched == 0, "no session: no SIGWINCH");
    signal(SIGWINCH, SIG_DFL);
    struct winsize back = { .ws_row = 25, .ws_col = 80 };
    tcsetwinsize(m, &back);
    check(tcgetpgrp(s) == -1 && errno == ENOTTY, "no session: no foreground group");
    check(tcgetattr(1, &t) == -1 && errno == ENOTTY, "the boot console is not a terminal");
    char c;
    check(read(m, &c, 1) == -1 && errno == EAGAIN, "the master never waits");

    /* Lines, editing, echo. */
    keys(m, "hello\r");
    check(slave_gets(s, "hello\n"), "Enter (\\r) ends a line, as \\n");
    check(master_shows(m, "hello\r\n"), "echo, with \\n as \\r\\n");
    keys(m, "abx\x7f" "c\r");
    check(slave_gets(s, "abc\n"), "Backspace edits the line");
    check(master_shows(m, "abx\b \bc\r\n"), "the erase is shown as back-blank-back");
    keys(m, "junk\x03ok\r");
    check(slave_gets(s, "ok\n"), "Ctrl-C throws the line away");
    check(master_shows(m, "junk^C\r\nok\r\n"), "Ctrl-C is shown");
    keys(m, "one\rtwo\r");
    check(slave_gets(s, "one\n") && slave_gets(s, "two\n"), "one line per read");
    keys(m, "part\x04");
    check(slave_gets(s, "part"), "Ctrl-D after text: the text, without a newline");
    keys(m, "\x04");
    check(read(s, &c, 1) == 0, "Ctrl-D on an empty line: end of file");
    master_shows(m, "one\r\ntwo\r\npart");

    /* Output processing. */
    write(s, "a\nb", 3);
    check(master_shows(m, "a\r\nb"), "program output: \\n as \\r\\n");

    /* Raw mode: every byte at once, no echo, output untouched. */
    check(tcgetattr(s, &saved) == 0, "tcgetattr");
    t = saved;
    cfmakeraw(&t);
    check(tcsetattr(s, TCSANOW, &t) == 0, "tcsetattr raw");
    keys(m, "xy\r\x7f");
    check(slave_gets(s, "xy\r\x7f"), "raw: bytes as typed, nothing edited");
    check(master_shows(m, ""), "raw: no echo");
    write(s, "a\nb", 3);
    check(master_shows(m, "a\nb"), "raw: output untouched");
    keys(m, "half");                            /* typed raw, then canonical: a line */
    check(tcsetattr(s, TCSAFLUSH, &saved) == 0, "back to canonical");
    check(slave_gets(s, "half"), "bytes typed raw are a line after switching back");

    ws = (struct winsize){ .ws_row = 40, .ws_col = 100 };
    check(tcsetwinsize(m, &ws) == 0 && tcgetwinsize(s, &ws) == 0 && ws.ws_row == 40 &&
              ws.ws_col == 100, "the window size, set on one end, seen on the other");
    check(tcgetattr(s, &t) == 0 && (t.c_lflag & ICANON), "the size keeps the mode");
    struct winsize ws2;
    check(ioctl(s, TIOCGWINSZ, &ws2) == 0 && ws2.ws_row == 40 && ws2.ws_col == 100, "ioctl TIOCGWINSZ");
    printf("lines, Backspace, Ctrl-C, Ctrl-D, echo, \\n -> \\r\\n, raw mode, window size\n");

    /* Waiting for keys with poll and select, as a program with a main
       loop does (a browser waits for keys and the network at once). */
    {
        struct pollfd p = { .fd = s, .events = POLLIN };
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        int r = poll(&p, 1, 100);
        clock_gettime(CLOCK_MONOTONIC, &t1);
        long ms = (t1.tv_sec - t0.tv_sec) * 1000 + (t1.tv_nsec - t0.tv_nsec) / 1000000;
        check(r == 0 && ms >= 90 && ms < 400, "poll: no key, it waits the 100 ms out");
        keys(m, "ab");                  /* canonical: not a line yet */
        check(poll(&p, 1, 0) == 0, "poll: half a line is nothing to read yet");
        keys(m, "\r");
        check(poll(&p, 1, 0) == 1 && (p.revents & POLLIN), "poll: a whole line is");
        int avail = 0;
        check(ioctl(s, FIONREAD, &avail) == 0 && avail == 3, "FIONREAD: the 3 bytes poll saw");
        check(slave_gets(s, "ab\n"), "read gets what poll looked at");
        master_shows(m, "ab\r\n");      /* (the echo) */
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(s, &rd);
        struct timeval tv = { 0, 50000 };
        check(select(s + 1, &rd, NULL, NULL, &tv) == 0 && !FD_ISSET(s, &rd), "select: no key, timed out");
        keys(m, "x\r");
        FD_SET(s, &rd);
        tv = (struct timeval){ 1, 0 };
        check(select(s + 1, &rd, NULL, NULL, &tv) == 1 && FD_ISSET(s, &rd), "select: a key");
        check(slave_gets(s, "x\n"), "and read gets it");
        master_shows(m, "x\r\n");
        int fl = fcntl(s, F_GETFL);
        check(fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0, "O_NONBLOCK on the terminal");
        char c2;
        check(read(s, &c2, 1) == -1 && errno == EAGAIN, "a non-blocking terminal read: EAGAIN");
        fcntl(s, F_SETFL, fl);
        printf("poll and select wait for keys (100 ms timeout kept: %ld ms); FIONREAD; O_NONBLOCK\n", ms);
    }

    with_child(m, s);
    close(m);

    if (failures) {
        printf("%d pseudo-terminal check(s) FAILED\n", failures);
        return 1;
    }
    printf("all pseudo-terminal checks passed\n");
    return 0;
}
