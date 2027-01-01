/*
 * luadaemon.c - require "daemon": a daemon in Lua (docs/daemons.md), on
 * libdaemon (lib/daemon/ldaemon.h).
 *
 *   local daemon = require "daemon"
 *
 *   function daemon.on_start()  daemon.every(10000, tick) end
 *   function daemon.on_pause()  daemon.log("pausing")     end
 *   function daemon.on_resume() daemon.log("resumed")     end
 *   function daemon.on_stop()   daemon.log("bye")         end
 *
 * The script only defines what it wants; a lua-daemon pack's script is run
 * by svcd as /bin/lua --daemon <pack> <script> (main.c), which starts the
 * loop when the script has ended. A script run by hand ends with
 * daemon.run() itself.
 *
 *   daemon.on_start, on_stop, on_pause, on_resume   the four events, any
 *       of them left out: nothing to do. on_start returning false (or
 *       failing) ends the daemon with status 1.
 *   daemon.every(ms, fn) -> id      fn() every ms milliseconds
 *   daemon.after(ms, fn) -> id      fn() once, after ms
 *   daemon.cancel(id)
 *   daemon.log(...)                 a time-stamped line in the log (its
 *                                   values with tostring, between spaces)
 *   daemon.name()                   the service's name ("" by hand)
 *   daemon.quit([status])           end the loop (on_stop is not called)
 *   daemon.run() -> status          the loop (by hand; once)
 *
 * The callbacks run from libdaemon's loop, one at a time: an error in one
 * is logged and the daemon goes on (except in on_start).
 */

#include <stdlib.h>
#include <string.h>

#include "lua.h"
#include "lauxlib.h"
#include "ldaemon.h"
#include "luamods.h"

#define TIMERS 32

static lua_State *DL;                   /* the main thread: timers run on it. Not the
                                           one that started them: a coroutine ends */
static int modref = LUA_NOREF;          /* the module table, in the registry */
static int ran, run_status;

static struct timer {
    int id;                             /* libdaemon's; 0: free */
    int ref;                            /* the function, in the registry */
    int once;
} timers[TIMERS];

/*
 * Call daemon.<name>() -- one of the four events -- from libdaemon's loop.
 *
 * L is the daemon's state; the module table is in the registry at modref
 * (lua_rawgeti(L, LUA_REGISTRYINDEX, modref) pushes it). Return:
 *
 *   0  done: the function ran and did not return false -- or the script
 *      did not define it (nil), which means "nothing to do"
 *   1  it failed: it raised an error, or it returned exactly false, or
 *      daemon.<name> is something other than a function
 *
 * On a failure, write one line to the log with ldaemon_log saying which
 * event failed and why (the error message), e.g.
 *     "on_pause failed: script.lua:12: attempt to index a nil value"
 * Use lua_pcall, so an error does not end the daemon, and leave the
 * stack as you found it (lua_gettop at the start, lua_settop at the end).
 */
static int call_event(lua_State *L, const char *name)
{
    if (name == NULL || name[0] == 0) {
        return 1;
    }

    int top = lua_gettop(L);

    lua_rawgeti(L, LUA_REGISTRYINDEX, modref);
    if (lua_isnil(L, -1)) {
        lua_settop(L, top);
        return 0;
    }

    // Find daemon.<name>
    lua_getfield(L, -1, name);
    if (lua_isnil(L, -1)) {
        lua_settop(L, top);
        return 0;
    }

    const char* typename = luaL_typename(L, -1);

    // daemon.<name> is not a function
    if (!lua_isfunction(L, -1)) {
        // Log that it is not a function
        ldaemon_log("%s failed: it is a %s, not a function", name, typename);
        lua_settop(L, top);
        return 1;
    }

    int r = lua_pcall(L, 0, 1, 0);
    if (r != LUA_OK) {
        ldaemon_log("%s failed: %s", name, lua_tostring(L, -1) ? lua_tostring(L, -1) : "(no message)");
        lua_settop(L, top);
        return 1;
    }

    if (lua_isboolean(L, -1) && !lua_toboolean(L, -1)) {
        ldaemon_log("%s failed", name);
        lua_settop(L, top);
        return 1;
    }

    lua_settop(L, top);
    return 0;
}

/* ---- the events, as libdaemon calls them -------------------------------- */

static int ev_start(void *ud)
{
    return call_event(ud, "on_start");
}

static void ev_stop(void *ud)
{
    call_event(ud, "on_stop");
}

static void ev_pause(void *ud)
{
    call_event(ud, "on_pause");
}

static void ev_resume(void *ud)
{
    call_event(ud, "on_resume");
}

/* ---- timers ------------------------------------------------------------- */

static void drop_timer(struct timer *t)
{
    luaL_unref(DL, LUA_REGISTRYINDEX, t->ref);
    t->id = 0;
    t->ref = LUA_NOREF;
}

static void on_timer(void *ud)
{
    struct timer *t = ud;
    lua_State *L = DL;
    int top = lua_gettop(L);
    lua_rawgeti(L, LUA_REGISTRYINDEX, t->ref);
    if (t->once)
        drop_timer(t);                  /* before the call: it may add another */
    if (lua_pcall(L, 0, 0, 0) != LUA_OK)
        ldaemon_log("a timer failed: %s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "(no message)");
    lua_settop(L, top);
}

static int add_timer(lua_State *L, int once)
{
    lua_Integer ms = luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    luaL_argcheck(L, ms >= 1 && ms <= 0x7fffffff, 1, "milliseconds: 1 or more");
    struct timer *t = NULL;
    for (int i = 0; i < TIMERS && !t; i++)
        if (!timers[i].id)
            t = &timers[i];
    if (!t)
        return luaL_error(L, "too many timers (%d)", TIMERS);
    lua_pushvalue(L, 2);
    t->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    t->once = once;
    t->id = once ? ldaemon_after((unsigned)ms, on_timer, t) : ldaemon_every((unsigned)ms, on_timer, t);
    if (t->id < 0) {
        luaL_unref(L, LUA_REGISTRYINDEX, t->ref);
        t->id = 0;
        return luaL_error(L, "too many timers");
    }
    lua_pushinteger(L, t->id);
    return 1;
}

static int d_every(lua_State *L)
{
    return add_timer(L, 0);
}

static int d_after(lua_State *L)
{
    return add_timer(L, 1);
}

static int d_cancel(lua_State *L)
{
    lua_Integer id = luaL_checkinteger(L, 1);
    for (int i = 0; i < TIMERS; i++)
        if (timers[i].id && timers[i].id == id) {
            ldaemon_cancel(timers[i].id);
            drop_timer(&timers[i]);
        }
    return 0;
}

/* ---- the rest ----------------------------------------------------------- */

static int d_log(lua_State *L)
{
    int n = lua_gettop(L);              /* before buffinit, which may push a box */
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; i++) {
        if (i > 1)
            luaL_addchar(&b, ' ');
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    ldaemon_log("%s", lua_tostring(L, -1));
    return 0;
}

static int d_name(lua_State *L)
{
    lua_pushstring(L, ldaemon_name());
    return 1;
}

static int d_quit(lua_State *L)
{
    ldaemon_quit((int)luaL_optinteger(L, 1, 0));
    return 0;
}

static int d_run(lua_State *L)
{
    if (ran)
        return luaL_error(L, "daemon.run: the daemon loop has already run");
    ran = 1;
    struct ldaemon_events ev = {
        .on_start = ev_start, .on_stop = ev_stop, .on_pause = ev_pause, .on_resume = ev_resume,
    };
    run_status = ldaemon_run(&ev, L);
    lua_pushinteger(L, run_status);
    return 1;
}

/* /bin/lua --daemon, once the script has ended (main.c): the loop, unless
   the script ran it itself. -1 if the script never required "daemon". */
int luadaemon_finish(lua_State *L)
{
    if (modref == LUA_NOREF)
        return -1;
    if (!ran) {
        lua_pushcfunction(L, d_run);
        if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
            ldaemon_log("%s", lua_tostring(L, -1) ? lua_tostring(L, -1) : "the loop failed");
            return 1;
        }
    }
    return run_status;
}

int luaopen_daemon(lua_State *L)
{
    static const luaL_Reg fns[] = {
        { "every", d_every }, { "after", d_after }, { "cancel", d_cancel }, { "log", d_log },
        { "name", d_name },   { "quit", d_quit },   { "run", d_run },       { NULL, NULL },
    };
    luaL_newlib(L, fns);
    lua_pushliteral(L, LUAMOD_DAEMON_VERSION);
    lua_setfield(L, -2, "_VERSION");
    lua_pushvalue(L, -1);
    modref = luaL_ref(L, LUA_REGISTRYINDEX);
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_MAINTHREAD);
    DL = lua_tothread(L, -1);
    lua_pop(L, 1);
    return 1;
}
