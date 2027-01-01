/*
 * svctest - the daemon manager at boot (docs/daemons.md): svcd and the
 * daemon command, with svcdemo as the daemon. Runs as root.
 *
 * It writes three daemons into /etc/daemons, reloads, and checks:
 * start as another user (the log says the uid and the group), stop with
 * SIGTERM, a restart policy (a daemon that keeps failing is started again,
 * then marked failed), SIGKILL after stop_timeout, enable/disable, the log,
 * a user who may not control daemons, and that removing the files drops
 * them. Pause and resume, of a plain program (SIGTSTP stops it) and of the
 * example daemon ticker (libdaemon: on_pause, then stopped; on_resume),
 * which it installs with pkg (its daemon file, started) and removes
 * again (stopped first). The same with the Lua daemon lticker (require
 * "daemon"), and what the daemon module does with a Lua daemon's mistakes:
 * on_start returning false, an error in on_pause, an on_resume that is not
 * a function. It cleans up after itself.
 */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "rat.h"
#include <rat/svc.h>

#define DEMO "/apps/tests/bin/svcdemo"

extern char **environ;
static int failures;
static int64_t svcd = -1;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("FAILED: %s\n", what);
        failures++;
    }
}

static int64_t ask(uint32_t op, const char *name, struct svc_info *info)
{
    struct svc_request rq;
    struct svc_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = op;
    snprintf(rq.name, sizeof rq.name, "%s", name ? name : "");
    memset(&rp, 0, sizeof rp);
    int64_t r = sys_call((uint64_t)svcd, &rq, sizeof rq, &rp, sizeof rp);
    if (info)
        *info = rp.info;
    return r < 0 ? r : rp.status;
}

/* Until name's state is want (ms at most); the last info. */
static int wait_state(const char *name, uint32_t want, int ms, struct svc_info *in)
{
    for (int t = 0; t < ms; t += 20) {
        if (ask(SVC_STATUS, name, in) == 0 && in->state == want)
            return 1;
        usleep(20000);
    }
    return 0;
}

static void write_conf(const char *name, const char *text)
{
    char path[128];
    snprintf(path, sizeof path, "/etc/daemons/%s.conf", name);
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
        chmod(path, 0644);
    }
    check(f != NULL, "write a daemon's file");
}

/* The whole output of a shell command (and its exit status in *st). */
static char *run(const char *cmd, int *st)
{
    static char out[4096];
    FILE *p = popen(cmd, "r");
    size_t n = p ? fread(out, 1, sizeof out - 1, p) : 0;
    out[n] = '\0';
    int s = p ? pclose(p) : -1;
    if (st)
        *st = WIFEXITED(s) ? WEXITSTATUS(s) : -1;
    return out;
}

static char *read_all(const char *path)
{
    static char buf[8192];
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f)
        fclose(f);
    buf[n] = '\0';
    return buf;
}

/* The size of a file now (0 if none): where new log lines will start. */
static long file_size(const char *path)
{
    struct stat sb;
    return stat(path, &sb) == 0 ? (long)sb.st_size : 0;
}

/* Wait (at most ms) until the file has `text` after byte `from`. */
static int wait_text(const char *path, long from, const char *text, int ms)
{
    for (int t = 0; t < ms; t += 20) {
        static char buf[4096];
        FILE *f = fopen(path, "r");
        size_t n = 0;
        if (f) {
            if (fseek(f, from, SEEK_SET) == 0)
                n = fread(buf, 1, sizeof buf - 1, f);
            fclose(f);
        }
        buf[n] = '\0';
        if (strstr(buf, text))
            return 1;
        usleep(20000);
    }
    return 0;
}

int main(void)
{
    for (int t = 0; t < 300 && svcd < 0; t++) {
        svcd = sys_lookup("svcd");
        if (svcd < 0)
            usleep(10000);
    }
    if (svcd < 0) {
        printf("svctest: FAILED: svcd is not running\n");
        return 1;
    }
    unlink("/var/log/daemons/svctest.log");
    write_conf("svctest", "# svctest's daemon\napp_note = ignored key\nexec = " DEMO "\n"
                          "user = jack\nenable = no\n");
    write_conf("svcfail", "exec = " DEMO " fail\nenable = no\nrestart = on-failure\n");
    write_conf("svcstuck", "exec = " DEMO " stubborn\nenable = no\nstop_timeout = 1\n");

    struct svc_info in;
    int64_t n = ask(SVC_RELOAD, NULL, NULL);
    check(n >= 3, "reload: the three daemons are there");
    check(ask(SVC_STATUS, "svctest", &in) == 0 && in.state == SVC_STOPPED && !in.enabled &&
              !strcmp(in.user, "jack"), "a daemon with enable = no is not started");

    /* start, as jack, in a group of its own; its output in the log */
    check(ask(SVC_START, "svctest", &in) == 0 && in.state == SVC_RUNNING && in.pid > 0,
          "start: running, with a pid");
    pid_t pid = (pid_t)in.pid;
    char want[128];
    snprintf(want, sizeof want, "svcdemo: started as uid 1000, pid %d, group %d", (int)pid, (int)pid);
    /* waited for, not slept on: a busy boot may take a while to start it */
    check(wait_text("/var/log/daemons/svctest.log", 0, want, 5000),
          "the daemon runs as its user, in a group of its own; stdout is its log");
    check(wait_text("/var/log/daemons/svctest.log", 0, "LEPT_SERVICE=svctest", 5000),
          "the daemon knows its daemon's name");
    int st;
    char *out = run("daemon", &st);
    check(st == 0 && strstr(out, "svctest") && strstr(out, "running"), "daemon lists it as running");
    out = run("daemon status svctest", &st);
    check(st == 0 && strstr(out, "as jack") && strstr(out, "at boot:   no"), "daemon status");

    /* someone else may not stop it */
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    posix_spawnattr_setuser_np(&at, 1000, 100);
    char *argv[] = { "daemon", "stop", "svctest", NULL };
    pid_t child;
    int err = posix_spawn(&child, "/bin/daemon", NULL, &at, argv, environ);
    posix_spawnattr_destroy(&at);
    check(err == 0 && waitpid(child, &st, 0) == child && WIFEXITED(st) && WEXITSTATUS(st) == 1,
          "a user may not stop a daemon");
    check(ask(SVC_STATUS, "svctest", &in) == 0 && in.state == SVC_RUNNING, "... and it still runs");

    /* stop: SIGTERM, it ends cleanly */
    out = run("daemon stop svctest", &st);
    check(st == 0, "daemon stop waits until it has ended");
    check(ask(SVC_STATUS, "svctest", &in) == 0 && in.state == SVC_STOPPED && in.last_status == 0 &&
              in.pid == 0, "stopped, status 0");
    check(kill(pid, 0) != 0, "the process is gone");
    out = run("daemon log svctest -n 3", &st);
    check(st == 0 && strstr(out, "svcdemo: stopping") && strstr(out, "ended with status 0"),
          "daemon log: its last lines");

    /* restart = on-failure: started again (1 s, 2 s ...), then failed */
    check(ask(SVC_START, "svcfail", &in) == 0, "start a daemon that fails");
    int restarted = 0;
    for (int t = 0; t < 60 && !restarted; t++) {
        usleep(100000);
        restarted = ask(SVC_STATUS, "svcfail", &in) == 0 && in.restarts >= 2;
    }
    check(restarted && in.last_status == 3, "on-failure: it is started again after it fails");
    out = run("daemon stop svcfail", &st);
    check(ask(SVC_STATUS, "svcfail", &in) == 0 && in.state == SVC_STOPPED,
          "stopping it ends the restarts");

    /* SIGKILL after stop_timeout */
    long stuck_log = file_size("/var/log/daemons/svcstuck.log");
    check(ask(SVC_START, "svcstuck", &in) == 0 && in.state == SVC_RUNNING, "start one that ignores SIGTERM");
    /* not before it ignores SIGTERM: until then SIGTERM would end it */
    check(wait_text("/var/log/daemons/svcstuck.log", stuck_log, "svcdemo: ready", 5000),
          "... and it says it is ready");
    check(ask(SVC_STOP, "svcstuck", &in) == 0 && in.state == SVC_STOPPING, "stopping: SIGTERM sent");
    int stopped = wait_state("svcstuck", SVC_STOPPED, 5000, &in);
    check(stopped && in.last_status == 128 + SIGKILL, "SIGKILL after stop_timeout");
    if (!stopped || in.last_status != 128 + SIGKILL)
        printf("svctest: svcstuck: state %u, last status %d\n", in.state, in.last_status);

    /* restart */
    check(ask(SVC_START, "svctest", &in) == 0, "start again");
    pid_t old = (pid_t)in.pid;
    out = run("daemon restart svctest", &st);
    check(st == 0 && ask(SVC_STATUS, "svctest", &in) == 0 && in.state == SVC_RUNNING && in.pid != old,
          "daemon restart: a new process");

    /* enable / disable: the file's line, then reloaded */
    out = run("daemon enable svctest", &st);
    check(st == 0 && strstr(read_all("/etc/daemons/svctest.conf"), "enable = yes") &&
              ask(SVC_STATUS, "svctest", &in) == 0 && in.enabled, "daemon enable");
    check(strstr(read_all("/etc/daemons/svctest.conf"), "exec = " DEMO) != NULL,
          "... the rest of the file kept");
    out = run("daemon disable svctest", &st);
    check(st == 0 && ask(SVC_STATUS, "svctest", &in) == 0 && !in.enabled, "daemon disable");
    /* a mistake in the file: the daemon goes on as it was */
    char good[1024];
    snprintf(good, sizeof good, "%s", read_all("/etc/daemons/svctest.conf"));
    write_conf("svctest", "nonsense\n");
    old = ask(SVC_STATUS, "svctest", &in) == 0 ? (pid_t)in.pid : 0;
    ask(SVC_RELOAD, NULL, NULL);
    usleep(300000);
    check(old && ask(SVC_STATUS, "svctest", &in) == 0 && in.state == SVC_RUNNING && in.pid == old,
          "a mistake in a running daemon's file: it goes on");
    write_conf("svctest", good);
    ask(SVC_RELOAD, NULL, NULL);

    out = run("daemon start nosuch", &st);
    check(st == 1, "daemon start of an unknown daemon fails");

    /* pause and resume a plain program: SIGTSTP stops it; stop works from paused */
    check(ask(SVC_PAUSE, "svctest", &in) == 0 && wait_state("svctest", SVC_PAUSED, 2000, &in),
          "pause: a plain program stops");
    out = run("daemon status svctest", &st);
    check(st == 0 && strstr(out, "paused"), "daemon status says paused");
    check(ask(SVC_RESUME, "svctest", &in) == 0 && in.state == SVC_RUNNING, "resume: running again");
    out = run("daemon pause svctest", &st);
    check(st == 0 && ask(SVC_STATUS, "svctest", &in) == 0 && in.state == SVC_PAUSED,
          "daemon pause waits until it has stopped");
    out = run("daemon stop svctest", &st);
    check(st == 0 && ask(SVC_STATUS, "svctest", &in) == 0 && in.state == SVC_STOPPED && in.last_status == 0,
          "stop from paused: SIGCONT too, then it ends cleanly");
    check(ask(SVC_RESUME, "svctest", NULL) == RAT_EINVAL, "resume of a stopped daemon: refused");

    /* the example daemon: pkg install gives it its file and starts it */
    unlink("/var/log/daemons/ticker.log");
    out = run("pkg install /ticker.lapp", &st);
    check(st == 0, "pkg install /ticker.lapp");
    const char *conf = read_all("/etc/daemons/ticker.conf");
    check(!strncmp(conf, "# written by pkg install", 24) && strstr(conf, "app = ticker") &&
              strstr(conf, "user = guest") && strstr(conf, "enable = yes"),
          "pkg wrote its daemon file from the manifest");
    check(wait_state("ticker", SVC_RUNNING, 3000, &in) && !strcmp(in.user, "guest"),
          "the installed daemon was started, as guest");
    pid_t tpid = (pid_t)in.pid;
    int tstarted = 0;                   /* in its loop: then a pause runs on_pause */
    for (int t = 0; t < 150 && !tstarted; t++) {
        usleep(20000);
        tstarted = strstr(read_all("/var/log/daemons/ticker.log"), "on_start: daemon 'ticker', uid 1001") != NULL;
    }
    check(tstarted, "libdaemon: on_start, with the daemon's name");
    out = run("daemon pause ticker", &st);
    check(st == 0 && ask(SVC_STATUS, "ticker", &in) == 0 && in.state == SVC_PAUSED,
          "pause the libdaemon daemon");
    check(strstr(read_all("/var/log/daemons/ticker.log"), "on_pause:") != NULL,
          "libdaemon: on_pause ran before it stopped");
    out = run("daemon resume ticker", &st);
    check(st == 0 && ask(SVC_STATUS, "ticker", &in) == 0 && in.state == SVC_RUNNING, "resume it");
    int resumed = 0;
    for (int t = 0; t < 50 && !resumed; t++) {
        usleep(20000);
        resumed = strstr(read_all("/var/log/daemons/ticker.log"), "on_resume:") != NULL;
    }
    check(resumed, "libdaemon: on_resume ran");
    if (!resumed)
        printf("svctest: ticker's log:\n%s", read_all("/var/log/daemons/ticker.log"));
    out = run("daemon restart ticker", &st);
    check(st == 0 && ask(SVC_STATUS, "ticker", &in) == 0 && in.state == SVC_RUNNING && in.pid != tpid,
          "restart it");
    tpid = (pid_t)in.pid;
    check(strstr(read_all("/var/log/daemons/ticker.log"), "on_stop:") != NULL &&
              strstr(read_all("/var/log/daemons/ticker.log"), "ended with status 0") != NULL,
          "libdaemon: on_stop, then a clean end");
    out = run("pkg remove ticker", &st);
    check(st == 0, "pkg remove ticker");
    struct stat sb;
    check(stat("/etc/daemons/ticker.conf", &sb) != 0 && ask(SVC_STATUS, "ticker", NULL) == RAT_ENOENT,
          "pkg remove: the daemon file and the daemon are gone");
    check(kill(tpid, 0) != 0, "... and the daemon was stopped first");

    /* the Lua daemon: pkg install, its events through /bin/lua --daemon */
    unlink("/var/log/daemons/lticker.log");
    out = run("pkg install /lticker.lapp", &st);
    check(st == 0 && wait_state("lticker", SVC_RUNNING, 3000, &in) && !strcmp(in.user, "guest"),
          "pkg install /lticker.lapp: the Lua daemon runs, as guest");
    tpid = (pid_t)in.pid;
    int lstarted = 0;
    for (int t = 0; t < 100 && !lstarted; t++) {
        usleep(20000);
        lstarted = strstr(read_all("/var/log/daemons/lticker.log"), "on_start: daemon 'lticker'") != NULL;
    }
    check(lstarted, "Lua: daemon.on_start ran, daemon.name() is the daemon's");
    out = run("daemon pause lticker", &st);
    check(st == 0 && strstr(read_all("/var/log/daemons/lticker.log"), "on_pause: 0 tick(s)") != NULL,
          "Lua: daemon.on_pause, then paused");
    out = run("daemon resume lticker", &st);
    resumed = 0;
    for (int t = 0; t < 50 && !resumed; t++) {
        usleep(20000);
        resumed = strstr(read_all("/var/log/daemons/lticker.log"), "on_resume: going on") != NULL;
    }
    check(st == 0 && resumed, "Lua: daemon.on_resume");
    out = run("pkg remove lticker", &st);
    check(st == 0 && strstr(read_all("/var/log/daemons/lticker.log"), "on_stop:") != NULL &&
              strstr(read_all("/var/log/daemons/lticker.log"), "ended with status 0") != NULL &&
              kill(tpid, 0) != 0, "Lua: pkg remove: daemon.on_stop, a clean end");

    /* a Lua daemon's mistakes (luadaemon.c's call_event) */
    FILE *lf = fopen("/tmp/svcluabad.lua", "w");
    if (lf) {
        fputs("local daemon = require \"daemon\"\n"
              "function daemon.on_start() daemon.log(\"refusing\") return false end\n", lf);
        fclose(lf);
    }
    lf = fopen("/tmp/svcluaerr.lua", "w");
    if (lf) {
        fputs("local daemon = require \"daemon\"\n"
              "function daemon.on_start()\n"
              "  coroutine.wrap(function() daemon.after(20, function()\n"
              "    collectgarbage() daemon.log(\"from a coroutine's timer\") end) end)()\n"
              "  collectgarbage()\n"
              "  daemon.log(\"in the loop\")\n"
              "end\n"
              "function daemon.on_pause() error(\"boom\") end\n"
              "daemon.on_resume = 42\n"
              "function daemon.on_stop() daemon.log(\"still here\") end\n", lf);
        fclose(lf);
    }
    chmod("/tmp/svcluabad.lua", 0644);
    chmod("/tmp/svcluaerr.lua", 0644);
    unlink("/var/log/daemons/svcluabad.log");
    unlink("/var/log/daemons/svcluaerr.log");
    write_conf("svcluabad", "exec = /bin/lua --daemon - /tmp/svcluabad.lua\nenable = no\nrestart = no\n");
    write_conf("svcluaerr", "exec = /bin/lua --daemon - /tmp/svcluaerr.lua\nenable = no\nrestart = no\n");
    ask(SVC_RELOAD, NULL, NULL);
    ask(SVC_START, "svcluabad", NULL);
    check(wait_state("svcluabad", SVC_FAILED, 3000, &in) && in.last_status == 1,
          "Lua: on_start returning false ends the daemon, status 1 (failed)");
    const char *log = read_all("/var/log/daemons/svcluabad.log");
    check(strstr(log, "refusing") && strstr(log, "on_start failed"), "... and the log says on_start failed");
    check(ask(SVC_START, "svcluaerr", &in) == 0, "start a Lua daemon with mistakes");
    int inloop = 0;                     /* (a pause before that only freezes it) */
    for (int t = 0; t < 150 && !inloop; t++) {
        usleep(20000);
        inloop = strstr(read_all("/var/log/daemons/svcluaerr.log"), "in the loop") != NULL;
    }
    check(inloop, "... it is in its loop");
    check(wait_text("/var/log/daemons/svcluaerr.log", 0, "from a coroutine's timer", 5000),
          "Lua: a timer started in a coroutine that has ended");
    out = run("daemon pause svcluaerr", &st);
    check(st == 0, "Lua: an error in on_pause: paused all the same");
    out = run("daemon resume svcluaerr", &st);
    usleep(300000);
    check(st == 0 && ask(SVC_STATUS, "svcluaerr", &in) == 0 && in.state == SVC_RUNNING,
          "Lua: on_resume not a function: it goes on running");
    out = run("daemon stop svcluaerr", &st);
    log = read_all("/var/log/daemons/svcluaerr.log");
    check(strstr(log, "on_pause failed:") && strstr(log, "boom"), "... the log has on_pause's error");
    check(strstr(log, "on_resume failed") != NULL, "... and that on_resume is not a function");
    check(strstr(log, "still here\n") && ask(SVC_STATUS, "svcluaerr", &in) == 0 && in.last_status == 0,
          "... and on_stop still ran: a clean end");
    if (failures)
        printf("svctest: svcluaerr's log:\n%s", read_all("/var/log/daemons/svcluaerr.log"));
    unlink("/etc/daemons/svcluabad.conf");
    unlink("/etc/daemons/svcluaerr.conf");
    unlink("/tmp/svcluabad.lua");
    unlink("/tmp/svcluaerr.lua");

    /* the system's own daemons, and the ones it cannot do without */
    check(ask(SVC_STATUS, "netd", &in) == 0 && in.state == SVC_RUNNING && in.enabled && !in.essential,
          "netd is a daemon, running");
    check(ask(SVC_STATUS, "powerd", &in) == 0 && in.state == SVC_RUNNING && in.essential,
          "powerd is an essential one");
    check(ask(SVC_STOP, "powerd", &in) == RAT_EBUSY && ask(SVC_PAUSE, "powerd", &in) == RAT_EBUSY &&
              ask(SVC_STATUS, "powerd", &in) == 0 && in.state == SVC_RUNNING, "... not stopped, not paused");
    out = run("daemon disable powerd 2>&1", &st);
    check(st == 1 && strstr(out, "the system needs it"), "... nor disabled");

    /* a file where they were until 2026-12-29 moves, but over no other */
    mkdir("/etc/services.d", 0755);
    run("echo exec = /bin/true > /etc/services.d/svcold.conf; echo enable = no >> /etc/services.d/svcold.conf; "
        "echo old > /etc/services.d/svctest.conf; chmod 644 /etc/services.d/*", &st);
    check(ask(SVC_RELOAD, NULL, NULL) > 0 && ask(SVC_STATUS, "svcold", &in) == 0 && !in.enabled &&
              access("/etc/services.d/svcold.conf", F_OK) != 0, "a file in /etc/services.d moves");
    check(!strcmp(read_all("/etc/services.d/svctest.conf"), "old\n") &&
              strstr(read_all("/etc/daemons/svctest.conf"), "exec = " DEMO), "... over no other");
    unlink("/etc/services.d/svctest.conf");
    rmdir("/etc/services.d");
    unlink("/etc/daemons/svcold.conf");

    /* the files removed: running ones stopped, all dropped */
    check(ask(SVC_START, "svctest", &in) == 0 && in.state == SVC_RUNNING, "start it once more");
    unlink("/etc/daemons/svctest.conf");
    unlink("/etc/daemons/svcfail.conf");
    unlink("/etc/daemons/svcstuck.conf");
    ask(SVC_RELOAD, NULL, NULL);
    int gone = 0;
    for (int t = 0; t < 100 && !gone; t++) {
        usleep(50000);
        gone = ask(SVC_STATUS, "svctest", NULL) == RAT_ENOENT;
    }
    check(gone && ask(SVC_STATUS, "svcfail", NULL) == RAT_ENOENT, "removed files: the daemons are gone");
    check(kill((pid_t)in.pid, 0) != 0, "... and the running one was stopped");
    if (failures)
        printf("svctest: %d check(s) FAILED\n", failures);
    else
        printf("svctest: all passed (start as a user, stop, restart policy, SIGKILL, enable, log, "
               "pause, libdaemon, pkg, Lua)\n");
    return failures ? 1 : 0;
}
