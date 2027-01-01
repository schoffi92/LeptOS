/*
 * sh - the LeptOS shell. It is an ordinary POSIX program: stdin and stdout
 * are the terminal (the terminal window starts it on a pseudo-terminal).
 * At a terminal it reads each line with its own editor (line.c, in raw
 * mode); anywhere else, a byte at a time.
 *
 *   sh                      read commands from stdin (a prompt if it is a
 *                           terminal)
 *   sh -c 'text' [$0 [$1..]]  run text
 *   sh file [args]          run a file of commands
 *   sh -s [args]            read commands from stdin, with arguments
 *
 * -e -f -u -x in front are set's (sh -ec 'text', #!/bin/sh -e).
 *
 * The language is a subset of the POSIX shell's: see sh.h for how the
 * parts fit, and docs/shell.md for what a user can write.
 */

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/utsname.h>
#include <unistd.h>

#include "sh.h"

extern char **environ;

/* The default prompt: "user:~/dir$ " (or # for root), coloured. */
#define DEFAULT_PS1 "\\e[92m\\u\\e[0m:\\e[94m\\w\\e[0m\\$ "

/* PS1 (or PS2 for a command that goes on) with its escapes worked out:
   \u user, \h host, \w the working directory (~ for home), \W its last
   part, \$ # for root else $, \n, \e (ESC: colours), \\. \[ and \] are
   accepted and mean nothing here (the editor measures escapes itself). */
static char *prompt_text(int more)
{
    const char *ps = var_get(more ? "PS2" : "PS1");
    if (!ps)
        ps = more ? "> " : DEFAULT_PS1;
    struct sbuf b = { 0 };
    sb_adds(&b, "");
    for (const char *c = ps; *c; c++) {
        if (*c != '\\' || !c[1]) {
            sb_addc(&b, *c);
            continue;
        }
        char cwd[512];
        switch (*++c) {
        case 'u': {
            const char *user = var_get("USER");
            struct passwd *pw = (!user || !*user) ? getpwuid(getuid()) : NULL;
            sb_adds(&b, user && *user ? user : pw ? pw->pw_name : "?");
            break;
        }
        case 'h': {
            struct utsname u;
            sb_adds(&b, uname(&u) == 0 ? u.nodename : "leptos");
            break;
        }
        case 'w':
        case 'W': {
            if (!getcwd(cwd, sizeof cwd))
                strcpy(cwd, "?");
            const char *home = var_get("HOME");
            size_t hl = home ? strlen(home) : 0;
            const char *shown = cwd;
            if (*c == 'W' && strcmp(cwd, "/")) {
                shown = strrchr(cwd, '/') + 1;
            } else if (hl > 1 && !strncmp(cwd, home, hl) && (cwd[hl] == '/' || !cwd[hl])) {
                sb_addc(&b, '~');
                shown = cwd + hl;
            }
            sb_adds(&b, shown);
            break;
        }
        case '$': sb_addc(&b, getuid() == 0 ? '#' : '$'); break;
        case 'n': sb_addc(&b, '\n'); break;
        case 'e': sb_addc(&b, '\x1b'); break;
        case '\\': sb_addc(&b, '\\'); break;
        case '[': case ']': break;
        default: sb_addc(&b, '\\'); sb_addc(&b, *c); break;
        }
    }
    return sb_take(&b);
}

/* One line, '\n' and all, added to b. From a terminal the line editor
   (line.c) reads it; from anything else we take a byte at a time, so
   that a program we start next still finds the rest of its input
   (sh < script with "read" or "cat" in it). 1: a line, 0: the end of
   the input, -1: Ctrl-C. */
static int read_line(struct sbuf *b, int more)
{
    if (sh.interactive) {
        char *prompt = prompt_text(more);
        int r = line_read(prompt, b);
        free(prompt);
        return r;
    }
    char buf[1];
    size_t had = b->len;
    for (;;) {
        ssize_t r = read(STDIN_FILENO, buf, 1);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            return b->len > had;
        sb_addn(b, buf, (size_t)r);
        if (buf[r - 1] == '\n')
            return 1;
    }
}

/* Read, parse, run. A command that goes on (an open quote, a trailing |,
   a here-document) gets more lines first: the text so far is parsed again
   from its start each time a line comes, which is simple and fast enough
   for what a person types. */
static int repl(void)
{
    struct sbuf text = { 0 };
    if (sh.interactive)
        printf("LeptOS sh. Type 'help' for the built-ins, Ctrl-D to leave.\n");
    for (;;) {
        if (!text.len) {
            traps_run();
            jobs_reap(1);               /* finished jobs: before a fresh prompt only */
        }
        int got = read_line(&text, text.len > 0);
        if (got < 0) {                  /* Ctrl-C: the command so far is dropped */
            text.len = 0;
            sh.status = 130;
            continue;
        }
        if (!got) {
            if (text.len) {
                fprintf(stderr, "sh: unexpected end of input\n");
                sh.status = 2;
                if (sh.interactive) {   /* Ctrl-D at "> ": drop the command, not the shell */
                    text.len = 0;
                    continue;
                }
            }
            if (sh.interactive && jobs_at_exit(1))
                continue;               /* stopped jobs: said so; Ctrl-D again leaves */
            break;
        }
        struct parser p;
        parser_init(&p, text.s, text.len, 0);
        size_t done = 0;
        for (;;) {
            struct node *n;
            int r = parse_command(&p, &n);
            if (r == P_INCOMPLETE) {
                /* keep what has not run yet, and read on */
                memmove(text.s, text.s + done, text.len - done);
                text.len -= done;
                text.s[text.len] = '\0';
                break;
            }
            if (r == P_EMPTY || r == P_ERROR) {
                if (r == P_ERROR) {
                    fprintf(stderr, "sh: %s\n", p.err);
                    sh.status = 2;
                    if (!sh.interactive) {      /* a script (sh < file) stops there */
                        sb_free(&text);
                        return 2;
                    }
                }
                text.len = 0;
                break;
            }
            done = p.pos;
            sh.interrupted = 0;
            run_node(n);
            ar_reset();
            if (sh.interrupted) {       /* Ctrl+C: the rest of the line is dropped */
                sh.interrupted = 0;
                sh.status = 130;
                clearerr(stdout);       /* (it may have cut a write short) */
                text.len = 0;
                break;
            }
        }
        ar_reset();
    }
    sb_free(&text);
    return sh.status;
}

#ifndef RAT_SIM
/* The terminal has gone (its window closed): the jobs are told, then we
   end as SIGHUP says. History is already saved, line by line. */
static void on_hangup(int sig)
{
    jobs_hangup();
    signal(sig, SIG_DFL);
    raise(sig);
}
#endif

/* Loops, functions and the parser recurse: more than the 16 KiB a
   process starts with (see posix.c). */
const size_t posix_stack_size = 512 * 1024;

int main(int argc, char **argv)
{
    sh.stack_base = (uintptr_t)__builtin_frame_address(0);
    var_import(environ);
    char cwd[512];
    if (!var_get("PWD") && getcwd(cwd, sizeof cwd))
        var_set("PWD", cwd);
    sh.arg0 = argv[0];
    sh.pid = getpid();

    int a = 1, from_text = 0, from_stdin = 0;
    for (; a < argc && (argv[a][0] == '-' || argv[a][0] == '+') && argv[a][1]; a++) {
        if (!strcmp(argv[a], "--")) {
            a++;
            break;
        }
        int on = argv[a][0] == '-';
        for (const char *o = argv[a] + 1; *o; o++) {
            if (on && *o == 'c')
                from_text = 1;
            else if (on && *o == 's')
                from_stdin = 1;
            else if (*o != 'i' && set_option(*o, on) < 0) {     /* -i: it is on a terminal */
                fprintf(stderr, "sh: -%c: unknown option\n"
                                "usage: sh [-efux] [file [args] | -c text [$0 [args]] | -s [args]]\n", *o);
                return 2;
            }
        }
    }
    if (a < argc && !strcmp(argv[a], "-"))
        a++;                            /* an old way to end the options */
    if (from_text) {
        if (a >= argc) {
            fprintf(stderr, "sh: -c needs the text to run\n");
            return 2;
        }
        const char *text = argv[a++];
        if (a < argc)
            sh.arg0 = argv[a++];
        set_args(argv + a, argc - a);
        shell_exit(run_text(text, strlen(text)));
    }
    if (a < argc && !from_stdin) {
        sh.arg0 = argv[a];
        set_args(argv + a + 1, argc - a - 1);
        shell_exit(run_file(argv[a], 1));
    }
    set_args(argv + a, argc - a);
    sh.interactive = isatty(STDIN_FILENO);
    if (sh.interactive) {
#ifndef RAT_SIM
        /* A session leader takes its terminal (the terminal window has
           given it already, if that is where we run). Started behind
           (sh &), we stop until we are brought to the front. */
        if (getsid(0) == getpid())
            ioctl(STDIN_FILENO, TIOCSCTTY, 0);
        pid_t front;
        while ((front = tcgetpgrp(STDIN_FILENO)) > 0 && front != getpgrp())
            kill(-getpgrp(), SIGTTIN);
#endif
        /* The terminal's signals (Ctrl+C, Ctrl+\, Ctrl+Z, a background
           read) are for the job in front, not for us: ignored here,
           given back to what we start (exec.c, child_attr). Ctrl+C with
           no job in front ends what we run ourselves (trap.c). */
        base_action(SIGINT);
        signal(SIGQUIT, SIG_IGN);
        signal(SIGTSTP, SIG_IGN);
        signal(SIGTTIN, SIG_IGN);
        signal(SIGTTOU, SIG_IGN);
#ifndef RAT_SIM
        /* Job control: a group of our own, in front on the terminal; each
           job gets a group of its own (exec.c). */
        if (getpgrp() != getpid())
            setpgid(0, 0);
        sh.tty_fd = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 10);
        if (sh.tty_fd >= 0 && tcsetpgrp(sh.tty_fd, getpgrp()) == 0) {
            sh.monitor = 1;
            signal(SIGHUP, on_hangup);
        }
#endif
        line_history_load();
        /* ~/.shrc: the user's own settings, functions, PS2... */
        const char *home = var_get("HOME");
        if (home && *home) {
            struct sbuf rc = { 0 };
            sb_adds(&rc, home);
            sb_adds(&rc, "/.shrc");
            run_file(sb_str(&rc), 0);
            sb_free(&rc);
        }
    }
    shell_exit(repl());
}
