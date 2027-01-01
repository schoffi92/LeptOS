/*
 * cmod.c - a Lua C module for the boot test (luapack/cmodtest.lua): built
 * as share/luapack/lib/lua/cmod.so (src/user/apps/lua/app.mk), loaded by
 * require "cmod" through Lua's dlopen loader (LP4).
 *
 * What a C module needs to do, once each: functions with checked
 * arguments, an error raised, a userdata with methods and a __gc, a call
 * back into Lua, a value of its own (_VERSION), and a second module in the
 * same file (require "cmod.extra": luaopen_cmod_extra, found by Lua's
 * "all in one" searcher).
 */
#include <string.h>

#include "lua.h"
#include "lauxlib.h"

static int collected;                   /* counters __gc has seen */

static int add(lua_State *L)
{
    lua_Number a = luaL_checknumber(L, 1), b = luaL_checknumber(L, 2);
    lua_pushnumber(L, a + b);
    return 1;
}

static int greet(lua_State *L)
{
    const char *name = luaL_optstring(L, 1, "world");
    lua_pushfstring(L, "hello, %s", name);
    return 1;
}

static int fail(lua_State *L)
{
    return luaL_error(L, "cmod: failed on purpose (%d)", (int)luaL_optinteger(L, 1, 0));
}

/* call(f, ...): f(...) from C, its results returned */
static int call(lua_State *L)
{
    luaL_checktype(L, 1, LUA_TFUNCTION);
    int n = lua_gettop(L) - 1;
    lua_call(L, n, LUA_MULTRET);
    return lua_gettop(L);
}

/* ---- a counter: a userdata with methods ---------------------------------- */

#define COUNTER "cmod.counter"

typedef struct { lua_Integer value; } counter;

static int counter_new(lua_State *L)
{
    counter *c = lua_newuserdatauv(L, sizeof *c, 0);
    c->value = luaL_optinteger(L, 1, 0);
    luaL_setmetatable(L, COUNTER);
    return 1;
}

static int counter_inc(lua_State *L)
{
    counter *c = luaL_checkudata(L, 1, COUNTER);
    c->value += luaL_optinteger(L, 2, 1);
    lua_settop(L, 1);
    return 1;                           /* itself: c:inc():inc() */
}

static int counter_get(lua_State *L)
{
    lua_pushinteger(L, ((counter *)luaL_checkudata(L, 1, COUNTER))->value);
    return 1;
}

static int counter_tostring(lua_State *L)
{
    lua_pushfstring(L, "counter(%I)", ((counter *)luaL_checkudata(L, 1, COUNTER))->value);
    return 1;
}

static int counter_gc(lua_State *L)
{
    (void)L;
    collected++;
    return 0;
}

static int get_collected(lua_State *L)
{
    lua_pushinteger(L, collected);
    return 1;
}

int luaopen_cmod(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "inc", counter_inc }, { "get", counter_get }, { NULL, NULL },
    };
    static const luaL_Reg meta[] = {
        { "__tostring", counter_tostring }, { "__gc", counter_gc }, { NULL, NULL },
    };
    static const luaL_Reg funcs[] = {
        { "add", add }, { "greet", greet }, { "fail", fail }, { "call", call },
        { "counter", counter_new }, { "collected", get_collected }, { NULL, NULL },
    };
    luaL_newmetatable(L, COUNTER);
    luaL_setfuncs(L, meta, 0);
    luaL_newlib(L, methods);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);

    luaL_newlib(L, funcs);
    lua_pushliteral(L, "1.0");
    lua_setfield(L, -2, "_VERSION");
    return 1;
}

int luaopen_cmod_extra(lua_State *L)
{
    lua_createtable(L, 0, 1);
    lua_pushinteger(L, 42);
    lua_setfield(L, -2, "answer");
    return 1;
}
