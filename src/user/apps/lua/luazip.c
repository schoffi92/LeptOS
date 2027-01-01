/*
 * zip - a Lua module for reading zip archives (and therefore .epub files),
 * backed by miniz (third_party/miniz). Read-only.
 *
 *   local zip = require "zip"
 *   local a = assert(zip.open("/home/jack/book.epub"))
 *   local opf = a:read("META-INF/container.xml")   -- the file's bytes, inflated
 *   for _, name in ipairs(a:names()) do print(name) end
 *   a:close()
 *
 * The whole archive is read into memory once (epubs are small), then miniz
 * reads its central directory and inflates entries on demand.
 *
 * Methods on an archive:
 *   a:read(name)   -> string (the entry's bytes), or nil, error
 *   a:names()      -> array of every entry name
 *   a:exists(name) -> boolean
 *   a:close()
 *
 * Linked into /bin/lua (there is no dlopen), found by require("zip") through
 * package.preload (main.c).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lauxlib.h"
#include "lua.h"

#include "miniz.h"
#include "luamods.h"

#define ARCHIVE_MT "zip.archive"

struct luazip {
    mz_zip_archive zip;
    void *bytes;            /* the archive, held while open */
    int open;
};

static struct luazip *checkzip(lua_State *L)
{
    struct luazip *z = luaL_checkudata(L, 1, ARCHIVE_MT);
    if (!z->open)
        luaL_error(L, "the archive is closed");
    return z;
}

/* Read a whole file into a malloc'd buffer; *len gets its size. */
static void *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long n = ftell(f);
    if (n < 0) { fclose(f); return NULL; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return NULL; }
    void *buf = malloc((size_t)n ? (size_t)n : 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    if (got != (size_t)n) { free(buf); return NULL; }
    *len = (size_t)n;
    return buf;
}

static int l_open(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);

    size_t len = 0;
    void *bytes = read_file(path, &len);
    if (!bytes) {
        lua_pushnil(L);
        lua_pushfstring(L, "cannot read '%s'", path);
        return 2;
    }

    struct luazip *z = lua_newuserdatauv(L, sizeof *z, 0);
    memset(z, 0, sizeof *z);
    luaL_setmetatable(L, ARCHIVE_MT);

    if (!mz_zip_reader_init_mem(&z->zip, bytes, len, 0)) {
        free(bytes);
        lua_pushnil(L);
        lua_pushfstring(L, "'%s' is not a valid zip archive", path);
        return 2;
    }
    z->bytes = bytes;
    z->open = 1;
    return 1;
}

static int l_read(lua_State *L)
{
    struct luazip *z = checkzip(L);
    const char *name = luaL_checkstring(L, 2);

    size_t size = 0;
    void *data = mz_zip_reader_extract_file_to_heap(&z->zip, name, &size, 0);
    if (!data) {
        lua_pushnil(L);
        lua_pushfstring(L, "no entry '%s' in the archive", name);
        return 2;
    }
    lua_pushlstring(L, (const char *)data, size);
    mz_free(data);
    return 1;
}

static int l_exists(lua_State *L)
{
    struct luazip *z = checkzip(L);
    const char *name = luaL_checkstring(L, 2);
    lua_pushboolean(L, mz_zip_reader_locate_file(&z->zip, name, NULL, 0) >= 0);
    return 1;
}

static int l_names(lua_State *L)
{
    struct luazip *z = checkzip(L);
    mz_uint n = mz_zip_reader_get_num_files(&z->zip);
    lua_createtable(L, (int)n, 0);
    int k = 0;
    for (mz_uint i = 0; i < n; i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&z->zip, i, &st))
            continue;
        lua_pushstring(L, st.m_filename);
        lua_rawseti(L, -2, ++k);
    }
    return 1;
}

static int l_close(lua_State *L)
{
    struct luazip *z = luaL_checkudata(L, 1, ARCHIVE_MT);
    if (z->open) {
        mz_zip_reader_end(&z->zip);
        free(z->bytes);
        z->bytes = NULL;
        z->open = 0;
    }
    return 0;
}

int luaopen_zip(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "read", l_read },     { "names", l_names },
        { "exists", l_exists }, { "close", l_close },
        { NULL, NULL },
    };
    luaL_newmetatable(L, ARCHIVE_MT);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, l_close);
    lua_setfield(L, -2, "__gc");
    luaL_setfuncs(L, methods, 0);
    lua_pop(L, 1);

    static const luaL_Reg functions[] = {
        { "open", l_open }, { NULL, NULL },
    };
    luaL_newlib(L, functions);
    lua_pushliteral(L, LUAMOD_ZIP_VERSION);
    lua_setfield(L, -2, "_VERSION");
    return 1;
}
