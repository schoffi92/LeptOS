/*
 * siminit: pid 1 of the simulated machine, what init is on LeptOS.
 *
 *   simkernel siminit [options] program [args...]
 *   simkernel siminit [options] --lapp app.lapp [--driver program]
 *   simkernel siminit [options] --app folder [--driver program]
 *
 * Starts LeptOS's services, each once the one before has registered its
 * name:
 *
 *   simfs ×3    the file system: the sim root (a folder on the PC) as "fs",
 *               and its dev/ and proc/ as "devfs" and "procfs"
 *   mountd      LeptOS's mount table (/ -> fs, /dev, /proc), unchanged
 *   simscreen   the PC window (the monitor, keyboard and mouse)
 *   inputd      LeptOS's input service, fed by simscreen
 *   display     LeptOS's display server, on the "sim" backend
 *   clipd       LeptOS's clipboard (simscreen keeps it and the PC's in step)
 *   ptyd        LeptOS's pseudo-terminals, for its Terminal
 *   audiod      LeptOS's sound mixer
 *   simsound    its sound card: the PC's speakers
 *   notifyd     LeptOS's notifications (an achievement's toast), as the
 *               user, as a session's is
 *
 * then the program, or a Lua app (the manifest's "type": "lua-app"):
 *
 *   --lapp F    a pack, as `make lapp` makes it: copied into the root
 *               (/var/lib/sim), served by LeptOS's packfs
 *   --app D     an app's folder as it is (manifest.json and the files its
 *               "files" list names), served by another simfs: edit a
 *               script and run again, no pack needed
 *
 * mounted at /apps/<name> and run as applaunch runs one:
 *   /bin/lua --pack /apps/<name> /apps/<name>/<entry script> <entry args>
 * or, for a terminal app ("terminal": true), in a Terminal window:
 *   /bin/terminal -T <title> /bin/lua --pack ...
 *
 * It runs as user UID (--as; 1000, jack, for an app; root for a program),
 * with the session a LeptOS login gives (HOME, USER, LANG, ...), in the
 * user's home. Its exit code is the simulation's; closing the window ends
 * it too (power off). With --driver, `program <app pid> <mount>` also runs,
 * as root (tests: it may feed keys and take screenshots), and its exit
 * code is the simulation's; the app is stopped when it ends.
 *
 * Options:
 *   --root DIR      the sim root (default: ../root beside siminit's folder)
 *   --as UID        the user
 *   --lang CODE     LANG=<code>.UTF-8 (default: the user's choice in
 *                   ~/.config, as at login; else C)
 *   --screen WxH, --scale N   for simscreen
 *   --mount F       also mount the pack (or app folder) F at /apps/<name>,
 *                   without running it (repeatable): a program run with
 *                   it, such as `lua /apps/edit/share/edit/edit.lua --test`
 *   --cmodules D    the apps' Lua modules in C, built for this PC (simcc),
 *                   are in the folder D: LEPTOS_SIM_CMODULES, for lua
 *                   (src/sim/lua/simdl.c)
 *
 * The simulator's programs come from siminit's own folder
 * ($LEPTOS_SIM_BINDIR): the services, lua and `program`, by name or path.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "fs.h"
#include "rat.h"
#include "simport.h"
#include "userdir.h"

static char bindir[4096], root[4096];

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = n > 0 ? malloc((size_t)n + 1) : NULL;
    if (buf && fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        buf = NULL;
    }
    if (buf)
        buf[n] = '\0';
    fclose(f);
    *size = (size_t)n;
    return buf;
}

/* ---- the user and the session ------------------------------------------ */

static struct {
    uint32_t uid, gid;
    char name[32], home[128], shell[64];
} user = { 0, 0, "root", "/", "/bin/sh" };

/* The user's line in the root's etc/passwd. */
static int find_user(uint32_t uid)
{
    char path[4200];
    snprintf(path, sizeof path, "%s/etc/passwd", root);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char line[512];
    int found = -1;
    while (found < 0 && fgets(line, sizeof line, f)) {
        char *field[7] = { 0 };
        int n = 0;
        for (char *p = line, *s; n < 7 && (s = strsep(&p, ":\n")); )
            field[n++] = s;
        if (n < 7 || (uint32_t)strtoul(field[2], NULL, 10) != uid)
            continue;
        user.uid = uid;
        user.gid = (uint32_t)strtoul(field[3], NULL, 10);
        snprintf(user.name, sizeof user.name, "%s", field[0]);
        snprintf(user.home, sizeof user.home, "%s", field[5]);
        snprintf(user.shell, sizeof user.shell, "%s", field[6]);
        found = 0;
    }
    fclose(f);
    return found;
}

#define ENV_MAX 24
static char env_text[ENV_MAX][1100];    /* --cmodules: a path of the PC's */
static int envc;

static void put_env(const char *fmt, const char *value)
{
    if (envc < ENV_MAX)
        snprintf(env_text[envc++], sizeof env_text[0], fmt, value);
}

/* A LeptOS login's environment (greeter.c), in the home. */
static void session(const char *lang)
{
    put_env("HOME=%s", user.home);
    put_env("USERPROFILE=%s", user.home);
    put_env("USER=%s", user.name);
    put_env("LOGNAME=%s", user.name);
    put_env("SHELL=%s", user.shell);
    put_env("PATH=%s", "/bin");
    put_env("LOCALAPPDATA=%s/.config", user.home);
    put_env("USERTEMP=%s/.tmp", user.home);
    put_env("TMPDIR=%s/.tmp", user.home);
    put_env("TEMP=%s/.tmp", user.home);
    put_env("TMP=%s/.tmp", user.home);
    put_env("GLOBALTMP=%s", "/tmp");
    put_env("GLOBALTEMP=%s", "/tmp");
    put_env("HOSTNAME=%s", "leptos");
    put_env("TERM=%s", "leptos");
    put_env("TZ=%s", "UTC0");
    put_env("RAT_CWD=%s", user.home);
    char appdata[300], code[LANG_CODE_MAX];
    snprintf(appdata, sizeof appdata, "%s/.config", user.home);
    if (lang && *lang)
        put_env("LANG=%s.UTF-8", lang);
    else if (user_lang(appdata, NULL, code, sizeof code))
        put_env("LANG=%s.UTF-8", code);
    else
        put_env("LANG=%s", "C");
}

/* ---- starting programs ------------------------------------------------- */

/* Start the simulator's program `prog` (a name in bindir, or a PC path)
   with argv, as uid/gid (0: root, no environment); its pid. */
static int64_t start(const char *prog, char **argv, int argc, uint32_t uid, uint32_t gid,
                     int with_env)
{
    char path[4200];
    if (strchr(prog, '/'))
        snprintf(path, sizeof path, "%s", prog);
    else
        snprintf(path, sizeof path, "%s/%s", bindir, prog);
    size_t size;
    uint8_t *image = read_file(path, &size);
    if (!image) {
        fprintf(stderr, "siminit: cannot read %s\n", path);
        return -1;
    }
    int nenv = with_env ? envc : 0;
    char block[RAT_ARGS_MAX];
    size_t at = 0;
    for (int i = 0; i < argc + nenv; i++) {
        const char *s = i < argc ? argv[i] : env_text[i - argc];
        size_t n = strlen(s) + 1;
        if (at + n > sizeof block) {
            free(image);
            fprintf(stderr, "siminit: the command line is too long\n");
            return -1;
        }
        memcpy(block + at, s, n);
        at += n;
    }
    char name[16];                      /* its last part (no basename(): */
    const char *slash = strrchr(argv[0], '/');  /* MinGW's writes to it) */
    snprintf(name, sizeof name, "%s", slash ? slash + 1 : argv[0]);
    struct rat_spawn s = {
        .image = (uint64_t)(uintptr_t)image, .image_size = size,
        .name = (uint64_t)(uintptr_t)name, .args = (uint64_t)(uintptr_t)block,
        .args_size = at, .argc = (uint64_t)argc, .envc = (uint64_t)nenv,
        .flags = uid ? RAT_SPAWN_AS : 0, .uid = uid, .gid = gid,
    };
    int64_t pid = sys_spawn_full(&s);
    free(image);
    if (pid < 0)
        fprintf(stderr, "siminit: cannot start %s (%lld)\n", path, (long long)pid);
    return pid;
}

/* Start a service (as root) and wait (5 s at most) for its name. */
static int service(const char *program, const char *name, char **args, int nargs)
{
    char *argv[16] = { (char *)program };
    for (int i = 0; i < nargs && i < 14; i++)
        argv[1 + i] = args[i];
    int64_t pid = start(program, argv, 1 + nargs, 0, 0, 0);
    if (pid < 0)
        return -1;
    sys_detach((uint64_t)pid);          /* services run until the end */
    for (int i = 0; i < 500; i++) {
        if (sys_lookup(name) >= 0)
            return 0;
        sys_sleep(10);
    }
    fprintf(stderr, "siminit: %s did not come up\n", program);
    return -1;
}

/* A simfs on the root's folder `sub`. The root's own keeps who owns what
   (the PC cannot) in root.owners, beside it. */
static int filesystem(const char *sub, const char *name)
{
    char dir[4200], owners[4300];
    snprintf(dir, sizeof dir, "%s%s", root, sub);
    snprintf(owners, sizeof owners, "%s.owners", root);
    char *args[4] = { "--owners", owners, dir, (char *)name };
    return *sub ? service("simfs", name, args + 2, 2) : service("simfs", name, args, 4);
}

/* ---- Lua apps ---------------------------------------------------------- */

static int copy_file(const char *from, const char *to)
{
    size_t size;
    uint8_t *data = read_file(from, &size);
    if (!data)
        return -1;
    FILE *f = fopen(to, "wb");
    int ok = f && fwrite(data, 1, size, f) == size;
    if (f && fclose(f) != 0)
        ok = 0;
    free(data);
    return ok ? 0 : -1;
}

static void make_dirs(const char *path)
{
    char p[4200];
    snprintf(p, sizeof p, "%s", path);
    for (char *s = p + 1; *s; s++)
        if (*s == '/') {
            *s = '\0';
            mkdir(p, 0755);
            *s = '/';
        }
    mkdir(p, 0755);
}

/* The app's name: the manifest's "name" (read from the PC). */
static cJSON *read_manifest(const char *path)
{
    size_t size;
    char *text = (char *)read_file(path, &size);
    cJSON *m = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!m)
        fprintf(stderr, "siminit: cannot read the manifest %s\n", path);
    return m;
}

/* Bring the app up at /apps/<name>: a folder (`is_dir`) by simfs, a pack by
   packfs. Fills mount; returns the manifest. */
static cJSON *mount_app(const char *what, int is_dir, char mount[MOUNT_POINT_MAX])
{
    char path[4200];
    cJSON *m;
    if (is_dir) {
        snprintf(path, sizeof path, "%s/manifest.json", what);
        m = read_manifest(path);
    } else {
        /* The manifest is the pack's first entry, stored: find it in the zip. */
        m = NULL;
        size_t size;
        uint8_t *zip = read_file(what, &size);
        if (zip && size > 30 && !memcmp(zip, "PK\3\4", 4)) {
            uint32_t csize = zip[18] | zip[19] << 8 | zip[20] << 16 | (uint32_t)zip[21] << 24;
            uint16_t nlen = (uint16_t)(zip[26] | zip[27] << 8), xlen = (uint16_t)(zip[28] | zip[29] << 8);
            size_t at = 30u + nlen + xlen;
            if (nlen == 13 && !memcmp(zip + 30, "manifest.json", 13) && at + csize <= size) {
                char *text = strndup((char *)zip + at, csize);
                m = text ? cJSON_Parse(text) : NULL;
                free(text);
            }
        }
        free(zip);
        if (!m)
            fprintf(stderr, "siminit: %s is not an app pack (no manifest first)\n", what);
    }
    if (!m)
        return NULL;
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(m, "name");
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(m, "type");
    if (!cJSON_IsString(name) || !name->valuestring[0] || strchr(name->valuestring, '/')) {
        fprintf(stderr, "siminit: the manifest has no name\n");
        cJSON_Delete(m);
        return NULL;
    }
    if (!cJSON_IsString(type) || strcmp(type->valuestring, "lua-app") != 0) {
        fprintf(stderr, "siminit: %s is not a Lua app (\"type\": \"lua-app\"); the simulator "
                "runs only those\n", name->valuestring);
        cJSON_Delete(m);
        return NULL;
    }
    char server[MOUNT_NAME_MAX];
    snprintf(server, sizeof server, "app-%s", name->valuestring);
    snprintf(mount, MOUNT_POINT_MAX, "/apps/%s", name->valuestring);

    int r;
    if (is_dir) {
        char *args[3] = { "--pack", (char *)what, server };    /* served as its pack would be */
        r = service("simfs", server, args, 3);
    } else {
        /* Into the root, where packfs reads it through the fs (as LeptOS's
           packs are in /var/lib/pkg). */
        char dir[4200], copy[4400], inside[300];
        snprintf(dir, sizeof dir, "%s/var/lib/sim", root);
        make_dirs(dir);
        snprintf(copy, sizeof copy, "%s/%s.lapp", dir, name->valuestring);
        snprintf(inside, sizeof inside, "/var/lib/sim/%s.lapp", name->valuestring);
        if (copy_file(what, copy) != 0) {
            fprintf(stderr, "siminit: cannot copy %s into the root\n", what);
            cJSON_Delete(m);
            return NULL;
        }
        char *args[2] = { inside, server };
        r = service("packfs", server, args, 2);
    }
    int64_t mr = r == 0 ? fs_mount(mount, server) : -1;
    if (mr < 0) {
        fprintf(stderr, "siminit: cannot mount the app at %s (%lld)\n", mount, (long long)mr);
        cJSON_Delete(m);
        return NULL;
    }
    return m;
}

/* [/bin/terminal -T <title>] /bin/lua --pack <mount> <mount>/<script>
   <args>, ${pack} in an argument replaced by the mount point (applaunch.c).
   argv strings in `store`. */
static int lua_command(const cJSON *m, const char *mount, char **argv, char store[][300], int max)
{
    const cJSON *entry = cJSON_GetObjectItemCaseSensitive(m, "entry");
    const cJSON *script = cJSON_GetObjectItemCaseSensitive(entry, "script");
    if (!cJSON_IsString(script)) {
        fprintf(stderr, "siminit: the manifest has no entry script\n");
        return -1;
    }
    int n = 0;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "terminal"))) {
        const cJSON *t = cJSON_GetObjectItemCaseSensitive(m, "title");
        if (!cJSON_IsString(t))
            t = cJSON_GetObjectItemCaseSensitive(m, "name");
        snprintf(store[n++], 300, "/bin/terminal");
        snprintf(store[n++], 300, "-T");
        snprintf(store[n++], 300, "%s", cJSON_IsString(t) ? t->valuestring : "Terminal");
    }
    snprintf(store[n++], 300, "/bin/lua");
    snprintf(store[n++], 300, "--pack");
    snprintf(store[n++], 300, "%s", mount);
    snprintf(store[n++], 300, "%s/%s", mount, script->valuestring);
    const cJSON *a;
    cJSON_ArrayForEach(a, cJSON_GetObjectItemCaseSensitive(entry, "args")) {
        if (n >= max || !cJSON_IsString(a))
            break;
        char *out = store[n++];
        size_t o = 0;
        for (const char *s = a->valuestring; *s && o < 299; ) {
            if (!strncmp(s, "${pack}", 7)) {
                o += (size_t)snprintf(out + o, 300 - o, "%s", mount);
                s += 7;
            } else {
                out[o++] = *s++;
            }
        }
        out[o < 299 ? o : 299] = '\0';
    }
    for (int i = 0; i < n; i++)
        argv[i] = store[i];
    return n;
}

int main(int argc, char **argv)
{
    char *screen_args[6];
    int nscreen = 0, i = 1, uid_given = 0;
    uint32_t uid = 0;
    const char *lapp = NULL, *appdir = NULL, *driver = NULL, *lang = NULL, *root_opt = NULL;
    const char *cmodules = NULL;
    const char *mounts[8];
    int nmounts = 0;
    for (; i < argc && argv[i][0] == '-'; i++) {
        const char *o = argv[i];
        int more = i + 1 < argc;
        if ((!strcmp(o, "--screen") || !strcmp(o, "--scale")) && more && nscreen < 4) {
            screen_args[nscreen++] = argv[i];
            screen_args[nscreen++] = argv[++i];
        } else if (!strcmp(o, "--as") && more) {
            uid = (uint32_t)strtoul(argv[++i], NULL, 10);
            uid_given = 1;
        } else if (!strcmp(o, "--root") && more) {
            root_opt = argv[++i];
        } else if (!strcmp(o, "--lapp") && more) {
            lapp = argv[++i];
        } else if (!strcmp(o, "--app") && more) {
            appdir = argv[++i];
        } else if (!strcmp(o, "--mount") && more && nmounts < 8) {
            mounts[nmounts++] = argv[++i];
        } else if (!strcmp(o, "--cmodules") && more) {
            struct stat st;
            cmodules = argv[++i];
            if (stat(cmodules, &st) != 0 || !S_ISDIR(st.st_mode) || strlen(cmodules) > 1000) {
                fprintf(stderr, "siminit: --cmodules %s: not a folder\n", cmodules);
                return 2;
            }
        } else if (!strcmp(o, "--driver") && more) {
            driver = argv[++i];
        } else if (!strcmp(o, "--lang") && more) {
            lang = argv[++i];
        } else if (!strcmp(o, "--")) {
            i++;
            break;
        } else {
            fprintf(stderr, "siminit: unknown option %s\n", o);
            return 2;
        }
    }
    int is_app = lapp || appdir;
    if ((is_app && i < argc) || (!is_app && i >= argc) || (lapp && appdir)) {
        fprintf(stderr, "usage: siminit [options] program [args...]\n"
                        "       siminit [options] --lapp app.lapp | --app folder [--driver program]\n");
        return 2;
    }

    /* Our own folder: simkernel says (we run from memory). */
    const char *dir = getenv("LEPTOS_SIM_BINDIR");
    if (!dir || !*dir) {
        fprintf(stderr, "siminit: LEPTOS_SIM_BINDIR is not set\n");
        return 1;
    }
    snprintf(bindir, sizeof bindir, "%s", dir);
    char guess[4200];
    snprintf(guess, sizeof guess, "%s/../root", bindir);
    if (!realpath(root_opt ? root_opt : guess, root)) {
        fprintf(stderr, "siminit: no sim root at %s (make sim builds one)\n",
                root_opt ? root_opt : guess);
        return 1;
    }

    if (!uid_given && is_app)
        uid = 1000;                     /* an app runs as the user, jack */
    if (uid && find_user(uid) != 0) {
        fprintf(stderr, "siminit: no user %u in the root's etc/passwd\n", uid);
        return 1;
    }

    /* clipd becomes the user it is told (the greeter's part on LeptOS). */
    char owner[2][16];
    snprintf(owner[0], sizeof owner[0], "%u", uid);
    snprintf(owner[1], sizeof owner[1], "%u", uid ? user.gid : 0);
    char *clipd_args[] = { owner[0], owner[1] };

    if (filesystem("", "fs") != 0 || filesystem("/dev", "devfs") != 0 ||
        filesystem("/proc", "procfs") != 0 || service("mountd", "mountd", NULL, 0) != 0 ||
        service("simscreen", "simscreen", screen_args, nscreen) != 0 ||
        service("inputd", "input", NULL, 0) != 0 ||
        service("display", "display", NULL, 0) != 0 ||
        service("clipd", "clip", clipd_args, 2) != 0 || service("ptyd", "pty", NULL, 0) != 0 ||
        service("audiod", "audio", NULL, 0) != 0 || service("simsound", "sound", NULL, 0) != 0)
        return 1;
    session(lang);                      /* reads the user's settings: after the fs */
    if (cmodules)
        put_env("LEPTOS_SIM_CMODULES=%s", cmodules);

    for (int k = 0; k < nmounts; k++) {
        struct stat st;
        char where[MOUNT_POINT_MAX];
        cJSON *m = mount_app(mounts[k], stat(mounts[k], &st) == 0 && S_ISDIR(st.st_mode), where);
        if (!m)
            return 1;
        cJSON_Delete(m);
    }

    /* Notifications: the session's notifyd runs as its user (it serves
       them and root). Not there: toasts are only left out. */
    {
        char *nargv[1] = { "notifyd" };
        int64_t n = start("notifyd", nargv, 1, user.uid, user.gid, 1);
        if (n >= 0) {
            sys_detach((uint64_t)n);
            for (int k = 0; k < 500 && sys_lookup("@notify") < 0; k++)
                sys_sleep(10);
        }
    }

    int64_t app;
    char mount[MOUNT_POINT_MAX] = "";
    if (is_app) {
        cJSON *m = mount_app(lapp ? lapp : appdir, appdir != NULL, mount);
        if (!m)
            return 1;
        static char store[32][300];
        char *largv[33];
        int largc = lua_command(m, mount, largv, store, 32);
        cJSON_Delete(m);
        if (largc < 0)
            return 1;
        app = start(strcmp(largv[0], "/bin/lua") ? "terminal" : "lua", largv, largc,
                    user.uid, user.gid, 1);
    } else {
        app = start(argv[i], argv + i, argc - i, user.uid, user.gid, 1);
    }
    if (app < 0)
        return 1;

    if (driver) {
        char pid[24];
        snprintf(pid, sizeof pid, "%lld", (long long)app);
        char *dargv[3] = { (char *)driver, pid, mount };
        int64_t d = start(driver, dargv, 3, 0, 0, 1);
        int64_t code = d < 0 ? 1 : sys_wait((uint64_t)d);
        sys_kill((uint64_t)app);
        sys_wait((uint64_t)app);
        return code < 0 ? 1 : (int)code;
    }
    int64_t code = sys_wait((uint64_t)app);
    return code < 0 ? 1 : (int)code;
}
