/*
 * mkpack - build a LeptOS application pack (.lapp). Runs on the build host.
 *
 * A .lapp is an ordinary zip archive: "manifest.json" first, then the payload
 * files. Every entry is STORED (uncompressed, compression method 0), so the
 * files inside can be read at any offset without decompressing -- which is
 * what packfs needs to serve them straight from a mounted pack (Doom reads
 * its SoundFont with plain seek+read, for instance).
 *
 *   mkpack <out.lapp> <manifest.json> [<archive-path>=<host-path> ...]
 *
 * Two entries are added last: SHA256SUMS, the SHA-256 of every other entry,
 * and, when $PACK_KEY names a minisign secret key, SHA256SUMS.minisig: its
 * signature, trusted comment "leptos-pack <name> <version>". pkg installs
 * only packs signed by a key in /etc/pkg/keys (docs/signing.md).
 *
 * The manifest file is stored as "manifest.json"; each PAIR stores the bytes
 * of <host-path> under the archive name <archive-path> (e.g.
 * bin/doom=build/user/doom.elf). Archive names use forward slashes and must
 * match the "files" list in the manifest.
 *
 * The manifest is checked as JSON. A "lua-app" pack runs on the system's
 * /bin/lua, so it must name its entry script and say exactly which Lua and
 * modules it needs, and must not bundle its own bin/lua:
 *   "entry": { "script": "share/app/app.lua", "args": [...] },
 *   "lua":   { "version": "5.5", "modules": { "gfx": "1.0" } }
 * An optional "lua": { "path": ["src", "vendor"] } names the pack's own module
 * folders (instead of src/ and the top): each must be inside the pack and
 * hold some of its files.
 * and optionally "terminal": true for an app that runs in a terminal window.
 *
 * Every native program and library in the pack (an ELF file) is checked
 * for the libraries it needs (DT_NEEDED): each must be a system library
 * (in /lib: MKPACK_SYSLIBS, from mk/libversions.mk) or one of the pack's
 * own, where a $ORIGIN folder of the file's RUNPATH points inside the
 * pack, as ld.so looks (src/user/ldso/ldso.c). One that is neither is a
 * warning (--strict: an error); --needs-ok=<name> accepts one on purpose,
 * and so does the manifest's "needs" (a library pack installs it in /lib).
 *
 * "needs" must be a list of "libfoo.so.1" strings or { "lib": ..., "min":
 * "1.2" } objects, each lib a plain path under /lib. A "library" pack must
 * hold files in lib/ (pkg install copies them into /lib); other files are
 * a warning: they stay in the pack, where nothing looks for them.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sha256.h"
#include "minisig.h"
#include "monocypher.h"
#include "cJSON.h"
#include "uiform.h"

/* A form (*.ui, a Qt Designer file shown by /bin/formdlg) must load: check it
   here with the same code the dialog uses, so a bad form fails the build
   rather than the user. */
static void check_form(const char *name, const uint8_t *data, uint32_t len)
{
    size_t nl = strlen(name);
    if (nl < 3 || strcmp(name + nl - 3, ".ui") != 0)
        return;
    static struct uf_form form;
    static unsigned char arena[64 * 1024];
    char *copy = malloc((size_t)len + 1);      /* uf_load works in place */
    if (!copy) { fprintf(stderr, "mkpack: out of memory\n"); exit(1); }
    memcpy(copy, data, len);
    if (uf_load(&form, copy, len, arena, sizeof arena) < 0) {
        fprintf(stderr, "mkpack: %s:%d: %s\n", name, form.err.line, form.err.msg);
        exit(1);
    }
    free(copy);
}

/* Entries in a pack, the two mkpack adds included; pkg reads as many
   (IDX_MAX), and packfs serves 1536 nodes, directories included. */
#define MAX_ENTRIES 1024
#define NAME_MAX_LEN 95             /* pkg's ENT_NAME, less the 0 */

static void die(const char *m)
{
    fprintf(stderr, "mkpack: %s\n", m);
    exit(1);
}

/* Standard zip CRC-32 (reflected, polynomial 0xEDB88320). */
static uint32_t crc_table[256];
static void crc_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        crc_table[i] = c;
    }
}
static uint32_t crc32_of(const uint8_t *p, size_t n)
{
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++)
        c = crc_table[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

static void put16(FILE *f, uint16_t v) { fputc(v & 0xFF, f); fputc((v >> 8) & 0xFF, f); }
static void put32(FILE *f, uint32_t v)
{
    fputc(v & 0xFF, f); fputc((v >> 8) & 0xFF, f);
    fputc((v >> 16) & 0xFF, f); fputc((v >> 24) & 0xFF, f);
}

static uint8_t *read_file(const char *path, long *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        die("cannot open an input file");
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < 0)
        die("cannot size an input file");
    uint8_t *buf = malloc((size_t)n ? (size_t)n : 1);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n)
        die("cannot read an input file");
    fclose(f);
    *out_len = n;
    return buf;
}

struct entry {
    const char *name;       /* archive path */
    uint8_t *data;
    uint32_t len;
    uint32_t crc;
    uint32_t local_offset;  /* where the local header starts in the file */
};

/* DOS date = 1980-01-01, time = 00:00:00 (fixed, so packs are reproducible). */
#define DOS_TIME 0x0000
#define DOS_DATE 0x0021

static void write_local(FILE *out, struct entry *e)
{
    e->local_offset = (uint32_t)ftell(out);
    uint16_t namelen = (uint16_t)strlen(e->name);
    put32(out, 0x04034b50);     /* local file header signature */
    put16(out, 20);             /* version needed to extract (2.0) */
    put16(out, 0);              /* general purpose flags */
    put16(out, 0);              /* method: 0 = stored */
    put16(out, DOS_TIME);
    put16(out, DOS_DATE);
    put32(out, e->crc);
    put32(out, e->len);         /* compressed size == uncompressed (stored) */
    put32(out, e->len);
    put16(out, namelen);
    put16(out, 0);              /* extra field length */
    fwrite(e->name, 1, namelen, out);
    fwrite(e->data, 1, e->len, out);
}

static void write_central(FILE *out, struct entry *e)
{
    uint16_t namelen = (uint16_t)strlen(e->name);
    put32(out, 0x02014b50);     /* central directory header signature */
    put16(out, 20);             /* version made by */
    put16(out, 20);             /* version needed to extract */
    put16(out, 0);              /* flags */
    put16(out, 0);              /* method: stored */
    put16(out, DOS_TIME);
    put16(out, DOS_DATE);
    put32(out, e->crc);
    put32(out, e->len);
    put32(out, e->len);
    put16(out, namelen);
    put16(out, 0);              /* extra length */
    put16(out, 0);              /* comment length */
    put16(out, 0);              /* disk number start */
    put16(out, 0);              /* internal attributes */
    put32(out, 0);              /* external attributes (modes live in manifest) */
    put32(out, e->local_offset);
    fwrite(e->name, 1, namelen, out);
}

/* Reject a manifest that is not JSON, or a lua-app one that does not say what
   it needs. `names` are the payload's archive paths. */
/* ---- A Lua pack's scripts (lua-app, lua-daemon) -------------------------
 * Every .lua file in the pack is compiled here, as /bin/lua would: a syntax
 * error stops the build, with its file and line. Then each require "name"
 * written out in them is looked for: a module of /bin/lua's own, one of the
 * manifest's lua.modules, a file of the pack on its Lua path (name.lua or
 * name/init.lua in lua.path's folders, else in src/ and the pack's top),
 * or a C module of the pack's (lib/lua/name.so; a.b also in lib/lua/a.so,
 * as Lua's all-in-one searcher looks). One found nowhere is a warning, not an error: a library
 * pack in /lib/lua may give it on LeptOS, and a require behind an `if` may
 * never run. --strict makes those warnings errors. */
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

/* /bin/lua's own modules (apps/lua/main.c, offered[]) and Lua's. */
static const char *const LUA_BUILTIN =
    "term gfx zip sys audio mgf game app test daemon "
    "string table math io os utf8 coroutine debug package";

/* The scan for require, in Lua: files = { [name] = text } (the .lua
   files; a C module's name with ""), dirs = the Lua path's folders,
   known = { [module] = true }. Returns a list of warnings.
   Long comments and the rest of a line after -- are left out; strings are
   not parsed, so a require written inside one counts too. */
static const char REQUIRE_SCAN[] =
    "local files, dirs, known = ...\n"
    "local warn = {}\n"
    "local function found(m)\n"
    "  if known[m] or known[m:match('^[^.]+')] then return true end\n"
    "  local p = m:gsub('%.', '/')\n"
    "  for _, d in ipairs(dirs) do\n"
    "    local pre = d == '.' and '' or d .. '/'\n"
    "    if files[pre .. p .. '.lua'] or files[pre .. p .. '/init.lua'] then return true end\n"
    "  end\n"
    "  if files['lib/lua/' .. p .. '.so'] or files['lib/lua/' .. m:match('^[^.]+') .. '.so'] then return true end\n"
    "end\n"
    "local names = {}\n"
    "for n, text in pairs(files) do if text ~= '' then names[#names + 1] = n end end\n"
    "table.sort(names)\n"
    "for _, n in ipairs(names) do\n"
    "  local text = files[n]:gsub('%-%-%[(=*)%[.-%]%1%]', function(c) return (c:gsub('[^\\n]', '')) end)\n"
    "  local line = 0\n"
    "  for whole in (text .. '\\n'):gmatch('([^\\n]*)\\n') do\n"
    "    line = line + 1\n"
    "    local l = whole:gsub('%-%-.*', '')\n"
    "    for m in l:gmatch('%f[%w_]require%s*%(?%s*[\"\\']([%w_.]+)[\"\\']') do\n"
    "      if not found(m) then\n"
    "        warn[#warn + 1] = ('%s:%d: require \"%s\": not in the pack, nor one of /bin/lua\\'s modules'):format(n, line, m)\n"
    "      end\n"
    "    end\n"
    "  end\n"
    "end\n"
    "return warn\n";

/* ---- Native files: the libraries they need ---------------------------------- */

#ifndef MKPACK_SYSLIBS
#define MKPACK_SYSLIBS ""
#endif

static const char *needs_ok[64];
static int nneeds_ok;

/* Is `name` one word of the space-separated list? */
static int in_words(const char *list, const char *name)
{
    size_t n = strlen(name);
    for (const char *p = list; *p;) {
        while (*p == ' ')
            p++;
        const char *e = p;
        while (*e && *e != ' ')
            e++;
        if ((size_t)(e - p) == n && !memcmp(p, name, n))
            return 1;
        p = e;
    }
    return 0;
}

/* A system library: lib<x>.so.<ABI> (the soname) or lib<x>.so, as /lib has. */
static int system_library(const char *name)
{
    if (in_words(MKPACK_SYSLIBS, name))
        return 1;
    char plain[128];
    size_t n = strlen(name);
    if (n > 3 && n < sizeof plain && !strcmp(name + n - 3, ".so")) {
        for (const char *p = MKPACK_SYSLIBS; *p;) {         /* lib<x>.so of some lib<x>.so.<N> */
            while (*p == ' ')
                p++;
            const char *e = p;
            while (*e && *e != ' ')
                e++;
            if ((size_t)(e - p) > n && !memcmp(p, name, n) && p[n] == '.')
                return 1;
            p = e;
        }
    }
    return 0;
}

static int has_entry(const struct entry *e, int n, const char *name)
{
    for (int i = 1; i < n; i++)
        if (!strcmp(e[i].name, name))
            return 1;
    return 0;
}

/* Make a pack-relative path plain in place ("a/./b/../c" -> "a/c"); 0 if
   it climbs above the pack's top. */
static int plain_relative(char *path)
{
    char out[512];
    size_t n = 0;
    const char *p = path;
    while (*p) {
        while (*p == '/')
            p++;
        const char *start = p;
        while (*p && *p != '/')
            p++;
        size_t len = (size_t)(p - start);
        if (len == 0 || (len == 1 && start[0] == '.'))
            continue;
        if (len == 2 && start[0] == '.' && start[1] == '.') {
            if (n == 0)
                return 0;
            while (n > 0 && out[n - 1] != '/')
                n--;
            if (n > 0)
                n--;
            continue;
        }
        if (n + len + 2 > sizeof out)
            return 0;
        if (n)
            out[n++] = '/';
        memcpy(out + n, start, len);
        n += len;
    }
    out[n] = '\0';
    strcpy(path, out);
    return 1;
}

static uint64_t rd64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}

/* Where virtual address `va` is in the file (a PT_LOAD holds it); ~0 if
   nowhere. */
static uint64_t file_offset(const uint8_t *d, uint64_t len, uint64_t phoff, int phnum, uint64_t va)
{
    for (int i = 0; i < phnum; i++) {
        const uint8_t *ph = d + phoff + (uint64_t)i * 56;
        uint64_t off = rd64(ph + 8), vaddr = rd64(ph + 16), filesz = rd64(ph + 32);
        if (rd32(ph) == 1 && va >= vaddr && va - vaddr < filesz && off + (va - vaddr) < len)
            return off + (va - vaddr);
    }
    return ~0ull;
}

/* Check one entry, if it is a 64-bit ELF file with a dynamic table: each
   library it needs is resolved as ld.so would. Returns the warnings. */
static int check_native(const struct entry *e, int n, const struct entry *f, int strict)
{
    const uint8_t *d = f->data;
    uint64_t len = f->len;
    if (len < 64 || memcmp(d, "\177ELF\2\1", 6))
        return 0;
    uint64_t phoff = rd64(d + 32);
    int phnum = rd16(d + 56);
    if (rd16(d + 54) != 56 || phoff > len || (uint64_t)phnum * 56 > len - phoff)
        return 0;
    uint64_t dyn = ~0ull, dynsz = 0;
    for (int i = 0; i < phnum; i++) {
        const uint8_t *ph = d + phoff + (uint64_t)i * 56;
        if (rd32(ph) == 2) {                            /* PT_DYNAMIC */
            dyn = rd64(ph + 8);
            dynsz = rd64(ph + 32);
        }
    }
    if (dyn == ~0ull || dyn > len || dynsz > len - dyn)
        return 0;                                       /* statically linked */
    uint64_t strtab = ~0ull, strsz = 0, runpath = ~0ull, rpath = ~0ull;
    for (uint64_t o = dyn; o + 16 <= dyn + dynsz; o += 16) {
        uint64_t tag = rd64(d + o), val = rd64(d + o + 8);
        if (tag == 0)
            break;
        if (tag == 5) strtab = val;                     /* DT_STRTAB (an address) */
        if (tag == 10) strsz = val;                     /* DT_STRSZ */
        if (tag == 29) runpath = val;                   /* DT_RUNPATH */
        if (tag == 15) rpath = val;                     /* DT_RPATH */
    }
    uint64_t str = strtab == ~0ull ? ~0ull : file_offset(d, len, phoff, phnum, strtab);
    if (str == ~0ull || strsz > len - str)
        return 0;
    const char *strs = (const char *)d + str;
    if (runpath == ~0ull)
        runpath = rpath;
    const char *rp = runpath < strsz && memchr(strs + runpath, 0, strsz - runpath) ? strs + runpath : NULL;

    char dir[512];                                      /* the entry's folder in the pack */
    snprintf(dir, sizeof dir, "%s", f->name);
    char *slash = strrchr(dir, '/');
    if (slash)
        *slash = '\0';
    else
        dir[0] = '\0';

    int nw = 0;
    for (uint64_t o = dyn; o + 16 <= dyn + dynsz; o += 16) {
        uint64_t tag = rd64(d + o), val = rd64(d + o + 8);
        if (tag == 0)
            break;
        if (tag != 1 || val >= strsz || !memchr(strs + val, 0, strsz - val))
            continue;                                   /* DT_NEEDED */
        const char *name = strs + val;
        int found = 0;
        for (const char *p = rp; p && *p && !found;) {
            const char *end = strchr(p, ':');
            if (!end)
                end = p + strlen(p);
            size_t l = (size_t)(end - p), skip = 0;
            if (l >= 7 && !memcmp(p, "$ORIGIN", 7))
                skip = 7;
            else if (l >= 9 && !memcmp(p, "${ORIGIN}", 9))
                skip = 9;
            if (skip && (l == skip || p[skip] == '/')) {
                char path[512];
                size_t dl = strlen(dir), rl = l - skip, nl = strlen(name);
                if (dl + rl + nl + 3 <= sizeof path) {
                    memcpy(path, dir, dl);
                    path[dl] = '/';
                    memcpy(path + dl + 1, p + skip, rl);
                    path[dl + 1 + rl] = '/';
                    memcpy(path + dl + rl + 2, name, nl + 1);
                    if (plain_relative(path) && has_entry(e, n, path))
                        found = 1;
                }
            }
            p = *end ? end + 1 : end;
        }
        if (found || system_library(name))
            continue;
        int ok = 0;
        for (int i = 0; i < nneeds_ok; i++)
            ok |= !strcmp(needs_ok[i], name);
        if (ok)
            continue;
        fprintf(stderr, "mkpack: %s: %s needs %s: not a system library (/lib), nor in the pack where "
                "its RUNPATH ($ORIGIN/...) points (RUNPATH: %s)\n", strict ? "error" : "warning",
                f->name, name, rp ? rp : "none");
        nw++;
    }
    return nw;
}

static void check_lua(const cJSON *lua, struct entry *e, int n, int strict)
{
    lua_State *L = luaL_newstate();
    if (!L)
        die("out of memory");
    luaL_openlibs(L);
    int bad = 0;
    for (int i = 1; i < n; i++) {
        size_t nl = strlen(e[i].name);
        if (nl < 5 || strcmp(e[i].name + nl - 4, ".lua"))
            continue;
        char chunk[300];
        snprintf(chunk, sizeof chunk, "=%s", e[i].name);
        if (luaL_loadbufferx(L, (const char *)e[i].data, e[i].len, chunk, "t") != LUA_OK) {
            fprintf(stderr, "mkpack: %s\n", lua_tostring(L, -1));
            bad = 1;
        }
        lua_pop(L, 1);
    }
    if (bad)
        die("a Lua file of the pack does not compile");

    if (luaL_loadbufferx(L, REQUIRE_SCAN, sizeof REQUIRE_SCAN - 1, "=mkpack", "t") != LUA_OK)
        die(lua_tostring(L, -1));
    lua_newtable(L);                        /* files */
    for (int i = 1; i < n; i++) {
        size_t nl = strlen(e[i].name);
        if (nl < 5 || strcmp(e[i].name + nl - 4, ".lua"))
            continue;
        lua_pushlstring(L, (const char *)e[i].data, e[i].len);
        lua_setfield(L, -2, e[i].name);
    }
    for (int i = 1; i < n; i++) {           /* C modules: lib/lua/<name>.so */
        size_t nl = strlen(e[i].name);
        if (nl > 11 && !strncmp(e[i].name, "lib/lua/", 8) && !strcmp(e[i].name + nl - 3, ".so")) {
            lua_pushliteral(L, "");
            lua_setfield(L, -2, e[i].name);
        }
    }
    lua_newtable(L);                        /* dirs */
    const cJSON *path = cJSON_GetObjectItemCaseSensitive(lua, "path");
    int k = 0;
    if (cJSON_IsArray(path)) {
        const cJSON *d;
        cJSON_ArrayForEach(d, path) {
            lua_pushstring(L, d->valuestring);
            lua_rawseti(L, -2, ++k);
        }
    } else {
        lua_pushstring(L, "src");
        lua_rawseti(L, -2, ++k);
        lua_pushstring(L, ".");
        lua_rawseti(L, -2, ++k);
    }
    lua_newtable(L);                        /* known */
    char names[256];
    snprintf(names, sizeof names, "%s", LUA_BUILTIN);
    for (char *t = strtok(names, " "); t; t = strtok(NULL, " ")) {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, t);
    }
    const cJSON *m;
    cJSON_ArrayForEach(m, cJSON_GetObjectItemCaseSensitive(lua, "modules")) {
        lua_pushboolean(L, 1);
        lua_setfield(L, -2, m->string);
    }
    if (lua_pcall(L, 3, 1, 0) != LUA_OK)
        die(lua_tostring(L, -1));
    lua_Integer nw = luaL_len(L, -1);
    for (lua_Integer w = 1; w <= nw; w++) {
        lua_rawgeti(L, -1, w);
        fprintf(stderr, "mkpack: %s: %s\n", strict ? "error" : "warning", lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    lua_close(L);
    if (strict && nw)
        die("a require is not found (--strict)");
}

static void check_manifest(const char *data, long len, const char **names, int nnames)
{
    cJSON *root = cJSON_ParseWithLength(data, (size_t)len);
    if (!root)
        die("the manifest is not valid JSON");
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!cJSON_IsString(type))
        die("the manifest has no \"type\"");
    /* "system": the Software Center may put its files into /usr/local
       instead (docs/manifest.md): for programs only. */
    const cJSON *sys = cJSON_GetObjectItemCaseSensitive(root, "system");
    if (sys && !cJSON_IsBool(sys))
        die("\"system\" must be true or false (true: its files work in /usr/local too)");
    if (cJSON_IsTrue(sys) && strcmp(type->valuestring, "native-app"))
        die("\"system\": true is for a native-app only");
    const cJSON *needs = cJSON_GetObjectItemCaseSensitive(root, "needs");
    if (needs && !cJSON_IsArray(needs))
        die("\"needs\" must be a list: [ { \"lib\": \"libfoo.so.1\", \"min\": \"1.2\" }, ... ]");
    const cJSON *nd;
    cJSON_ArrayForEach(nd, needs) {
        const cJSON *lib = cJSON_IsString(nd) ? nd : cJSON_GetObjectItemCaseSensitive(nd, "lib");
        const cJSON *min = cJSON_IsObject(nd) ? cJSON_GetObjectItemCaseSensitive(nd, "min") : NULL;
        if (!cJSON_IsString(lib) || !lib->valuestring[0] || lib->valuestring[0] == '/' ||
            strstr(lib->valuestring, "..") || strstr(lib->valuestring, "//"))
            die("each of \"needs\" names a library under /lib: \"libfoo.so.1\" or { \"lib\": \"libfoo.so.1\" }");
        if (min && (!cJSON_IsString(min) || !min->valuestring[0] ||
                    strspn(min->valuestring, "0123456789.") != strlen(min->valuestring)))
            die("a need's \"min\" is a release: \"1.2\"");
        if (nneeds_ok < 64 && !strchr(lib->valuestring, '/'))
            needs_ok[nneeds_ok++] = strdup(lib->valuestring);
    }
    if (!strcmp(type->valuestring, "library")) {
        int libs = 0;
        for (int i = 0; i < nnames; i++) {
            if (!strncmp(names[i], "lib/", 4) && names[i][4])
                libs++;
            else if (strncmp(names[i], "locale/", 7))
                fprintf(stderr, "mkpack: warning: %s is not in lib/: a library pack installs only "
                        "lib/ (into /lib)\n", names[i]);
        }
        if (!libs)
            die("a library pack needs its libraries in lib/ (lib/libfoo.so.1.0.0, lib/lua/vec.so)");
    }
    if (!strcmp(type->valuestring, "native-daemon")) {
        /* the daemon manager runs it (docs/daemons.md): a program in the pack */
        const cJSON *entry = cJSON_GetObjectItemCaseSensitive(root, "entry");
        const cJSON *exec = cJSON_GetObjectItemCaseSensitive(entry, "exec");
        if (!cJSON_IsString(exec) || !exec->valuestring[0])
            die("a native-daemon needs \"entry\": { \"exec\": \"<path in the pack>\" }");
        int found = 0;
        for (int i = 0; i < nnames; i++)
            found |= !strcmp(names[i], exec->valuestring);
        if (!found) {
            fprintf(stderr, "mkpack: the daemon's program '%s' is not in the pack\n", exec->valuestring);
            exit(1);
        }
        const cJSON *svc = cJSON_GetObjectItemCaseSensitive(root, "service");
        if (svc && !cJSON_IsObject(svc))
            die("\"service\" must be an object: { \"user\": ..., \"enable\": ..., \"restart\": ... }");
    }
    if (!strcmp(type->valuestring, "lua-app") || !strcmp(type->valuestring, "lua-daemon")) {
        /* a script on the system's /bin/lua; a lua-daemon's runs under the
           daemon manager (docs/daemons.md) */
        const cJSON *entry = cJSON_GetObjectItemCaseSensitive(root, "entry");
        const cJSON *script = cJSON_GetObjectItemCaseSensitive(entry, "script");
        if (!cJSON_IsString(script) || !script->valuestring[0])
            die("a Lua pack needs \"entry\": { \"script\": \"<path in the pack>\" }");
        const cJSON *term = cJSON_GetObjectItemCaseSensitive(root, "terminal");
        if (term && !cJSON_IsBool(term))
            die("\"terminal\" must be true or false (true: run in a Terminal window)");
        const cJSON *lua = cJSON_GetObjectItemCaseSensitive(root, "lua");
        const cJSON *ver = cJSON_GetObjectItemCaseSensitive(lua, "version");
        const cJSON *mods = cJSON_GetObjectItemCaseSensitive(lua, "modules");
        if (!cJSON_IsString(ver) || !ver->valuestring[0])
            die("a Lua pack needs \"lua\": { \"version\": \"5.5\", ... }");
        if (!cJSON_IsObject(mods))
            die("a Lua pack needs \"lua\": { \"modules\": { \"<name>\": \"<version>\", ... } }");
        const cJSON *m;
        cJSON_ArrayForEach(m, mods)
            if (!cJSON_IsString(m) || !m->valuestring[0]) {
                fprintf(stderr, "mkpack: module '%s' needs a version string\n", m->string);
                exit(1);
            }
        const cJSON *path = cJSON_GetObjectItemCaseSensitive(lua, "path");
        if (path && !cJSON_IsArray(path))
            die("\"lua\": { \"path\" } must be a list of the pack's folders: [\"src\", ...]");
        const cJSON *d;
        cJSON_ArrayForEach(d, path) {
            const char *dir = cJSON_IsString(d) ? d->valuestring : "";
            size_t dl = strlen(dir);
            if (!dl || dir[0] == '/' || strstr(dir, "..") || strpbrk(dir, ";?\\") || dl > 100) {
                fprintf(stderr, "mkpack: lua.path: '%s' is not a folder inside the pack\n", dir);
                exit(1);
            }
            int has = !strcmp(dir, ".");
            for (int i = 0; i < nnames && !has; i++)
                has = !strncmp(names[i], dir, dl) && names[i][dl] == '/';
            if (!has) {
                fprintf(stderr, "mkpack: lua.path: the folder '%s' has nothing in the pack\n", dir);
                exit(1);
            }
        }
        int found = 0;
        for (int i = 0; i < nnames; i++) {
            if (!strcmp(names[i], "bin/lua"))
                die("a Lua pack runs on the system /bin/lua: do not bundle bin/lua");
            if (!strcmp(names[i], script->valuestring))
                found = 1;
        }
        if (!found) {
            fprintf(stderr, "mkpack: the entry script '%s' is not in the pack\n", script->valuestring);
            exit(1);
        }
    }
    cJSON_Delete(root);
}

/* Sign SHA256SUMS with the minisign secret key at key_path (unencrypted:
   the build cannot stop to ask for a password). The trusted comment names
   the pack, "leptos-pack <name> <version>", which pkg checks against the
   manifest. Returns the length of the .minisig text written to out. */
static size_t sign_sums(const char *key_path, const char *manifest, uint32_t mlen, const char *sums, size_t sl,
                        char *out, size_t cap)
{
    long klen;
    char *ktext = (char *)read_file(key_path, &klen);
    struct minisig_seckey sk;
    uint8_t keyid[MINISIG_KEYID_SIZE], secret[MINISIG_SK_SIZE];
    if (minisig_parse_seckey(ktext, (size_t)klen, &sk) != MINISIG_OK)
        die("PACK_KEY is not a minisign secret key");
    if (sk.encrypted)
        die("PACK_KEY has a password; the pack key must have none (minisign -C -W)");
    if (minisig_seckey_open(&sk, NULL, 0, NULL, 0, keyid, secret) != MINISIG_OK)
        die("PACK_KEY cannot be opened");
    memset(ktext, 0, (size_t)klen);
    free(ktext);

    char *copy = malloc(mlen + 1);
    if (!copy)
        die("out of memory");
    memcpy(copy, manifest, mlen);
    copy[mlen] = 0;
    cJSON *root = cJSON_Parse(copy);
    const cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name");
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(root, "version");
    if (!cJSON_IsString(name) || !cJSON_IsString(version))
        die("the manifest needs a name and a version to be signed");
    char trusted[256];
    int tl = snprintf(trusted, sizeof trusted, "leptos-pack %s %s", name->valuestring, version->valuestring);
    cJSON_Delete(root);
    free(copy);
    if (tl < 0 || (size_t)tl >= sizeof trusted)
        die("the pack's name and version are too long");

    uint8_t hash[64];
    crypto_blake2b(hash, 64, (const uint8_t *)sums, sl);
    struct minisig_sig sig;
    if (minisig_sign(keyid, secret, hash, sizeof hash, 1, trusted, (size_t)tl, &sig) != MINISIG_OK)
        die("signing failed");
    crypto_wipe(secret, sizeof secret);
    char untrusted[64], hex[17];
    minisig_keyid_hex(keyid, hex);
    snprintf(untrusted, sizeof untrusted, "LeptOS pack signed by key %s", hex);
    size_t n = minisig_format_sig(&sig, untrusted, out, cap);
    if (n == 0)
        die("signature too long");
    return n;
}

/* The files to pack may also be in a list, "@<file>", a line for each: more
   than a command holds. Returns the arguments with the lists put in. */
static char **expand_lists(int *argc, char **argv)
{
    char **out = calloc((size_t)*argc + MAX_ENTRIES + 1, sizeof *out);
    int n = 0;
    if (!out)
        die("out of memory");
    for (int i = 0; i < *argc; i++) {
        if (i < 3 || argv[i][0] != '@') {
            out[n++] = argv[i];
            continue;
        }
        long len;
        char *data = (char *)read_file(argv[i] + 1, &len), *text = malloc((size_t)len + 1);
        if (!text)
            die("out of memory");
        memcpy(text, data, (size_t)len);
        text[len] = 0;
        free(data);
        for (char *l = strtok(text, "\r\n"); l; l = strtok(NULL, "\r\n")) {
            if (n > MAX_ENTRIES + i)        /* (the other arguments still need their room) */
                die("too many files for this pack");
            out[n++] = l;
        }
    }
    *argc = n;
    return out;
}

int main(int argc, char **argv)
{
    int test_unlisted = 0, strict = 0;
    while (argc > 1 && argv[1][0] == '-' && argv[1][1] == '-') {
        if (strcmp(argv[1], "--test-unlisted") == 0)
            test_unlisted = 1;
        else if (strcmp(argv[1], "--strict") == 0)
            strict = 1;
        else if (strncmp(argv[1], "--needs-ok=", 11) == 0 && nneeds_ok < 64)
            needs_ok[nneeds_ok++] = argv[1] + 11;
        else
            break;
        argv++;
        argc--;
    }
    if (argc < 3)
        die("usage: mkpack [--strict] [--test-unlisted] [--needs-ok=<lib>] <out.lapp> <manifest.json> [<archive-path>=<host-path> | @<list> ...]");
    argv = expand_lists(&argc, argv);
    crc_init();

    static struct entry entries[MAX_ENTRIES];
    int n = 0;

    /* The manifest is always the first entry, named "manifest.json". */
    long mlen;
    entries[n].name = "manifest.json";
    entries[n].data = read_file(argv[2], &mlen);
    entries[n].len = (uint32_t)mlen;
    entries[n].crc = crc32_of(entries[n].data, entries[n].len);
    n++;

    for (int i = 3; i < argc; i++) {
        if (n >= MAX_ENTRIES - 2)       /* room for SHA256SUMS and its signature */
            die("too many files for this pack");
        char *eq = strchr(argv[i], '=');
        if (!eq || eq == argv[i])
            die("each payload argument must be <archive-path>=<host-path>");
        *eq = '\0';
        const char *arcname = argv[i];
        const char *hostpath = eq + 1;
        if (arcname[0] == '/' || strstr(arcname, ".."))
            die("archive paths must be relative and must not contain '..'");
        if (strlen(arcname) > NAME_MAX_LEN)
            die("a path in a pack has at most 95 characters");
        long len;
        entries[n].name = arcname;
        entries[n].data = read_file(hostpath, &len);
        entries[n].len = (uint32_t)len;
        entries[n].crc = crc32_of(entries[n].data, entries[n].len);
        n++;
    }

    const char *names[MAX_ENTRIES];
    for (int i = 1; i < n; i++)
        names[i - 1] = entries[i].name;
    check_manifest((const char *)entries[0].data, (long)entries[0].len, names, n - 1);
    {
        cJSON *root = cJSON_ParseWithLength((const char *)entries[0].data, entries[0].len);
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
        if (cJSON_IsString(type) && (!strcmp(type->valuestring, "lua-app") || !strcmp(type->valuestring, "lua-daemon")))
            check_lua(cJSON_GetObjectItemCaseSensitive(root, "lua"), entries, n, strict);
        cJSON_Delete(root);
    }
    for (int i = 1; i < n; i++)
        check_form(entries[i].name, entries[i].data, entries[i].len);
    int native_warnings = 0;
    for (int i = 1; i < n; i++)
        native_warnings += check_native(entries, n, &entries[i], strict);
    if (strict && native_warnings)
        die("a needed library is not found (--strict)");

    /* A SHA256SUMS entry over every other entry, so the installer can verify
       the pack's contents. It is not listed in itself. --test-unlisted
       leaves the last file out, for pkg's boot test of exactly that. */
    static char sums[MAX_ENTRIES * (64 + 2 + NAME_MAX_LEN) + 1];
    size_t sl = 0;
    for (int i = 0; i < n - (test_unlisted && n > 1 ? 1 : 0); i++) {
        uint8_t d[SHA256_SIZE];
        sha256(entries[i].data, entries[i].len, d);
        for (int b = 0; b < SHA256_SIZE; b++)
            sl += (size_t)sprintf(sums + sl, "%02x", d[b]);
        sl += (size_t)sprintf(sums + sl, " %s\n", entries[i].name);
    }
    entries[n].name = "SHA256SUMS";
    entries[n].data = (uint8_t *)sums;
    entries[n].len = (uint32_t)sl;
    entries[n].crc = crc32_of(entries[n].data, entries[n].len);
    n++;

    /* Signed: SHA256SUMS.minisig, a minisign signature of SHA256SUMS by the
       key in $PACK_KEY (mk/tools.mk: made once per build machine). As
       SHA256SUMS holds the hash of every other entry, it covers the pack. */
    static char sig_text[1024];
    const char *key = getenv("PACK_KEY");
    if (key && *key) {
        size_t sigl = sign_sums(key, (const char *)entries[0].data, entries[0].len, sums, sl, sig_text,
                                sizeof sig_text);
        entries[n].name = "SHA256SUMS.minisig";
        entries[n].data = (uint8_t *)sig_text;
        entries[n].len = (uint32_t)sigl;
        entries[n].crc = crc32_of(entries[n].data, entries[n].len);
        n++;
    }

    FILE *out = fopen(argv[1], "wb");
    if (!out)
        die("cannot create the output pack");

    for (int i = 0; i < n; i++)
        write_local(out, &entries[i]);

    uint32_t cd_start = (uint32_t)ftell(out);
    for (int i = 0; i < n; i++)
        write_central(out, &entries[i]);
    uint32_t cd_size = (uint32_t)ftell(out) - cd_start;

    put32(out, 0x06054b50);     /* end of central directory signature */
    put16(out, 0);              /* this disk number */
    put16(out, 0);              /* disk with central directory */
    put16(out, (uint16_t)n);    /* entries on this disk */
    put16(out, (uint16_t)n);    /* total entries */
    put32(out, cd_size);
    put32(out, cd_start);
    put16(out, 0);              /* archive comment length */

    if (ferror(out))
        die("error writing the pack");
    fclose(out);

    fprintf(stderr, "mkpack: %s: %d entries (stored)", argv[1], n);
    for (int i = 0; i < n; i++)
        fprintf(stderr, "; %s (%u bytes)", entries[i].name, entries[i].len);
    fprintf(stderr, "\n");
    return 0;
}
