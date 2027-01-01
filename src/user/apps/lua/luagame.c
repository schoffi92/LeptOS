/*
 * luagame.c - require "game": libgame for Lua games (lgame.h,
 * docs/games.md, docs/lua_api.md).
 *
 *   local game = require "game"
 *   game.init()                          -- which game: from applaunch
 *   game.unlock("first_win")             -- true if newly; a toast
 *   game.progress("hundred_laps", laps)
 *   game.add_stat("laps", 1)
 *   local f = io.open(game.save_path("slot1.sav"), "w")
 *
 * Ids and stat names are strings; numbers are integers. Asking about an
 * achievement the pack does not declare returns nil and a reason.
 */

#include <string.h>
#include "lauxlib.h"
#include "lua.h"
#include "lgame.h"
#include "luamods.h"

static int fail(lua_State *L, const char *why)
{
    lua_pushnil(L);
    lua_pushstring(L, why);
    return 2;
}

/* 1 / 0 / -1 as true / false / nil, "no such achievement". */
static int tri(lua_State *L, int r)
{
    if (r < 0) return fail(L, "no such achievement");
    lua_pushboolean(L, r);
    return 1;
}

static int l_init(lua_State *L)
{
    if (lgame_init(luaL_optstring(L, 1, NULL)) != 0)
        return fail(L, "not a known game (started without applaunch? pass its name)");
    lua_pushboolean(L, 1);
    return 1;
}

static int l_name(lua_State *L) { lua_pushstring(L, lgame_name()); return 1; }
static int l_unlock(lua_State *L) { return tri(L, lgame_unlock(luaL_checkstring(L, 1))); }
static int l_unlocked(lua_State *L) { return tri(L, lgame_unlocked(luaL_checkstring(L, 1))); }

static int l_progress(lua_State *L)
{
    return tri(L, lgame_progress(luaL_checkstring(L, 1), (int)luaL_checkinteger(L, 2)));
}

static int l_reset(lua_State *L)
{
    if (lgame_reset(luaL_optstring(L, 1, NULL)) != 0) return fail(L, "no such achievement");
    lua_pushboolean(L, 1);
    return 1;
}

static int l_stat(lua_State *L) { lua_pushinteger(L, lgame_stat(luaL_checkstring(L, 1))); return 1; }

static int l_set_stat(lua_State *L)
{
    if (lgame_stat_set(luaL_checkstring(L, 1), luaL_checkinteger(L, 2)) != 0)
        return fail(L, "a bad stat name, or no game");
    lua_pushboolean(L, 1);
    return 1;
}

static int l_add_stat(lua_State *L)
{
    lua_pushinteger(L, lgame_stat_add(luaL_checkstring(L, 1), luaL_optinteger(L, 2, 1)));
    return 1;
}

static int l_max_stat(lua_State *L)
{
    lua_pushboolean(L, lgame_stat_max(luaL_checkstring(L, 1), luaL_checkinteger(L, 2)));
    return 1;
}

static int l_min_stat(lua_State *L)
{
    lua_pushboolean(L, lgame_stat_min(luaL_checkstring(L, 1), luaL_checkinteger(L, 2)));
    return 1;
}

static int l_save_dir(lua_State *L) { lua_pushstring(L, lgame_save_dir()); return 1; }
static int l_save_path(lua_State *L) { lua_pushstring(L, lgame_save_path(luaL_checkstring(L, 1))); return 1; }

/* The running game's record, or game `name`'s (opened for this call). */
static LGame *record(lua_State *L, int arg, int *opened)
{
    const char *name = luaL_optstring(L, arg, NULL);
    *opened = 0;
    if (!name || !strcmp(name, lgame_name())) return lgame_current();
    LGame *g = lgame_open(name);
    *opened = g != NULL;
    return g;
}

/* game.achievements([name]): { {id=, title=, description=, icon=, hidden=,
   goal=, progress=, unlocked=<time or false>}, ... } in the pack's order. */
static int l_achievements(lua_State *L)
{
    int opened;
    LGame *g = record(L, 1, &opened);
    if (!g) return fail(L, "no such game");
    lua_createtable(L, lgame_count(g), 0);
    LGameAchievement a;
    for (int i = 0; lgame_get(g, i, &a) == 0; i++) {
        lua_createtable(L, 0, 8);
        lua_pushstring(L, a.id);          lua_setfield(L, -2, "id");
        lua_pushstring(L, a.title);       lua_setfield(L, -2, "title");
        lua_pushstring(L, a.description); lua_setfield(L, -2, "description");
        lua_pushstring(L, a.icon);        lua_setfield(L, -2, "icon");
        lua_pushboolean(L, a.hidden);     lua_setfield(L, -2, "hidden");
        lua_pushinteger(L, a.goal);       lua_setfield(L, -2, "goal");
        lua_pushinteger(L, a.progress);   lua_setfield(L, -2, "progress");
        if (a.unlocked) lua_pushinteger(L, a.unlocked); else lua_pushboolean(L, 0);
        lua_setfield(L, -2, "unlocked");
        lua_rawseti(L, -2, i + 1);
    }
    if (opened) lgame_close(g);
    return 1;
}

/* game.info([name]): { title=, achievements=, unlocked=, played=<seconds>,
   times=, last=<time or false>, running=<since or false> }. */
static int l_info(lua_State *L)
{
    int opened;
    LGame *g = record(L, 1, &opened);
    if (!g) return fail(L, "no such game");
    lua_createtable(L, 0, 7);
    lua_pushstring(L, lgame_title(g));            lua_setfield(L, -2, "title");
    lua_pushinteger(L, lgame_count(g));           lua_setfield(L, -2, "achievements");
    lua_pushinteger(L, lgame_unlocked_count(g));  lua_setfield(L, -2, "unlocked");
    lua_pushinteger(L, lgame_time_played(g));     lua_setfield(L, -2, "played");
    lua_pushinteger(L, lgame_times_played(g));    lua_setfield(L, -2, "times");
    long long last = lgame_last_played(g), since = 0;
    if (last) lua_pushinteger(L, last); else lua_pushboolean(L, 0);
    lua_setfield(L, -2, "last");
    if (lgame_running(g, &since)) lua_pushinteger(L, since); else lua_pushboolean(L, 0);
    lua_setfield(L, -2, "running");
    if (opened) lgame_close(g);
    return 1;
}

int luaopen_game(lua_State *L)
{
    static const luaL_Reg functions[] = {
        { "init", l_init },           { "name", l_name },
        { "unlock", l_unlock },       { "progress", l_progress },
        { "unlocked", l_unlocked },   { "reset", l_reset },
        { "stat", l_stat },           { "set_stat", l_set_stat },
        { "add_stat", l_add_stat },   { "max_stat", l_max_stat },
        { "min_stat", l_min_stat },
        { "save_dir", l_save_dir },   { "save_path", l_save_path },
        { "achievements", l_achievements }, { "info", l_info },
        { NULL, NULL }
    };
    luaL_newlib(L, functions);
    lua_pushstring(L, LUAMOD_GAME_VERSION);
    lua_setfield(L, -2, "_VERSION");
    return 1;
}
