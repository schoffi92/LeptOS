/*
 * sys - a tiny Lua module for the few OS operations the standard io/os
 * libraries cannot do on LeptOS:
 *
 *   local sys = require "sys"
 *   assert(sys.mkdir("/home/jack/.config"))   -- true (also true if it exists)
 *   local home = sys.home()                     -- "/home/jack", or nil
 *   local lang = sys.lang()                     -- "hu_HU", "en_US", ... (1.1)
 *   local _, ngettext = sys.gettext("calc")     -- translations (1.2)
 *   print(_("Settings"), ngettext("%d lap", "%d laps", n):format(n))
 *
 * sys.mkdir(path) -> true, or nil, error. An already-existing directory counts
 * as success, so callers can mkdir each level of a path without checking first
 * (the filesystem server has no "mkdir -p"). It does NOT create parents.
 *
 * sys.dir(path) -> { {name=, dir=bool, size=n}, ... } sorted by name, or
 * nil, error (sys 1.3). "." and ".." are not listed.
 *
 * sys.home() -> the current user's home directory from /etc/passwd, or nil.
 * Needed because apps started by applaunch inherit no environment, so
 * os.getenv("HOME") is unavailable to them.
 *
 * sys.gettext(domain [, dir]) -> _, ngettext: the two lookups of libintl
 * (libintl.h) bound to domain. _(s) is s in the user's language, or s
 * itself if no catalog has it; ngettext(singular, plural, n) picks the form
 * for n. The catalogs are dir/<lang>/LC_MESSAGES/<domain>.mo; without dir,
 * a pack's own /apps/<domain>/locale if it has one (the domain is the
 * pack's name), else the system's /usr/share/locale. make pot finds the
 * strings: _("...") and ngettext("...", "...", n) in a .lua file.
 *
 * sys.modules([load]) -> { {name=, version=, kind=, path=}, ... } sorted
 * by name (sys 1.5): what require can load. kind is "built-in" (in
 * /bin/lua), "standard" (Lua's), "system" (a file in /lib/lua) or "pack"
 * (the pack's own: its Lua path, the C modules in its lib/lua); path is the file. A
 * version is given for the built-in and standard ones, and for those
 * already loaded (their _VERSION); load = true loads the others to read
 * theirs (one that fails to load gets error = its message). The folders
 * looked in are those of package.path and package.cpath that are
 * absolute: never the working directory.
 *
 * sys.clipboard() -> the system clipboard's text, or nil when it holds none
 * (empty, or a file from Files). sys.setclipboard(text) -> true, or nil,
 * error; at most 4096 bytes, what clipd holds (sys 1.4; 255 before 1.6). Other programs'
 * Paste takes it, and Ctrl+V in a text field.
 *
 * sys.savefile(path, text) -> true, or nil, error (sys 1.8): the text into
 * the file, written beside it first and then put in its place: a full disk
 * or a power cut leaves the old file. It keeps its mode and owner; a
 * symbolic link stays one.
 *
 * Linked into /bin/lua, found by require("sys") through package.preload
 * (main.c).
 */

#include <stdlib.h>                     /* getenv */
#include <stdio.h>                      /* snprintf */
#include "libintl.h"
#include "lauxlib.h"
#include "lua.h"

#include "rat.h"
#include "fs.h"
#include "userdir.h"
#include "clip.h"
#include "keepfile.h"
#include "luamods.h"

/* sys.clipboard(): the text there, or nil. */
static int l_clipboard(lua_State *L)
{
    struct clip_data d;
    if (clip_open(&d, CLIP_KIND_TEXT) != CLIP_KIND_TEXT) {
        lua_pushnil(L);
        return 1;
    }
    char text[CLIP_TEXT_MAX];           /* pushing may raise: close first */
    memcpy(text, d.data, d.info.size);
    size_t n = d.info.size;
    clip_close(&d);
    lua_pushlstring(L, text, n);
    return 1;
}

/* sys.setclipboard(text): true, or nil and why. Longer than clipd holds
   is refused rather than cut, so a caller knows to keep its own copy. */
static int l_setclipboard(lua_State *L)
{
    size_t len;
    const char *text = luaL_checklstring(L, 1, &len);
    if (len > CLIP_TEXT_MAX) {
        luaL_pushfail(L);
        lua_pushfstring(L, "longer than the clipboard holds (%d bytes)", CLIP_TEXT_MAX);
        return 2;
    }
    int64_t r = clip_set_text(text, len);
    if (r < 0) {
        luaL_pushfail(L);
        lua_pushstring(L, r == RAT_EINVAL ? "not text (it has a zero byte)"
                        : r == RAT_EPERM ? "another user's clipboard" : "no clipboard service");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int by_name(lua_State *L)
{
    lua_getfield(L, 1, "name");
    lua_getfield(L, 2, "name");
    lua_pushboolean(L, lua_compare(L, -2, -1, LUA_OPLT));
    return 1;
}

/* sys.dir(path): fs_list over the open directory (newlib has no
   opendir), then sorted by name with table.sort. */
static int l_dir(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0 || st.type != FS_TYPE_DIR) {
        if (h >= 0)
            fs_close((uint32_t)h);
        lua_pushnil(L);
        lua_pushfstring(L, "%s: not a directory one can read", path);
        return 2;
    }
    lua_newtable(L);
    char name[FS_NAME_MAX];
    struct fs_stat es;
    int n = 0;
    for (int64_t idx = 0;;) {
        int64_t r = fs_list((uint32_t)h, (uint64_t)idx, name, &es);
        if (r < 0)
            break;                          /* RAT_ENOENT: the end */
        idx = r + 1;
        lua_createtable(L, 0, 4);
        lua_pushstring(L, name);            lua_setfield(L, -2, "name");
        lua_pushboolean(L, es.type == FS_TYPE_DIR); lua_setfield(L, -2, "dir");
        lua_pushinteger(L, (lua_Integer)es.size); lua_setfield(L, -2, "size");
        if (es.mtime) {                     /* else nil: not known */
            lua_pushinteger(L, (lua_Integer)es.mtime); lua_setfield(L, -2, "time");
        }
        lua_rawseti(L, -2, ++n);
    }
    fs_close((uint32_t)h);
    if (lua_getglobal(L, "table") == LUA_TTABLE && lua_getfield(L, -1, "sort") == LUA_TFUNCTION) {
        lua_pushvalue(L, -3);               /* table.sort(list, by_name) */
        lua_pushcfunction(L, by_name);
        lua_call(L, 2, 0);
        lua_pop(L, 1);
    } else {
        lua_pop(L, 2);
    }
    return 1;
}

/* sys.savefile(path, text): keepfile.h. */
static int l_savefile(lua_State *L)
{
    size_t len;
    const char *path = luaL_checkstring(L, 1), *text = luaL_checklstring(L, 2, &len);
    char real[PATH_MAX], part[PATH_MAX];
    if (keep_begin(path, real, part) != 0)
        return luaL_fileresult(L, 0, path);
    FILE *f = fopen(part, "wb");
    int bad = !f || fwrite(text, 1, len, f) != len, err = errno;
    if (f && fclose(f) != 0 && !bad) {
        bad = 1;
        err = errno;
    }
    if (bad && f)
        unlink(part);
    errno = err;
    if (bad || keep_end(part, real) != 0)
        return luaL_fileresult(L, 0, path);
    lua_pushboolean(L, 1);
    return 1;
}

static int l_mkdir(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    int64_t r = fs_mkdir(path, 0755);
    if (r >= 0) {
        lua_pushboolean(L, 1);
        return 1;
    }
    struct fs_stat st;                       /* already there? count as success */
    if (fs_stat(path, &st) >= 0) {
        lua_pushboolean(L, 1);
        return 1;
    }
    lua_pushnil(L);
    lua_pushfstring(L, "cannot create '%s' (%d)", path, (int)r);
    return 2;
}

static int l_home(lua_State *L)
{
    char home[256];
    if (user_home(home, sizeof home) && home[0]) {
        lua_pushstring(L, home);
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

/* sys.lang() -> the user's language as a locale code ("hu_HU", "en_US"):
   the one chosen in Appearance, else LANG, else en_US. Programs started
   from the desktop have no LANG, so this reads the user's locale file. */
static int l_lang(lua_State *L)
{
    char code[LANG_CODE_MAX];
    user_lang(getenv("LOCALAPPDATA"), getenv("LANG"), code, sizeof code);
    lua_pushstring(L, code);
    return 1;
}

/* _(s): upvalue 1 is the domain. "" stays "" (gettext("") is the
   catalog's header). */
static int l_tr(lua_State *L)
{
    const char *domain = lua_tostring(L, lua_upvalueindex(1));
    const char *s = luaL_checkstring(L, 1);
    lua_pushstring(L, s[0] ? dgettext(domain, s) : s);
    return 1;
}

/* ngettext(singular, plural, n) */
static int l_ntr(lua_State *L)
{
    const char *domain = lua_tostring(L, lua_upvalueindex(1));
    const char *one = luaL_checkstring(L, 1), *many = luaL_checkstring(L, 2);
    lua_Integer n = luaL_checkinteger(L, 3);
    lua_pushstring(L, dngettext(domain, one, many, (unsigned long)(n < 0 ? -n : n)));
    return 1;
}

static int l_gettext(lua_State *L)
{
    const char *domain = luaL_checkstring(L, 1);
    const char *dir = luaL_optstring(L, 2, NULL);
    char packdir[256];
    struct fs_stat st;
    if (!dir) {
        snprintf(packdir, sizeof packdir, "/apps/%s/locale", domain);
        if (fs_stat(packdir, &st) >= 0)
            dir = packdir;
    }
    if (dir)
        bindtextdomain(domain, dir);
    lua_pushstring(L, domain);
    lua_pushcclosure(L, l_tr, 1);
    lua_pushstring(L, domain);
    lua_pushcclosure(L, l_ntr, 1);
    return 2;
}

/* sys.modules, in Lua: given sys.dir and the built-in list (main.c). */
static const char MODULES_LUA[] =
    "local dir, builtin = ...\n"
    "return function(load)\n"
    "  local list, seen = {}, {}\n"
    "  local function add(m)\n"
    "    if not seen[m.name] then seen[m.name] = true; list[#list + 1] = m end\n"
    "  end\n"
    "  for _, m in ipairs(builtin()) do add(m) end\n"
    "  local top = package.pack and package.pack.dir\n"
    "  local function scan(base, prefix, ext, kind, deep)\n"
    "    for _, e in ipairs(dir(base) or {}) do\n"
    "      local path = base .. '/' .. e.name\n"
    "      if e.dir and deep then\n"
    "        if ext == '.lua' then\n"
    "          for _, f in ipairs(dir(path) or {}) do\n"
    "            if f.name == 'init.lua' then add({ name = prefix .. e.name, kind = kind, path = path .. '/init.lua' }) end\n"
    "          end\n"
    "        end\n"
    "        if #prefix < 60 then scan(path, prefix .. e.name .. '.', ext, kind, true) end\n"
    "      elseif not e.dir and e.name ~= 'init.lua' and e.name:sub(-#ext) == ext and #e.name > #ext then\n"
    "        add({ name = prefix .. e.name:sub(1, -#ext - 1), kind = kind, path = path })\n"
    "      end\n"
    "    end\n"
    "  end\n"
    "  for _, spec in ipairs({ { package.path, '.lua' }, { package.cpath, '.so' } }) do\n"
    "    for t in spec[1]:gmatch('[^;]+') do\n"
    "      local base = t:sub(1, 1) == '/' and t:sub(-(#spec[2] + 2)) == '/?' .. spec[2] and t:sub(1, -(#spec[2] + 3))\n"
    "      if base and base ~= '' then\n"
    "        local own = top and (base == top or base:sub(1, #top + 1) == top .. '/')\n"
    "        -- the pack's top: its own files only, not its folders (tests/, assets/, ...)\n"
    "        scan(base, '', spec[2], own and 'pack' or 'system', base ~= top)\n"
    "      end\n"
    "    end\n"
    "  end\n"
    "  for _, m in ipairs(list) do\n"
    "    if not m.version then\n"
    "      local mod = package.loaded[m.name]\n"
    "      if mod == nil and load then\n"
    "        local good, got = pcall(require, m.name)\n"
    "        if good then mod = got else m.error = tostring(got) end\n"
    "      end\n"
    "      if type(mod) == 'table' and type(mod._VERSION) == 'string' then m.version = mod._VERSION end\n"
    "    end\n"
    "  end\n"
    "  table.sort(list, function(a, b) return a.name < b.name end)\n"
    "  return list\n"
    "end\n";

static int l_builtin(lua_State *L)
{
    luamod_push_builtin(L);
    return 1;
}

int luaopen_sys(lua_State *L)
{
    static const luaL_Reg functions[] = {
        { "mkdir", l_mkdir }, { "home", l_home }, { "lang", l_lang }, { "dir", l_dir },
        { "gettext", l_gettext }, { "clipboard", l_clipboard }, { "setclipboard", l_setclipboard },
        { "savefile", l_savefile },
        { NULL, NULL },
    };
    luaL_newlib(L, functions);
    lua_pushliteral(L, LUAMOD_SYS_VERSION);
    lua_setfield(L, -2, "_VERSION");
    if (luaL_loadbufferx(L, MODULES_LUA, sizeof MODULES_LUA - 1, "=[sys.modules]", "t") != LUA_OK)
        return lua_error(L);
    lua_getfield(L, -2, "dir");
    lua_pushcfunction(L, l_builtin);
    lua_call(L, 2, 1);
    lua_setfield(L, -2, "modules");
    return 1;
}
