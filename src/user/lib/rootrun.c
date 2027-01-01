/* rootrun.c - run a command as root from a GUI program. See rootrun.h. */
#include "rootrun.h"

#include <errno.h>
#include <fcntl.h>
#include <pty.h>
#include <spawn.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

extern char **environ;

/* What is waiting on the terminal into out at *len; 1 if anything came.
   (A master read never waits: it says EAGAIN when there is nothing, so
   poll, which calls a master always ready, would not help.) */
static int drain(int fd, char *out, size_t cap, size_t *len)
{
    int got = 0;
    for (;;) {
        char buf[512];
        ssize_t n = read(fd, buf, sizeof buf);
        if (n <= 0)
            break;
        got = 1;
        for (ssize_t i = 0; i < n; i++)
            if (buf[i] != '\r' && *len + 1 < cap)
                out[(*len)++] = buf[i];
    }
    if (cap)
        out[*len < cap ? *len : cap - 1] = '\0';
    return got;
}

int root_run(char *const argv[], char *out, size_t cap)
{
    return root_run_input(argv, NULL, out, cap);
}

int root_run_input(char *const argv[], const char *input, char *out, size_t cap)
{
    size_t len = 0;
    if (cap)
        out[0] = '\0';
    int m, s;
    if (openpty(&m, &s, NULL, NULL, NULL) < 0)
        return -1;
    fcntl(m, F_SETFD, FD_CLOEXEC);
    if (input) {                        /* typed unseen: no echo into out */
        struct termios t;
        if (tcgetattr(s, &t) == 0) {
            t.c_lflag &= ~(tcflag_t)(ECHO | ECHONL);
            tcsetattr(s, TCSANOW, &t);
        }
    }
    int n = 0;
    while (argv[n])
        n++;
    char *args[n + 2];
    args[0] = "sudo";
    for (int i = 0; i <= n; i++)
        args[i + 1] = argv[i];
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, s, 0);
    posix_spawn_file_actions_adddup2(&fa, s, 1);
    posix_spawn_file_actions_adddup2(&fa, s, 2);
    pid_t pid;
    int err = posix_spawn(&pid, "/bin/sudo", &fa, NULL, args, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(s);
    if (err) {
        close(m);
        errno = err;
        return -1;
    }
    if (input) {
        size_t n = strlen(input);
        if (write(m, input, n) == (ssize_t)n)  /* the pty keeps it until read */
            write(m, "\n", 1);
    }
    int status = 0;
    for (;;) {
        int got = drain(m, out, cap, &len);
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid || (w < 0 && errno != EINTR))
            break;
        if (!got)
            usleep(50000);              /* nothing yet: let them work */
    }
    drain(m, out, cap, &len);           /* the rest of what it wrote */
    close(m);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
}
