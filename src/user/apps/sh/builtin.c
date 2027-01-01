/*
 * sh: the built-in commands (see sh.h).
 *
 * A built-in runs inside the shell, either because it must change the
 * shell itself (cd, export, set, read, local, return...) or because a
 * script uses it so often that starting a program each time would be
 * slow (echo, test, [). exec.c runs them, with their redirections done
 * on the shell's own descriptors and undone afterwards.
 */

#include <ctype.h>
#include <errno.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

#include "sh.h"
#include "printf_impl.h"      /* b_printf; also /bin/printf */

int test_main(int argc, char **argv);

static int b_true(int argc, char **argv)
{
    (void)argc, (void)argv;
    return 0;
}

static int b_false(int argc, char **argv)
{
    (void)argc, (void)argv;
    return 1;
}

/* A count for break/continue/return/shift/exit: 'def' if not given. */
static int count_arg(const char *name, const char *arg, int def, int *ok)
{
    *ok = 1;
    if (!arg)
        return def;
    char *end;
    long v = strtol(arg, &end, 10);
    if (*end || end == arg || v < 0) {
        fprintf(stderr, "%s: %s: a number is needed\n", name, arg);
        *ok = 0;
        return def;
    }
    return (int)v;
}

static int b_cd(int argc, char **argv)
{
    /* -P and -L are taken: the directory shown is always the real one */
    while (argc > 1 && (!strcmp(argv[1], "-P") || !strcmp(argv[1], "-L") ||
                        !strcmp(argv[1], "--"))) {
        int last = argv[1][1] == '-';
        argc--, argv++;
        if (last)
            break;
    }
    if (argc > 2) {
        fprintf(stderr, "cd: too many arguments\n");
        return 1;
    }
    const char *dir = argc > 1 ? argv[1] : var_get("HOME");
    int print = 0;
    if (argc > 1 && !strcmp(dir, "-")) {
        dir = var_get("OLDPWD");
        if (!dir) {
            fprintf(stderr, "cd: OLDPWD not set\n");
            return 1;
        }
        print = 1;
    }
    if (!dir || !*dir) {                /* cd "$unset" && rm -r *: not here, not in / */
        fprintf(stderr, argc > 1 ? "cd: the name is empty\n" : "cd: HOME not set\n");
        return 1;
    }
    char old[512], now[512];
    if (!getcwd(old, sizeof old))
        old[0] = '\0';
    if (chdir(dir) != 0) {
        fprintf(stderr, "cd: %s: %s\n", dir, strerror(errno));
        return 1;
    }
    if (old[0])
        var_set("OLDPWD", old);
    if (getcwd(now, sizeof now)) {
        var_set("PWD", now);
        if (print)
            printf("%s\n", now);
    }
    return 0;
}

static int b_pwd(int argc, char **argv)
{
    (void)argc, (void)argv;
    char cwd[512];
    if (!getcwd(cwd, sizeof cwd)) {
        fprintf(stderr, "pwd: %s\n", strerror(errno));
        return 1;
    }
    printf("%s\n", cwd);
    return 0;
}

static int b_exit(int argc, char **argv)
{
    int ok;
    int code = count_arg("exit", argc > 1 ? argv[1] : NULL, sh.status, &ok);
    if (jobs_at_exit(1))
        return 1;                       /* stopped jobs: say so once */
    shell_exit(ok ? code & 0xFF : 2);
}

/* .state $? $$ $! IN-A-FUNCTION -OPTIONS: written by var_state in front of
   what a new sh runs for us, so that ( ) and $(...) go on where we are. */
static int b_state(int argc, char **argv)
{
    if (argc != 6)
        return 2;
    sh.pid = (pid_t)atoi(argv[2]);
    sh.last_bg = (pid_t)atoi(argv[3]);
    sh.funcs = atoi(argv[4]) > 0;
    for (const char *o = argv[5] + 1; *o; o++)
        set_option(*o, 1);
    sh.fresh = 1;
    return atoi(argv[1]);
}

/* echo [-n] args: the same as /bin/echo (no backslash escapes). */
static int b_echo(int argc, char **argv)
{
    int i = 1, newline = 1;
    if (argc > 1 && !strcmp(argv[1], "-n")) {
        newline = 0;
        i = 2;
    }
    for (; i < argc; i++) {
        fputs(argv[i], stdout);
        if (i < argc - 1)
            putchar(' ');
    }
    if (newline)
        putchar('\n');
    return fflush(stdout) == 0 ? 0 : 1;
}

static int b_export(int argc, char **argv)
{
    if (argc == 1 || (argc == 2 && !strcmp(argv[1], "-p"))) {
        var_print(1);
        return 0;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int nl = var_name_len(argv[i]);
        if (!nl || (argv[i][nl] && argv[i][nl] != '=')) {
            fprintf(stderr, "export: %s: not a valid name\n", argv[i]);
            rc = 1;
            continue;
        }
        if (argv[i][nl] == '=')
            var_setn(argv[i], (size_t)nl, argv[i] + nl + 1);
        char name[128];
        snprintf(name, sizeof name, "%.*s", nl, argv[i]);
        var_export(name);
    }
    return rc;
}

/* local NAME[=value]: until the function ends. */
static int b_local(int argc, char **argv)
{
    if (!sh.funcs) {
        fprintf(stderr, "local: only inside a function\n");
        return 1;
    }
    for (int i = 1; i < argc; i++) {
        int nl = var_name_len(argv[i]);
        if (!nl || (argv[i][nl] && argv[i][nl] != '=')) {
            fprintf(stderr, "local: %s: not a valid name\n", argv[i]);
            return 1;
        }
        char name[128];
        snprintf(name, sizeof name, "%.*s", nl, argv[i]);
        var_local(name);
        if (argv[i][nl] == '=')
            var_set(name, argv[i] + nl + 1);
    }
    return 0;
}

static int b_unset(int argc, char **argv)
{
    int funcs = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-f"))
            funcs = 1;
        else if (!strcmp(argv[i], "-v"))
            funcs = 0;
        else if (funcs)
            func_unset(argv[i]);
        else
            var_unset(argv[i]);
    }
    return 0;
}

int set_option(char c, int on)
{
    switch (c) {
    case 'f': sh.noglob = on; return 0;
    case 'x': sh.xtrace = on; return 0;
    case 'e': sh.errexit = on; return 0;
    case 'u': sh.nounset = on; return 0;
    }
    return -1;
}

static int b_set(int argc, char **argv)
{
    if (argc == 1) {
        var_print(0);
        return 0;
    }
    int i = 1;
    for (; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--")) {
            i++;
            set_args(argv + i, argc - i);
            return 0;
        }
        if ((a[0] != '-' && a[0] != '+') || !a[1])
            break;
        int on = a[0] == '-';
        for (a++; *a; a++) {
            if (set_option(*a, on) < 0) {
                fprintf(stderr, "set: -%c: unknown option\n", *a);
                return 2;
            }
        }
    }
    if (i < argc)
        set_args(argv + i, argc - i);
    return 0;
}

static int b_shift(int argc, char **argv)
{
    int ok, n = count_arg("shift", argc > 1 ? argv[1] : NULL, 1, &ok);
    if (!ok)
        return 2;
    if (n > sh.nargs) {
        fprintf(stderr, "shift: only %d arguments\n", sh.nargs);
        return 1;
    }
    char **rest = sh.args + n;
    int count = sh.nargs - n;
    char **copy = xmalloc(((size_t)count + 1) * sizeof *copy);
    memcpy(copy, rest, ((size_t)count + 1) * sizeof *copy);
    for (int i = 0; i < count; i++)
        copy[i] = xstrdup(copy[i]);
    set_args(copy, count);
    for (int i = 0; i < count; i++)
        free(copy[i]);
    free(copy);
    return 0;
}

static int b_break(int argc, char **argv)
{
    int ok, n = count_arg(argv[0], argc > 1 ? argv[1] : NULL, 1, &ok);
    if (!ok || n < 1)
        return 2;
    if (!sh.loops) {
        fprintf(stderr, "%s: only inside a loop\n", argv[0]);
        return 1;
    }
    if (n > sh.loops)
        n = sh.loops;
    if (argv[0][0] == 'b')
        sh.breaking = n;
    else
        sh.continuing = n;
    return 0;
}

static int b_return(int argc, char **argv)
{
    int ok, n = count_arg("return", argc > 1 ? argv[1] : NULL, sh.status, &ok);
    if (!sh.funcs && !sh.sourced) {
        fprintf(stderr, "return: only in a function or a . file\n");
        return 1;
    }
    sh.status = ok ? n & 0xFF : 2;
    sh.returning = 1;
    return sh.status;
}

/* . file: its commands run here, in this shell. A name without '/' is
   looked for in $PATH, then in the working directory. */
static int b_dot(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "%s: a file is needed\n", argv[0]);
        return 2;
    }
    char path[512];
    struct stat st;
    if (strchr(argv[1], '/') || find_program(argv[1], path, sizeof path) != 0 ||
        stat(path, &st) != 0)
        snprintf(path, sizeof path, "%s", argv[1]);
    char **old_args = NULL;
    int old_n = 0, own_args = argc > 2;
    if (own_args) {                     /* . file args: $1... for the file */
        old_args = sh.args;
        old_n = sh.nargs;
        sh.args = NULL;
        sh.nargs = 0;
        set_args(argv + 2, argc - 2);
    }
    sh.sourced++;
    int rc = run_file(path, 1);
    sh.sourced--;
    sh.returning = 0;
    if (own_args) {
        set_args(NULL, 0);
        free(sh.args);
        sh.args = old_args;
        sh.nargs = old_n;
    }
    return rc;
}

static int b_eval(int argc, char **argv)
{
    struct sbuf text = { 0 };
    for (int i = 1; i < argc; i++) {
        if (i > 1)
            sb_addc(&text, ' ');
        sb_adds(&text, argv[i]);
    }
    if (strspn(sb_str(&text), " \t\n") == text.len)
        sh.status = 0;                  /* nothing to run (else $? is still the last one's) */
    int rc = run_text(sb_str(&text), text.len);
    sb_free(&text);
    return rc;
}

/* read [-r] [-p prompt] [name...]: one line from stdin, cut at $IFS into
   the names (the last takes the rest; none: REPLY). A byte at a time, so
   that what follows the line is still there for the next reader. 1 at
   the end of the input. */
static int b_read(int argc, char **argv)
{
    int raw = 0, i = 1;
    const char *prompt = NULL;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-r"))
            raw = 1;
        else if (!strcmp(argv[i], "-p") && i + 1 < argc)
            prompt = argv[++i];
        else if (!strcmp(argv[i], "--")) {
            i++;
            break;
        } else {
            fprintf(stderr, "read: %s: unknown option\n", argv[i]);
            return 2;
        }
    }
    if (prompt && isatty(STDIN_FILENO)) {     /* only to someone typing */
        fputs(prompt, stderr);
        fflush(stderr);
    }
    fflush(stdout);
    struct sbuf line = { 0 };
    struct sbuf quoted = { 0 };     /* 1 where a character was escaped: no split there */
    int got_eof = 0;
    for (;;) {
        char c;
        ssize_t r = read(STDIN_FILENO, &c, 1);
        if (r < 0 && sh.interrupted) {  /* Ctrl+C */
            sb_free(&line);
            sb_free(&quoted);
            return 130;
        }
        if (r <= 0) {
            got_eof = 1;
            break;
        }
        if (c == '\n')
            break;
        if (c == '\\' && !raw) {
            if (read(STDIN_FILENO, &c, 1) <= 0) {
                got_eof = 1;
                break;
            }
            if (c == '\n')
                continue;               /* a line continuation */
            sb_addc(&line, c);
            sb_addc(&quoted, 1);
            continue;
        }
        sb_addc(&line, c);
        sb_addc(&quoted, 0);
    }

    const char *ifs = var_get("IFS");
    if (!ifs)
        ifs = " \t\n";
    const char *s = sb_str(&line);
    const char *q = sb_str(&quoted);
    size_t len = line.len, pos = 0;
#define IS_IFS(k) (!q[k] && s[k] && strchr(ifs, s[k]))
#define IS_WS(k) (IS_IFS(k) && (s[k] == ' ' || s[k] == '\t' || s[k] == '\n'))
    int nnames = argc - i;
    char *def[] = { "REPLY" };
    char **names = nnames ? argv + i : def;
    if (!nnames)
        nnames = 1;
    for (int k = 0; k < nnames; k++) {
        while (pos < len && IS_WS(pos))
            pos++;
        size_t start = pos, end;
        if (k == nnames - 1) {
            end = len;                  /* the last name takes the rest */
            while (end > start && IS_WS(end - 1))
                end--;
        } else {
            while (pos < len && !IS_IFS(pos))
                pos++;
            end = pos;
            if (pos < len)
                pos++;                  /* the separator */
        }
        char *v = xstrndup(s + start, end - start);
        if (!var_name_len(names[k])) {
            fprintf(stderr, "read: %s: not a valid name\n", names[k]);
            free(v);
            sb_free(&line);
            sb_free(&quoted);
            return 2;
        }
        var_set(names[k], v);
        free(v);
    }
#undef IS_WS
#undef IS_IFS
    int rc = got_eof;                   /* the line, if any, is set even so */
    sb_free(&line);
    sb_free(&quoted);
    return rc;
}

static int b_umask(int argc, char **argv)
{
    if (argc < 2) {
        mode_t m = umask(0);
        umask(m);
        printf("%04o\n", (unsigned)m);
        return 0;
    }
    char *end;
    long m = strtol(argv[1], &end, 8);
    if (*end || m < 0 || m > 0777) {
        fprintf(stderr, "umask: %s: an octal mode is needed\n", argv[1]);
        return 1;
    }
    umask((mode_t)m);
    return 0;
}

static int b_type(int argc, char **argv)
{
    int rc = 0;
    char path[512];
    for (int i = 1; i < argc; i++) {
        if (func_get(argv[i]))
            printf("%s is a function\n", argv[i]);
        else if (is_builtin(argv[i]))
            printf("%s is a shell built-in\n", argv[i]);
        else if (find_program(argv[i], path, sizeof path) == 0)
            printf("%s is %s\n", argv[i], path);
        else {
            fprintf(stderr, "type: %s: not found\n", argv[i]);
            rc = 1;
        }
    }
    return rc;
}

/* command -v NAME: what would run (only that form). */
static int b_command(int argc, char **argv)
{
    if (argc < 3 || strcmp(argv[1], "-v")) {
        fprintf(stderr, "command: only 'command -v name' is supported\n");
        return 2;
    }
    char path[512];
    int status = 0;
    for (int i = 2; i < argc; i++) {
        if (func_get(argv[i]) || is_builtin(argv[i]))
            printf("%s\n", argv[i]);
        else if (find_program(argv[i], path, sizeof path) == 0)
            printf("%s\n", path);
        else
            status = 1;
    }
    return status;
}

/* getopts optstring name [args]: the next option of $@ (or args) in
   name, its argument in OPTARG; OPTIND counts the arguments done. */
static int b_getopts(int argc, char **argv)
{
    static int sub = 1;                 /* where in a "-abc" we are */
    static int last_ind;
    if (argc < 3) {
        fprintf(stderr, "getopts: optstring and name are needed\n");
        return 2;
    }
    const char *opts = argv[1];
    char **args = argc > 3 ? argv + 3 : sh.args;
    int nargs = argc > 3 ? argc - 3 : sh.nargs;
    const char *oi = var_get("OPTIND");
    int ind = oi ? atoi(oi) : 1;
    if (ind < 1)
        ind = 1;
    if (ind != last_ind)
        sub = 1;                        /* OPTIND was reset: start over */
    int quiet = opts[0] == ':';
    if (quiet)
        opts++;
    char num[16];
    var_unset("OPTARG");
    if (ind > nargs || args[ind - 1][0] != '-' || !args[ind - 1][1] || !strcmp(args[ind - 1], "--")) {
        if (ind <= nargs && !strcmp(args[ind - 1], "--"))
            ind++;
        snprintf(num, sizeof num, "%d", ind);
        var_set("OPTIND", num);
        var_set(argv[2], "?");
        last_ind = ind;
        sub = 1;
        return 1;
    }
    const char *a = args[ind - 1];
    char c = a[sub];
    const char *spec = c != ':' ? strchr(opts, c) : NULL;
    char opt[2] = { c, 0 };
    if (!a[++sub]) {
        ind++;
        sub = 1;
    }
    if (!spec) {
        if (quiet)
            var_set("OPTARG", opt);
        else
            fprintf(stderr, "%s: -%c: unknown option\n", sh.arg0 ? sh.arg0 : "sh", c);
        var_set(argv[2], "?");
    } else if (spec[1] == ':') {
        if (sub > 1) {                  /* -ovalue */
            var_set("OPTARG", a + sub);
            ind++;
            sub = 1;
        } else if (ind <= nargs) {      /* -o value */
            var_set("OPTARG", args[ind - 1]);
            ind++;
        } else {
            if (quiet) {
                var_set("OPTARG", opt);
                var_set(argv[2], ":");
            } else {
                fprintf(stderr, "%s: -%c needs a value\n", sh.arg0 ? sh.arg0 : "sh", c);
                var_set(argv[2], "?");
            }
            goto done;
        }
        var_set(argv[2], opt);
    } else {
        var_set(argv[2], opt);
    }
done:
    snprintf(num, sizeof num, "%d", ind);
    var_set("OPTIND", num);
    last_ind = ind;
    return 0;
}

static int b_jobs(int argc, char **argv)
{
    (void)argc, (void)argv;
    jobs_print();
    return 0;
}

static int b_fg(int argc, char **argv)
{
    return jobs_continue(argc, argv, 1);
}

static int b_bg(int argc, char **argv)
{
    return jobs_continue(argc, argv, 0);
}

/* kill: /bin/kill, unless a job (%n) is named: then here, for the job's
   group. */
static int b_kill(int argc, char **argv)
{
    int jobs_named = 0;
    for (int i = 1; i < argc; i++)
        jobs_named |= argv[i][0] == '%';
    if (!jobs_named) {
        char path[512];
        if (find_program("kill", path, sizeof path) != 0) {
            fprintf(stderr, "kill: /bin/kill is missing\n");
            return 127;
        }
        pid_t pid;
        int st;
        fflush(stdout);
        if (posix_spawn(&pid, path, NULL, NULL, argv, environ) != 0)
            return 126;
        while (waitpid(pid, &st, 0) < 0)
            if (errno != EINTR)
                return 1;
        return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + WTERMSIG(st);
    }
    int sig = SIGTERM, i = 1;
    if (i + 1 < argc && !strcmp(argv[i], "-s")) {
        sig = sig_number(argv[i + 1]);
        i += 2;
    } else if (i < argc && argv[i][0] == '-' && argv[i][1] && strcmp(argv[i], "--")) {
        sig = sig_number(argv[i] + 1);
        i++;
    }
    if (i < argc && !strcmp(argv[i], "--"))
        i++;
    if (sig < 0) {
        fprintf(stderr, "kill: no such signal\n");
        return 2;
    }
    int rc = 0;
    for (; i < argc; i++) {
        int r;
        if (argv[i][0] == '%') {
            int j = job_find(argv[i], "kill");
            if (j < 0) {
                rc = 1;
                continue;
            }
            r = job_signal(j, sig);
        } else {
            r = kill((pid_t)atoi(argv[i]), sig);
        }
        if (r != 0) {
            fprintf(stderr, "kill: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    return rc;
}

/* wait: for every background job; wait PID... or %n...: for those, the
   last one's status. */
static int b_wait(int argc, char **argv)
{
    if (argc == 1)
        return jobs_wait(0);
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '%') {
            int j = job_find(argv[i], "wait");
            rc = j < 0 ? 127 : jobs_wait_job(j);
            continue;
        }
        if (!*argv[i] || strspn(argv[i], "0123456789") != strlen(argv[i])) {
            fprintf(stderr, "wait: %s: not a process number or a job\n", argv[i]);
            rc = 2;
            continue;
        }
        rc = jobs_wait((pid_t)atoi(argv[i]));
        if (rc < 0) {
            fprintf(stderr, "wait: %s: not a child of this shell\n", argv[i]);
            rc = 127;
        }
    }
    return rc;
}

static int b_help(int argc, char **argv)
{
    (void)argc, (void)argv;
    printf("sh built-ins:\n"
           "  cd [dir|-]  pwd  echo [-n]  printf FORMAT [ARG...]  exit [n]\n"
           "  export NAME[=VAL]  unset [-f] NAME  local NAME[=VAL]\n"
           "  set [-efux] [-- args]  shift [n]  read [-r] [-p prompt] NAME...\n"
           "  test EXPR, [ EXPR ]  true  false  :  type NAME  command -v NAME\n"
           "  . FILE  eval ARGS  exec [CMD]  umask [MODE]  getopts OPTS NAME\n"
           "  break [n]  continue [n]  return [n]  help\n"
           "  jobs  fg [%%n]  bg [%%n]  wait [pid|%%n]  kill [-SIG] pid|%%n  trap [CMD] SIG...\n"
           "Ctrl+Z stops the program in front; fg goes on with it, bg lets it run behind.\n"
           "The language: 'quotes' \"$VAR\" ${VAR:-default} $(cmd) $((1+2)) ~ * ? [a-z],\n"
           "a | b, a && b, a || b, a; b, a &, > >> < 2> 2>&1 <<EOF, ( ), { },\n"
           "if/then/elif/else/fi, while/until/do/done, for/in, case/esac, name() { }.\n");
    return 0;
}

static const struct {
    const char *name;
    builtin_fn *fn;
} builtins[] = {
    { ":", b_true }, { "true", b_true }, { "false", b_false }, { "cd", b_cd },
    { "pwd", b_pwd }, { "exit", b_exit }, { "echo", b_echo }, { "printf", b_printf },
    { "export", b_export },
    { "local", b_local }, { "unset", b_unset }, { "set", b_set }, { "shift", b_shift },
    { "break", b_break }, { "continue", b_break }, { "return", b_return }, { ".", b_dot },
    { "source", b_dot }, { "eval", b_eval }, { "read", b_read }, { "test", test_main },
    { "[", test_main }, { "umask", b_umask }, { "type", b_type }, { "command", b_command },
    { "getopts", b_getopts }, { "exec", b_true /* exec.c does it */ }, { "jobs", b_jobs },
    { "wait", b_wait }, { "help", b_help }, { "fg", b_fg }, { "bg", b_bg },
    { "kill", b_kill }, { "trap", b_trap }, { ".state", b_state },
};

builtin_fn *find_builtin(const char *name)
{
    for (size_t i = 0; i < sizeof builtins / sizeof builtins[0]; i++)
        if (!strcmp(builtins[i].name, name))
            return builtins[i].fn;
    return NULL;
}

int is_builtin(const char *name)
{
    return find_builtin(name) != NULL;
}
