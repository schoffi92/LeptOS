/*
 * applaunch - run an installed application pack by name.
 *
 *   applaunch [-n] [-w] <name> [extra args...]
 *     -n   print the command that would run, but do not run it
 *     -w   wait for the app to exit and return its exit code
 *
 * It asks regd where <name> is mounted and what type it is, reads that pack's
 * manifest for the entry point, and acts on the type. For "native-app" it runs
 * <mount>/<exec> with the manifest's args, where "${pack}" in an argument is
 * replaced by the mount point -- so a pack refers to its own files without
 * knowing where it lands. Extra args given to applaunch follow the
 * manifest's. "default_args" (same form as "args") are used only when there
 * are no extra args: a viewer's sample document, say, which a file the user
 * asked to open replaces. The app runs as whoever ran applaunch. A
 * native-app with "terminal": true is a text-mode program: it is run in a
 * new Terminal window, /bin/terminal -T <title> <mount>/<exec> <args>.
 *
 * For "lua-app" the pack holds only a script (entry.script) and its data; it
 * runs on the system's Lua: /bin/lua --pack <mount> <mount>/<script> <args>.
 * /bin/lua then checks the Lua version and modules the manifest's "lua" block
 * asks for, and warns (Continue / Abort) if this system differs. That check
 * runs in the app's own process, not here: callers wait for applaunch, so a
 * dialog here would freeze them. A lua-app with "terminal": true reads keys
 * and writes to a terminal, so it is run inside a new Terminal window:
 * /bin/terminal -T <title> /bin/lua --pack ...
 *
 * The app gets our environment, and LANG set to the user's language
 * (user_lang: the choice in Appearance), so programs that follow LANG
 * themselves -- Links, NetSurf -- speak it too, even when started from
 * the desktop, which passes no environment.
 *
 * Every app also gets LEPT_APP (its pack's name) and LEPT_APP_DIR (where
 * the pack is mounted): libgame finds the game's achievements with them.
 *
 * A pack whose manifest says "game": true is a game: the monitor records
 * each time it is played, for the Games app (docs/games.md). While it runs,
 * ~/.local/share/games/<name>/running holds "<start> <pid>"; when it ends,
 * "<start> <end>" (Unix seconds) is added to .../sessions, and running goes.
 * A game also gets LEPTOS_GL_POST, the post-processing chain for its GL
 * picture the player chose in the Games app (libgame's lgame_post: the
 * game's own, ~/.local/share/games/<name>/post, else the default,
 * ~/.config/games/post), unless our environment already has one.
 *
 * This is the per-type runner: a new type (say a "runtime" for Mono) becomes a
 * new case here, with the rest of the system unchanged.
 */

#define LUA_RUNTIME "/bin/lua"
#define TERMINAL    "/bin/terminal"

#include <rat/reg.h>
#include <rat/rtc.h>
#include "rat.h"
#include "fs.h"
#include "userdir.h"
#include "needs.h"

#define ARGS_MAX 16
#define ARG_LEN  160
#define EXIT_KILLED 128     /* kernel EXIT_KILLED_BASE (process.h): an exit code
                               >= this means the app was killed or faulted
                               (142 = page fault, i.e. 128 + CPU vector 14). */

static char manifest[4096];
static char argblk[4096];
static char app_var[REG_PATH_MAX + 16];       /* LEPT_APP=<name>, set by main */
static char app_dir_var[REG_PATH_MAX + 16];   /* LEPT_APP_DIR=<mount> */
static char post_var[1024 + 16];              /* LEPTOS_GL_POST=<chain>, for a game */

static const char *find_sub(const char *hay, const char *needle)
{
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (p[i] && needle[i] && p[i] == needle[i])
            i++;
        if (!needle[i])
            return p;
    }
    return 0;
}

static void skip_ws(const char **pp)
{
    const char *p = *pp;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
        p++;
    *pp = p;
}

/* A "key": "value" string field. Returns its length, or -1. */
static int get_field(const char *buf, const char *key, char *out, size_t cap)
{
    char pat[40];
    rat_snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = find_sub(buf, pat);
    if (!p)
        return -1;
    p += strlen(pat);
    skip_ws(&p);
    if (*p++ != ':')
        return -1;
    skip_ws(&p);
    if (*p++ != '"')
        return -1;
    size_t i = 0;
    while (*p && *p != '"' && i < cap - 1)
        out[i++] = *p++;
    out[i] = '\0';
    return (int)i;
}

/* A "key": true field (anything else, or no such key, is false). */
static int get_bool(const char *buf, const char *key)
{
    char pat[40];
    rat_snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = find_sub(buf, pat);
    if (!p)
        return 0;
    p += strlen(pat);
    skip_ws(&p);
    if (*p++ != ':')
        return 0;
    skip_ws(&p);
    return p[0] == 't' && p[1] == 'r' && p[2] == 'u' && p[3] == 'e';
}

/* A "key": ["a", "b", ...] array of strings. Returns the count. */
static int get_array(const char *buf, const char *key, char out[ARGS_MAX][ARG_LEN])
{
    char pat[40];
    rat_snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = find_sub(buf, pat);
    if (!p)
        return 0;
    p += strlen(pat);
    skip_ws(&p);
    if (*p++ != ':')
        return 0;
    skip_ws(&p);
    if (*p++ != '[')
        return 0;
    int n = 0;
    while (n < ARGS_MAX) {
        while (*p && *p != '"' && *p != ']')
            p++;
        if (*p != '"')
            break;                      /* ']' or end */
        p++;
        int i = 0;
        while (*p && *p != '"' && i < ARG_LEN - 1)
            out[n][i++] = *p++;
        out[n][i] = '\0';
        if (*p == '"')
            p++;
        n++;
    }
    return n;
}

static const char *find_char(const char *s, char c)
{
    for (; *s; s++)
        if (*s == c)
            return s;
    return 0;
}

/* Copy `in` into `out`, replacing each ${pack} with `mount`, ${home} with
   `home`, and ${<var>} with `val` (if `var` is given). Unknown ${...} tokens
   are left as they are. */
static void resolve(const char *in, const char *mount, const char *home,
                    const char *var, const char *val, char *out, size_t cap)
{
    size_t o = 0;
    const char *p = in;
    while (*p && o < cap - 1) {
        if (p[0] == '$' && p[1] == '{') {
            const char *e = find_char(p + 2, '}');
            if (e) {
                char nm[32];
                size_t nl = (size_t)(e - (p + 2));
                if (nl < sizeof(nm)) {
                    memcpy(nm, p + 2, nl);
                    nm[nl] = '\0';
                    const char *rep = 0;
                    if (!strcmp(nm, "pack")) rep = mount;
                    else if (!strcmp(nm, "home")) rep = home;
                    else if (var && !strcmp(nm, var)) rep = val;
                    if (rep) {
                        while (*rep && o < cap - 1)
                            out[o++] = *rep++;
                        p = e + 1;
                        continue;
                    }
                }
            }
        }
        out[o++] = *p++;
    }
    out[o] = '\0';
}

static int64_t read_manifest(const char *mount)
{
    char path[REG_PATH_MAX + 16];
    rat_snprintf(path, sizeof(path), "%s/manifest.json", mount);
    struct fs_stat st;
    int64_t h = -1;
    for (int t = 0; t < 300 && h < 0; t++) {
        h = fs_open(path, FS_READ_ACCESS, 0, &st);
        if (h < 0)
            sys_sleep(10);
    }
    if (h < 0)
        return h;
    uint64_t n = 0;
    while (n < st.size && n < sizeof(manifest) - 1) {
        int64_t r = fs_read((uint32_t)h, n, manifest + n, (sizeof(manifest) - 1) - (size_t)n);
        if (r <= 0)
            break;
        n += (uint64_t)r;
    }
    fs_close((uint32_t)h);
    manifest[n] = '\0';
    return (int64_t)n;
}

/* The app's argument block followed by its environment: ours, with LANG
   set to the user's language if they chose one (else LANG as we have
   it). Returns the block's length and sets *envc. */
static char exe_var[300];               /* RAT_EXE=<program>: for ld.so ($ORIGIN) */

static size_t with_env(const char *args, size_t len, char *out, size_t cap, uint64_t *envc)
{
    size_t o = len < cap ? len : cap;
    memcpy(out, args, o);
    *envc = 0;
    char lang[LANG_CODE_MAX], var[LANG_CODE_MAX + 16] = "";
    if (user_lang(rat_getenv("LOCALAPPDATA"), rat_getenv("LANG"), lang, sizeof lang))
        rat_snprintf(var, sizeof var, "LANG=%s.UTF-8", lang);
    char **envp = rat_environ();
    for (int i = 0; envp && envp[i] && *envc < RAT_ENVC_MAX - 1; i++) {
        const char *v = envp[i];
        if ((!memcmp(v, "RAT_", 4) && memcmp(v, "RAT_CWD=", 8)) || (var[0] && !memcmp(v, "LANG=", 5)))
            continue;                   /* startup vars but the directory we are in; LANG comes below */
        if (app_var[0] && (!memcmp(v, "LEPT_APP=", 9) || !memcmp(v, "LEPT_APP_DIR=", 13)))
            continue;                   /* the app's own come below */
        size_t t = strlen(v) + 1;
        if (o + t > cap)
            break;
        memcpy(out + o, v, t);
        o += t;
        (*envc)++;
    }
    const char *mine[5] = { var, app_var, app_dir_var, exe_var, post_var };
    for (int k = 0; k < 5; k++) {
        size_t t = strlen(mine[k]) + 1;
        if (mine[k][0] && o + t <= cap && *envc < RAT_ENVC_MAX - 1) {
            memcpy(out + o, mine[k], t);
            o += t;
            (*envc)++;
        }
    }
    return o;
}

/* The program file the kernel keeps for the app (RAT_PROC_GETPATH, the
   firewall's per-program rules): prog, or for a lua-app (lua --pack
   MOUNT SCRIPT ...) its script. 0 if it does not fit. */
static uint64_t app_file(const char *prog, const char *args, size_t len, uint64_t argc)
{
    const char *file = prog;
    if (!strcmp(prog, LUA_RUNTIME) && argc >= 4) {
        const char *a[4];
        size_t at = 0;
        for (int i = 0; i < 4 && at < len; i++) {
            a[i] = args + at;
            at += strlen(a[i]) + 1;
        }
        if (at <= len && !strcmp(a[1], "--pack"))
            file = a[3];
    }
    return strlen(file) < RAT_PROC_PATH_MAX ? (uint64_t)file : 0;
}

static int64_t spawn_app(const char *prog, const char *args, size_t len, uint64_t argc)
{
    static char block[RAT_ARGS_MAX];
    uint64_t envc;
    rat_snprintf(exe_var, sizeof exe_var, "RAT_EXE=%s", prog);   /* (prog is absolute) */
    len = with_env(args, len, block, sizeof block, &envc);
    args = block;
    struct fs_stat st;
    int64_t h = fs_open(prog, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return h;
    if (!(st.mode & 0111) || st.type != FS_TYPE_FILE) {
        fs_close((uint32_t)h);
        return RAT_EACCES;
    }
    uint64_t size = (st.size + 4095) & ~4095ull;
    if (!size)
        size = 4096;
    int64_t image = sys_mmap(0, size);
    if (image < 0) {
        fs_close((uint32_t)h);
        return image;
    }
    int64_t err = 0;
    uint64_t done = 0;
    while (done < st.size) {
        int64_t r = fs_read((uint32_t)h, done, (char *)image + done, st.size - done);
        if (r <= 0) { err = r < 0 ? r : RAT_EIO; break; }
        done += (uint64_t)r;
    }
    fs_close((uint32_t)h);

    int64_t pid = err;
    if (!err) {
        const char *base = prog;
        for (const char *p = prog; *p; p++)
            if (*p == '/')
                base = p + 1;
        char name[16];
        rat_snprintf(name, sizeof(name), "%s", base);
        struct rat_spawn s = {
            .image = (uint64_t)image, .image_size = st.size, .name = (uint64_t)name,
            .args = (uint64_t)args, .args_size = len, .argc = argc, .envc = envc,
            .path = app_file(prog, args, len, argc),
        };
        pid = sys_spawn_full(&s);     /* inherits our uid/gid: the app runs as us */
    }
    sys_munmap((uint64_t)image, size);
    return pid;
}

/* Append `s` (with its NUL) to an argv block, counting it as one argument.
   Returns 0 if it would not fit. */
static int pack_str(char *blk, size_t *len, uint64_t *n, size_t cap, const char *s)
{
    size_t t = strlen(s) + 1;
    if (*len + t > cap)
        return 0;
    memcpy(blk + *len, s, t);
    *len += t;
    (*n)++;
    return 1;
}

/* Create one directory, treating "it already exists" as success. */
static void mkdir_one(const char *path)
{
    if (fs_mkdir(path, 0755) >= 0)
        return;
    struct fs_stat st;
    (void)fs_stat(path, &st);           /* best-effort: ignore the result */
}

/* mkdir -p: create every missing component of an absolute path. */
static void mkdir_p(const char *path)
{
    char tmp[FS_PATH_MAX];
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(tmp))
        return;
    memcpy(tmp, path, n + 1);
    for (char *p = tmp + 1; *p; p++) {  /* skip the leading '/' */
        if (*p == '/') {
            *p = '\0';
            mkdir_one(tmp);
            *p = '/';
        }
    }
    mkdir_one(tmp);
}

/* Record a crashed app at <LOCALAPPDATA>/applauncher/<appname>/crash_<ts>.log.
   Strictly best-effort: any failure is swallowed so it never disturbs the app
   or this monitor. Called only when the app died abnormally (code>=EXIT_KILLED). */
static void write_crash_log(const char *appname, const char *prog, int code)
{
    /* Per-user config dir: $LOCALAPPDATA, else ~/.config, else /home/.config. */
    char base[FS_PATH_MAX];
    const char *la = rat_getenv("LOCALAPPDATA");
    if (la && la[0]) {
        rat_snprintf(base, sizeof(base), "%s", la);
    } else {
        char home[REG_PATH_MAX] = "";
        if (!user_home(home, sizeof(home)) || !home[0])
            rat_snprintf(home, sizeof(home), "%s", "/home");
        rat_snprintf(base, sizeof(base), "%s/.config", home);
    }

    char dir[FS_PATH_MAX];
    rat_snprintf(dir, sizeof(dir), "%s/applauncher/%s", base, appname);
    mkdir_p(dir);

    /* Timestamp from the RTC driver, or an uptime stamp if it is unavailable. */
    char ts[32];
    struct rtc_time t;
    int64_t rtc = sys_lookup("rtc");
    if (rtc >= 0 && sys_call((uint64_t)rtc, "t", 1, &t, sizeof(t)) == (int64_t)sizeof(t))
        rat_snprintf(ts, sizeof(ts), "%04u%02u%02u_%02u%02u%02u",
                     t.year, t.month, t.day, t.hour, t.minute, t.second);
    else
        rat_snprintf(ts, sizeof(ts), "boot_%lu", (unsigned long)sys_clock());

    char path[FS_PATH_MAX];
    rat_snprintf(path, sizeof(path), "%s/crash_%s.log", dir, ts);

    /* Decode the reason. 128 + vector; vector 14 is a page fault. */
    int vec = code - EXIT_KILLED;
    char reason[48];
    if (vec == 14)
        rat_snprintf(reason, sizeof(reason), "page fault (CPU exception 14)");
    else if (vec >= 0 && vec < 32)
        rat_snprintf(reason, sizeof(reason), "CPU exception %d", vec);
    else
        rat_snprintf(reason, sizeof(reason), "killed");

    char body[1024];
    rat_snprintf(body, sizeof(body),
        "LeptOS application crash\n"
        "app:       %s\n"
        "program:   %s\n"
        "exit code: %d\n"
        "reason:    %s\n"
        "time:      %s\n"
        "\n"
        "The faulting register dump was printed to the kernel journal when the\n"
        "crash happened; this file records that the crash occurred.\n",
        appname, prog, code, reason, ts);

    struct fs_stat st;
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, &st);
    if (h < 0)
        return;
    fs_write((uint32_t)h, 0, body, strlen(body));
    fs_close((uint32_t)h);
}

/* ---- Time played ------------------------------------------------------ */

/* The time now in Unix seconds (rtc's epoch plus the time since boot), or
   0 if the clock driver is not there. */
static int64_t unix_now(void)
{
    int64_t rtc = sys_lookup("rtc"), epoch = 0;
    char op = RTC_EPOCH;
    if (rtc < 0 || sys_call((uint64_t)rtc, &op, 1, &epoch, sizeof epoch) != (int64_t)sizeof epoch)
        return 0;
    return (epoch + sys_clock()) / 1000000000ll;
}

/* ~/.local/share/games/<name>/<file>, its folder made. 0 if no home. */
static int games_path(const char *name, const char *file, char *out, size_t size)
{
    char home[REG_PATH_MAX] = "";
    if (!user_home(home, sizeof home) || !home[0])
        return 0;
    size_t hl = strlen(home);
    if (hl > 0 && home[hl - 1] == '/')
        home[hl - 1] = '\0';                   /* root's is "/" */
    char dir[FS_PATH_MAX];
    rat_snprintf(dir, sizeof dir, "%s/.local/share/games/%s", home, name);
    mkdir_p(dir);
    rat_snprintf(out, size, "%s/%s", dir, file);
    return 1;
}

static void write_line(const char *path, const char *line, int append)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0644, &st);
    if (h < 0)
        return;
    if (append)
        fs_append((uint32_t)h, line, strlen(line));
    else {
        fs_truncate((uint32_t)h);
        fs_write((uint32_t)h, 0, line, strlen(line));
    }
    fs_close((uint32_t)h);
}

/* The first line of a file into out ("" if there is none). 1 if the file
   is there. */
static int first_line(const char *path, char *out, size_t size)
{
    struct fs_stat st;
    out[0] = '\0';
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    int64_t r = fs_read((uint32_t)h, 0, out, size - 1);
    fs_close((uint32_t)h);
    out[r > 0 ? r : 0] = '\0';
    for (char *c = out; *c; c++)
        if (*c == '\r' || *c == '\n') {
            *c = '\0';
            break;
        }
    return 1;
}

/* LEPTOS_GL_POST for game `name`, as libgame's lgame_post finds it: the
   game's own chain, else the default; nothing if neither file is there,
   or if our environment already has a LEPTOS_GL_POST (it wins). */
static void game_post(const char *name)
{
    char home[REG_PATH_MAX] = "", path[FS_PATH_MAX], chain[1024];
    if (rat_getenv("LEPTOS_GL_POST") || !user_home(home, sizeof home) || !home[0])
        return;
    size_t hl = strlen(home);
    if (hl > 0 && home[hl - 1] == '/')
        home[hl - 1] = '\0';                   /* root's is "/" */
    rat_snprintf(path, sizeof path, "%s/.local/share/games/%s/post", home, name);
    int found = first_line(path, chain, sizeof chain);
    if (!found) {
        rat_snprintf(path, sizeof path, "%s/.config/games/post", home);
        found = first_line(path, chain, sizeof chain);
    }
    if (found && chain[0])
        rat_snprintf(post_var, sizeof post_var, "LEPTOS_GL_POST=%s", chain);
}

/* Wait for a game to end, keeping its "running" file meanwhile and adding
   the session to its "sessions" when it is over. Best-effort: a failure
   only loses the record. Returns the game's exit code. */
static int64_t play(const char *name, int64_t pid)
{
    char running[FS_PATH_MAX], sessions[FS_PATH_MAX], line[64];
    int64_t start = unix_now();
    int ok = start > 0 && games_path(name, "running", running, sizeof running) &&
             games_path(name, "sessions", sessions, sizeof sessions);
    if (ok) {
        rat_snprintf(line, sizeof line, "%ld %ld\n", (long)start, (long)pid);
        write_line(running, line, 0);
    }
    int64_t code = sys_wait((uint64_t)pid);
    if (ok) {
        int64_t end = unix_now();
        rat_snprintf(line, sizeof line, "%ld %ld\n", (long)start, (long)(end >= start ? end : start));
        write_line(sessions, line, 1);
        fs_delete(running);
    }
    return code;
}

int main(uint64_t arg0, uint64_t arg1)
{
    uint64_t argc = arg0;
    char **argv = (char **)arg1;

    /* Detached monitor mode (spawned by the normal path below):
         applaunch --monitor|--monitor-game <appname> <prog> [app args...]
       Spawn the real app, wait for it, and log it if it crashed; a game's
       time is recorded too. This process is the app's parent, so it can
       sys_wait even after the launcher exited. */
    if (argc >= 4 && (!strcmp(argv[1], "--monitor") || !strcmp(argv[1], "--monitor-game"))) {
        int game = !strcmp(argv[1], "--monitor-game");
        const char *appname = argv[2];
        const char *prog = argv[3];
        size_t len = 0;
        uint64_t n = 0;
        for (int a = 3; a < (int)argc; a++)     /* argv[3] becomes the app's argv[0] */
            if (!pack_str(argblk, &len, &n, sizeof(argblk), argv[a]))
                break;
        int64_t pid = spawn_app(prog, argblk, len, n);
        if (pid < 0)
            return 1;
        int64_t code = game ? play(appname, pid) : sys_wait((uint64_t)pid);
        if (code >= EXIT_KILLED)
            write_crash_log(appname, prog, (int)code);
        return 0;
    }

    int i = 1, nflag = 0, wflag = 0;
    while (i < (int)argc && argv[i][0] == '-' && argv[i][1]) {
        if (!strcmp(argv[i], "-n")) nflag = 1;
        else if (!strcmp(argv[i], "-w")) wflag = 1;
        else break;
        i++;
    }
    if (i >= (int)argc) {
        print("usage: applaunch [-n] [-w] <app> [args...]\n");
        return 1;
    }
    const char *name = argv[i++];

    int64_t regd = -1;
    for (int t = 0; t < 300 && regd < 0; t++) {
        regd = sys_lookup("regd");
        if (regd < 0)
            sys_sleep(10);
    }
    if (regd < 0) {
        print("applaunch: the registry (regd) is not running\n");
        return 1;
    }

    struct reg_request rq;
    struct reg_reply rp;
    memset(&rq, 0, sizeof(rq));
    rq.op = REG_LOOKUP;
    rat_snprintf(rq.name, sizeof(rq.name), "%s", name);
    if (sys_call((uint64_t)regd, &rq, sizeof(rq), &rp, sizeof(rp)) < 0 || rp.status < 0) {
        rat_printf("applaunch: '%s' is not installed\n", name);
        return 1;
    }

    if (read_manifest(rp.entry.mount) < 0) {
        rat_printf("applaunch: cannot read the manifest of '%s'\n", name);
        return 1;
    }
    /* Its "needs": the libraries library packs put in /lib (lib/needs.h).
       Missing, ld.so would stop it anyway; this says which, and why. */
    static struct need needs[NEEDS_MAX];
    char have[NEED_VERSION_MAX * 2];
    int why, unmet = needs_first_unmet(manifest, needs, &why, have, sizeof have);
    if (unmet == -2) {
        rat_printf("applaunch: the manifest of '%s' has a bad \"needs\"\n", name);
        return 1;
    }
    if (unmet >= 0) {
        if (why == NEED_MISSING)
            rat_printf("applaunch: '%s' needs /lib/%s, which is not installed: install its library pack\n",
                       name, needs[unmet].lib);
        else
            rat_printf("applaunch: '%s' needs /lib/%s %s or later, not %s: update its library pack\n",
                       name, needs[unmet].lib, needs[unmet].min, have[0] ? have : "one of no known release");
        return 1;
    }
    int game = get_bool(manifest, "game");
    rat_snprintf(app_var, sizeof app_var, "LEPT_APP=%s", name);
    rat_snprintf(app_dir_var, sizeof app_dir_var, "LEPT_APP_DIR=%s", rp.entry.mount);
    if (game)
        game_post(name);

    /* What to run, and the arguments that come before the manifest's own. */
    char prog[REG_PATH_MAX + ARG_LEN];
    static char prefix[8][REG_PATH_MAX + ARG_LEN];
    int npre = 0;
    if (!strcmp(rp.entry.type, "native-app")) {
        char exec[ARG_LEN];
        if (get_field(manifest, "exec", exec, sizeof(exec)) <= 0) {
            print("applaunch: the manifest has no exec\n");
            return 1;
        }
        if (get_bool(manifest, "terminal")) {
            /* A text-mode program (Links, say): run it in a new Terminal
               window titled for the app, as for a terminal lua-app. */
            char title[64];
            if (get_field(manifest, "title", title, sizeof(title)) <= 0)
                rat_snprintf(title, sizeof(title), "%s", name);
            rat_snprintf(prog, sizeof(prog), "%s", TERMINAL);
            rat_snprintf(prefix[npre++], sizeof(prefix[0]), "-T");
            rat_snprintf(prefix[npre++], sizeof(prefix[0]), "%s", title);
            rat_snprintf(prefix[npre++], sizeof(prefix[0]), "%s/%s", rp.entry.mount, exec);
        } else {
            rat_snprintf(prog, sizeof(prog), "%s/%s", rp.entry.mount, exec);
        }
    } else if (!strcmp(rp.entry.type, "lua-app")) {
        char script[ARG_LEN];
        if (get_field(manifest, "script", script, sizeof(script)) <= 0) {
            print("applaunch: the manifest has no entry script\n");
            return 1;
        }
        if (get_bool(manifest, "terminal")) {
            /* A terminal app (it reads keys and writes ANSI): we have no
               terminal to give it, so open one -- a Terminal window, titled
               for the app, running the Lua command below. */
            char title[64];
            if (get_field(manifest, "title", title, sizeof(title)) <= 0)
                rat_snprintf(title, sizeof(title), "%s", name);
            rat_snprintf(prog, sizeof(prog), "%s", TERMINAL);
            rat_snprintf(prefix[npre++], sizeof(prefix[0]), "-T");
            rat_snprintf(prefix[npre++], sizeof(prefix[0]), "%s", title);
            rat_snprintf(prefix[npre++], sizeof(prefix[0]), "%s", LUA_RUNTIME);
        } else {
            rat_snprintf(prog, sizeof(prog), "%s", LUA_RUNTIME);
        }
        rat_snprintf(prefix[npre++], sizeof(prefix[0]), "--pack");
        rat_snprintf(prefix[npre++], sizeof(prefix[0]), "%s", rp.entry.mount);
        rat_snprintf(prefix[npre++], sizeof(prefix[0]), "%s/%s", rp.entry.mount, script);
    } else if (!strcmp(rp.entry.type, "library")) {
        rat_printf("applaunch: '%s' is a library pack: nothing to run (its libraries are in /lib)\n", name);
        return 1;
    } else if (!strcmp(rp.entry.type, "native-daemon") || !strcmp(rp.entry.type, "lua-daemon")) {
        rat_printf("applaunch: '%s' is a daemon: the daemon manager runs it "
                   "(daemon start %s; docs/daemons.md)\n", name, name);
        return 1;
    } else {
        rat_printf("applaunch: don't know how to run type '%s' yet\n", rp.entry.type);
        return 1;
    }

    char home[REG_PATH_MAX] = "";
    user_home(home, sizeof(home));

    /* Optional: bind a variable to the first of pick_paths that exists. Doom
       uses this to prefer a user-supplied WAD over the bundled shareware. */
    char pickvar[32] = "", pickval[REG_PATH_MAX + ARG_LEN] = "";
    if (get_field(manifest, "pick_var", pickvar, sizeof(pickvar)) > 0) {
        static char cands[ARGS_MAX][ARG_LEN];
        int nc = get_array(manifest, "pick_paths", cands);
        for (int c = 0; c < nc; c++) {
            char cand[REG_PATH_MAX + ARG_LEN];
            resolve(cands[c], rp.entry.mount, home, 0, 0, cand, sizeof(cand));
            struct fs_stat s2;
            if (fs_stat(cand, &s2) >= 0) {
                rat_snprintf(pickval, sizeof(pickval), "%s", cand);
                break;
            }
        }
    }

    static char margs[2 * ARGS_MAX][ARG_LEN];
    int na = get_array(manifest, "args", margs);
    if (i >= (int)argc)                 /* no extra args: add the defaults */
        na += get_array(manifest, "default_args", margs + na);

    /* Build the argument block: argv[0] = the program, then the type's
       prefix (lua-app: --pack <mount> <script>), then the manifest's args
       and default_args (with ${pack} resolved), then any extra args given
       to us. */
    size_t len = 0;
    uint64_t n = 0;
    size_t t = strlen(prog) + 1;
    memcpy(argblk + len, prog, t); len += t; n++;
    for (int a = 0; a < npre; a++)
        pack_str(argblk, &len, &n, sizeof(argblk), prefix[a]);
    for (int a = 0; a < na; a++) {
        char resolved[ARG_LEN + REG_PATH_MAX];
        resolve(margs[a], rp.entry.mount, home, pickvar[0] ? pickvar : 0, pickval,
                resolved, sizeof(resolved));
        t = strlen(resolved) + 1;
        if (len + t > sizeof(argblk)) break;
        memcpy(argblk + len, resolved, t); len += t; n++;
    }
    for (; i < (int)argc; i++) {
        t = strlen(argv[i]) + 1;
        if (len + t > sizeof(argblk)) break;
        memcpy(argblk + len, argv[i], t); len += t; n++;
    }

    if (nflag) {
        char line[sizeof(argblk) + 32];
        rat_snprintf(line, sizeof(line), "applaunch: would run:");
        size_t o = strlen(line);
        const char *p = argblk;
        for (uint64_t k = 0; k < n && o < sizeof(line) - 1; k++) {
            rat_snprintf(line + o, sizeof(line) - o, " %s", p);
            o += strlen(line + o);
            p += strlen(p) + 1;
        }
        rat_printf("%s\n", line);
        return 0;
    }

    if (wflag) {
        /* Foreground: run the app directly, wait, log a crash, return its code. */
        int64_t pid = spawn_app(prog, argblk, len, n);
        if (pid < 0) {
            rat_printf("applaunch: cannot run '%s' (%ld)\n", name, pid);
            return 1;
        }
        int64_t code = game ? play(name, pid) : sys_wait((uint64_t)pid);
        if (code >= EXIT_KILLED)
            write_crash_log(name, prog, (int)code);
        rat_printf("applaunch: %s exited with code %ld\n", name, code);
        return (int)code;
    }

    /* Default: spawn a detached monitor so this process stays short-lived (its
       callers wait on it). The monitor waits on the app and logs any crash.
       Monitor argv = "applaunch" "--monitor" <name> <app argv...>. */
    static char monblk[sizeof(argblk)];
    size_t mlen = 0;
    uint64_t mn = 0;
    if (pack_str(monblk, &mlen, &mn, sizeof(monblk), "/bin/applaunch") &&
        pack_str(monblk, &mlen, &mn, sizeof(monblk), game ? "--monitor-game" : "--monitor") &&
        pack_str(monblk, &mlen, &mn, sizeof(monblk), name) &&
        mlen + len <= sizeof(monblk)) {
        memcpy(monblk + mlen, argblk, len);
        mlen += len;
        mn += n;
        int64_t pid = spawn_app("/bin/applaunch", monblk, mlen, mn);
        if (pid >= 0) {
            rat_printf("applaunch: started %s (pid %ld)\n", name, pid);
            return 0;
        }
    }

    /* Fallback (monitor could not be spawned): run the app directly, unmonitored,
       rather than fail the launch. */
    int64_t pid = spawn_app(prog, argblk, len, n);
    if (pid < 0) {
        rat_printf("applaunch: cannot run '%s' (%ld)\n", name, pid);
        return 1;
    }
    rat_printf("applaunch: started %s (pid %ld)\n", name, pid);
    return 0;
}
