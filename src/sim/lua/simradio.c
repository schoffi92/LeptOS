/*
 * simradio.c: audio.radio and audio.resolve until the simulator has the
 * network (luaradio.c needs libcurl and LeptOS's sockets).
 *
 * A radio here is a station that cannot be reached, as luaradio.c reports
 * one: r:state() is "connecting" at first, then "error" with a message
 * saying why; r:read() gives "" while connecting, then nil. So a player
 * meets the same states as on LeptOS with no network. audio.resolve
 * answers nil and that message.
 */
#include "lauxlib.h"
#include "lua.h"

#define WHY "internet radio is not in the simulator yet"
#define META "simradio"

struct radio { int asked; };            /* a state() call or two: connecting */

static struct radio *get(lua_State *L)
{
    return luaL_checkudata(L, 1, META);
}

static int failed(struct radio *r)
{
    return r->asked++ > 0;
}

static int r_state(lua_State *L)
{
    if (!failed(get(L))) {
        lua_pushliteral(L, "connecting");
        return 1;
    }
    lua_pushliteral(L, "error");
    lua_pushliteral(L, WHY);
    return 2;
}

static int r_read(lua_State *L)
{
    if (!failed(get(L)))
        lua_pushliteral(L, "");
    else
        lua_pushnil(L);
    return 1;
}

static int r_nil(lua_State *L)
{
    get(L);
    lua_pushnil(L);
    return 1;
}

static int r_station(lua_State *L)
{
    get(L);
    lua_newtable(L);
    return 1;
}

static int r_close(lua_State *L)
{
    get(L);
    return 0;
}

static int l_radio(lua_State *L)
{
    luaL_checkstring(L, 1);
    struct radio *r = lua_newuserdatauv(L, sizeof *r, 0);
    r->asked = 0;
    luaL_setmetatable(L, META);
    return 1;
}

static int l_resolve(lua_State *L)
{
    luaL_checkstring(L, 1);
    lua_pushnil(L);
    lua_pushliteral(L, WHY);
    return 2;
}

void luaradio_open(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "state", r_state }, { "read", r_read }, { "info", r_nil }, { "title", r_nil },
        { "station", r_station }, { "close", r_close }, { NULL, NULL },
    };
    luaL_newmetatable(L, META);
    luaL_newlib(L, methods);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);
    lua_pushcfunction(L, l_radio);
    lua_setfield(L, -2, "radio");
    lua_pushcfunction(L, l_resolve);
    lua_setfield(L, -2, "resolve");
}
