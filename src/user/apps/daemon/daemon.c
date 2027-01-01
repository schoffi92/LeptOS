/*
 * daemon - ask the daemon manager, svcd (rat/svc.h, docs/daemons.md).
 *
 *   daemon [list]                 every daemon: state, pid, at boot, restarts
 *   daemon status NAME            one, in full (why it failed, too)
 *   daemon start NAME             start it (root)
 *   daemon stop NAME              stop it, and wait until it has ended (root)
 *   daemon restart NAME           stop, then start (root)
 *   daemon pause NAME             SIGTSTP: on_pause, then frozen (root)
 *   daemon resume NAME            SIGCONT: it goes on, on_resume (root)
 *   daemon enable NAME            start it at boot: "enable = yes" in its file (root)
 *   daemon disable NAME           not at boot: "enable = no" (root)
 *   daemon reload                 read /etc/daemons again (root)
 *   daemon log NAME [-n LINES]    the end of its log (20 lines)
 *
 * Exit status: 0, 1 (refused or failed), 2 (wrong use).
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "rat.h"
#include <rat/svc.h>

#define CONF_DIR "/etc/daemons"
#define LOG_DIR  "/var/log/daemons"

static int64_t svcd = -1;

static int usage(void)
{
    fprintf(stderr, "usage: daemon [list] | status|start|stop|restart|pause|resume|enable|disable NAME\n"
                    "       daemon reload\n"
                    "       daemon log NAME [-n LINES]\n");
    return 2;
}

static const char *state_name(uint32_t s)
{
    static const char *const names[] = { "stopped", "starting", "running", "stopping", "paused",
                                         "failed" };
    return s < sizeof names / sizeof names[0] ? names[s] : "?";
}

static int64_t ask(uint32_t op, const char *name, uint32_t index, struct svc_reply *rp)
{
    if (svcd < 0) {
        svcd = sys_lookup("svcd");
        if (svcd < 0) {
            fprintf(stderr, "daemon: the daemon manager (svcd) is not running\n");
            exit(1);
        }
    }
    struct svc_request rq;
    memset(&rq, 0, sizeof rq);
    rq.op = op;
    rq.index = index;
    snprintf(rq.name, sizeof rq.name, "%s", name ? name : "");
    memset(rp, 0, sizeof *rp);
    int64_t r = sys_call((uint64_t)svcd, &rq, sizeof rq, rp, sizeof *rp);
    return r < 0 ? r : rp->status;
}

static int complain(const char *name, int64_t r)
{
    if (r == RAT_EPERM)
        fprintf(stderr, "daemon: only root may do that\n");
    else if (r == RAT_EBUSY)
        fprintf(stderr, "daemon: %s: the system needs it; it can only be restarted\n", name);
    else if (r == RAT_ENOENT)
        fprintf(stderr, "daemon: %s: no such daemon (no %s/%s.conf)\n", name, CONF_DIR, name);
    else
        fprintf(stderr, "daemon: %s: refused (%lld)\n", name, (long long)r);
    return 1;
}

static int list(void)
{
    struct svc_reply rp;
    printf("%-16s %-9s %6s %-4s %8s  %s\n", "NAME", "STATE", "PID", "BOOT", "RESTARTS", "WHAT");
    for (uint32_t i = 0; ask(SVC_LIST, NULL, i, &rp) >= 0; i++) {
        const struct svc_info *in = &rp.info;
        char pid[16] = "-";
        if (in->pid)
            snprintf(pid, sizeof pid, "%lld", (long long)in->pid);
        printf("%-16s %-9s %6s %-4s %8u  %s\n", in->name, state_name(in->state), pid,
               in->enabled ? "yes" : "no", in->restarts, in->what);
    }
    return 0;
}

static int status(const char *name)
{
    struct svc_reply rp;
    int64_t r = ask(SVC_STATUS, name, 0, &rp);
    if (r < 0)
        return complain(name, r);
    const struct svc_info *in = &rp.info;
    printf("%s: %s", in->name, state_name(in->state));
    if (in->pid)
        printf(" (pid %lld)", (long long)in->pid);
    printf("\n  runs:      %s, as %s\n", in->what, in->user);
    printf("  at boot:   %s\n", in->enabled ? "yes" : "no");
    printf("  restarts:  %u\n", in->restarts);
    if (in->last_status >= 0)
        printf("  last end:  status %d\n", in->last_status);
    if (in->error[0])
        printf("  error:     %s\n", in->error);
    printf("  log:       %s/%s.log\n", LOG_DIR, in->name);
    return 0;
}

/* stop / restart: wait (10 s at most) until it is no longer stopping. */
static int settle(const char *name, int want_running)
{
    struct svc_reply rp;
    for (int i = 0; i < 200; i++) {
        if (ask(SVC_STATUS, name, 0, &rp) < 0)
            return 1;
        uint32_t s = rp.info.state;
        if (s != SVC_STOPPING && s != SVC_STARTING &&
            (!want_running || s == SVC_RUNNING || s == SVC_FAILED || s == SVC_STOPPED))
            return s == SVC_FAILED ? 1 : 0;
        usleep(50000);
    }
    fprintf(stderr, "daemon: %s: still %s\n", name, state_name(rp.info.state));
    return 1;
}

/* pause: until it has really stopped (5 s at most). */
static int wait_for(const char *name, uint32_t want)
{
    struct svc_reply rp;
    for (int i = 0; i < 100; i++) {
        if (ask(SVC_STATUS, name, 0, &rp) < 0)
            return 1;
        if (rp.info.state == want)
            return 0;
        usleep(50000);
    }
    fprintf(stderr, "daemon: %s: still %s (does it ignore SIGTSTP?)\n", name, state_name(rp.info.state));
    return 1;
}

/* "enable = yes|no" in the daemon's file, the rest kept; then reload. */
static int set_enable(const char *name, int on)
{
    char path[256], tmp[264];
    snprintf(path, sizeof path, "%s/%s.conf", CONF_DIR, name);
    snprintf(tmp, sizeof tmp, "%s.new", path);
    FILE *in = fopen(path, "r");
    if (!in) {
        fprintf(stderr, "daemon: %s: %s\n", path, strerror(errno));
        return 1;
    }
    FILE *out = fopen(tmp, "w");
    if (!out) {
        fprintf(stderr, "daemon: %s: %s\n", tmp, strerror(errno));
        fclose(in);
        return 1;
    }
    char line[512];
    int done = 0;
    while (fgets(line, sizeof line, in)) {
        const char *t = line + strspn(line, " \t");
        if (!strncmp(t, "enable", 6) && strchr(" \t=", t[6])) {
            if (!done)
                fprintf(out, "enable = %s\n", on ? "yes" : "no");
            done = 1;
            continue;
        }
        fputs(line, out);
    }
    if (!done)
        fprintf(out, "enable = %s\n", on ? "yes" : "no");
    fclose(in);
    if (fclose(out) != 0 || chmod(tmp, 0644) != 0 || rename(tmp, path) != 0) {
        fprintf(stderr, "daemon: %s: %s\n", path, strerror(errno));
        unlink(tmp);
        return 1;
    }
    struct svc_reply rp;
    int64_t r = ask(SVC_RELOAD, NULL, 0, &rp);
    return r < 0 ? complain(name, r) : 0;
}

/* The last n lines of the log. */
static int show_log(const char *name, int n)
{
    char path[256];
    snprintf(path, sizeof path, "%s/%s.log", LOG_DIR, name);
    FILE *f = fopen(path, "r");
    if (!f) {
        fprintf(stderr, "daemon: %s: %s\n", path, strerror(errno));
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    long from = size > 65536 ? size - 65536 : 0;
    fseek(f, from, SEEK_SET);
    static char buf[65537];
    size_t len = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[len] = '\0';
    size_t at = len;
    int lines = 0;
    if (at && buf[at - 1] == '\n')
        at--;
    while (at > 0) {
        if (buf[at - 1] == '\n' && ++lines == n)
            break;
        at--;
    }
    fputs(buf + at, stdout);
    return 0;
}

/* A change that worked ends with "daemon: done": run through sudo, which
   cannot pass the exit status on, that line is how the Daemons panel
   (svcset) knows. */
static int done(int rc)
{
    if (rc == 0)
        printf("daemon: done\n");
    return rc;
}

int main(int argc, char **argv)
{
    const char *cmd = argc > 1 ? argv[1] : "list";
    const char *name = argc > 2 ? argv[2] : NULL;
    if (!strcmp(cmd, "list"))
        return argc > 2 ? usage() : list();
    if (!strcmp(cmd, "reload")) {
        struct svc_reply rp;
        int64_t r = ask(SVC_RELOAD, NULL, 0, &rp);
        if (r < 0)
            return complain("reload", r);
        printf("%lld daemon(s)\n", (long long)r);
        return 0;
    }
    if (!name)
        return usage();
    if (!strcmp(cmd, "status"))
        return status(name);
    if (!strcmp(cmd, "log")) {
        int n = 20;
        if (argc > 4 && !strcmp(argv[3], "-n"))
            n = atoi(argv[4]) > 0 ? atoi(argv[4]) : 20;
        return show_log(name, n);
    }
    if (!strcmp(cmd, "enable") || !strcmp(cmd, "disable")) {
        struct svc_reply rp;
        int64_t r = ask(SVC_STATUS, name, 0, &rp);
        if (r < 0)
            return complain(name, r);
        if (getuid() != 0)
            return complain(name, RAT_EPERM);
        if (rp.info.essential && !strcmp(cmd, "disable"))
            return complain(name, RAT_EBUSY);
        return done(set_enable(name, !strcmp(cmd, "enable")));
    }
    uint32_t op = !strcmp(cmd, "start") ? SVC_START : !strcmp(cmd, "stop") ? SVC_STOP
                : !strcmp(cmd, "restart") ? SVC_RESTART : !strcmp(cmd, "pause") ? SVC_PAUSE
                : !strcmp(cmd, "resume") ? SVC_RESUME : 0;
    if (!op)
        return usage();
    struct svc_reply rp;
    int64_t r = ask(op, name, 0, &rp);
    if (r < 0) {
        if (r == RAT_EINVAL && rp.info.error[0]) {
            fprintf(stderr, "daemon: %s: %s\n", name, rp.info.error);
            return 1;
        }
        return complain(name, r);
    }
    if (op == SVC_PAUSE)
        return done(wait_for(name, SVC_PAUSED));
    if (op == SVC_STOP || op == SVC_RESTART)
        return done(settle(name, op == SVC_RESTART));
    return done(0);
}
