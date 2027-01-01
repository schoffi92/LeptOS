/*
 * luamods.h - the versions of LeptOS's own Lua modules.
 *
 * Each module sets its version as `_VERSION` in its table (gfx._VERSION), and
 * /bin/lua checks a lua-app pack's declared needs against the same values
 * (main.c). Bump the minor version when the API only grows (a pack made for
 * 1.1 still runs on 1.2), the major when it changes or loses something, so
 * packs made for the old API get the "different Lua runtime" warning.
 */
#ifndef LUAMODS_H
#define LUAMODS_H

#define LUAMOD_TERM_VERSION "1.1"   /* 1.1: term.keys (modifiers, F-keys) */
#define LUAMOD_GFX_VERSION  "1.91"  /* 1.1: gfx.form; 1.2: wait(ms), clock,
                                       trapezoid, ellipse, clip (for games);
                                       1.3: resizable windows, "resize" events;
                                       1.4: screen, modes, setmode, "screen" events;
                                       1.5: gfx.wait over all the windows, gfx.theme,
                                       w:uifont, "look" events;
                                       1.6: mouse wheel and middle button, image
                                       methods size/rotate/flip/scale, loadimage's
                                       pixel limit; 1.7: gfx.screenshot,
                                       img:savepng; 1.8: game pads (gfx.pads,
                                       gfx.pad, gfx.rumble); 1.9: gfx.notify;
                                       1.91: gfx.clipimage, img:copy
                                       (not 1.10: scripts compare it as a number) */
#define LUAMOD_ZIP_VERSION  "1.0"
#define LUAMOD_SYS_VERSION  "1.8"   /* 1.1: lang; 1.2: gettext; 1.3: dir; 1.4: clipboard;
                                       1.5: modules; 1.6: clipboard to 4096 bytes;
                                       1.7: dir gives times; 1.8: savefile */
#define LUAMOD_AUDIO_VERSION "1.4"   /* 1.1: audio.load (decoders), audio.levels;
                                       1.2: audio.radio, audio.resolve; 1.3: audio.eq;
                                       1.4: audio.clipboard, audio.setclipboard */
#define LUAMOD_MGF_VERSION  "1.0"   /* MGF's widgets (luamgf.c) */
#define LUAMOD_GAME_VERSION "1.0"   /* libgame: achievements, stats, saves (luagame.c) */
#define LUAMOD_DAEMON_VERSION "1.0" /* a daemon's events and timers (luadaemon.c) */
#define LUAMOD_APP_VERSION    "1.0" /* an app's name, files, settings, loop (luaapp.c, app.lua;
                                       app._VERSION must say the same) */
#define LUAMOD_TEST_VERSION   "1.0" /* unit tests, lua --test (luaapp.c, test.lua) */

/* sys.modules (luasys.c): pushes a list of the modules built into
   /bin/lua and Lua's own, { { name =, version =, kind = "built-in" or
   "standard" }, ... } (main.c, from what it offers manifests). */
struct lua_State;
void luamod_push_builtin(struct lua_State *L);

#endif
