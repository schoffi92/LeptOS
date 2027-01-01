/*
 * kill - send a signal to processes.
 *
 *   kill [-s NAME | -NAME | -N] <pid>...
 *   kill -l [N]
 *
 * Sends SIGTERM unless told otherwise: a program may catch that and tidy
 * up first. SIGKILL (kill -9, kill -KILL) cannot be caught. You may signal
 * your own processes (the same user); root may signal any. Signal 0 only
 * checks that the process is there and may be signalled. A negative pid
 * is a process group (kill -- -5, kill -TERM -5), 0 our own group, -1
 * every process we may signal. kill -l lists the names; kill -l N names
 * one (N may be an exit status, 128 + N).
 */

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *const names[NSIG] = {
    [SIGHUP] = "HUP",   [SIGINT] = "INT",     [SIGQUIT] = "QUIT", [SIGILL] = "ILL",
    [SIGTRAP] = "TRAP", [SIGABRT] = "ABRT",   [SIGFPE] = "FPE",
#ifdef SIGEMT                           /* (not on Linux: the simulator) */
    [SIGEMT] = "EMT",
#endif
    [SIGKILL] = "KILL", [SIGBUS] = "BUS",     [SIGSEGV] = "SEGV", [SIGSYS] = "SYS",
    [SIGPIPE] = "PIPE", [SIGALRM] = "ALRM",   [SIGTERM] = "TERM", [SIGURG] = "URG",
    [SIGSTOP] = "STOP", [SIGTSTP] = "TSTP",   [SIGCONT] = "CONT", [SIGCHLD] = "CHLD",
    [SIGTTIN] = "TTIN", [SIGTTOU] = "TTOU",   [SIGIO] = "IO",     [SIGXCPU] = "XCPU",
    [SIGXFSZ] = "XFSZ", [SIGVTALRM] = "VTALRM", [SIGPROF] = "PROF", [SIGWINCH] = "WINCH",
    [SIGUSR1] = "USR1", [SIGUSR2] = "USR2",
#ifdef SIGLOST
    [SIGLOST] = "LOST",
#endif
};

/* A name (TERM, SIGTERM, term) or a number; -1 if neither. */
static int parse_sig(const char *s)
{
    if (isdigit((unsigned char)*s)) {
        char *end;
        long n = strtol(s, &end, 10);
        return *end || n < 0 || n >= NSIG ? -1 : (int)n;
    }
    if (!strncasecmp(s, "SIG", 3))
        s += 3;
    if (!strcasecmp(s, "CLD"))
        return SIGCHLD;
    if (!strcasecmp(s, "IOT"))
        return SIGABRT;
    if (!strcasecmp(s, "POLL"))
        return SIGIO;
    for (int i = 1; i < NSIG; i++)
        if (names[i] && !strcasecmp(s, names[i]))
            return i;
    return -1;
}

static int list(const char *which)
{
    if (which) {
        char *end;
        long n = strtol(which, &end, 10);
        if (*end || n <= 0) {
            fprintf(stderr, "kill: %s: not a signal number\n", which);
            return 1;
        }
        if (n > 128)
            n -= 128;                   /* an exit status from a signal */
        if (n >= NSIG || !names[n]) {
            fprintf(stderr, "kill: %s: not a signal number\n", which);
            return 1;
        }
        printf("%s\n", names[n]);
        return 0;
    }
    for (int i = 1; i < NSIG; i++)
        if (names[i])
            printf("%2d) SIG%-7s%s", i, names[i], i % 4 == 0 || i == NSIG - 1 ? "\n" : "  ");
    return 0;
}

static void usage(void)
{
    fprintf(stderr, "usage: kill [-s NAME | -NAME | -N] <pid>...\n"
                    "       kill -l [N]\n");
}

int main(int argc, char **argv)
{
    int sig = SIGTERM;
    int i = 1;
    if (i < argc && !strcmp(argv[i], "-l"))
        return list(i + 1 < argc ? argv[i + 1] : NULL);
    if (i < argc && !strcmp(argv[i], "-s")) {
        if (i + 1 >= argc || (sig = parse_sig(argv[i + 1])) < 0) {
            fprintf(stderr, "kill: %s: unknown signal\n", i + 1 < argc ? argv[i + 1] : "");
            return 2;
        }
        i += 2;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] && strcmp(argv[i], "--")) {
        if ((sig = parse_sig(argv[i] + 1)) < 0) {
            fprintf(stderr, "kill: %s: unknown signal\n", argv[i] + 1);
            return 2;
        }
        i++;
    }
    if (i < argc && !strcmp(argv[i], "--"))
        i++;
    if (i >= argc) {
        usage();
        return 2;
    }

    int rc = 0;
    for (; i < argc; i++) {
        char *end;
        errno = 0;
        long pid = strtol(argv[i], &end, 10);
        /* one too big must not turn into another (-1 is every process) */
        if (*end != '\0' || end == argv[i] || errno || pid != (pid_t)pid) {
            fprintf(stderr, "kill: %s: not a pid\n", argv[i]);
            rc = 1;
            continue;
        }
        if (kill((pid_t)pid, sig) < 0) {
            const char *why = errno == ESRCH ? "no such process"
                            : errno == EPERM ? "not permitted"
                                             : strerror(errno);
            fprintf(stderr, "kill: %s: %s\n", argv[i], why);
            rc = 1;
        }
    }
    return rc;
}
