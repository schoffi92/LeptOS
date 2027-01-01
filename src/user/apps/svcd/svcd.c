/*
 * svcd - the daemon manager: starts the system's daemons and keeps them
 * running (rat/svc.h, docs/daemons.md).
 *
 * Each file /etc/daemons/<name>.conf is one daemon:
 *
 *   # /etc/daemons/hello.conf
 *   app = hello                 # a native-daemon pack ... or
 *   exec = /sbin/foo -v         # ... a program, with its arguments
 *   args = --quiet              # more arguments (after the manifest's)
 *   user = jack                 # who it runs as (root if not given)
 *   enable = yes                # start it at boot (yes, or no: by hand)
 *   restart = on-failure        # no, on-failure (the default), always
 *   after = netd-up other       # start these daemons first
 *   stop_timeout = 5            # seconds between SIGTERM and SIGKILL
 *   essential = yes             # the system needs it: no stop, no pause
 *
 * Like init's launch list, a file is believed only if root alone can
 * change it (and the directory), and so is the program it names.
 *
 * Pausing sends SIGTSTP to the group: a program with libdaemon runs its
 * on_pause and then stops itself, a plain one stops at once; either way
 * waitpid reports it stopped, and it is "paused". Resuming sends SIGCONT
 * (libdaemon then runs on_resume).
 *
 * Every daemon runs in a process group of its own, with stdin /dev/null
 * and stdout and stderr appended to /var/log/daemons/<name>.log, which
 * also gets a line from svcd when it starts and ends. Stopping sends
 * SIGTERM to the group, then SIGKILL after stop_timeout. One that ends by
 * itself is started again as "restart" says, after 1, 2, 4 ... 32 s; five
 * times within a minute and it is marked failed.
 *
 * The loop: requests (sys_accept_cred), woken every 250 ms by SIGALRM and
 * at once by SIGCHLD. The handlers have SA_RESTART, so a file call they cut
 * short is sent again (getpwnam's open, a log's write); sys_accept_cred is
 * a plain system call, which no library restarts, so it still returns.
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "cJSON.h"
#include "rat.h"
#include <rat/reg.h>
#include <rat/svc.h>
#include "needs.h"

#define CONF_DIR    "/etc/daemons"
#define LOG_DIR     "/var/log/daemons"
#define LOG_ROTATE  (512 * 1024)        /* bigger at a start: kept as .log.1 */
#define FAIL_WINDOW 60000               /* ms: five ends in this, and it failed */
#define FAIL_MAX    5
#define LINE_MAX_   512
#define ARGV_MAX    32

enum { R_NO, R_ON_FAILURE, R_ALWAYS };

struct svc {
    int used;
    int gone;                           /* its file was removed: drop once stopped */
    char name[SVC_NAME_MAX];
    /* from the file */
    char app[SVC_NAME_MAX];
    char exec[LINE_MAX_];
    char args[LINE_MAX_];
    char user[SVC_NAME_MAX];
    char after[LINE_MAX_];
    int enabled, restart, stop_timeout_ms, essential;
    /* running */
    int state;
    pid_t pid;
    int last_status;
    uint32_t restarts;
    uint64_t since, due;                /* ms since boot */
    uint64_t started_at;
    int fails;
    uint64_t first_fail;
    int stop_asked, start_after_stop;
    char error[SVC_TEXT_MAX];
};

static struct svc svcs[SVC_MAX];
static volatile sig_atomic_t quit;
extern char **environ;

static void on_signal(int sig)
{
    if (sig == SIGTERM)
        quit = 1;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

static void set_state(struct svc *s, int state)
{
    s->state = state;
    s->since = now_ms();
}

static void copy(char *dst, size_t size, const char *src)
{
    snprintf(dst, size, "%s", src ? src : "");
}

/* ---- the log ------------------------------------------------------------ */

static void log_path(const struct svc *s, char *out, size_t size)
{
    snprintf(out, size, "%s/%s.log", LOG_DIR, s->name);
}

/* A line from svcd in the daemon's log: "--- <date> <text>". */
static void log_line(const struct svc *s, const char *fmt, ...)
    __attribute__((format(printf, 2, 3)));
static void log_line(const struct svc *s, const char *fmt, ...)
{
    char path[128], text[256], when[32];
    log_path(s, path, sizeof path);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof text, fmt, ap);
    va_end(ap);
    time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", &tm);
    FILE *f = fopen(path, "a");
    if (f) {
        fprintf(f, "--- %s UTC svcd: %s\n", when, text);
        fclose(f);
    }
}

/* The log for a new start: the old one kept as .log.1 if it grew big. */
static int open_log(const struct svc *s)
{
    char path[128], old[136];
    log_path(s, path, sizeof path);
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > LOG_ROTATE) {
        snprintf(old, sizeof old, "%s.1", path);
        unlink(old);
        rename(path, old);
    }
    return open(path, O_WRONLY | O_CREAT | O_APPEND, 0640);
}

/* ---- the files ---------------------------------------------------------- */

/* Root alone may change it (owned by root, not writable by group or others). */
static int root_only(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && st.st_uid == 0 && !(st.st_mode & 022);
}

static int good_name(const char *n, size_t len)
{
    if (len == 0 || len >= SVC_NAME_MAX)
        return 0;
    for (size_t i = 0; i < len; i++)
        if (!islower((unsigned char)n[i]) && !isdigit((unsigned char)n[i]) && n[i] != '-' &&
            n[i] != '_')
            return 0;
    return 1;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t')
        s++;
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
    return s;
}

/* One file into c (its running state untouched). 0, or -1 (reported). */
static int read_conf(const char *path, struct svc *c)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    c->app[0] = c->exec[0] = c->args[0] = c->after[0] = '\0';
    copy(c->user, sizeof c->user, "root");
    c->enabled = 1;
    c->essential = 0;
    c->restart = R_ON_FAILURE;
    c->stop_timeout_ms = 5000;
    char line[LINE_MAX_];
    int n = 0, bad = 0;
    while (fgets(line, sizeof line, f)) {
        n++;
        char *hash = strchr(line, '#');
        if (hash)
            *hash = '\0';
        char *t = trim(line);
        if (!*t)
            continue;
        char *eq = strchr(t, '=');
        if (!eq) {
            fprintf(stderr, "svcd: %s:%d: no '='\n", path, n);
            bad = 1;
            continue;
        }
        *eq = '\0';
        char *key = trim(t), *val = trim(eq + 1);
        if (!strcmp(key, "app"))
            copy(c->app, sizeof c->app, val);
        else if (!strcmp(key, "exec"))
            copy(c->exec, sizeof c->exec, val);
        else if (!strcmp(key, "args"))
            copy(c->args, sizeof c->args, val);
        else if (!strcmp(key, "user"))
            copy(c->user, sizeof c->user, val);
        else if (!strcmp(key, "after"))
            copy(c->after, sizeof c->after, val);
        else if (!strcmp(key, "enable"))
            c->enabled = !strcmp(val, "yes") || !strcmp(val, "true") || !strcmp(val, "1");
        else if (!strcmp(key, "restart"))
            c->restart = !strcmp(val, "no") ? R_NO : !strcmp(val, "always") ? R_ALWAYS : R_ON_FAILURE;
        else if (!strcmp(key, "essential"))
            c->essential = !strcmp(val, "yes") || !strcmp(val, "true") || !strcmp(val, "1");
        else if (!strcmp(key, "stop_timeout"))
            c->stop_timeout_ms = atoi(val) > 0 ? atoi(val) * 1000 : 5000;
        else
            fprintf(stderr, "svcd: %s:%d: unknown key '%s' (ignored)\n", path, n, key);
    }
    fclose(f);
    if (!c->app[0] == !c->exec[0]) {
        fprintf(stderr, "svcd: %s: needs app = <pack> or exec = <program> (one of them)\n", path);
        return -1;
    }
    return bad ? -1 : 0;
}

static struct svc *find(const char *name)
{
    for (int i = 0; i < SVC_MAX; i++)
        if (svcs[i].used && !strcmp(svcs[i].name, name))
            return &svcs[i];
    return NULL;
}

static void start(struct svc *s);

/* The files were in /etc/services.d until 2026-12-29: a disk set up before
   that has its owner's there. Each moves, unless its name is taken. */
static void move_old(void)
{
    static const char old[] = "/etc/services.d";
    DIR *d = root_only(old) ? opendir(old) : NULL;
    if (!d)
        return;
    mkdir(CONF_DIR, 0755);
    int moved;
    do {                                /* from the start again after a change */
        moved = 0;
        rewinddir(d);
        struct dirent *e;
        while (!moved && (e = readdir(d))) {
            char from[300], to[300];
            struct stat st;
            snprintf(from, sizeof from, "%s/%s", old, e->d_name);
            snprintf(to, sizeof to, "%s/%s", CONF_DIR, e->d_name);
            if (e->d_name[0] != '.' && stat(to, &st) != 0 && rename(from, to) == 0)
                moved = 1;
        }
    } while (moved);
    closedir(d);
    if (rmdir(old) == 0)
        fprintf(stderr, "svcd: the files of %s are in %s now\n", old, CONF_DIR);
}

/* Read /etc/daemons: new daemons added, changed ones take their new
   settings at their next start, gone ones are stopped and dropped. One
   whose file is there but refused (a mistake in it) keeps the settings it
   has: only a file taken away ends a daemon. The count of daemons. */
static int load(int start_new)
{
    move_old();
    for (int i = 0; i < SVC_MAX; i++)
        if (svcs[i].used)
            svcs[i].gone = 1;
    DIR *d = NULL;
    if (!root_only(CONF_DIR))
        fprintf(stderr, "svcd: %s refused: not only root may change it\n", CONF_DIR);
    else
        d = opendir(CONF_DIR);
    for (int i = 0; !d && i < SVC_MAX; i++)
        svcs[i].gone = 0;               /* the folder cannot be read: nothing is known */
    struct dirent *e;
    while (d && (e = readdir(d))) {
        size_t len = strlen(e->d_name);
        if (len < 6 || strcmp(e->d_name + len - 5, ".conf"))
            continue;
        if (!good_name(e->d_name, len - 5)) {
            fprintf(stderr, "svcd: %s: a name of a-z 0-9 - _ (at most %d)\n", e->d_name,
                    SVC_NAME_MAX - 1);
            continue;
        }
        char path[300], name[SVC_NAME_MAX];
        snprintf(path, sizeof path, "%s/%s", CONF_DIR, e->d_name);
        snprintf(name, sizeof name, "%.*s", (int)(len - 5), e->d_name);
        struct svc *s = find(name);
        if (s)
            s->gone = 0;
        if (!root_only(path)) {
            fprintf(stderr, "svcd: %s refused: not only root may change it\n", path);
            continue;
        }
        struct svc conf;
        memset(&conf, 0, sizeof conf);
        if (read_conf(path, &conf) < 0)
            continue;
        int fresh = !s;
        for (int i = 0; !s && i < SVC_MAX; i++)
            if (!svcs[i].used) {
                s = &svcs[i];
                memset(s, 0, sizeof *s);
                s->used = 1;
                copy(s->name, sizeof s->name, name);
                s->last_status = -1;
                set_state(s, SVC_STOPPED);
            }
        if (!s) {
            fprintf(stderr, "svcd: more than %d daemons: %s left out\n", SVC_MAX, name);
            continue;
        }
        s->gone = 0;
        memcpy(s->app, conf.app, sizeof s->app);
        memcpy(s->exec, conf.exec, sizeof s->exec);
        memcpy(s->args, conf.args, sizeof s->args);
        memcpy(s->user, conf.user, sizeof s->user);
        memcpy(s->after, conf.after, sizeof s->after);
        s->enabled = conf.enabled || conf.essential;
        s->essential = conf.essential;
        s->restart = conf.restart;
        s->stop_timeout_ms = conf.stop_timeout_ms;
        if (fresh && start_new && s->enabled)
            start(s);
    }
    if (d)
        closedir(d);
    int count = 0;
    for (int i = 0; i < SVC_MAX; i++) {
        struct svc *s = &svcs[i];
        if (!s->used)
            continue;
        if (s->gone && (s->state == SVC_RUNNING || s->state == SVC_PAUSED)) {
            s->stop_asked = 1;
            if (s->state == SVC_PAUSED)
                kill(-s->pid, SIGCONT);
            kill(-s->pid, SIGTERM);
            set_state(s, SVC_STOPPING);
            s->due = now_ms() + (uint64_t)s->stop_timeout_ms;
        } else if (s->gone && s->state != SVC_STOPPING) {
            s->used = 0;
            continue;
        }
        if (!s->gone)
            count++;
    }
    return count;
}

/* ---- starting ----------------------------------------------------------- */

static void fail(struct svc *s, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void fail(struct svc *s, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->error, sizeof s->error, fmt, ap);
    va_end(ap);
    set_state(s, SVC_FAILED);
    s->pid = 0;
    fprintf(stderr, "svcd: %s: %s\n", s->name, s->error);
    log_line(s, "%s", s->error);
}

/* Words split at spaces (no quoting) onto argv. */
static int split(char *text, char **argv, int n)
{
    for (char *t = strtok(text, " \t"); t && n < ARGV_MAX - 1; t = strtok(NULL, " \t"))
        argv[n++] = t;
    return n;
}

/* app = <pack>: where it is mounted and what its manifest runs. 0, or -1
   with s->error set (by fail). */
static int resolve_app(struct svc *s, char *prog, size_t prog_size, char *pre, size_t pre_size,
                       char *mount, size_t mount_size)
{
    int64_t regd = -1;
    for (int t = 0; t < 1500 && regd < 0; t++) {
        regd = sys_lookup("regd");
        if (regd < 0)
            usleep(10000);
    }
    if (regd < 0) {
        fail(s, "the registry (regd) is not running");
        return -1;
    }
    struct reg_request rq;
    struct reg_reply rp;
    memset(&rq, 0, sizeof rq);
    rq.op = REG_LOOKUP;
    copy(rq.name, sizeof rq.name, s->app);
    if (sys_call((uint64_t)regd, &rq, sizeof rq, &rp, sizeof rp) < 0 || rp.status < 0) {
        fail(s, "the pack '%s' is not installed", s->app);
        return -1;
    }
    int lua = !strcmp(rp.entry.type, "lua-daemon");
    if (!lua && strcmp(rp.entry.type, "native-daemon")) {
        fail(s, "the pack '%s' is a %s, not a daemon", s->app, rp.entry.type);
        return -1;
    }
    copy(mount, mount_size, rp.entry.mount);
    char path[REG_PATH_MAX + 32];
    snprintf(path, sizeof path, "%s/manifest.json", rp.entry.mount);
    FILE *f = fopen(path, "r");
    static char text[16384];
    size_t len = f ? fread(text, 1, sizeof text - 1, f) : 0;
    if (f)
        fclose(f);
    text[len] = '\0';
    /* Its "needs": the libraries library packs put in /lib (lib/needs.h). */
    struct need needs[NEEDS_MAX];
    char have[NEED_VERSION_MAX * 2];
    int why, bad = needs_first_unmet(text, needs, &why, have, sizeof have);
    if (bad == -2) {
        fail(s, "the manifest of '%s' has a bad \"needs\"", s->app);
        return -1;
    }
    if (bad >= 0) {
        fail(s, "'%s' needs /lib/%s%s%s: %s", s->app, needs[bad].lib, needs[bad].min[0] ? " " : "",
             needs[bad].min, why == NEED_MISSING ? "not installed (its library pack)" : "too old");
        return -1;
    }
    cJSON *m = cJSON_Parse(text);
    cJSON *entry = cJSON_GetObjectItemCaseSensitive(m, "entry");
    cJSON *exec = cJSON_GetObjectItemCaseSensitive(entry, lua ? "script" : "exec");
    if (!cJSON_IsString(exec) || strstr(exec->valuestring, "..")) {
        cJSON_Delete(m);
        fail(s, "the manifest of '%s' has no entry.%s", s->app, lua ? "script" : "exec");
        return -1;
    }
    size_t used = 0;
    pre[0] = '\0';
    if (lua) {
        /* the system's Lua: it checks the manifest's "lua" needs, runs the
           script, then the daemon loop (/bin/lua --daemon, apps/lua/main.c) */
        copy(prog, prog_size, "/bin/lua");
        used = (size_t)snprintf(pre, pre_size, "--daemon %s %s/%s", rp.entry.mount, rp.entry.mount,
                                exec->valuestring);
    } else {
        snprintf(prog, prog_size, "%s/%s", rp.entry.mount, exec->valuestring);
    }
    /* the manifest's own arguments, ${pack} being the mount point */
    cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(entry, "args")) {
        if (!cJSON_IsString(a))
            continue;
        const char *v = a->valuestring;
        char one[256];
        if (!strncmp(v, "${pack}", 7))
            snprintf(one, sizeof one, "%s%s", rp.entry.mount, v + 7);
        else
            copy(one, sizeof one, v);
        used += (size_t)snprintf(pre + used, used < pre_size ? pre_size - used : 0, "%s%s",
                                 used ? " " : "", one);
    }
    cJSON_Delete(m);
    return 0;
}

static void start(struct svc *s)
{
    s->error[0] = '\0';
    s->stop_asked = 0;
    s->start_after_stop = 0;
    struct passwd *pw = getpwnam(s->user);
    if (!pw) {
        fail(s, "no user '%s'", s->user);
        return;
    }
    static char prog[LINE_MAX_], line[LINE_MAX_ * 3], mount[REG_PATH_MAX];
    char pre[LINE_MAX_];
    char *argv[ARGV_MAX];
    int argc = 0;
    mount[0] = pre[0] = '\0';
    if (s->app[0]) {
        if (resolve_app(s, prog, sizeof prog, pre, sizeof pre, mount, sizeof mount) < 0)
            return;
        snprintf(line, sizeof line, "%s %s %s", prog, pre, s->args);
    } else {
        snprintf(line, sizeof line, "%s %s", s->exec, s->args);
    }
    argc = split(line, argv, 0);
    argv[argc] = NULL;
    if (argc == 0) {
        fail(s, "nothing to run");
        return;
    }
    if (argv[0][0] != '/') {
        fail(s, "%s: the program needs a full path", argv[0]);
        return;
    }
    if (!root_only(argv[0])) {
        fail(s, "%s refused: missing, or not only root may change it", argv[0]);
        return;
    }

    int logfd = open_log(s);
    if (logfd < 0) {
        fail(s, "cannot open its log in %s (%s)", LOG_DIR, strerror(errno));
        return;
    }
    char env_app[64], env_dir[REG_PATH_MAX + 16], env_svc[64], env_home[300], env_user[64];
    snprintf(env_app, sizeof env_app, "LEPT_APP=%s", s->app);
    snprintf(env_dir, sizeof env_dir, "LEPT_APP_DIR=%s", mount);
    snprintf(env_svc, sizeof env_svc, "LEPT_SERVICE=%s", s->name);
    snprintf(env_home, sizeof env_home, "HOME=%s", pw->pw_dir);
    snprintf(env_user, sizeof env_user, "USER=%s", pw->pw_name);
    char *env[] = { "PATH=/bin:/sbin", env_home, env_user, env_svc,
                    s->app[0] ? env_app : NULL, s->app[0] ? env_dir : NULL, NULL };

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_adddup2(&fa, logfd, 1);
    posix_spawn_file_actions_adddup2(&fa, logfd, 2);
    posix_spawnattr_t at;
    posix_spawnattr_init(&at);
    sigset_t all, none;
    sigfillset(&all);
    sigemptyset(&none);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGDEF |
                                      POSIX_SPAWN_SETSIGMASK);
    posix_spawnattr_setpgroup(&at, 0);
    posix_spawnattr_setsigdefault(&at, &all);
    posix_spawnattr_setsigmask(&at, &none);
    if (pw->pw_uid != 0)
        posix_spawnattr_setuser_np(&at, pw->pw_uid, pw->pw_gid);
    pid_t pid = 0;
    int err = posix_spawn(&pid, argv[0], &fa, &at, argv, env);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    close(logfd);
    if (err) {
        fail(s, "%s: cannot start it (%s)", argv[0], strerror(err));
        return;
    }
    s->pid = pid;
    s->started_at = now_ms();
    set_state(s, SVC_RUNNING);
    log_line(s, "started %s as %s (pid %d)", argv[0], s->user, (int)pid);
}

/* At boot: the enabled daemons, each after those its "after" names. */
static void start_all(void)
{
    int left = 1;
    for (int round = 0; left && round <= SVC_MAX; round++) {
        left = 0;
        for (int i = 0; i < SVC_MAX; i++) {
            struct svc *s = &svcs[i];
            if (!s->used || !s->enabled || s->state != SVC_STOPPED || s->last_status != -1)
                continue;
            int ready = 1;
            char after[LINE_MAX_];
            copy(after, sizeof after, s->after);
            for (char *t = strtok(after, " \t,"); t; t = strtok(NULL, " \t,")) {
                struct svc *o = find(t);
                if (o && o != s && o->enabled && o->state == SVC_STOPPED && o->last_status == -1)
                    ready = round == SVC_MAX;   /* a loop: start it anyway at the end */
            }
            if (ready)
                start(s);
            else
                left = 1;
        }
    }
}

/* ---- stopping, and what happens when one ends ---------------------------- */

static void stop(struct svc *s, int then_start)
{
    if (s->state == SVC_RUNNING || s->state == SVC_PAUSED) {
        s->stop_asked = 1;
        s->start_after_stop = then_start;
        if (s->state == SVC_PAUSED)
            kill(-s->pid, SIGCONT);
        kill(-s->pid, SIGTERM);
        set_state(s, SVC_STOPPING);
        s->due = now_ms() + (uint64_t)s->stop_timeout_ms;
        log_line(s, "stopping (SIGTERM)");
    } else if (s->state == SVC_STOPPING) {
        s->start_after_stop = then_start;
    } else {
        set_state(s, SVC_STOPPED);
        if (then_start)
            start(s);
    }
}

static void ended(struct svc *s, int st)
{
    int code = WIFSIGNALED(st) ? 128 + WTERMSIG(st) : WEXITSTATUS(st);
    s->last_status = code;
    s->pid = 0;
    if (WIFSIGNALED(st))
        log_line(s, "ended by signal %d (status %d)", WTERMSIG(st), code);
    else
        log_line(s, "ended with status %d", code);
    if (s->stop_asked || s->gone || quit) {
        set_state(s, SVC_STOPPED);
        if (s->gone && !quit) {
            s->used = 0;
            return;
        }
        if (s->start_after_stop && !quit)
            start(s);
        return;
    }
    int again = s->restart == R_ALWAYS || (s->restart == R_ON_FAILURE && code != 0);
    if (!again) {
        if (code)
            fail(s, "ended with status %d", code);
        else
            set_state(s, SVC_STOPPED);
        return;
    }
    uint64_t now = now_ms();
    if (now - s->started_at > FAIL_WINDOW || now - s->first_fail > FAIL_WINDOW) {
        s->fails = 0;
        s->first_fail = now;
    }
    if (++s->fails >= FAIL_MAX) {
        fail(s, "ended %d times within a minute: not started again", s->fails);
        return;
    }
    uint64_t delay = 1000ull << (s->fails - 1 < 5 ? s->fails - 1 : 5);
    set_state(s, SVC_STARTING);
    s->due = now + delay;
    s->restarts++;
    log_line(s, "starting it again in %llu s", (unsigned long long)(delay / 1000));
}

static void reap(void)
{
    int st;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG | WUNTRACED | WCONTINUED)) > 0)
        for (int i = 0; i < SVC_MAX; i++) {
            struct svc *s = &svcs[i];
            if (!s->used || s->pid != pid)
                continue;
            if (WIFSTOPPED(st)) {
                if (s->state == SVC_RUNNING) {
                    set_state(s, SVC_PAUSED);
                    log_line(s, "paused (signal %d)", WSTOPSIG(st));
                }
            } else if (WIFCONTINUED(st)) {
                if (s->state == SVC_PAUSED) {
                    set_state(s, SVC_RUNNING);
                    log_line(s, "resumed");
                }
            } else {
                ended(s, st);
            }
            break;
        }
}

static void tick(void)
{
    uint64_t now = now_ms();
    for (int i = 0; i < SVC_MAX; i++) {
        struct svc *s = &svcs[i];
        if (!s->used || now < s->due)
            continue;
        if (s->state == SVC_STARTING) {
            start(s);
        } else if (s->state == SVC_STOPPING && s->pid) {
            log_line(s, "still there after %d s: SIGKILL", s->stop_timeout_ms / 1000);
            kill(-s->pid, SIGKILL);
            kill(s->pid, SIGKILL);
            s->due = UINT64_MAX;
        }
    }
}

/* ---- requests ----------------------------------------------------------- */

static void fill(const struct svc *s, struct svc_info *in)
{
    memset(in, 0, sizeof *in);
    copy(in->name, sizeof in->name, s->name);
    if (s->app[0])
        snprintf(in->what, sizeof in->what, "app %s", s->app);
    else
        snprintf(in->what, sizeof in->what, "%.*s", (int)sizeof in->what - 1, s->exec);
    copy(in->user, sizeof in->user, s->user);
    in->state = (uint32_t)s->state;
    in->enabled = (uint32_t)s->enabled;
    in->essential = (uint32_t)s->essential;
    in->pid = s->pid;
    in->restarts = s->restarts;
    in->last_status = s->last_status;
    in->since = s->since / 1000;
    copy(in->error, sizeof in->error, s->error);
}

static void handle(int64_t client, const struct svc_request *rq, uint32_t uid)
{
    struct svc_reply rp;
    memset(&rp, 0, sizeof rp);
    char name[SVC_NAME_MAX];
    copy(name, sizeof name, rq->name);
    struct svc *s = find(name);
    if (s && s->gone)
        s = NULL;
    int control = rq->op != SVC_LIST && rq->op != SVC_STATUS;
    if (control && uid != 0) {
        rp.status = RAT_EPERM;
    } else if (rq->op == SVC_LIST) {
        int k = 0;
        rp.status = RAT_ENOENT;
        for (int i = 0; i < SVC_MAX; i++)
            if (svcs[i].used && !svcs[i].gone && k++ == (int)rq->index) {
                fill(&svcs[i], &rp.info);
                rp.status = rq->index;
                break;
            }
    } else if (rq->op == SVC_RELOAD) {
        rp.status = load(1);
    } else if (!s) {
        rp.status = RAT_ENOENT;
    } else if (s->essential && (rq->op == SVC_STOP || rq->op == SVC_PAUSE)) {
        rp.status = RAT_EBUSY;
        fill(s, &rp.info);
    } else {
        switch (rq->op) {
        case SVC_STATUS:
            break;
        case SVC_START:
            if (s->state == SVC_STOPPING)
                s->start_after_stop = 1;
            else if (s->state != SVC_RUNNING && s->state != SVC_PAUSED) {
                s->fails = 0;
                start(s);
            }
            rp.status = s->state == SVC_FAILED ? RAT_EINVAL : 0;
            break;
        case SVC_STOP:
            stop(s, 0);
            break;
        case SVC_RESTART:
            s->fails = 0;
            stop(s, 1);
            break;
        case SVC_PAUSE:                 /* paused once it has stopped (reap) */
            if (s->state == SVC_RUNNING)
                kill(-s->pid, SIGTSTP);
            else if (s->state != SVC_PAUSED)
                rp.status = RAT_EINVAL;
            break;
        case SVC_RESUME:
            if (s->state == SVC_PAUSED) {
                kill(-s->pid, SIGCONT);
                set_state(s, SVC_RUNNING);
                log_line(s, "resumed");
            } else if (s->state != SVC_RUNNING) {
                rp.status = RAT_EINVAL;
            }
            break;
        default:
            rp.status = RAT_EINVAL;
        }
        fill(s, &rp.info);
    }
    sys_reply((uint64_t)client, &rp, sizeof rp);
}

int main(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_signal;
    sa.sa_flags = SA_RESTART;           /* file calls go on; accept wakes up */
    sigaction(SIGALRM, &sa, NULL);
    sigaction(SIGCHLD, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    static char errbuf[512];
    setvbuf(stderr, errbuf, _IOLBF, sizeof errbuf);  /* whole lines in the boot log */

    if (sys_register("svcd") < 0) {
        fprintf(stderr, "svcd: already running\n");
        return 1;
    }
    mkdir("/var/log", 0755);
    rename("/var/log/services", LOG_DIR);   /* where they were until 2026-12-29 */
    mkdir(LOG_DIR, 0755);
    int n = load(0);
    start_all();
    fprintf(stderr, "svcd: %d daemon(s)\n", n);

    struct itimerval it = { { 0, 250000 }, { 0, 250000 } };
    setitimer(ITIMER_REAL, &it, NULL);
    uint64_t quit_until = 0;
    for (;;) {
        struct svc_request rq;
        uint64_t len = 0;
        uint32_t uid = 0, gid = 0;
        memset(&rq, 0, sizeof rq);
        int64_t client = sys_accept_cred(&rq, sizeof rq, &len, 1, &uid, &gid);
        if (client == RAT_EMSG) {
            struct rat_message m;
            sys_receive(&m);
        } else if (client > 0) {
            if (len < sizeof rq) {
                struct svc_reply rp = { .status = RAT_EINVAL };
                sys_reply((uint64_t)client, &rp, sizeof rp);
            } else {
                handle(client, &rq, uid);
            }
        }
        reap();
        tick();
        if (quit) {                     /* SIGTERM: every daemon stopped first */
            int running = 0;
            for (int i = 0; i < SVC_MAX; i++) {
                if (!svcs[i].used)
                    continue;
                if (svcs[i].state == SVC_RUNNING || svcs[i].state == SVC_PAUSED)
                    stop(&svcs[i], 0);
                if (svcs[i].state == SVC_STOPPING)
                    running++;
            }
            if (!quit_until)
                quit_until = now_ms() + 10000;
            if (!running || now_ms() > quit_until)
                return 0;
        }
    }
}
