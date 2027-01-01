/*
 * trap: commands the shell runs when a signal comes (or when it ends:
 * EXIT). The handler only notes the signal; the command runs between
 * commands (traps_run), as POSIX has it: after the command in front has
 * finished, before the next prompt, or when "wait" is cut short.
 */

#include <ctype.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "sh.h"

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
};

static char *action[NSIG];              /* [0]: EXIT; NULL: no trap */
static volatile sig_atomic_t pending[NSIG];
static volatile sig_atomic_t any_pending;
static volatile sig_atomic_t last_signal;

/* A name (INT, SIGINT, int), EXIT, or a number; -1 if none of those. */
int sig_number(const char *s)
{
    if (isdigit((unsigned char)*s)) {
        char *end;
        long n = strtol(s, &end, 10);
        return *end || n < 0 || n >= NSIG ? -1 : (int)n;
    }
    if (!strcasecmp(s, "EXIT"))
        return 0;
    if (!strncasecmp(s, "SIG", 3))
        s += 3;
    for (int i = 1; i < NSIG; i++)
        if (names[i] && !strcasecmp(s, names[i]))
            return i;
    return -1;
}

const char *sig_name(int sig)
{
    return sig > 0 && sig < NSIG && names[sig] ? names[sig] : "?";
}

static void on_signal(int sig)
{
    pending[sig] = 1;
    last_signal = sig;
    any_pending = 1;
}

/* Ctrl+C while the shell itself is in front (a loop of built-ins, wait,
   read, $(...)): what runs is dropped, the shell stays. No SA_RESTART, so
   that what it waits in returns. */
void on_interrupt(int sig)
{
    (void)sig;
    sh.interrupted = 1;
}

static void catch(int sig, void (*handler)(int))
{
#ifdef RAT_SIM
    signal(sig, handler);
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sigaction(sig, &sa, NULL);
#endif
}

/* What the shell does with sig when no trap is set: an interactive one
   lives through the terminal's signals (sh.c), anything else is the
   default. */
void base_action(int sig)
{
    if (sh.interactive && sig == SIGINT) {
        catch(sig, on_interrupt);
        return;
    }
    int ignore = sh.interactive && (sig == SIGINT || sig == SIGQUIT || sig == SIGTSTP ||
                                    sig == SIGTTIN || sig == SIGTTOU);
    signal(sig, ignore ? SIG_IGN : SIG_DFL);
}

int trap_pending(void)
{
    return any_pending;
}

int trap_last_signal(void)
{
    return last_signal;
}

/* The commands of the signals that came, each once; $? is kept. */
void traps_run(void)
{
    static int running;
    if (!any_pending || running)
        return;
    running = 1;
    any_pending = 0;
    for (int sig = 1; sig < NSIG; sig++) {
        if (!pending[sig])
            continue;
        pending[sig] = 0;
        if (!action[sig] || !*action[sig])
            continue;
        int status = sh.status;
        char *text = xstrdup(action[sig]);      /* it may set a new trap */
        run_text(text, strlen(text));
        free(text);
        sh.status = status;
    }
    running = 0;
}

/* The shell ends: the EXIT trap, once. */
void trap_exit(void)
{
    char *text = action[0];
    if (!text)
        return;
    action[0] = NULL;
    run_text(text, strlen(text));
    free(text);
}

static void print_trap(int sig)
{
    struct sbuf b = { 0 };
    sb_adds(&b, "trap -- ");
    sh_quote(&b, action[sig]);
    printf("%s %s\n", sb_str(&b), sig ? names[sig] : "EXIT");
    sb_free(&b);
}

/* trap: every trap; trap ACTION SIG...: set (ACTION '' ignores, - is the
   default); trap SIG...: back to the default; trap -l: the names. */
int b_trap(int argc, char **argv)
{
    int i = 1;
    if (i < argc && !strcmp(argv[i], "--"))
        i++;
    if (i < argc && !strcmp(argv[i], "-l")) {
        for (int s = 1; s < NSIG; s++)
            if (names[s])
                printf("%2d) SIG%-7s%s", s, names[s], s % 4 == 0 || s == NSIG - 1 ? "\n" : "  ");
        printf("\n");
        return 0;
    }
    if (i < argc && !strcmp(argv[i], "-p"))
        i++;
    if (i >= argc) {
        for (int s = 0; s < NSIG; s++)
            if (action[s])
                print_trap(s);
        return 0;
    }
    /* the first word is the action, unless it is a number (POSIX) */
    const char *act = NULL;
    if (sig_number(argv[i]) < 0 || !isdigit((unsigned char)argv[i][0]))
        act = argv[i++];
    if (act && !strcmp(act, "-"))
        act = NULL;
    if (i >= argc && act) {             /* "trap INT": a lone signal */
        i--;
        act = NULL;
    }
    int rc = 0;
    for (; i < argc; i++) {
        int sig = sig_number(argv[i]);
        if (sig < 0 || sig == SIGKILL || sig == SIGSTOP) {
            fprintf(stderr, "trap: %s: %s\n", argv[i],
                    sig < 0 ? "no such signal" : "cannot be caught");
            rc = 1;
            continue;
        }
        free(action[sig]);
        action[sig] = act ? xstrdup(act) : NULL;
        if (sig == 0)
            continue;
        if (!act) {
            base_action(sig);
        } else if (!*act) {
            signal(sig, SIG_IGN);
        } else {
            catch(sig, on_signal);      /* no SA_RESTART: "wait" returns */
        }
    }
    return rc;
}
