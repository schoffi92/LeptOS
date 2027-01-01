/*
 * lua - the Lua interpreter: an interactive prompt, or a script.
 *
 *   lua                  the prompt: type Lua, see results (Ctrl-D leaves)
 *   lua script.lua a b   run a script; its arguments are in `arg` and `...`
 *   lua -e "print(1)"    run a line of Lua
 *   lua -v               the version
 *   lua --pack <mount> script.lua a b
 *                        run a lua-app pack's script (applaunch does this):
 *                        first check the Lua version and modules the pack's
 *                        manifest asks for, and warn if this system differs;
 *                        `require` then finds the pack's own modules (in
 *                        src/ and the pack's top, or the manifest's
 *                        "lua": { "path": [...] }) before the system's
 *   lua -m [name] [pack folder]
 *                        the modules require can load (sys.modules), or
 *                        one module's version and fields, with its _DOC
 *                        lines; with a pack's folder, its modules too
 *   lua --test <folder> [file.lua ...]
 *                        run a pack's unit tests: every .lua file in tests/ (or the
 *                        files named), each in a fresh Lua with the pack's
 *                        modules on the path, through require "test";
 *                        exit status 0 if every case passed
 *
 * This is Lua's own stand-alone interpreter, third_party/lua/lua.c, built
 * unmodified: this file only sets three things before including it.
 *
 *   - A 256 KiB stack instead of the kernel's 16 KiB (posix_stack_size):
 *     Lua's C code recurses deeply (luatest measured 114 KiB).
 *   - Whether stdin is a terminal comes from isatty(0). Without this, lua.c
 *     on a system it does not know assumes "always a terminal", and would
 *     show prompts even when stdin is a file.
 *   - Our own modules. There is no dlopen, so a C module must be linked
 *     in; lua.c opens the libraries through luai_openlibs, which we replace
 *     with rat_openlibs: the standard libraries, then ours in
 *     package.preload, where require() finds them (term.c: require "term").
 *
 * What lua.c would do with signals does not apply: there are none yet, so
 * Ctrl-C only clears the line being typed (the pty does that) and cannot
 * stop a running script.
 *
 * The file is called main.c, not lua.c: `#include "lua.c"` looks in this
 * file's own directory first, and would include itself.
 */

#include <stddef.h>
#include <unistd.h>

const size_t posix_stack_size = 256 * 1024;

#define lua_stdin_is_tty() isatty(0)

struct lua_State;
static void rat_openlibs(struct lua_State *L);
#define luai_openlibs(L) rat_openlibs(L)

/* lua.c brings its own main(); we wrap it (see main() at the end). */
#define main lua_main
#include "lua.c"
#undef main

int luaopen_term(lua_State *L);
int luaopen_gfx(lua_State *L);
int luaopen_zip(lua_State *L);
int luaopen_sys(lua_State *L);
int luaopen_audio(lua_State *L);
int luaopen_mgf(lua_State *L);
int luaopen_game(lua_State *L);
int luaopen_app(lua_State *L);
int luaopen_test(lua_State *L);
#ifndef RAT_SIM                         /* (the simulator has no daemon manager) */
int luaopen_daemon(lua_State *L);
int luadaemon_finish(lua_State *L);
#endif

/* A pack's own module folders (--pack, --daemon): put before the system's
   in package.path once the libraries are open (set_pack_path, below). Not
   an environment variable: that would follow into programs the app starts. */
static char pack_path[1200];
/* and its C modules: "<mount>/lib/lua/?.so;" before the system's in
   package.cpath (LP4: Lua's loader with dlopen, mk/lua.mk). */
static char pack_cpath[300];

/* The pack, from its manifest (pack_check), for require "app":
   package.pack = { dir =, name =, version =, title = }. */
static char pack_dir[256], pack_name[64], pack_version[32], pack_title[128];

static void rat_openlibs(lua_State *L)
{
    luaL_openselectedlibs(L, ~0, 0);        /* all standard libraries */
    if (pack_path[0]) {
        lua_getglobal(L, "package");
        lua_getfield(L, -1, "path");
        lua_pushfstring(L, "%s%s", pack_path, lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
        lua_setfield(L, -3, "path");
        lua_pop(L, 2);
    }
    if (pack_cpath[0]) {
        lua_getglobal(L, "package");
        lua_getfield(L, -1, "cpath");
        lua_pushfstring(L, "%s%s", pack_cpath, lua_tostring(L, -1) ? lua_tostring(L, -1) : "");
        lua_setfield(L, -3, "cpath");
        lua_pop(L, 2);
    }
    if (pack_dir[0]) {
        lua_getglobal(L, "package");
        lua_createtable(L, 0, 4);
        lua_pushstring(L, pack_dir);
        lua_setfield(L, -2, "dir");
        lua_pushstring(L, pack_name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, pack_version);
        lua_setfield(L, -2, "version");
        lua_pushstring(L, pack_title);
        lua_setfield(L, -2, "title");
        lua_setfield(L, -2, "pack");
        lua_pop(L, 1);
    }
    luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_PRELOAD_TABLE);
    lua_pushcfunction(L, luaopen_term);
    lua_setfield(L, -2, "term");
    lua_pushcfunction(L, luaopen_gfx);
    lua_setfield(L, -2, "gfx");
    lua_pushcfunction(L, luaopen_zip);
    lua_setfield(L, -2, "zip");
    lua_pushcfunction(L, luaopen_sys);
    lua_setfield(L, -2, "sys");
    lua_pushcfunction(L, luaopen_audio);
    lua_setfield(L, -2, "audio");
    lua_pushcfunction(L, luaopen_mgf);
    lua_setfield(L, -2, "mgf");
    lua_pushcfunction(L, luaopen_game);
    lua_setfield(L, -2, "game");
    lua_pushcfunction(L, luaopen_app);
    lua_setfield(L, -2, "app");
    lua_pushcfunction(L, luaopen_test);
    lua_setfield(L, -2, "test");
#ifndef RAT_SIM
    lua_pushcfunction(L, luaopen_daemon);
    lua_setfield(L, -2, "daemon");
#endif
    lua_pop(L, 1);
}

/* ---- lua-app packs: check what the manifest asks for --------------------- */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "gfx.h"
#include "luamods.h"

#define LUA_FULL_VERSION LUA_VERSION_MAJOR "." LUA_VERSION_MINOR "." LUA_VERSION_RELEASE

/* What this interpreter offers: our modules with their own versions (own:
   a newer minor version still serves, see module_compatible), and the
   standard libraries, whose version is Lua's. */
static const struct { const char *name, *version; int own; } offered[] = {
    { "term", LUAMOD_TERM_VERSION, 1 }, { "gfx", LUAMOD_GFX_VERSION, 1 },
    { "zip",  LUAMOD_ZIP_VERSION, 1  }, { "sys", LUAMOD_SYS_VERSION, 1 },
    { "audio", LUAMOD_AUDIO_VERSION, 1 }, { "mgf", LUAMOD_MGF_VERSION, 1 },
    { "game", LUAMOD_GAME_VERSION, 1 }, { "app", LUAMOD_APP_VERSION, 1 },
    { "test", LUAMOD_TEST_VERSION, 1 },
#ifndef RAT_SIM
    { "daemon", LUAMOD_DAEMON_VERSION, 1 },
#endif
    { "string", LUA_FULL_VERSION, 0 },  { "table", LUA_FULL_VERSION, 0 },
    { "math", LUA_FULL_VERSION, 0 },    { "io", LUA_FULL_VERSION, 0 },
    { "os", LUA_FULL_VERSION, 0 },      { "utf8", LUA_FULL_VERSION, 0 },
    { "coroutine", LUA_FULL_VERSION, 0 }, { "debug", LUA_FULL_VERSION, 0 },
    { "package", LUA_FULL_VERSION, 0 },
};

void luamod_push_builtin(lua_State *L)
{
    int n = (int)(sizeof offered / sizeof offered[0]);
    lua_createtable(L, n, 0);
    for (int i = 0; i < n; i++) {
        lua_createtable(L, 0, 3);
        lua_pushstring(L, offered[i].name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, offered[i].version);
        lua_setfield(L, -2, "version");
        lua_pushstring(L, offered[i].own ? "built-in" : "standard");
        lua_setfield(L, -2, "kind");
        lua_rawseti(L, -2, i + 1);
    }
}

/* Does `have` match `want` component by component, as far as `want` goes?
   "5.5" matches "5.5.1"; "5.5.1" matches only "5.5.1"; "5" does not match "55". */
static int version_match(const char *want, const char *have)
{
    size_t n = strlen(want);
    return n && strncmp(want, have, n) == 0 && (have[n] == '\0' || have[n] == '.');
}

/* Does our module at version `have` serve a pack made for `want`? A minor
   version only adds to a module's API (luamods.h), so the same major and
   an equal or newer rest: "1.1" is served by "1.2" and "1.1.3", not by
   "1.0" or "2.0". (Lua itself is not like that -- 5.4 and 5.5 differ --
   so Lua and its standard libraries keep version_match.) */
static int module_compatible(const char *want, const char *have)
{
    if (strspn(want, "0123456789.") != strlen(want))
        return 0;                       /* not a version */
    char *end;
    unsigned long w = strtoul(want, &end, 10), h;
    if (end == want)
        return 0;
    const char *wp = end, *hp = have;
    h = strtoul(hp, &end, 10);
    if (end == hp || h != w)
        return 0;                       /* another major: another API */
    hp = end;
    while (*wp == '.') {                /* the rest, compared part by part */
        w = strtoul(wp + 1, &end, 10);
        wp = end;
        h = *hp == '.' ? strtoul(hp + 1, &end, 10) : 0;
        if (*hp == '.')
            hp = end;
        if (h != w)
            return h > w;
    }
    return *wp == '\0';
}

/* The problem list shown to the user. Kept short enough for the dialog's
   argument block (gfx_spawn_wait); extra problems collapse into "- ...". */
static char problems[520];
static int nproblems;

static void problem(const char *title, const char *line)
{
    fprintf(stderr, "lua: %s: %s\n", title, line);
    size_t used = strlen(problems), need = strlen(line) + 3;
    if (used + need < sizeof problems - 8) {
        strcat(problems, "- ");
        strcat(problems, line);
        strcat(problems, "\n");
    } else if (!strstr(problems, "- ...\n")) {
        strcat(problems, "- ...\n");
    }
    nproblems++;
}

/* Read <mount>/manifest.json into a malloc'd string, or NULL. */
static char *read_manifest(const char *mount)
{
    char path[512];
    snprintf(path, sizeof path, "%s/manifest.json", mount);
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    size_t cap = 64 * 1024, n = 0;
    char *buf = malloc(cap);
    if (buf) {
        n = fread(buf, 1, cap - 1, f);
        buf[n] = '\0';
    }
    fclose(f);
    return buf;
}

static void set_pack_path(const char *mount, const cJSON *lua);
static void rat_openlibs(lua_State *L);

/* A module the manifest names that /bin/lua does not have built in: one of
   the pack's own (lib/lua/<name>.so, a Lua file on its path) or one
   installed in /lib/lua. It is loaded in a Lua of its own, with the pack's
   paths, to read its _VERSION. 1: found, *version its _VERSION ("" if it
   has none: nothing to compare); 0: not found, or it failed to load (the
   reason in *version). */
static int other_module(const char *name, char *version, size_t cap)
{
    lua_State *L = luaL_newstate();
    version[0] = '\0';
    if (!L)
        return 0;
    rat_openlibs(L);
    lua_getglobal(L, "require");
    lua_pushstring(L, name);
    int found = 0;
    if (lua_pcall(L, 1, 1, 0) == LUA_OK) {
        found = 1;
        if (lua_istable(L, -1)) {
            lua_getfield(L, -1, "_VERSION");
            if (lua_type(L, -1) == LUA_TSTRING)
                snprintf(version, cap, "%s", lua_tostring(L, -1));
            lua_pop(L, 1);
        }
    } else {
        const char *e = lua_tostring(L, -1);
        /* "module 'x' not found:" and the places looked: not found, quietly */
        if (e && !strstr(e, "' not found:")) {
            /* the whole of it in the terminal; for the dialog, short: without
               Lua's "error loading module 'x' from file '...':" */
            fprintf(stderr, "lua: %s\n", e);
            const char *why = strstr(e, "':\n\t");
            snprintf(version, cap, "%s", why ? why + 4 : e);
            version[strcspn(version, "\n")] = '\0';
        }
    }
    lua_close(L);
    return found;
}

/* 0 = go ahead, 1 = the user chose Abort (or nothing could be asked).
   Not interactive (a daemon: no one to ask): any problem is printed, and 1. */
static int pack_check(const char *mount, int interactive)
{
    char line[160];
    char *text = read_manifest(mount);
    cJSON *root = text ? cJSON_Parse(text) : NULL;
    free(text);
    if (!root) {
        fprintf(stderr, "lua: cannot read the manifest in %s\n", mount);
        return 1;
    }

    const cJSON *t = cJSON_GetObjectItemCaseSensitive(root, "title");
    if (!cJSON_IsString(t))
        t = cJSON_GetObjectItemCaseSensitive(root, "name");
    char title[64];
    snprintf(title, sizeof title, "%s", cJSON_IsString(t) ? t->valuestring : "This app");
    {
        const cJSON *nm = cJSON_GetObjectItemCaseSensitive(root, "name");
        const cJSON *vs = cJSON_GetObjectItemCaseSensitive(root, "version");
        const cJSON *tt = cJSON_GetObjectItemCaseSensitive(root, "title");
        snprintf(pack_dir, sizeof pack_dir, "%s", mount);
        snprintf(pack_name, sizeof pack_name, "%s", cJSON_IsString(nm) ? nm->valuestring : "");
        snprintf(pack_version, sizeof pack_version, "%s", cJSON_IsString(vs) ? vs->valuestring : "");
        snprintf(pack_title, sizeof pack_title, "%s", cJSON_IsString(tt) ? tt->valuestring : pack_name);
    }

    const cJSON *lua = cJSON_GetObjectItemCaseSensitive(root, "lua");
    set_pack_path(mount, lua);
    const cJSON *ver = cJSON_GetObjectItemCaseSensitive(lua, "version");
    const cJSON *mods = cJSON_GetObjectItemCaseSensitive(lua, "modules");
    if (!cJSON_IsObject(lua) || !cJSON_IsString(ver) || !cJSON_IsObject(mods)) {
        problem(title, "its manifest does not say which Lua and modules it needs");
    } else {
        if (!version_match(ver->valuestring, LUA_FULL_VERSION)) {
            snprintf(line, sizeof line, "needs Lua %.20s, this system has " LUA_FULL_VERSION,
                     ver->valuestring);
            problem(title, line);
        }
        const cJSON *m;
        cJSON_ArrayForEach(m, mods) {
            const char *want = cJSON_IsString(m) ? m->valuestring : "?";
            const char *have = NULL;
            int own = 0;
            for (size_t i = 0; i < sizeof offered / sizeof offered[0]; i++)
                if (!strcmp(offered[i].name, m->string)) {
                    have = offered[i].version;
                    own = offered[i].own;
                }
            char other[120];
            if (!have && other_module(m->string, other, sizeof other)) {
                if (!other[0])
                    continue;                   /* no _VERSION: nothing to compare */
                have = other;
                own = 1;
            }
            if (!have && other[0])
                snprintf(line, sizeof line, "module '%.24s' does not load: %.80s", m->string, other);
            else if (!have)
                snprintf(line, sizeof line, "module '%.24s' %.12s is not installed", m->string, want);
            else if (own ? !module_compatible(want, have) : !version_match(want, have))
                snprintf(line, sizeof line, "module '%.24s' needs %.12s, installed %.24s",
                         m->string, want, have);
            else
                continue;
            problem(title, line);
        }
    }
    cJSON_Delete(root);

    if (!nproblems)
        return 0;
    if (!interactive) {
        fprintf(stderr, "lua: %s was made for a different Lua runtime:\n%snot starting it\n",
                title, problems);
        return 1;
    }
    char msg[640];
    snprintf(msg, sizeof msg, "%s was made for a different Lua runtime:\n%sContinue anyway?",
             title, problems);
    int r = gfx_message("warning", "continueabort", msg);
    if (r < 0)
        fprintf(stderr, "lua: could not ask (dialog error %d); not starting %s\n", r, title);
    return r == 0 ? 0 : 1;
}

/* Is d a folder inside the pack: relative, no "..", nothing Lua's path
   treats specially? "." is the pack's top. */
static int pack_dir_ok(const char *d)
{
    if (!d[0] || d[0] == '/' || strpbrk(d, ";?\\") || strlen(d) > 100)
        return 0;
    for (const char *p = d; (p = strstr(p, "..")) != NULL; p += 2)
        if ((p == d || p[-1] == '/') && (p[2] == '\0' || p[2] == '/'))
            return 0;
    return 1;
}

/* pack_path for the pack at mount: each folder of the manifest's lua.path,
   or src/ and the pack's top: "<mount>/<dir>/?.lua;<mount>/<dir>/?/init.lua;".
   A folder that is not inside the pack is skipped, with a warning. */
static void set_pack_path(const char *mount, const cJSON *lua)
{
    static const char *const defaults[] = { "src", "." };
    const cJSON *dirs = cJSON_GetObjectItemCaseSensitive(lua, "path");
    int n = cJSON_IsArray(dirs) ? cJSON_GetArraySize(dirs) : 2;
    size_t used = 0;
    pack_path[0] = '\0';
    for (int i = 0; i < n; i++) {
        const char *d = defaults[i < 2 ? i : 1];
        if (cJSON_IsArray(dirs)) {
            const cJSON *item = cJSON_GetArrayItem(dirs, i);
            d = cJSON_IsString(item) ? item->valuestring : "";
        }
        if (!pack_dir_ok(d)) {
            char line[200];             /* one write: stderr is unbuffered */
            snprintf(line, sizeof line, "lua: lua.path: '%.100s' is not a folder inside the pack: skipped\n", d);
            fputs(line, stderr);
            continue;
        }
        char base[300];
        if (!strcmp(d, "."))
            snprintf(base, sizeof base, "%s", mount);
        else
            snprintf(base, sizeof base, "%s/%s", mount, d);
        int w = snprintf(pack_path + used, sizeof pack_path - used, "%s/?.lua;%s/?/init.lua;", base, base);
        if (w < 0 || (size_t)w >= sizeof pack_path - used) {
            pack_path[used] = '\0';        /* no room: the folders so far */
            break;
        }
        used += (size_t)w;
    }
    snprintf(pack_cpath, sizeof pack_cpath, "%.250s/lib/lua/?.so;", mount);
}

/* lua --daemon <pack mount | -> script.lua [args]: a lua-daemon, as svcd
   starts it (luadaemon.c). The manifest's needs are checked without asking;
   the script runs, then the daemon loop (unless it ran it itself). The exit
   status is the loop's. */
#ifndef RAT_SIM
static int daemon_main(int argc, char **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: lua --daemon <pack mount | -> script.lua [args]\n");
        return 1;
    }
    if (strcmp(argv[2], "-") != 0 && pack_check(argv[2], 0))
        return 1;
    lua_State *L = luaL_newstate();
    if (!L) {
        fprintf(stderr, "lua: out of memory\n");
        return 1;
    }
    rat_openlibs(L);
    lua_createtable(L, argc - 4, 1);    /* arg: [0] the script, then its own */
    for (int i = 3; i < argc; i++) {
        lua_pushstring(L, argv[i]);
        lua_rawseti(L, -2, i - 3);
    }
    lua_setglobal(L, "arg");
    int status;
    if (luaL_loadfile(L, argv[3]) != LUA_OK || lua_pcall(L, 0, 0, 0) != LUA_OK) {
        fprintf(stderr, "lua: %s\n", lua_tostring(L, -1) ? lua_tostring(L, -1) : "(no message)");
        status = 1;
    } else {
        status = luadaemon_finish(L);
        if (status < 0) {
            fprintf(stderr, "lua: %s is not a daemon: it does not require \"daemon\"\n", argv[3]);
            status = 1;
        }
    }
    fflush(stdout);
    lua_close(L);
    return status;
}
#endif

/* ---- lua --test: a pack's unit tests (test.lua) -------------------------- */

#include <dirent.h>

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* One test file in a fresh Lua: test.run_file(path, label). Adds what it
   passed and failed to *passed and *failed. */
static void run_test_file(const char *path, int *passed, int *failed)
{
    lua_State *L = luaL_newstate();
    if (!L) {
        fprintf(stderr, "lua --test: out of memory\n");
        (*failed)++;
        return;
    }
    rat_openlibs(L);
    lua_createtable(L, 0, 1);               /* arg[0]: the test file */
    lua_pushstring(L, path);
    lua_rawseti(L, -2, 0);
    lua_setglobal(L, "arg");
    const char *base = strrchr(path, '/');
    char label[128];
    snprintf(label, sizeof label, "%s", base ? base + 1 : path);
    char *dot = strrchr(label, '.');
    if (dot && !strcmp(dot, ".lua"))
        *dot = '\0';
    lua_getglobal(L, "require");
    lua_pushstring(L, "test");
    if (lua_pcall(L, 1, 1, 0) != LUA_OK) {
        fprintf(stderr, "lua --test: %s\n", lua_tostring(L, -1));
        (*failed)++;
    } else {
        lua_getfield(L, -1, "run_file");
        lua_pushstring(L, path);
        lua_pushstring(L, label);
        if (lua_pcall(L, 2, 2, 0) != LUA_OK) {
            fprintf(stderr, "lua --test: %s: %s\n", label, lua_tostring(L, -1));
            (*failed)++;
        } else {
            *passed += (int)lua_tointeger(L, -2);
            *failed += (int)lua_tointeger(L, -1);
        }
    }
    fflush(stdout);
    lua_close(L);
}

/* lua --test <folder> [file.lua ...]: the folder is a pack's (with its
   manifest, whose needs are checked without asking) or a project's; the
   files are the .lua files in its tests/, sorted, unless named (a bare name is taken
   from tests/). Exit status: 0 if every case passed, 1 if not, 2 for a
   wrong use. */
static int test_main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: lua --test <pack or project folder> [test.lua ...]\n");
        return 2;
    }
    const char *dir = argv[2];
    char path[600];
    snprintf(path, sizeof path, "%s/manifest.json", dir);
    FILE *mf = fopen(path, "r");
    if (mf) {
        fclose(mf);
        if (pack_check(dir, 0))
            return 1;
    } else {
        set_pack_path(dir, NULL);           /* src/ and the folder itself */
    }

    static char *files[256];
    int n = 0;
    if (argc > 3) {
        for (int i = 3; i < argc && n < 256; i++) {
            char one[600];
            if (strchr(argv[i], '/'))
                snprintf(one, sizeof one, "%s", argv[i]);
            else
                snprintf(one, sizeof one, "%s/tests/%s", dir, argv[i]);
            files[n++] = strdup(one);
        }
    } else {
        snprintf(path, sizeof path, "%s/tests", dir);
        DIR *d = opendir(path);
        struct dirent *e;
        while (d && (e = readdir(d)) != NULL && n < 256) {
            size_t len = strlen(e->d_name);
            if (len > 4 && !strcmp(e->d_name + len - 4, ".lua")) {
                char one[1000];
                snprintf(one, sizeof one, "%s/%s", path, e->d_name);
                files[n++] = strdup(one);
            }
        }
        if (d)
            closedir(d);
        qsort(files, (size_t)n, sizeof files[0], by_name);
    }
    if (n == 0) {
        fprintf(stderr, "lua --test: no tests in %s/tests (tests/*.lua)\n", dir);
        return 1;
    }
    int passed = 0, failed = 0;
    for (int i = 0; i < n; i++) {
        run_test_file(files[i], &passed, &failed);
        free(files[i]);
    }
    printf("lua --test: %d file(s), %d case(s) passed, %d failed\n", n, passed, failed);
    return failed ? 1 : 0;
}

/* ---- lua -m: what a module offers ------------------------------------------ */

static const char MODULE_LUA[] =
    "local name, all = ...\n"
    "local sys = require 'sys'\n"
    "if not name then\n"
    "  for _, m in ipairs(sys.modules(all)) do\n"
    "    print(('%-14s %-8s %-9s %s'):format(m.name, m.version or '-', m.kind, m.path or ''))\n"
    "  end\n"
    "  return 0\n"
    "end\n"
    "local good, mod = pcall(require, name)\n"
    "if not good then io.stderr:write('lua -m: ', tostring(mod), '\\n'); return 1 end\n"
    "if type(mod) ~= 'table' then print(name .. ': a ' .. type(mod)); return 0 end\n"
    "print(name .. (type(mod._VERSION) == 'string' and (' ' .. mod._VERSION) or ''))\n"
    "local doc = mod._DOC\n"
    "if type(doc) == 'string' then print(doc) end\n"
    "if type(doc) ~= 'table' then doc = {} end\n"
    "if type(doc[1]) == 'string' then print(doc[1]) end\n"
    "local keys = {}\n"
    "for k in pairs(mod) do\n"
    "  if type(k) == 'string' and k:sub(1, 1) ~= '_' then keys[#keys + 1] = k end\n"
    "end\n"
    "table.sort(keys)\n"
    "for _, k in ipairs(keys) do\n"
    "  local v = mod[k]\n"
    "  if type(doc[k]) == 'string' then print('  ' .. doc[k])\n"
    "  elseif type(v) == 'function' then print('  ' .. k .. '(...)')\n"
    "  elseif type(v) == 'table' then print('  ' .. k .. ': a table')\n"
    "  else print('  ' .. k .. ' = ' .. (type(v) == 'string' and ('%q'):format(v) or tostring(v))) end\n"
    "end\n"
    "return 0\n";

/* lua -m [name] [pack folder]; lua -m --load: the list, every module
   loaded for its version. */
static int module_main(int argc, char **argv)
{
    const char *name = NULL, *pack = NULL;
    int all = 0;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--load"))
            all = 1;
        else if (!name && !strchr(argv[i], '/'))
            name = argv[i];
        else if (!pack)
            pack = argv[i];
        else {
            fprintf(stderr, "usage: lua -m [--load] [module] [pack folder]\n");
            return 2;
        }
    }
    if (pack) {
        char path[600];
        snprintf(path, sizeof path, "%s/manifest.json", pack);
        FILE *mf = fopen(path, "r");
        if (mf) {
            fclose(mf);
            pack_check(pack, 0);            /* its paths; a problem is only printed */
        } else {
            set_pack_path(pack, NULL);
        }
    }
    lua_State *L = luaL_newstate();
    if (!L)
        return 1;
    rat_openlibs(L);
    int code = 1;
    if (luaL_loadbufferx(L, MODULE_LUA, sizeof MODULE_LUA - 1, "=[lua -m]", "t") != LUA_OK) {
        fprintf(stderr, "lua -m: %s\n", lua_tostring(L, -1));
    } else {
        if (name)
            lua_pushstring(L, name);
        else
            lua_pushnil(L);
        lua_pushboolean(L, all);
        if (lua_pcall(L, 2, 1, 0) != LUA_OK)
            fprintf(stderr, "lua -m: %s\n", lua_tostring(L, -1));
        else
            code = (int)lua_tointeger(L, -1);
    }
    fflush(stdout);
    lua_close(L);
    return code;
}

int main(int argc, char **argv)
{
    if (argc >= 2 && !strcmp(argv[1], "--test"))
        return test_main(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "-m"))
        return module_main(argc, argv);
#ifndef RAT_SIM
    if (argc >= 2 && !strcmp(argv[1], "--daemon"))
        return daemon_main(argc, argv);
#endif
    if (argc >= 2 && !strcmp(argv[1], "--pack")) {
        if (argc < 4) {
            fprintf(stderr, "usage: lua --pack <mount> script.lua [args]\n");
            return 1;
        }
        if (pack_check(argv[2], 1))
            return 1;
        argv[2] = argv[0];                  /* drop "--pack <mount>" */
        return lua_main(argc - 2, argv + 2);
    }
    return lua_main(argc, argv);
}
