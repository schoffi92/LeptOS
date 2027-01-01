/*
 * sh: running the tree (see sh.h).
 *
 * Programs are started with posix_spawn, which takes the descriptor
 * changes a child needs as a list ("file actions"): a pipeline is a pipe
 * per '|' and each command's stdin/stdout moved onto its ends. Files that
 * redirections name are opened here, in the shell, so that an error can
 * say which file; the child then gets them by dup2.
 *
 * Every descriptor the shell opens for itself is moved to 10 or above and
 * marked close-on-exec, so a child holds only what its actions give it.
 * That matters for pipes: a reader sees the end only once every copy of
 * the write end is closed.
 *
 * Built-ins, functions and the compound commands run inside the shell
 * (cd must change *our* directory, a loop must see the variables it
 * sets), with their redirections done on our own descriptors and undone
 * after. What must run in a process of its own - a pipeline's parts that
 * are not programs, '&', ( ), $(...) - is given to a new "sh -c" with the
 * text to run and our state (functions, variables, options) in front.
 */

#include <errno.h>
#include <fcntl.h>
#include <fnmatch.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/termios.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sh.h"

extern char **environ;

#ifndef SH_PATH
#define SH_PATH "/bin/sh"           /* this shell, for what runs in a new one */
#endif

struct shell sh;

void set_args(char **v, int n)
{
    for (int i = 0; i < sh.nargs; i++)
        free(sh.args[i]);
    free(sh.args);
    sh.args = xmalloc(((size_t)n + 1) * sizeof *sh.args);
    for (int i = 0; i < n; i++)
        sh.args[i] = xstrdup(v[i]);
    sh.args[n] = NULL;
    sh.nargs = n;
}

/* ------------------------------------------------------------------------ */
/* Redirections                                                             */
/* ------------------------------------------------------------------------ */

#define MAX_ACTIONS 32

enum {
    HERE_NOW,       /* a built-in: the here-document is written into a pipe now */
    HERE_LATER,     /* a program: written once it has started (finish) */
    HERE_FILE,      /* a compound command, a function: a file in /tmp */
};

struct rplan {
    struct { int fd, src; } act[MAX_ACTIONS];   /* dup2(src, fd); src -1: close(fd) */
    int nact;
    int opened[MAX_ACTIONS];                    /* ours: closed once started */
    int nopened;
    int here_fd[MAX_HEREDOCS];                  /* here-documents still to write */
    char *here_body[MAX_HEREDOCS];
    int nhere;
    struct tmpfile *tmp[MAX_HEREDOCS];          /* files to delete afterwards */
    int ntmp;
    struct sbuf late;                           /* from the first FIFO on (HERE_LATER): the
                                                   redirections the command's own process does */
};

/* Out of the way of the descriptors commands use, and not inherited. */
static int high_fd(int fd)
{
    if (fd < 0)
        return -1;
    int h = fcntl(fd, F_DUPFD_CLOEXEC, 10);
    close(fd);
    return h;
}

static int write_all(int fd, const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0 && errno == EINTR && !sh.interrupted)
            continue;
        if (w <= 0)
            return -1;                  /* EPIPE: the command did not read it all */
        s += w;
        n -= (size_t)w;
    }
    return 0;
}

static int add_action(struct rplan *rp, int fd, int src)
{
    if (rp->nact == MAX_ACTIONS) {
        fprintf(stderr, "sh: too many redirections\n");
        return -1;
    }
    rp->act[rp->nact].fd = fd;
    rp->act[rp->nact].src = src;
    rp->nact++;
    return 0;
}

/* fd is open now, or an earlier redirection of the same command opens it
   (3>log >&3). */
static int will_be_open(struct rplan *rp, int fd)
{
    for (int i = rp->nact - 1; i >= 0; i--)
        if (rp->act[i].fd == fd)
            return rp->act[i].src >= 0;
    return fcntl(fd, F_GETFD) >= 0;
}

/* Is path a FIFO that this open would wait on, until the other side opens it? */
static int waits_for_peer(const char *path, int op)
{
    struct stat st;
    return op != T_LESSGREAT && stat(path, &st) == 0 && S_ISFIFO(st.st_mode);
}

/* One more redirection for the command's own process, as text: fd, op,
   and the word, expanded already. */
static void add_late(struct rplan *rp, int fd, const char *op, const char *word)
{
    sb_printf(&rp->late, " %d%s", fd, op);
    sh_quote(&rp->late, word);
}

static int keep_open(struct rplan *rp, int fd)
{
    rp->opened[rp->nopened++] = fd;
    return fd;
}

/* The files here-documents are in now: deleted once their command is
   done, or when the shell ends in the middle of it (exit in a loop). A
   deleted file cannot be read on, so not before. */
struct tmpfile {
    struct tmpfile *next;
    char path[24];
};
static struct tmpfile *tmpfiles;

static void tmp_delete(struct tmpfile *t)
{
    for (struct tmpfile **p = &tmpfiles; *p; p = &(*p)->next)
        if (*p == t) {
            *p = t->next;
            break;
        }
    unlink(t->path);
    free(t);
}

static void tmp_delete_all(void)
{
    while (tmpfiles)
        tmp_delete(tmpfiles);
}

/* A here-document as a file: what a loop reads can be passed on to the
   programs it starts whatever its size (a pipe that still holds more than
   a few KiB cannot be). -1 (reported) if that cannot be done. */
static int here_file(struct rplan *rp, const char *body)
{
    static int at_end;
    struct tmpfile *t = xmalloc(sizeof *t);
    strcpy(t->path, "/tmp/.sh-XXXXXX");
    int fd = mkstemp(t->path);          /* a new file, of a name nobody can guess */
    if (fd < 0) {
        fprintf(stderr, "sh: here-document: %s\n", strerror(errno));
        free(t);
        return -1;
    }
    if (!at_end)
        at_end = atexit(tmp_delete_all) == 0;
    t->next = tmpfiles;
    tmpfiles = t;
    rp->tmp[rp->ntmp++] = t;
    if (write_all(fd, body, strlen(body)) < 0 || lseek(fd, 0, SEEK_SET) != 0) {
        fprintf(stderr, "sh: here-document: %s\n", strerror(errno));
        close(fd);
        return -1;
    }
    return high_fd(fd);
}

#define HERE_PIPE 2048      /* what surely fits into a pipe nobody reads yet */

/* Open what the redirections name and list what goes where. For a program
   (HERE_LATER) not a FIFO: opening one waits for its other side, and that
   must be the command's wait, not the shell's ("cmd > fifo &" returns at
   once). It and what comes after it go to rp->late. */
static int prepare(struct redir *r, struct rplan *rp, int here)
{
    for (; r; r = r->next) {
        if (rp->nopened >= MAX_ACTIONS - 1) {
            fprintf(stderr, "sh: too many redirections\n");
            return -1;
        }
        switch (r->op) {
        case T_LESS: case T_GREAT: case T_DGREAT: case T_CLOBBER: case T_LESSGREAT: {
            char *path = expand_string(r->word);
            if (!path)
                return -1;
            int flags = r->op == T_LESS ? O_RDONLY
                      : r->op == T_DGREAT ? O_WRONLY | O_CREAT | O_APPEND
                      : r->op == T_LESSGREAT ? O_RDWR | O_CREAT
                      : O_WRONLY | O_CREAT | O_TRUNC;
            if (here == HERE_LATER && (rp->late.len || waits_for_peer(path, r->op))) {
                add_late(rp, r->fd, r->op == T_LESS ? "<" : r->op == T_DGREAT ? ">>"
                                  : r->op == T_LESSGREAT ? "<>" : r->op == T_CLOBBER ? ">|" : ">", path);
                free(path);
                break;
            }
            int fd = open(path, flags, 0666);
            if (fd < 0) {
                fprintf(stderr, "sh: %s: %s\n", path, strerror(errno));
                free(path);
                return -1;
            }
            free(path);
            if (add_action(rp, r->fd, keep_open(rp, high_fd(fd))) < 0)
                return -1;
            break;
        }
        case T_LESSAND: case T_GREATAND: {
            char *w = expand_string(r->word);
            if (!w)
                return -1;
            if (rp->late.len) {
                add_late(rp, r->fd, r->op == T_LESSAND ? "<&" : ">&", w);
                free(w);
                break;
            }
            int src = -2;
            if (!strcmp(w, "-"))
                src = -1;
            else if (*w && strspn(w, "0123456789") == strlen(w) && will_be_open(rp, atoi(w)))
                src = atoi(w);
            if (src == -2)
                fprintf(stderr, "sh: %s: bad file descriptor\n", w);
            free(w);
            if (src == -2 || add_action(rp, r->fd, src) < 0)
                return -1;
            break;
        }
        case T_DLESS: case T_DLESSDASH: {
            const char *raw = r->body ? r->body : "";
            char *body = r->quoted ? xstrdup(raw) : expand_heredoc(raw);
            if (!body)
                return -1;
            int rd = -1;
            if ((here == HERE_FILE || (here == HERE_NOW && strlen(body) > HERE_PIPE)) &&
                rp->ntmp < MAX_HEREDOCS) {
                rd = here_file(rp, body);
                free(body);
                if (rd < 0)
                    return -1;
            } else {
                int pf[2];
                if (pipe(pf) < 0) {
                    fprintf(stderr, "sh: here-document: %s\n", strerror(errno));
                    free(body);
                    return -1;
                }
                rd = high_fd(pf[0]);
                int wr = high_fd(pf[1]);
                if (here == HERE_LATER) {
                    rp->here_fd[rp->nhere] = wr;
                    rp->here_body[rp->nhere++] = body;
                } else {
                    write_all(wr, body, strlen(body));
                    close(wr);
                    free(body);
                }
            }
            if (add_action(rp, r->fd, keep_open(rp, rd)) < 0)
                return -1;
            break;
        }
        }
    }
    return 0;
}

/* Once the programs have started: the here-documents, then our copies. */
static void finish(struct rplan *rp)
{
    /* our copies of the reading ends first: once the command is gone,
       writing on must fail, not wait for ever (nor kill us: SIGPIPE) */
    for (int i = 0; i < rp->nopened; i++)
        close(rp->opened[i]);
    rp->nopened = 0;
    if (rp->nhere) {
#ifdef SIGPIPE
        void (*was)(int) = signal(SIGPIPE, SIG_IGN);
#endif
        for (int i = 0; i < rp->nhere; i++) {
            write_all(rp->here_fd[i], rp->here_body[i], strlen(rp->here_body[i]));
            close(rp->here_fd[i]);
            free(rp->here_body[i]);
        }
#ifdef SIGPIPE
        if (was != SIG_ERR)
            signal(SIGPIPE, was);
#endif
    }
    rp->nhere = 0;
    for (int i = 0; i < rp->ntmp; i++)
        tmp_delete(rp->tmp[i]);
    rp->ntmp = 0;
    sb_free(&rp->late);
}

/* Inside the shell: do the plan on our own descriptors, keeping copies of
   what they were to put back (sv NULL: for good, exec >file). */
struct saved {
    int fd, copy;                       /* copy -1: it was not open */
};

static int apply(struct rplan *rp, struct saved *sv)
{
    int n = 0;
    fflush(stdout);
    fflush(stderr);
    for (int i = 0; i < rp->nact; i++) {
        int fd = rp->act[i].fd, seen = 0;
        for (int k = 0; k < n; k++)
            seen |= sv[k].fd == fd;
        if (!seen && sv) {
            sv[n].fd = fd;
            sv[n].copy = fcntl(fd, F_DUPFD_CLOEXEC, 10);
            n++;
        }
        if (rp->act[i].src < 0)
            close(fd);
        else
            dup2(rp->act[i].src, fd);
    }
    return n;
}

static void restore(struct saved *sv, int n)
{
    fflush(stdout);
    fflush(stderr);
    while (n--) {
        if (sv[n].copy >= 0) {
            dup2(sv[n].copy, sv[n].fd);
            close(sv[n].copy);
        } else {
            close(sv[n].fd);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Jobs                                                                     */
/* ------------------------------------------------------------------------ */

/* A wait status as $? has it: the exit code, or 128 + the signal that
   ended it (130 for Ctrl+C). */
static int wait_code(int st)
{
    return WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st);
}

/* waitpid for one child, through signals a trap catches (they cut a
   wait short: trap's handlers have no SA_RESTART). */
static pid_t wait_child(pid_t pid, int *st)
{
    pid_t r;
    while ((r = waitpid(pid, st, 0)) < 0 && errno == EINTR)
        ;
    return r;
}

/*
 * A job is a pipeline (or a '&' command). With job control (sh.monitor:
 * an interactive shell on a terminal of its session) each job is a
 * process group of its own: the first process leads it, the rest join
 * it. A job in front gets the terminal (tcsetpgrp, done by posix_spawn
 * before the child runs), so Ctrl+C and Ctrl+Z reach it and not us; when
 * it ends or stops, the terminal comes back to the shell's group. One
 * stopped by Ctrl+Z, or a background one that wanted to read, waits in
 * the table until fg or bg continues it (SIGCONT to its group).
 */

#define JOB_PIDS 16

enum { JOB_RUNNING, JOB_STOPPED };

static struct job {
    int used;
    pid_t pids[JOB_PIDS];               /* 0 once it has ended */
    int left;                           /* how many have not */
    pid_t last;                         /* its status is the job's */
    pid_t pgid;                         /* its group; 0 without job control */
    int state;
    int stopsig;                        /* what stopped it */
    unsigned seq;                       /* the newest is %+, the one before %- */
    int status;
    char *text;
#ifndef RAT_SIM
    struct termios modes;               /* the terminal as it left it */
    int have_modes;
#endif
} *jobs;                                /* (grows: a pointer into it does not last) */
static int njobs;
static unsigned job_seq;

/* The last background processes that ended, for a later "wait PID". */
#define PAST 256
static struct { pid_t pid; int status; } past[PAST];
static int past_at;

static int past_take(pid_t pid)         /* its status (once), or -1 */
{
    for (int i = 0; i < PAST; i++)
        if (pid && past[i].pid == pid) {
            past[i].pid = 0;
            return past[i].status;
        }
    return -1;
}

/* Starting a job's processes: in a group (jc_pgid, 0 until the first has
   started), and the first takes the terminal if the job is in front. */
static int jc_on, jc_fg;
static int in_subst;                    /* starting a $(...) */
static pid_t jc_pgid;

/* %+ and %-: the newest job, and the one before it. */
static int job_newest(int skip)
{
    int best = -1;
    for (int j = 0; j < njobs; j++)
        if (jobs[j].used && j != skip && (best < 0 || jobs[j].seq > jobs[best].seq))
            best = j;
    return best;
}

static char job_mark(int j)
{
    int cur = job_newest(-1);
    return j == cur ? '+' : j == job_newest(cur) ? '-' : ' ';
}

static const char *stop_text(int sig)
{
    return sig == SIGTTIN ? "Stopped (tty input)" : sig == SIGTTOU ? "Stopped (tty output)"
                                                                   : "Stopped";
}

static void job_report(int j, const char *state)
{
    fprintf(stderr, "[%d]%c  %-22s%s\n", j + 1, job_mark(j), state, jobs[j].text);
}

static int job_add(const pid_t *pids, int n, const char *text, size_t len, pid_t pgid,
                   int quiet)
{
    if (!quiet)
        sh.last_bg = pids[n - 1];
    past_take(pids[n - 1]);             /* an old process of the same number */
    int free_at = 0;
    while (free_at < njobs && jobs[free_at].used)
        free_at++;
    if (free_at == njobs) {
        njobs += 16;
        jobs = xrealloc(jobs, (size_t)njobs * sizeof *jobs);
        memset(jobs + free_at, 0, 16 * sizeof *jobs);
    }
    struct job *jb = &jobs[free_at];
    memset(jb, 0, sizeof *jb);
    jb->used = 1;
    for (int i = 0; i < n && i < JOB_PIDS; i++)
        if (pids[i])
            jb->pids[jb->left++] = pids[i];
    jb->last = pids[n - 1];
    jb->pgid = pgid;
    jb->seq = ++job_seq;
    jb->text = xstrndup(text, len);
    if (sh.interactive && !quiet)
        fprintf(stderr, "[%d] %d\n", free_at + 1, (int)pids[n - 1]);
    return free_at;
}

static void job_free(int j)
{
    free(jobs[j].text);
    jobs[j].used = 0;
}

/* What waitpid said about one of our children: which job it is in, and
   what that changes. */
static void job_status(pid_t pid, int st, int report)
{
    for (int j = 0; j < njobs; j++) {
        struct job *jb = &jobs[j];
        if (!jb->used)
            continue;
        for (int i = 0; i < JOB_PIDS; i++) {
            if (!pid || jb->pids[i] != pid)
                continue;
            if (WIFSTOPPED(st)) {
                if (jb->state != JOB_STOPPED) {
                    jb->state = JOB_STOPPED;
                    jb->stopsig = WSTOPSIG(st);
                    jb->seq = ++job_seq;
                    if (report && sh.interactive)
                        job_report(j, stop_text(jb->stopsig));
                }
                return;
            }
            if (WIFCONTINUED(st)) {
                jb->state = JOB_RUNNING;
                return;
            }
            jb->pids[i] = 0;
            if (pid == jb->last) {
                jb->status = wait_code(st);
                past[past_at].pid = pid;
                past[past_at].status = jb->status;
                past_at = (past_at + 1) % PAST;
            }
            if (--jb->left == 0) {
                if (report && sh.interactive) {
                    char state[32];
                    if (jb->status > 128 && WIFSIGNALED(st))
                        snprintf(state, sizeof state, "Killed (SIG%s)", sig_name(WTERMSIG(st)));
                    else if (jb->status)
                        snprintf(state, sizeof state, "Exit %d", jb->status);
                    else
                        snprintf(state, sizeof state, "Done");
                    job_report(j, state);
                }
                job_free(j);
            }
            return;
        }
    }
}

/* An interactive shell ignores the terminal's signals (sh.c); what it
   starts gets them back at their defaults, so Ctrl+C ends the program
   and not the shell. With job control it starts in the job's group.
   NULL: not interactive, nothing to do. */
static const posix_spawnattr_t *child_attr(void)
{
#ifdef RAT_SIM
    return NULL;                        /* the simulator has no signals */
#else
    static posix_spawnattr_t attr;
    static int ready;
    sigset_t def;
    if (!sh.interactive)
        return NULL;
    if (!ready) {
        if (posix_spawnattr_init(&attr) != 0)
            return NULL;
        ready = 1;
    }
    sigemptyset(&def);
    sigaddset(&def, SIGINT);
    sigaddset(&def, SIGQUIT);
    if (!in_subst) {                    /* $(...) is no job: stopped by Ctrl+Z, nobody
                                           could go on with it, and we would wait for ever */
        sigaddset(&def, SIGTSTP);
        sigaddset(&def, SIGTTIN);
        sigaddset(&def, SIGTTOU);
    }
    posix_spawnattr_setsigdefault(&attr, &def);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGDEF | (jc_on ? POSIX_SPAWN_SETPGROUP : 0));
    posix_spawnattr_setpgroup(&attr, jc_pgid);
    return &attr;
#endif
}

/* posix_spawn for every child of the shell: the job's group, the
   terminal for the first of a job in front. */
static int sh_spawn(pid_t *pid, const char *path, posix_spawn_file_actions_t *fa, char **argv,
                    char **env)
{
#ifndef RAT_SIM
    if (jc_on && jc_fg && !jc_pgid)
        posix_spawn_file_actions_addtcsetpgrp_np(fa, sh.tty_fd);
#endif
    int err = posix_spawn(pid, path, fa, child_attr(), argv, env);
    if (!err && jc_on && !jc_pgid)
        jc_pgid = *pid;
    return err;
}

/* The terminal back to the shell, with the modes it had. */
static void take_terminal(void)
{
#ifndef RAT_SIM
    if (sh.monitor)
        tcsetpgrp(sh.tty_fd, getpgrp());
#endif
}

/* Wait for job j in front until it ends or stops: its status (128 + the
   signal for a stop, as $? has it). */
static int job_wait_front(int j)
{
    struct job *jb = &jobs[j];
    int status = 0;
    if (!jb->pgid)
        return 1;
    while (jb->used && jb->state == JOB_RUNNING) {
        int st;
        pid_t pid = waitpid(-jb->pgid, &st, WUNTRACED);
        if (pid < 0) {
            if (errno == EINTR)
                continue;
            break;                      /* none left (reaped elsewhere) */
        }
        if (WIFSTOPPED(st)) {
#ifndef RAT_SIM
            jb->have_modes = tcgetattr(sh.tty_fd, &jb->modes) == 0;
#endif
            status = 128 + WSTOPSIG(st);
            fprintf(stderr, "\n");
            job_status(pid, st, 1);
            break;
        }
        if (pid == jb->last) {
            status = wait_code(st);
            if (WIFSIGNALED(st) && WTERMSIG(st) == SIGINT)
                sh.interrupted = 1;     /* Ctrl+C: the rest of the line too */
        }
        if (WIFSIGNALED(st) && WTERMSIG(st) != SIGINT && WTERMSIG(st) != SIGPIPE &&
            pid == jb->last)
            fprintf(stderr, "%s\n", WTERMSIG(st) == SIGKILL ? "Killed" : strsignal(WTERMSIG(st)));
        job_status(pid, st, 0);
    }
    take_terminal();
    return status;
}

void jobs_reap(int report)
{
    int st;
    pid_t pid;
    int opts = WNOHANG | (sh.monitor ? WUNTRACED | WCONTINUED : 0);
    while ((pid = waitpid(-1, &st, opts)) > 0)
        job_status(pid, st, report);
}

void jobs_print(void)
{
    jobs_reap(1);
    for (int j = 0; j < njobs; j++) {
        if (!jobs[j].used)
            continue;
        if (!sh.monitor)
            printf("[%d] Running\t%s\n", j + 1, jobs[j].text);
        else
            printf("[%d]%c  %-22s%s\n", j + 1, job_mark(j),
                   jobs[j].state == JOB_STOPPED ? stop_text(jobs[j].stopsig) : "Running",
                   jobs[j].text);
    }
}

/* %n, %+ (%%), %-, %text (starts with), %?text (has it), or a pid in a
   job: the job's index, or -1 (reported). */
int job_find(const char *spec, const char *who)
{
    int j = -1;
    if (spec[0] != '%') {
        pid_t pid = (pid_t)atoi(spec);
        for (int k = 0; k < njobs && j < 0; k++)
            for (int i = 0; jobs[k].used && i < JOB_PIDS; i++)
                if (pid && (jobs[k].pids[i] == pid || jobs[k].pgid == pid))
                    j = k;
    } else if (!spec[1] || !strcmp(spec, "%%") || !strcmp(spec, "%+")) {
        j = job_newest(-1);
    } else if (!strcmp(spec, "%-")) {
        j = job_newest(job_newest(-1));
    } else if (spec[1] >= '0' && spec[1] <= '9') {
        int n = atoi(spec + 1);
        if (n >= 1 && n <= njobs && jobs[n - 1].used)
            j = n - 1;
    } else {
        int has = spec[1] == '?';
        const char *s = spec + 1 + has;
        for (int k = 0; k < njobs; k++)
            if (jobs[k].used && (has ? strstr(jobs[k].text, s) != NULL
                                     : !strncmp(jobs[k].text, s, strlen(s)))) {
                if (j >= 0) {
                    fprintf(stderr, "%s: %s: more than one job\n", who, spec);
                    return -1;
                }
                j = k;
            }
    }
    if (j < 0)
        fprintf(stderr, "%s: %s: no such job\n", who, spec[0] ? spec : "%+");
    return j;
}

/* kill %n: the signal to job j's group (or to each of its processes,
   without job control). A stopped job gets SIGCONT after it, so that it
   can act on the signal. 0, or -1 with errno. */
int job_signal(int j, int sig)
{
    struct job *jb = &jobs[j];
    int r = 0;
    if (jb->pgid) {
        r = kill(-jb->pgid, sig);
    } else {
        for (int i = 0; i < JOB_PIDS; i++)
            if (jb->pids[i] && kill(jb->pids[i], sig) != 0)
                r = -1;
    }
    if (r == 0 && jb->pgid && jb->state == JOB_STOPPED && sig != SIGKILL && sig != SIGCONT &&
        sig != SIGSTOP && sig != SIGTSTP && sig != SIGTTIN && sig != SIGTTOU && sig != 0)
        kill(-jb->pgid, SIGCONT);
    return r;
}

/* fg [job] / bg [job]... */
int jobs_continue(int argc, char **argv, int front)
{
    const char *who = front ? "fg" : "bg";
    if (!sh.monitor) {
        fprintf(stderr, "%s: no job control\n", who);
        return 1;
    }
    jobs_reap(1);
    int rc = 0;
    for (int a = 1; a < argc || a == 1; a++) {
        int j = job_find(a < argc ? argv[a] : "%+", who);
        if (j < 0) {
            rc = 1;
            continue;
        }
        struct job *jb = &jobs[j];
        if (front) {
            fprintf(stderr, "%s\n", jb->text);
#ifndef RAT_SIM
            if (jb->have_modes)
                tcsetattr(sh.tty_fd, TCSADRAIN, &jb->modes);
            tcsetpgrp(sh.tty_fd, jb->pgid);
#endif
            int was_stopped = jb->state == JOB_STOPPED;
            jb->state = JOB_RUNNING;
            jb->seq = ++job_seq;
            if (was_stopped)
                kill(-jb->pgid, SIGCONT);
            return job_wait_front(j);
        }
        if (jb->state == JOB_RUNNING) {
            fprintf(stderr, "bg: job %d is already running\n", j + 1);
            continue;
        }
        jb->state = JOB_RUNNING;
        fprintf(stderr, "[%d]%c %s &\n", j + 1, job_mark(j), jb->text);
        kill(-jb->pgid, SIGCONT);
    }
    return rc;
}

/* Jobs left when the shell ends: stopped ones get SIGHUP and SIGCONT
   (else they would wait for ever); with exit_check, a first "exit" only
   warns. 1: do not end yet. */
int jobs_at_exit(int exit_check)
{
    static int warned;
    int stopped = 0;
    if (!sh.monitor)
        return 0;
    jobs_reap(0);
    for (int j = 0; j < njobs; j++)
        if (jobs[j].used && jobs[j].state == JOB_STOPPED)
            stopped++;
    if (stopped && exit_check && !warned) {
        warned = 1;
        fprintf(stderr, "There are stopped jobs.\n");
        return 1;
    }
    for (int j = 0; j < njobs; j++)
        if (jobs[j].used && jobs[j].state == JOB_STOPPED) {
            kill(-jobs[j].pgid, SIGHUP);
            kill(-jobs[j].pgid, SIGCONT);
        }
    return 0;
}

/* The terminal hung up: every job is told, then the shell ends as SIGHUP
   says. */
void jobs_hangup(void)
{
    for (int j = 0; j < njobs; j++)
        if (jobs[j].used && jobs[j].pgid) {
            kill(-jobs[j].pgid, SIGHUP);
            if (jobs[j].state == JOB_STOPPED)
                kill(-jobs[j].pgid, SIGCONT);
        }
}

/* waitpid for "wait": 0, or 128 + the signal if a trapped one (or Ctrl+C)
   cut it short; *got: what waitpid said. */
static int wait_cut(pid_t pid, int *st, pid_t *got)
{
    while ((*got = waitpid(pid, st, 0)) < 0 && errno == EINTR) {
        if (trap_pending())
            return 128 + trap_last_signal();
        if (sh.interrupted)
            return 128 + SIGINT;
    }
    return 0;
}

/* wait %n: until every process of job j has ended; the job's status. */
int jobs_wait_job(int j)
{
    pid_t last = jobs[j].last;
    int status = 0;
    for (int i = 0; jobs[j].used && i < JOB_PIDS; i++) {
        pid_t p = jobs[j].pids[i];
        if (!p)
            continue;
        int st;
        pid_t r;
        int cut = wait_cut(p, &st, &r);
        if (cut)
            return cut;
        if (r == p) {
            if (p == last)
                status = wait_code(st);
            job_status(p, st, 0);
        }
    }
    return status;
}

/* wait (pid 0: for every job) -> the status, or -1: not our child;
   128 + the signal if a trapped signal cut it short. */
int jobs_wait(pid_t pid)
{
    int st = 0;
    if (pid == 0) {
        for (int j = 0; j < njobs; j++)
            for (int i = 0; jobs[j].used && i < JOB_PIDS; i++) {
                pid_t p = jobs[j].pids[i];
                if (!p)
                    continue;
                pid_t r;
                int cut = wait_cut(p, &st, &r);
                if (cut)
                    return cut;
                if (r == p)
                    job_status(p, st, 0);
            }
        memset(past, 0, sizeof past);
        return 0;
    }
    pid_t r;
    int cut = wait_cut(pid, &st, &r);
    if (cut)
        return cut;
    if (r != pid)
        return past_take(pid);          /* it has ended already */
    job_status(pid, st, 0);
    past_take(pid);
    return wait_code(st);
}

/* ------------------------------------------------------------------------ */
/* Starting programs                                                        */
/* ------------------------------------------------------------------------ */

static int find_program_in(const char *path, const char *name, char *out, size_t size);

/* The PATH a command is looked for in: "PATH=dir name" looks in dir. */
static const char *path_for(const struct strlist *assigns)
{
    const char *path = var_get("PATH");
    for (int i = 0; i < assigns->n; i++)
        if (!strncmp(assigns->v[i], "PATH=", 5))
            path = assigns->v[i] + 5;
    return path;
}

/* A name with a '/' is a path; otherwise each directory of $PATH (/bin if
   unset), then a pack's own command (/apps/NAME/bin/NAME). */
int find_program(const char *name, char *out, size_t size)
{
    return find_program_in(var_get("PATH"), name, out, size);
}

static int find_program_in(const char *path, const char *name, char *out, size_t size)
{
    struct stat st;
    if (strchr(name, '/')) {
        snprintf(out, size, "%s", name);
        return 0;
    }
    if (!path || !*path)
        path = "/bin";
    for (;;) {
        const char *colon = strchr(path, ':');
        size_t dl = colon ? (size_t)(colon - path) : strlen(path);
        snprintf(out, size, "%.*s/%s", (int)(dl ? dl : 1), dl ? path : ".", name);
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode))
            return 0;
        if (!colon)
            break;
        path = colon + 1;
    }
    snprintf(out, size, "/apps/%s/bin/%s", name, name);
    if (stat(out, &st) == 0 && S_ISREG(st.st_mode))
        return 0;
    return ENOENT;
}

/* set -x: the command as it runs, after expansion. */
static void trace(char **assigns, int na, char **argv)
{
    struct sbuf b = { 0 };
    sb_addc(&b, '+');
    for (int pass = 0; pass < 2; pass++) {
        char **v = pass ? argv : assigns;
        int n = pass ? -1 : na;
        for (int i = 0; v && (n < 0 ? v[i] != NULL : i < n); i++) {
            sb_addc(&b, ' ');
            if (v[i][strcspn(v[i], " \t\n'\"\\$*?[]|&;<>()")] || !v[i][0])
                sh_quote(&b, v[i]);
            else
                sb_adds(&b, v[i]);
        }
    }
    fprintf(stderr, "%s\n", sb_str(&b));
    sb_free(&b);
}

/* NAME=value words, expanded. */
static int expand_assigns(struct node *n, struct strlist *out)
{
    /* each sees the ones before it (a=1 b=$a cmd); the variables
       themselves are as they were afterwards */
    struct saved_var *old = n->nassigns ? xmalloc((size_t)n->nassigns * sizeof *old) : NULL;
    int done = 0, rc = 0;
    for (; done < n->nassigns; done++) {
        char *v = expand_assignment(n->assigns[done]);
        if (!v) {
            rc = -1;
            break;
        }
        sl_add(out, v);
        size_t len = strcspn(v, "=");
        char *name = xstrndup(v, len);
        var_save(name, &old[done]);
        free(name);
        var_setn(v, len, v + len + 1);
    }
    while (done-- > 0)
        var_restore(&old[done]);
    free(old);
    return rc;
}

static void set_assigns(struct strlist *assigns)
{
    for (int i = 0; i < assigns->n; i++) {
        char *eq = strchr(assigns->v[i], '=');
        var_setn(assigns->v[i], (size_t)(eq - assigns->v[i]), eq + 1);
    }
}

static int spawn_failed_on(int fd, const char *name, int err)
{
    if (fd < 0)
        ;                               /* 2>&- */
    else if (err == ENOENT)
        dprintf(fd, "%s: command not found\n", name);
    else if (err == EACCES || err == ENOEXEC)
        dprintf(fd, "%s: not a program\n", name);
    else
        dprintf(fd, "%s: %s\n", name, strerror(err));
    return err == ENOENT ? 127 : 126;
}

static int spawn_failed(const char *name, int err)
{
    fflush(stderr);
    return spawn_failed_on(2, name, err);
}

/* Where the command's own errors would go: "nosuch 2> /dev/null" is quiet,
   "nosuch 2>&1 | cat" is not. out: its end of a pipe, or -1. */
static int error_fd(const struct rplan *rp, int out)
{
    int to[3] = { 0, out >= 0 ? out : 1, 2 };
    for (int i = 0; i < rp->nact; i++) {
        int src = rp->act[i].src;
        if (rp->act[i].fd == 1 || rp->act[i].fd == 2)
            to[rp->act[i].fd] = src == 1 || src == 2 ? to[src] : src;
    }
    return to[2];
}

/* A new sh to run 'text', with our state in front and our $0 $1 ... */
static int spawn_shell(const char *text, posix_spawn_file_actions_t *fa, pid_t *pid)
{
    struct sbuf script = { 0 };
    var_state(&script);
    sb_adds(&script, text);
    char **argv = xmalloc(((size_t)sh.nargs + 5) * sizeof *argv);
    int k = 0;
    argv[k++] = "sh";
    argv[k++] = "-c";
    argv[k++] = (char *)sb_str(&script);
    argv[k++] = sh.arg0 ? sh.arg0 : "sh";
    for (int i = 0; i < sh.nargs; i++)
        argv[k++] = sh.args[i];
    argv[k] = NULL;
    char **env = var_environ(NULL, 0);
    int err = sh_spawn(pid, SH_PATH, fa, argv, env);
    var_free_env(env);
    free(argv);
    sb_free(&script);
    return err;
}

/* The here-documents whose bodies come after the text of n (on the lines
   after it), so that its text alone can be run again. */
static void later_heredocs(struct node *n, size_t end, struct sbuf *b)
{
    if (!n)
        return;
    later_heredocs(n->left, end, b);
    later_heredocs(n->right, end, b);
    later_heredocs(n->els, end, b);
    for (int i = 0; i < n->nkids; i++)
        later_heredocs(n->kids[i], end, b);
    for (struct case_item *it = n->items; it; it = it->next)
        later_heredocs(it->body, end, b);
    for (struct redir *r = n->redirs; r; r = r->next) {
        if ((r->op == T_DLESS || r->op == T_DLESSDASH) && r->body_at >= end) {
            sb_adds(b, r->body ? r->body : "");
            sb_adds(b, r->delim ? r->delim : "");
            sb_addc(b, '\n');
        }
    }
}

/* n as text again: its source, then the here-document bodies it needs
   (end: how much of it; the bodies after that are added). */
static char *node_text(struct node *n)
{
    struct sbuf b = { 0 };
    sb_addn(&b, n->src + n->start, n->end - n->start);
    struct sbuf here = { 0 };
    later_heredocs(n, n->end, &here);
    if (here.len) {
        sb_addc(&b, '\n');
        sb_addn(&b, here.s, here.len);
    }
    sb_free(&here);
    return sb_take(&b);
}

/* ( ) that gets a process of its own anyway: the commands inside, so
   that $! is the shell that runs them, not one that waits for it. Its
   redirections are prepared here; what they cannot do yet (a FIFO to
   open) stays in the text. NULL after an error. */
static char *inner_text(struct node *n, struct rplan *rp)
{
    if (prepare(n->redirs, rp, HERE_LATER) < 0)
        return NULL;
    char *in = node_text(n->left);
    if (!rp->late.len)
        return in;
    struct sbuf b = { 0 };
    sb_adds(&b, "(");
    sb_adds(&b, in);
    sb_adds(&b, "\n)");
    sb_adds(&b, sb_str(&rp->late));
    free(in);
    return sb_take(&b);
}

/* The descriptor changes for a process of its own. */
static void own_actions(posix_spawn_file_actions_t *fa, int in, int out, int bg, struct rplan *rp)
{
    posix_spawn_file_actions_init(fa);
    if (in >= 0)
        posix_spawn_file_actions_adddup2(fa, in, 0);
    else if (bg && !sh.monitor) {       /* no job control: keep it off the terminal */
        int null = high_fd(open("/dev/null", O_RDONLY));
        if (null >= 0)
            posix_spawn_file_actions_adddup2(fa, keep_open(rp, null), 0);
    }
    if (out >= 0)
        posix_spawn_file_actions_adddup2(fa, out, 1);
    for (int i = 0; i < rp->nact; i++) {
        if (rp->act[i].src < 0)
            posix_spawn_file_actions_addclose(fa, rp->act[i].fd);
        else
            posix_spawn_file_actions_adddup2(fa, rp->act[i].src, rp->act[i].fd);
    }
}

/* Start one part of a pipeline (or a '&' command) as a process of its
   own, stdin/stdout on 'in'/'out' if they are not -1. Returns 0 with *pid
   set, or a status (*pid 0) if it did not start. Here-documents wait in
   rp (finish). 'words': a simple command's words if already expanded
   (taken), else NULL. */
static int launch(struct node *n, struct strlist *words, int in, int out, int bg, pid_t *pid,
                  struct rplan *rp)
{
    posix_spawn_file_actions_t fa;
    *pid = 0;
    if (n->kind != N_CMD) {             /* a compound command: a new sh */
        char *text = n->kind == N_SUBSHELL ? inner_text(n, rp) : node_text(n);
        if (!text)
            return 1;
        own_actions(&fa, in, out, bg, rp);
        int err = spawn_shell(text, &fa, pid);
        free(text);
        posix_spawn_file_actions_destroy(&fa);
        return err ? spawn_failed("sh", err) : 0;
    }

    struct strlist argv = { 0 }, assigns = { 0 };
    int rc = 0;
    if (words) {
        argv = *words;
        *words = (struct strlist){ 0 };
    } else if (expand_command(n->words, n->nwords, &argv) < 0) {
        rc = 1;
        goto out;
    }
    if (expand_assigns(n, &assigns) < 0 || prepare(n->redirs, rp, HERE_LATER) < 0) {
        rc = 1;
        goto out;
    }
    if (argv.n == 0)
        goto out;                       /* only assignments or redirections: nothing to run */
    if (sh.xtrace)
        trace(assigns.v, assigns.n, argv.v);

    own_actions(&fa, in, out, bg, rp);
    int err;
    int own = is_builtin(argv.v[0]) || func_get(argv.v[0]) != NULL;
    if (own || rp->late.len) {          /* a new sh; for a program, one that becomes it */
        struct sbuf text = { 0 };
        for (int i = 0; i < assigns.n; i++) {
            const char *eq = strchr(assigns.v[i], '=');
            sb_addn(&text, assigns.v[i], (size_t)(eq - assigns.v[i]) + 1);
            sh_quote(&text, eq + 1);
            sb_addc(&text, ' ');
        }
        if (!own)
            sb_adds(&text, "exec ");
        for (int i = 0; i < argv.n; i++) {
            sh_quote(&text, argv.v[i]);
            sb_addc(&text, ' ');
        }
        if (rp->late.len)
            sb_adds(&text, sb_str(&rp->late));
        err = spawn_shell(sb_str(&text), &fa, pid);
        sb_free(&text);
    } else {
        char path[512];
        err = find_program_in(path_for(&assigns), argv.v[0], path, sizeof path);
        if (!err) {
            char **env = var_environ(assigns.v, assigns.n);
            err = sh_spawn(pid, path, &fa, argv.v, env);
            if (err == ENOEXEC) {
                /* a text file without #!: POSIX says a shell runs it */
                char **sv = xmalloc(((size_t)argv.n + 2) * sizeof *sv);
                sv[0] = "sh";
                sv[1] = path;
                for (int i = 1; i <= argv.n; i++)
                    sv[i + 1] = argv.v[i];
                err = sh_spawn(pid, SH_PATH, &fa, sv, env);
                free(sv);
            }
            var_free_env(env);
        }
    }
    posix_spawn_file_actions_destroy(&fa);
    if (err) {
        *pid = 0;
        rc = spawn_failed_on(error_fd(rp, out), argv.v[0], err);
    }
out:
    sl_free(&argv);
    sl_free(&assigns);
    return rc;
}

/* cmds[0] | cmds[1] | ... : every command started, then waited for (or
   not, in the background). The status is the last command's. */
static int run_pipeline(struct node **cmds, int n, int bg, struct node *whole,
                        struct strlist *words)
{
    pid_t *pids = xmalloc((size_t)n * sizeof *pids);
    struct rplan *rps = calloc((size_t)n, sizeof *rps);
    int prev = -1, status = 0;
    int jc = sh.monitor && !jc_on;      /* a job of its own, in a group */
    if (jc) {
        jc_on = 1;
        jc_fg = !bg;
        jc_pgid = 0;
    }
    for (int i = 0; i < n; i++) {
        int pf[2] = { -1, -1 };
        if (i < n - 1 && pipe(pf) == 0) {
            pf[0] = high_fd(pf[0]);
            pf[1] = high_fd(pf[1]);
        }
        status = launch(cmds[i], i == 0 ? words : NULL, prev, pf[1], bg, &pids[i], &rps[i]);
        if (prev >= 0)
            close(prev);
        if (pf[1] >= 0)
            close(pf[1]);
        prev = pf[0];
    }
    for (int i = 0; i < n; i++)
        finish(&rps[i]);
    free(rps);
    pid_t pgid = jc ? jc_pgid : 0;
    if (jc)
        jc_on = 0;

    if (bg || pgid) {
        pid_t started[JOB_PIDS];
        int k = 0;
        for (int i = 0; i < n && k < JOB_PIDS; i++)
            if (pids[i])
                started[k++] = pids[i];
        if (!k) {
            take_terminal();
            free(pids);
            return bg ? 0 : status;
        }
        int last_started = pids[n - 1] != 0;
        char *text = node_text(whole);
        int j = job_add(started, k, text, strlen(text), pgid, !bg);
        free(text);
        free(pids);
        if (bg)
            return 0;
        int st;
        if (j < 0) {                    /* no room to keep it: wait as before */
            for (int i = 0; i < k; i++)
                if (wait_child(started[i], &st) == started[i] && i == k - 1 && last_started)
                    status = wait_code(st);
            take_terminal();
            return status;
        }
        st = job_wait_front(j);
        return last_started ? st : status;  /* else: why the last did not start */
    }
    for (int i = 0; i < n; i++) {
        int st;
        if (pids[i] && wait_child(pids[i], &st) == pids[i] && i == n - 1)
            status = wait_code(st);
    }
    free(pids);
    return status;
}

/* ------------------------------------------------------------------------ */
/* Inside the shell                                                         */
/* ------------------------------------------------------------------------ */

/* name args: the function's text is parsed again and run with its own
   $1 $2 ... and its own locals. */
static int call_function(const char *name, struct strlist *argv)
{
    /* (and before the stack is used up, whatever is on it) */
    if (sh.funcs >= 200 ||
        sh.stack_base - (uintptr_t)__builtin_frame_address(0) > posix_stack_size - 96 * 1024) {
        fprintf(stderr, "sh: %s: functions nested too deep\n", name);
        return 2;
    }
    char *text = xstrdup(func_get(name));  /* it may define itself again */
    char **old_args = sh.args;
    int old_n = sh.nargs;
    sh.args = NULL;
    sh.nargs = 0;
    set_args(argv->v + 1, argv->n - 1);
    int frame = var_frame(), loops = sh.loops;
    sh.funcs++;
    sh.loops = 0;                       /* break in it does not leave its caller's loop */
    run_text(text, strlen(text));
    sh.loops = loops;
    sh.funcs--;
    var_unwind(frame);
    set_args(NULL, 0);
    free(sh.args);
    sh.args = old_args;
    sh.nargs = old_n;
    sh.returning = 0;
    free(text);
    return sh.status;
}

#ifndef RAT_SIM
/* exec with a program: this process becomes it. Returns only if that is
   not possible: -1 (nothing done: a built-in, a function, a here-document
   whose text somebody has to write), else the status to end with. */
static int become(struct node *n, struct strlist *argv)
{
    char **args = argv->v + 1, path[512];
    if (is_builtin(args[0]) || func_get(args[0]))
        return -1;
    for (struct redir *r = n->redirs; r; r = r->next)
        if (r->op == T_DLESS || r->op == T_DLESSDASH)
            return -1;
    struct strlist assigns = { 0 };
    struct rplan rp = { 0 };
    if (expand_assigns(n, &assigns) < 0 || prepare(n->redirs, &rp, HERE_NOW) < 0)
        return 1;
    if (sh.xtrace)
        trace(assigns.v, assigns.n, args);
    apply(&rp, NULL);
    finish(&rp);
    int err = find_program_in(path_for(&assigns), args[0], path, sizeof path);
    if (err)
        return spawn_failed(args[0], err);
    char **env = var_environ(assigns.v, assigns.n);
    if (sh.interactive) {               /* as child_attr */
        static const int own[] = { SIGINT, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU };
        for (size_t i = 0; i < sizeof own / sizeof own[0]; i++)
            signal(own[i], SIG_DFL);
    }
    execve(path, args, env);
    err = errno;
    if (err == ENOEXEC) {               /* a text file without #!: a shell runs it */
        char **sv = xmalloc(((size_t)argv->n + 2) * sizeof *sv);
        sv[0] = "sh";
        sv[1] = path;
        for (int i = 1; i < argv->n; i++)
            sv[i + 1] = args[i];        /* with the NULL at the end */
        execve(SH_PATH, sv, env);
        err = errno;
    }
    return spawn_failed(args[0], err);
}
#endif

/* exec: with a command, this process becomes it (a built-in, or in the
   simulator, which has no exec: run it and end with its status); without,
   the redirections stay. */
static int do_exec(struct node *n, struct strlist *argv)
{
    if (argv->n > 1) {
        char path[512];                 /* a typing mistake does not end a prompt's shell */
        if (sh.interactive && !is_builtin(argv->v[1]) && !func_get(argv->v[1]) &&
            find_program(argv->v[1], path, sizeof path) != 0)
            return spawn_failed(argv->v[1], ENOENT);
#ifndef RAT_SIM
        int rc = become(n, argv);
        if (rc >= 0)
            shell_exit(rc);
#endif
        struct strlist rest = { 0 };
        for (int i = 1; i < argv->n; i++)
            sl_add(&rest, xstrdup(argv->v[i]));
        struct node copy = *n;
        struct node *one = &copy;
        int st = run_pipeline(&one, 1, 0, n, &rest);
        sl_free(&rest);
        shell_exit(st);
    }
    struct rplan rp = { 0 };
    if (prepare(n->redirs, &rp, HERE_NOW) < 0) {
        finish(&rp);
        return 1;
    }
    apply(&rp, NULL);
    rp.ntmp = 0;                        /* a here-document's file: until the shell ends */
    finish(&rp);
    return 0;
}

/* POSIX's special built-ins: X=1 in front of one stays set. */
static int is_special(const char *name)
{
    static const char *const names[] = { ":", ".", "source", "break", "continue", "eval", "exec",
                                         "exit", "export", "return", "set", "shift", "trap",
                                         "unset" };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(names[i], name))
            return 1;
    return 0;
}

/* A simple command in the foreground. */
static __attribute__((noinline)) int run_simple(struct node *n)
{
    unsigned cs_before = sh.cs_count;
    struct strlist argv = { 0 }, assigns = { 0 };
    /* not on the stack: functions call each other through here */
    struct { struct rplan rp; struct saved sv[MAX_ACTIONS]; } *w = xmalloc(sizeof *w);
    memset(w, 0, sizeof *w);
    int rc = 1;

    if (expand_command(n->words, n->nwords, &argv) < 0)
        goto out;
    if (argv.n == 0) {
        /* X=1 [> file]: variables of the shell, one after the other
           (a=1 b=$a); the status is the last $(...)'s, if there was one */
        if (prepare(n->redirs, &w->rp, HERE_NOW) < 0)
            goto out;
        for (int i = 0; i < n->nassigns; i++) {
            struct strlist one = { 0 };
            char *v = expand_assignment(n->assigns[i]);
            if (!v)
                goto out;
            sl_add(&one, v);
            set_assigns(&one);
            sl_add(&assigns, xstrdup(v));
            sl_free(&one);
        }
        if (sh.xtrace && assigns.n)
            trace(assigns.v, assigns.n, NULL);
        rc = sh.cs_count != cs_before ? sh.cs_status : 0;
        goto out;
    }

    const char *name = argv.v[0];
    builtin_fn *fn = find_builtin(name);
    int is_func = func_get(name) != NULL;
    if (!fn && !is_func) {
        rc = run_pipeline(&n, 1, 0, n, &argv);
        goto out;
    }
    if (fn && !strcmp(name, "exec")) {
        rc = do_exec(n, &argv);
        goto out;
    }
    if (expand_assigns(n, &assigns) < 0 ||
        prepare(n->redirs, &w->rp, is_func ? HERE_FILE : HERE_NOW) < 0)
        goto out;
    /* X=1 in front: for this command only (IFS= read x), and what a
       function starts gets it too */
    int keep = !is_func && is_special(name);
    struct saved_var *old = keep || !assigns.n ? NULL : xmalloc((size_t)assigns.n * sizeof *old);
    for (int i = 0; old && i < assigns.n; i++) {
        char *vn = xstrndup(assigns.v[i], strcspn(assigns.v[i], "="));
        var_save(vn, &old[i]);
        free(vn);
    }
    set_assigns(&assigns);
    for (int i = 0; old && i < assigns.n; i++)
        var_export(old[i].name);
    if (sh.xtrace)
        trace(assigns.v, assigns.n, argv.v);
    int ns = apply(&w->rp, w->sv);
    rc = is_func ? call_function(name, &argv) : fn(argv.n, argv.v);
    restore(w->sv, ns);
    for (int i = assigns.n; old && i-- > 0;)
        var_restore(&old[i]);
    free(old);
out:
    finish(&w->rp);
    free(w);
    sl_free(&assigns);
    sl_free(&argv);
    return rc;
}

/* The end of one turn of a loop: 1 to leave the loop. */
static int loop_turn_over(void)
{
    if (sh.interrupted)
        return 1;                       /* Ctrl+C: out of every loop */
    if (sh.breaking) {
        sh.breaking--;
        return 1;
    }
    if (sh.continuing) {
        if (--sh.continuing)
            return 1;                   /* continue 2: the outer loop's next turn */
        return 0;
    }
    return sh.returning;
}

/* A condition: set -e does not end the shell when it fails. */
static int run_cond(struct node *n)
{
    sh.cond++;
    int st = run_node(n);
    sh.cond--;
    return st;
}

static int run_compound(struct node *n)
{
    int st = 0;
    switch (n->kind) {
    case N_IF:
        st = run_cond(n->left);
        if (SH_UNWINDING())
            break;
        if (st == 0)
            st = run_node(n->right);
        else
            st = n->els ? run_node(n->els) : 0;
        break;
    case N_WHILE:
    case N_UNTIL:
        sh.loops++;
        for (;;) {
            int c = run_cond(n->left);
            if (SH_UNWINDING()) {
                if (loop_turn_over())
                    break;
                continue;
            }
            if ((c == 0) != (n->kind == N_WHILE))
                break;
            st = run_node(n->right);
            if (loop_turn_over())
                break;
        }
        sh.loops--;
        break;
    case N_FOR: {
        struct strlist items = { 0 };
        if (n->has_in) {
            if (expand_words(n->words, n->nwords, &items) < 0) {
                st = 1;
                break;
            }
        } else {
            for (int i = 0; i < sh.nargs; i++)
                sl_add(&items, xstrdup(sh.args[i]));
        }
        sh.loops++;
        for (int i = 0; i < items.n; i++) {
            var_set(n->name, items.v[i]);
            st = run_node(n->right);
            if (loop_turn_over())
                break;
        }
        sh.loops--;
        sl_free(&items);
        break;
    }
    case N_CASE: {
        char *word = expand_string(n->name);
        if (!word) {
            st = 1;
            break;
        }
        for (struct case_item *it = n->items; it; it = it->next) {
            int hit = 0;
            for (int k = 0; k < it->npatterns && !hit; k++) {
                char *pat = expand_pattern(it->patterns[k]);
                hit = pat && fnmatch(pat, word, 0) == 0;
                free(pat);
            }
            if (hit) {
                st = it->body ? run_node(it->body) : 0;
                break;
            }
        }
        free(word);
        break;
    }
    case N_GROUP:
        st = run_node(n->left);
        break;
    case N_SUBSHELL: {
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        char *text = node_text(n->left);
        pid_t pid;
        int jc = sh.monitor && !jc_on;  /* ( ) in front: a job */
        if (jc) {
            jc_on = 1;
            jc_fg = 1;
            jc_pgid = 0;
        }
        int err = spawn_shell(text, &fa, &pid);
        if (jc)
            jc_on = 0;
        posix_spawn_file_actions_destroy(&fa);
        int j = !err && jc ? job_add(&pid, 1, text, strlen(text), pid, 1) : -1;
        free(text);
        if (err)
            st = spawn_failed("sh", err);
        else if (j >= 0)
            st = job_wait_front(j);
        else if (wait_child(pid, &st) == pid)
            st = wait_code(st);
        else
            st = 1;
        if (!err && jc && j < 0)
            take_terminal();
        break;
    }
    case N_FUNC: {
        char *text = node_text(n->left);
        func_set(n->name, text);
        free(text);
        break;
    }
    }
    return st;
}

/* Something with '&' after it. */
static int run_bg(struct node *n)
{
    if (!sh.interactive)
        jobs_reap(0);                   /* (at a prompt they are reported first) */
    if (n->kind == N_CMD)
        return run_pipeline(&n, 1, 1, n, NULL);
    if (n->kind == N_PIPE)
        return run_pipeline(n->kids, n->nkids, 1, n, NULL);

    /* a && b &, a loop: a new shell runs it */
    struct rplan rp = { 0 };
    posix_spawn_file_actions_t fa;
    char *run = n->kind == N_SUBSHELL ? inner_text(n, &rp) : node_text(n);
    if (!run) {
        finish(&rp);
        return 1;
    }
    own_actions(&fa, -1, -1, 1, &rp);
    char *text = node_text(n);
    pid_t pid;
    int jc = sh.monitor && !jc_on;
    if (jc) {
        jc_on = 1;
        jc_fg = 0;
        jc_pgid = 0;
    }
    int err = spawn_shell(run, &fa, &pid);
    free(run);
    if (jc)
        jc_on = 0;
    posix_spawn_file_actions_destroy(&fa);
    finish(&rp);
    if (err)
        spawn_failed("sh", err);
    else
        job_add(&pid, 1, text, strlen(text), jc ? pid : 0, 0);
    free(text);
    return err ? 126 : 0;
}

void shell_exit(int code)
{
    sh.status = code;
    sh.breaking = sh.continuing = sh.returning = 0;     /* the trap's commands do run */
    sh.interrupted = 0;
    trap_exit();
    fflush(stdout);
    exit(code);
}

/* { ...; } > file, and loops with a redirection: apart, for the stack it takes. */
static __attribute__((noinline)) int run_redirected(struct node *n)
{
    struct rplan rp = { 0 };
    struct saved sv[MAX_ACTIONS];
    int st = 1;
    if (prepare(n->redirs, &rp, HERE_FILE) == 0) {
        int ns = apply(&rp, sv);
        st = run_compound(n);
        restore(sv, ns);
    }
    finish(&rp);
    return st;
}

int run_node(struct node *n)
{
    int st = 0;
    if (n->bg) {
        st = run_bg(n);
    } else {
        switch (n->kind) {
        case N_CMD:
            st = run_simple(n);
            break;
        case N_PIPE:
            st = run_pipeline(n->kids, n->nkids, 0, n, NULL);
            break;
        case N_AND:
            st = run_cond(n->left);
            if (st == 0 && !SH_UNWINDING())
                st = run_node(n->right);
            break;
        case N_OR:
            st = run_cond(n->left);
            if (st != 0 && !SH_UNWINDING())
                st = run_node(n->right);
            break;
        case N_NOT:
            st = !run_cond(n->left);
            break;
        case N_LIST:
            for (int i = 0; i < n->nkids && !SH_UNWINDING(); i++)
                st = run_node(n->kids[i]);
            break;
        default:
            st = n->redirs && n->kind != N_FUNC ? run_redirected(n) : run_compound(n);
            break;
        }
    }
    if (sh.returning)
        st = sh.status;                 /* return n set it */
    sh.status = st;
    if (sh.fresh) {                     /* .state: $? as it was, nothing failed here */
        sh.fresh = 0;
        return st;
    }
    if (trap_pending())
        traps_run();
    /* set -e: a command that failed ends the shell, unless it was tested */
    if (st && sh.errexit && !sh.cond && !n->bg && !SH_UNWINDING() &&
        (n->kind == N_CMD || n->kind == N_PIPE || n->kind == N_SUBSHELL))
        shell_exit(st);
    return st;
}

int run_text(const char *text, size_t len)
{
    struct ar_mark m = ar_mark();
    struct parser p;
    parser_init(&p, text, len, 1);
    for (;;) {
        struct node *n;
        int r = parse_command(&p, &n);
        if (r == P_EMPTY)
            break;
        if (r < 0) {
            fprintf(stderr, "sh: %s\n", p.err);
            sh.status = 2;
            break;
        }
        run_node(n);
        ar_release(m);
        if (SH_UNWINDING())
            break;
    }
    ar_release(m);
    return sh.status;
}

/* $(...): the text in a new sh, its stdout through a pipe. Its status is
   $? at once ("$(cmd) $?"), and kept for "X=$(cmd)", whose status is cmd's. */
char *command_output(const char *text, size_t len)
{
    struct sbuf out = { 0 };
    int pf[2];
    if (pipe(pf) < 0) {
        fprintf(stderr, "sh: $(...): %s\n", strerror(errno));
        return xstrdup("");
    }
    pf[0] = high_fd(pf[0]);
    pf[1] = high_fd(pf[1]);
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pf[1], 1);
    char *copy = xstrndup(text, len);
    pid_t pid;
    int jc = jc_on;                     /* $(...) is no job: it stays in ours */
    jc_on = 0;
    in_subst = 1;
    int err = spawn_shell(copy, &fa, &pid);
    in_subst = 0;
    jc_on = jc;
    posix_spawn_file_actions_destroy(&fa);
    free(copy);
    close(pf[1]);
    char buf[4096];
    ssize_t r;
    while (!err && ((r = read(pf[0], buf, sizeof buf)) > 0 || (r < 0 && errno == EINTR)))
        if (r > 0)
            sb_addn(&out, buf, (size_t)r);
    close(pf[0]);
    int st;
    if (err)
        sh.cs_status = spawn_failed("sh", err);
    else
        sh.cs_status = wait_child(pid, &st) == pid ? wait_code(st) : 1;
    sh.cs_count++;
    sh.status = sh.cs_status;
    while (out.len && out.s[out.len - 1] == '\n')
        out.s[--out.len] = '\0';
    return sb_take(&out);
}

/* sh file, and ".": the whole file is read first, then run. */
int run_file(const char *path, int must_exist)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        if (must_exist)
            fprintf(stderr, "sh: %s: %s\n", path, strerror(errno));
        return must_exist ? 127 : 0;
    }
    struct sbuf text = { 0 };
    char buf[4096];
    ssize_t r;
    while ((r = read(fd, buf, sizeof buf)) > 0)
        sb_addn(&text, buf, (size_t)r);
    close(fd);
    int st = run_text(sb_str(&text), text.len);
    sb_free(&text);
    return st;
}
