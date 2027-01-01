/*
 * luaapp.c - require "app" and require "test" (docs/lua_api.md): modules
 * written in Lua, apps/lua/app.lua and test.lua, compiled into /bin/lua as
 * strings (tools/lua2c.sh makes app_lua.c and test_lua.c at build time).
 * Loading one runs its chunk, which returns the module table.
 *
 * Errors in them name "[app.lua]" or "[test.lua]" and the line in the file.
 */

#include <string.h>

#include "lua.h"
#include "lauxlib.h"
#include "luamods.h"

#include "app_lua.c"                    /* static const char app_lua[] */
#include "test_lua.c"                   /* static const char test_lua[] */

static int load(lua_State *L, const char *text, size_t len, const char *name)
{
    if (luaL_loadbufferx(L, text, len, name, "t") != LUA_OK)
        return lua_error(L);
    lua_call(L, 0, 1);
    return 1;
}

int luaopen_app(lua_State *L)  { return load(L, app_lua, sizeof app_lua - 1, "=[app.lua]"); }
int luaopen_test(lua_State *L) { return load(L, test_lua, sizeof test_lua - 1, "=[test.lua]"); }
