/*
 * gfx - a Lua module for graphical windows, wrapping libgfx (lib/gfx.h).
 * It lets a Lua script open a window, draw into it, and read mouse and
 * keyboard events -- enough for a small GUI app such as the calculator.
 *
 *   local gfx = require "gfx"
 *   local w = assert(gfx.open(240, 320, "Calc"))
 *   -- gfx.open(w, h, title, { resizable = true }): the window can be
 *   -- maximised; a "resize" event then gives its new size (gfx 1.3)
 *   -- { x = 100, y = 80 }: where its inside's top-left should go on the
 *   -- screen (gfx 1.5); the title bar and border are above and around it
 *   w:fill(0, 0, 240, 320, 0x101418)        -- a filled rectangle
 *   w:text(8, 8, "hello", 0xFFFFFF, 2)       -- text (scale optional, default 1)
 *   w:show()                                 -- push what was drawn to the screen
 *   local e = w:wait()                       -- the next event (a table, see below)
 *   w:close()
 *
 * A window is also a value with methods:
 *   w:fill(x, y, width, height, color)
 *   w:text(x, y, string, color [, scale])
 *   w:textwidth(string [, scale])  -> pixels
 *   w:show()
 *   w:size()                       -> width, height
 *   w:focus()                      -- ask for the keyboard focus
 *   w:wait([ms])                   -> event table; with ms, at most that long
 *                                     (then { type = "timeout" }). Events for
 *                                     the program's other windows come back
 *                                     as "other": with several, use gfx.wait
 *   gfx.wait([ms])                 -> the next event of any of the program's
 *                                     windows, with e.window that window
 *                                     (gfx 1.5); a timeout has no window
 *   w:close()
 *   w:setfont(font)                -- draw text with a gfx.loadfont font; nil = built-in
 *   w:uifont()                     -> scale, line height: draw text in the
 *                                     user's font (the Appearance setting;
 *                                     gfx 1.5); the scale to give w:text and
 *                                     w:textwidth (2 for the built-in font, 1
 *                                     for a chosen one), a line's pixels
 *
 * The user's theme (gfx 1.5):
 *   gfx.theme([codename])          -> { name = codename, window = 0x.., text = ..,
 *                                     ... every colour of the theme file under
 *                                     its key (docs/theme_format.md),
 *                                     line = a control's border in px,
 *                                     uppercase = bool }
 *        without codename: the theme the user chose in Appearance. A "look"
 *        event says it changed: gfx.theme(e.theme) then.
 *   w:blit(image, x, y [, width, height])  -- a gfx.loadimage image, scaled
 *
 * Fonts and images:
 *   gfx.loadfont(path, px [, mono_w])  -> font, height, ascent (TrueType at px pixels)
 *   gfx.loadimage(bytes)               -> image, width, height, format
 *   gfx.clipimage()                    -> image, width, height, or nil
 *        PNG, JPEG, GIF, BMP, TGA, PNM, WebP, from a string; at most 8M pixels
 *
 * For games, drawing in a few calls what would take hundreds of fills:
 *   w:trapezoid(x1, y1, hw1, x2, y2, hw2, color)
 *        a shape with horizontal top and bottom edges: row y1 is centred on
 *        x1 and hw1 pixels wide each side, row y2 on x2, hw2; the rows in
 *        between are interpolated (a stretch of road seen in perspective)
 *   w:ellipse(cx, cy, rx, ry, color)  a filled ellipse
 *   w:clip(x, y, width, height)    fill/trapezoid/ellipse stay inside it
 *   w:clip()                       ... until lifted again
 *   gfx.clock()                    -> milliseconds since boot (a float)
 *
 * The screen (gfx 1.4):
 *   gfx.screen()                   -> width, height of the usable area
 *   gfx.modes()                    -> { {width=, height=}, ... }, width, height
 *        the modes the display can switch to, and the one it is in
 *   gfx.setmode(width, height)     -> true | nil, message
 *        the session's user only; every window then gets a "screen" event
 *
 * Screenshots (gfx 1.7):
 *   gfx.screenshot(["screen" | "window"]) -> image, width, height | nil, message
 *        what is on the screen, or the active window with its frame; the
 *        session's user (or root) only
 *   img:savepng(path)              -> true | nil, message   any image, as PNG
 *
 * Game pads (gfx 1.8), from inputd's pad service (docs/gamepads.md): asked
 * for, not events -- a game reads them once a frame.
 *   gfx.pads()                     -> { { id=, name=, type=, standard=,
 *                                     rumble=, buttons=, axes=, vendor=,
 *                                     product= }, ... }   type "xboxone",
 *                                     "xbox360", "ps4", "ps5", "mapped", "hid"
 *   gfx.pad(id)                    -> state | nil (gone)
 *        a pad in the standard layout (standard = true):
 *          { a=, b=, x=, y=, lb=, rb=, back=, start=, ls=, rs=, guide=, misc=,
 *            up=, down=, left=, right=   (booleans: held)
 *            lx=, ly=, rx=, ry=          (sticks, -1..1; down is +)
 *            lt=, rt= }                  (triggers, 0..1)
 *        any pad also: buttons = { [1]=bool, ... }, axes = { [1]=-1..1, ... },
 *          and up/down/left/right from its hat
 *   gfx.rumble(id, strong, weak [, ms]) -> true | nil, message
 *        the motors 0..1 (big, small); ms default 300, at most 10000; 0, 0 stops
 *   Only the user at the screen (and root) may read them: otherwise
 *   gfx.pads() is empty.
 *
 * Colours are integers, 0xRRGGBB.
 *
 * System dialogs (modal: each blocks until the user closes it). Cancel gives
 * nil; a dialog that could not start gives nil, message.
 *   gfx.openfile([filter [, startdir]])   -> path      filter ".png,.bmp" / "*"
 *   gfx.savefile([filter [, startdir]])   -> path
 *   gfx.pickfolder([startdir])            -> path
 *   gfx.input(prompt [, initial])         -> text
 *   gfx.message(text [, level [, buttons]]) -> true (OK/Yes) | false
 *        level "info"|"warning"|"error", buttons "ok"|"okcancel"|"yesno"|"continueabort"
 *   gfx.info(text)  gfx.warning(text)  gfx.error(text)
 *   gfx.confirm(text)                     -> true (Yes) | false (No)
 *   gfx.pickcolor([initial])              -> 0xRRGGBB
 *   gfx.pickfont([baked [, filter]])      -> font path (.ttf; .rfn if baked)
 *        filter ".ttf": offer only those fonts (no .rfn/.rfn2 bitmap fonts)
 *   gfx.pickfontstyle([style])            -> style
 *        style = { family=path|"", size=px, bold=b, italic=b, color=c|nil,
 *                  filter=".ttf" (in only: which fonts to offer) }
 *   gfx.properties(path)                  -- file-properties window
 *   gfx.form(ui [, valuesfile])           -> { name = "value", ... }
 *        ui: a Qt Designer .ui file's path, or its XML text. valuesfile: a
 *        key=value file that fills the form and gets the new values on OK.
 *        Values are strings: a checkbox "1"/"0", a colour "rrggbb".
 *        See docs/form_dialog.md for the supported .ui subset.
 *
 * An event table always has a `type` field:
 *   { type = "key",   scancode=<n>, char=<"a"> or nil, pressed=<bool>,
 *                     shift=<bool>, ctrl=<bool>, alt=<bool>, extended=<bool> }
 *   { type = "mouse", x=<n>, y=<n>, kind="move"|"press"|"release"|"wheel",
 *                     left=<bool>, right=<bool>, middle=<bool>,
 *                     wheel=<notches, + towards the user> (kind "wheel") }
 *   { type = "close" }                 the close box was clicked
 *   { type = "focus", focused=<bool> }
 *   { type = "screen", width=<n>, height=<n> }  the screen mode changed: the
 *                                      new usable area (gfx 1.4)
 *   { type = "resize", width=<n>, height=<n> }   a resizable window was
 *                                      maximised or restored: draw it anew
 *   { type = "look", theme=<codename> }  the user chose another theme (gfx 1.5)
 *   { type = "other" }                 anything else (ignore it)
 *
 * Linked into /bin/lua (there is no dlopen), found by require("gfx") through
 * package.preload (main.c).
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

#include "lauxlib.h"
#include "lua.h"

#include "gfx.h"
#include "utf8.h"
#include "ttf.h"
#include "clip.h"
#include "image.h"              /* libimage.so: PNG, JPEG, GIF, BMP, TGA, PNM, WebP */
#include <rat/abi.h>            /* RAT_E*: why a screenshot was refused */
#include <rat/input.h>
#include <rat/window.h>
#include "luamods.h"
#include "rat.h"                  /* sys_clock */
#include "theme.h"                /* gfx.theme */
#include "appearance.h"           /* the user's theme and font */
#include <rat/pad.h>              /* gfx.pads */
#include <pwd.h>
#include <stdlib.h>
#include <unistd.h>

#define WINDOW_MT "gfx.window"
#define FONT_MT   "gfx.font"
#define IMAGE_MT  "gfx.image"

struct luawin {
    struct gfx_window w;
    int open;
    int clip_x0, clip_y0, clip_x1, clip_y1;     /* w:clip: fills stay inside */
};

/* gfx_fill, kept inside the window's clip rectangle (w:clip). */
static void clip_fill(struct luawin *lw, int x, int y, int w, int h, uint32_t color)
{
    int x1 = x + w, y1 = y + h;
    if (x < lw->clip_x0) x = lw->clip_x0;
    if (y < lw->clip_y0) y = lw->clip_y0;
    if (x1 > lw->clip_x1) x1 = lw->clip_x1;
    if (y1 > lw->clip_y1) y1 = lw->clip_y1;
    if (x1 > x && y1 > y)
        gfx_fill(&lw->w, x, y, x1 - x, y1 - y, color);
}

/* A loaded font, held by value in a Lua userdata (~66 KB). The window keeps
   the one it currently draws with alive in its uservalue (see l_setfont). */
struct luafont {
    struct gfx_font f;
};

/* A decoded image: RGBA pixels (4 bytes each) from libimage, freed in
   __gc. Held in a Lua userdata with the IMAGE_MT metatable. */
struct luaimg {
    struct image *im;
    uint8_t *px;                        /* im->pixels */
    int w, h;
};

/* The open windows, for gfx.wait, and a weak table in the registry from
   each one (a light userdata) to its Lua value, for e.window. */
#define MAX_WINDOWS 16
#define WINDOWS_KEY "gfx.windows"
static struct luawin *open_wins[MAX_WINDOWS];

static void windows_table(lua_State *L)
{
    if (lua_getfield(L, LUA_REGISTRYINDEX, WINDOWS_KEY) == LUA_TTABLE)
        return;
    lua_pop(L, 1);
    lua_newtable(L);
    lua_createtable(L, 0, 1);
    lua_pushliteral(L, "v");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);
    lua_pushvalue(L, -1);
    lua_setfield(L, LUA_REGISTRYINDEX, WINDOWS_KEY);
}

/* The window userdata at index idx is open: list it. */
static void remember_window(lua_State *L, struct luawin *lw, int idx)
{
    idx = lua_absindex(L, idx);
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (!open_wins[i]) {
            open_wins[i] = lw;
            break;
        }
    windows_table(L);
    lua_pushlightuserdata(L, lw);
    lua_pushvalue(L, idx);
    lua_settable(L, -3);
    lua_pop(L, 1);
}

static void forget_window(struct luawin *lw)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (open_wins[i] == lw)
            open_wins[i] = NULL;
}

static struct luawin *checkwin(lua_State *L)
{
    struct luawin *lw = luaL_checkudata(L, 1, WINDOW_MT);
    if (!lw->open)
        luaL_error(L, "the window is closed");
    return lw;
}

static int l_open(lua_State *L)
{
    int width = (int)luaL_checkinteger(L, 1);
    int height = (int)luaL_checkinteger(L, 2);
    const char *title = luaL_optstring(L, 3, "Lua");
    int resizable = 0;                      /* 4th: { resizable = true, x =, y = } */
    int at = 0, x = 0, y = 0;
    if (lua_istable(L, 4)) {
        lua_getfield(L, 4, "resizable");
        resizable = lua_toboolean(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 4, "x");
        lua_getfield(L, 4, "y");
        if (lua_isinteger(L, -2) && lua_isinteger(L, -1)) {
            at = 1;
            x = (int)lua_tointeger(L, -2);
            y = (int)lua_tointeger(L, -1);
        }
        lua_pop(L, 2);
    }

    struct luawin *lw = lua_newuserdatauv(L, sizeof *lw, 1);  /* uv 1 = current font */
    lw->open = 0;
    luaL_setmetatable(L, WINDOW_MT);

    int r = at ? (resizable ? gfx_open_resizable_at(&lw->w, x, y, width, height, title)
                            : gfx_open_at(&lw->w, x, y, width, height, title))
               : (resizable ? gfx_open_resizable(&lw->w, width, height, title)
                            : gfx_open(&lw->w, width, height, title));
    if (r < 0) {
        lua_pushnil(L);
        lua_pushfstring(L, "gfx.open failed (%d)", r);
        return 2;
    }
    lw->open = 1;
    lw->clip_x0 = lw->clip_y0 = 0;
    lw->clip_x1 = width;
    lw->clip_y1 = height;
    remember_window(L, lw, -1);
    return 1;               /* the window userdata */
}

static int l_fill(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    int x = (int)luaL_checkinteger(L, 2);
    int y = (int)luaL_checkinteger(L, 3);
    int w = (int)luaL_checkinteger(L, 4);
    int h = (int)luaL_checkinteger(L, 5);
    uint32_t color = (uint32_t)luaL_checkinteger(L, 6);
    clip_fill(lw, x, y, w, h, color);
    lua_settop(L, 1);
    return 1;               /* return the window, for chaining */
}

/* w:blit(image, x, y [, w, h]) -> self. Draws a gfx.image scaled into the
   rectangle (defaulting to the image's natural size). */
static int l_blit(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    struct luaimg *img = luaL_checkudata(L, 2, IMAGE_MT);
    int x = (int)luaL_checkinteger(L, 3);
    int y = (int)luaL_checkinteger(L, 4);
    int dw = (int)luaL_optinteger(L, 5, img->w);
    int dh = (int)luaL_optinteger(L, 6, img->h);
    if (img->px)
        gfx_blit(&lw->w, x, y, dw, dh, img->px, img->w, img->h);
    lua_settop(L, 1);
    return 1;
}

static int l_text(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    int x = (int)luaL_checkinteger(L, 2);
    int y = (int)luaL_checkinteger(L, 3);
    const char *s = luaL_checkstring(L, 4);
    uint32_t color = (uint32_t)luaL_checkinteger(L, 5);
    int scale = (int)luaL_optinteger(L, 6, 1);
    gfx_text(&lw->w, x, y, s, color, scale);
    lua_settop(L, 1);
    return 1;
}

static int l_textwidth(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    const char *s = luaL_checkstring(L, 2);
    int scale = (int)luaL_optinteger(L, 3, 1);
    lua_pushinteger(L, gfx_text_width(&lw->w, s, scale));
    return 1;
}

static int l_show(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    gfx_show(&lw->w);
    lua_settop(L, 1);
    return 1;
}

static int l_size(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    lua_pushinteger(L, lw->w.width);
    lua_pushinteger(L, lw->w.height);
    return 2;
}

static int l_focus(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    gfx_request_focus(&lw->w);
    lua_settop(L, 1);
    return 1;
}

/* w:setfont(font)  -- draw text with this font until changed; nil = built-in.
   The font object is pinned in the window's uservalue so it stays alive while
   w->font points into it. */
static int l_setfont(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    if (lua_isnoneornil(L, 2)) {
        gfx_set_font(&lw->w, NULL);
        lua_pushnil(L);
        lua_setiuservalue(L, 1, 1);
    } else {
        struct luafont *lf = luaL_checkudata(L, 2, FONT_MT);
        gfx_set_font(&lw->w, &lf->f);
        lua_pushvalue(L, 2);
        lua_setiuservalue(L, 1, 1);
    }
    lua_settop(L, 1);
    return 1;
}

/* The user's ~/.config/appearance (the defaults if there is none). */
static void user_look(struct appearance *a)
{
    appearance_defaults(a);
    const char *home = getenv("HOME");
    if (!home || !home[0]) {
        struct passwd *pw = getpwuid(getuid());
        home = pw && pw->pw_dir ? pw->pw_dir : NULL;
    }
    if (!home)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/.config/appearance", home);
    appearance_load(path, a);
}

/* w:uifont() -> scale, line height. None chosen, or one that cannot be read: the
   built-in one, also after another. The font lives in a gfx.font userdata, kept in the
   window's uservalue as w:setfont keeps one. */
static int l_uifont(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    struct appearance look;
    user_look(&look);
    int chosen = 0;
    if (look.font[0]) {
        struct luafont *lf = lua_newuserdatauv(L, sizeof *lf, 0);
        luaL_setmetatable(L, FONT_MT);
        if (gfx_load_font(look.font, &lf->f) == 0) {
            gfx_set_font(&lw->w, &lf->f);
            lua_setiuservalue(L, 1, 1);
            chosen = 1;
        } else {
            lua_pop(L, 1);
        }
    }
    if (!chosen) {
        gfx_set_font(&lw->w, NULL);
        lua_pushnil(L);
        lua_setiuservalue(L, 1, 1);
    }
    int scale = gfx_font_scale(&lw->w);
    lua_pushinteger(L, scale);
    lua_pushinteger(L, (lw->w.font ? lw->w.font->height : 8) * scale);
    return 2;
}

/* gfx.theme([codename]) -> the theme's colours by their keys. */
static int l_theme(lua_State *L)
{
    static struct theme th;                 /* big (its icons): not on the stack */
    char name[APPEARANCE_THEME_NAME_MAX];
    if (lua_isnoneornil(L, 1)) {
        struct appearance look;
        user_look(&look);
        snprintf(name, sizeof name, "%s", look.theme_name);
    } else {
        snprintf(name, sizeof name, "%s", luaL_checkstring(L, 1));
    }
    if (theme_open(&th, name) < 0)
        theme_builtin(&th);                 /* the built-in Light */
    lua_createtable(L, 0, THEME_C_COUNT + 3);
    lua_pushstring(L, theme_codename(&th));
    lua_setfield(L, -2, "name");
#define PUSH_COLOR(id, key) \
    lua_pushinteger(L, theme_color(&th, THEME_C_##id)); lua_setfield(L, -2, #key);
    THEME_COLORS(PUSH_COLOR)
#undef PUSH_COLOR
    lua_pushinteger(L, theme_metric(&th, THEME_M_OUTLINE));
    lua_setfield(L, -2, "line");
    lua_pushboolean(L, theme_metric(&th, THEME_M_UPPERCASE));
    lua_setfield(L, -2, "uppercase");
    return 1;
}

static void push_event(lua_State *L, const struct gfx_event *ev)
{
    lua_newtable(L);
    switch (ev->type) {
    case WIN_EVENT_KEY:
        lua_pushstring(L, "key");       lua_setfield(L, -2, "type");
        lua_pushinteger(L, ev->key.scancode); lua_setfield(L, -2, "scancode");
        lua_pushboolean(L, ev->key.pressed);  lua_setfield(L, -2, "pressed");
        lua_pushboolean(L, ev->key.extended); lua_setfield(L, -2, "extended");
        lua_pushboolean(L, (ev->key.modifiers & INPUT_MOD_SHIFT) != 0);
        lua_setfield(L, -2, "shift");
        lua_pushboolean(L, (ev->key.modifiers & INPUT_MOD_CTRL) != 0);
        lua_setfield(L, -2, "ctrl");
        lua_pushboolean(L, (ev->key.modifiers & INPUT_MOD_ALT) != 0);
        lua_setfield(L, -2, "alt");
        if (ev->key.ch) {               /* the character, as a UTF-8 string */
            char c[UTF8_MAX + 1];
            c[utf8_encode(ev->key.ch, c)] = 0;
            lua_pushstring(L, c);
            lua_setfield(L, -2, "char");
        }
        break;
    case WIN_EVENT_MOUSE:
        lua_pushstring(L, "mouse");     lua_setfield(L, -2, "type");
        lua_pushinteger(L, ev->x);      lua_setfield(L, -2, "x");
        lua_pushinteger(L, ev->y);      lua_setfield(L, -2, "y");
        lua_pushstring(L, ev->kind == WIN_MOUSE_PRESS ? "press" :
                          ev->kind == WIN_MOUSE_RELEASE ? "release" :
                          ev->kind == WIN_MOUSE_WHEEL ? "wheel" : "move");
        lua_setfield(L, -2, "kind");
        lua_pushboolean(L, (ev->buttons & INPUT_BUTTON_LEFT) != 0);
        lua_setfield(L, -2, "left");
        lua_pushboolean(L, (ev->buttons & INPUT_BUTTON_RIGHT) != 0);
        lua_setfield(L, -2, "right");
        lua_pushboolean(L, (ev->buttons & INPUT_BUTTON_MIDDLE) != 0);
        lua_setfield(L, -2, "middle");
        lua_pushnumber(L, (lua_Number)gfx_event_ms());
        lua_setfield(L, -2, "time");
        if (ev->kind == WIN_MOUSE_WHEEL) {
            lua_pushinteger(L, ev->wheel);
            lua_setfield(L, -2, "wheel");
        }
        break;
    case WIN_EVENT_CLOSE:
        lua_pushstring(L, "close");     lua_setfield(L, -2, "type");
        break;
    case WIN_EVENT_FOCUS:
        lua_pushstring(L, "focus");     lua_setfield(L, -2, "type");
        lua_pushboolean(L, ev->focused); lua_setfield(L, -2, "focused");
        break;
    case GFX_EVENT_TIMEOUT:
        lua_pushstring(L, "timeout");   lua_setfield(L, -2, "type");
        break;
    case WIN_EVENT_SCREEN:              /* the screen mode changed */
        lua_pushstring(L, "screen");    lua_setfield(L, -2, "type");
        lua_pushinteger(L, ev->width);  lua_setfield(L, -2, "width");
        lua_pushinteger(L, ev->height); lua_setfield(L, -2, "height");
        break;
    case WIN_EVENT_RESIZE:              /* maximised or restored: a new size */
        lua_pushstring(L, "resize");    lua_setfield(L, -2, "type");
        lua_pushinteger(L, ev->width);  lua_setfield(L, -2, "width");
        lua_pushinteger(L, ev->height); lua_setfield(L, -2, "height");
        break;
    case WIN_EVENT_LOOK:                /* another theme: gfx.theme(e.theme) */
        lua_pushstring(L, "look");      lua_setfield(L, -2, "type");
        lua_pushstring(L, ev->theme);   lua_setfield(L, -2, "theme");
        break;
    default:
        lua_pushstring(L, "other");     lua_setfield(L, -2, "type");
        break;
    }
}

static void resized(struct luawin *lw)       /* the clip box is the whole new window */
{
    lw->clip_x0 = lw->clip_y0 = 0;
    lw->clip_x1 = lw->w.width;
    lw->clip_y1 = lw->w.height;
}

static int l_wait(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    struct gfx_event ev;
    if (lua_isnoneornil(L, 2)) {
        gfx_wait(&lw->w, &ev);
    } else {
        lua_Integer ms = luaL_checkinteger(L, 2);
        gfx_wait_timeout(&lw->w, &ev, ms > 0 ? (uint64_t)ms : 1);
    }
    if (ev.type == WIN_EVENT_RESIZE)
        resized(lw);
    push_event(L, &ev);
    return 1;
}

/* gfx.wait([ms]): each message is offered to the open windows in turn
   (gfx_handle_message), the first that takes it as an event gives it,
   with e.window. A message for no window still open is dropped; one not
   from the display comes back as "other", from the first window. */
static int l_gwait(lua_State *L)
{
    int have = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        have |= open_wins[i] != NULL;
    if (!have)
        return luaL_error(L, "gfx.wait: no window is open");
    int timed = !lua_isnoneornil(L, 1);
    lua_Integer ms = timed ? luaL_checkinteger(L, 1) : 0;
    uint64_t deadline = timed ? sys_clock() / 1000000 + (uint64_t)(ms > 0 ? ms : 1) : 0;
    for (;;) {
        struct rat_message msg;
        int64_t from;
        if (timed) {
            uint64_t now = sys_clock() / 1000000;
            from = now >= deadline ? RAT_ETIMEOUT : sys_receive_timeout(&msg, deadline - now);
            if (from == RAT_ETIMEOUT) {
                lua_createtable(L, 0, 1);
                lua_pushliteral(L, "timeout");
                lua_setfield(L, -2, "type");
                return 1;
            }
        } else {
            from = sys_receive(&msg);
        }
        if (from < 0)
            continue;
        for (int i = 0; i < MAX_WINDOWS; i++) {
            struct luawin *lw = open_wins[i];
            if (!lw)
                continue;
            struct gfx_event ev;
            int r = gfx_handle_message(&lw->w, from, &msg, &ev);
            if (r == GFX_MSG_OTHER_WINDOW)
                continue;
            if (r == GFX_MSG_TAKEN)
                break;
            if (ev.type == WIN_EVENT_RESIZE)
                resized(lw);
            push_event(L, &ev);
            windows_table(L);
            lua_pushlightuserdata(L, lw);
            lua_gettable(L, -2);
            lua_setfield(L, -3, "window");
            lua_pop(L, 1);
            return 1;
        }
    }
}

/* w:trapezoid(x1, y1, hw1, x2, y2, hw2, color) -> self. One gfx_fill per
   row; the centre and half-width move linearly from row y1 to row y2. */
static int l_trapezoid(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    double x1 = luaL_checknumber(L, 2), y1 = luaL_checknumber(L, 3);
    double w1 = luaL_checknumber(L, 4);
    double x2 = luaL_checknumber(L, 5), y2 = luaL_checknumber(L, 6);
    double w2 = luaL_checknumber(L, 7);
    uint32_t color = (uint32_t)luaL_checkinteger(L, 8);
    if (y2 < y1) {                      /* either order */
        double t;
        t = x1; x1 = x2; x2 = t;
        t = y1; y1 = y2; y2 = t;
        t = w1; w1 = w2; w2 = t;
    }
    int top = (int)y1, bottom = (int)y2;
    if (top < 0)
        top = 0;
    if (bottom > lw->w.height)
        bottom = lw->w.height;
    double span = y2 - y1;
    for (int y = top; y < bottom; y++) {
        double t = span > 0 ? (y + 0.5 - y1) / span : 0;
        double cx = x1 + (x2 - x1) * t, hw = w1 + (w2 - w1) * t;
        int left = (int)(cx - hw), right = (int)(cx + hw + 0.5);
        clip_fill(lw, left, y, right - left, 1, color);
    }
    lua_settop(L, 1);
    return 1;
}

/* w:ellipse(cx, cy, rx, ry, color) -> self: filled, one row at a time. */
static int l_ellipse(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    double cx = luaL_checknumber(L, 2), cy = luaL_checknumber(L, 3);
    double rx = luaL_checknumber(L, 4), ry = luaL_checknumber(L, 5);
    uint32_t color = (uint32_t)luaL_checkinteger(L, 6);
    if (rx > 0 && ry > 0) {
        for (int y = (int)(cy - ry); y <= (int)(cy + ry); y++) {
            double dy = (y + 0.5 - cy) / ry;
            if (dy < -1 || dy > 1)
                continue;
            double hw = rx * sqrt(1 - dy * dy);
            int left = (int)(cx - hw + 0.5), right = (int)(cx + hw + 0.5);
            clip_fill(lw, left, y, right - left, 1, color);
        }
    }
    lua_settop(L, 1);
    return 1;
}

/* w:clip(x, y, width, height) -> self: fill, trapezoid and ellipse draw only
   inside this rectangle from now on. w:clip() lifts it again. */
static int l_clip(lua_State *L)
{
    struct luawin *lw = checkwin(L);
    if (lua_isnoneornil(L, 2)) {
        lw->clip_x0 = lw->clip_y0 = 0;
        lw->clip_x1 = lw->w.width;
        lw->clip_y1 = lw->w.height;
    } else {
        int x = (int)luaL_checkinteger(L, 2), y = (int)luaL_checkinteger(L, 3);
        lw->clip_x0 = x;
        lw->clip_y0 = y;
        lw->clip_x1 = x + (int)luaL_checkinteger(L, 4);
        lw->clip_y1 = y + (int)luaL_checkinteger(L, 5);
    }
    lua_settop(L, 1);
    return 1;
}

/* gfx.clock() -> milliseconds since boot, for frame timing. */
static int l_clock(lua_State *L)
{
    lua_pushnumber(L, (lua_Number)sys_clock() / 1e6);
    return 1;
}

/* gfx.screen() -> width, height of the usable screen (below the strip). */
static int l_screen(lua_State *L)
{
    int w, h;
    int r = gfx_screen_size(&w, &h);
    if (r < 0) {
        lua_pushnil(L);
        lua_pushfstring(L, "no display (%d)", r);
        return 2;
    }
    lua_pushinteger(L, w);
    lua_pushinteger(L, h);
    return 2;
}

/* gfx.modes() -> { {width=, height=}, ... }, width, height (the mode now). */
static int l_modes(lua_State *L)
{
    static struct win_modes_reply mr;
    int r = gfx_screen_modes(&mr);
    if (r < 0) {
        lua_pushnil(L);
        lua_pushfstring(L, "no display (%d)", r);
        return 2;
    }
    lua_createtable(L, (int)mr.count, 0);
    for (uint32_t i = 0; i < mr.count; i++) {
        lua_createtable(L, 0, 2);
        lua_pushinteger(L, mr.mode[i].width);  lua_setfield(L, -2, "width");
        lua_pushinteger(L, mr.mode[i].height); lua_setfield(L, -2, "height");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    lua_pushinteger(L, mr.width);
    lua_pushinteger(L, mr.height);
    return 3;
}

/* gfx.setmode(width, height) -> true | nil, message */
static int l_setmode(lua_State *L)
{
    int r = gfx_set_screen_mode((int)luaL_checkinteger(L, 1), (int)luaL_checkinteger(L, 2));
    if (r < 0) {
        lua_pushnil(L);
        lua_pushstring(L, r == RAT_EPERM ? "only the session's user may change the screen mode"
                                         : "the display cannot show that mode");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_close(lua_State *L)
{
    struct luawin *lw = luaL_checkudata(L, 1, WINDOW_MT);
    if (lw->open) {
        gfx_close(&lw->w);
        lw->open = 0;
        forget_window(lw);
    }
    return 0;
}

/* gfx.loadfont(path, px [, mono_w]) -> font, or nil, err.
   Rasterises a TrueType file at `px` pixels (mono_w>0 = fixed cell). */
static int l_loadfont(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    int px = (int)luaL_checkinteger(L, 2);
    int mono_w = (int)luaL_optinteger(L, 3, 0);

    struct luafont *lf = lua_newuserdatauv(L, sizeof *lf, 0);
    luaL_setmetatable(L, FONT_MT);
    if (ttf_load(path, px, mono_w, &lf->f) != 0) {
        lua_pushnil(L);
        lua_pushfstring(L, "cannot load font '%s' at %d px", path, px);
        return 2;
    }
    lua_pushinteger(L, lf->f.height);   /* 2nd return: line height in px */
    lua_pushinteger(L, lf->f.ascent);   /* 3rd return: baseline from top */
    return 3;                           /* font, height, ascent */
}

/* gfx.loadimage(bytes) -> image, w, h, format, or nil, err. Decodes an
   image held in a Lua string (e.g. an EPUB entry read via the zip module)
   to RGBA: PNG, JPEG, GIF, BMP, TGA, PNM or WebP (lib/image.h). */
static int l_loadimage(lua_State *L)
{
    size_t len;
    const char *buf = luaL_checklstring(L, 1, &len);
    /* The most pixels it may have: 8 million (32 MB of RGBA) unless asked
       for more, up to 50 million (a 50-megapixel photo, 200 MB). */
    lua_Integer max = luaL_optinteger(L, 2, 8000000);
    luaL_argcheck(L, max > 0 && max <= 50000000, 2, "between 1 and 50000000");
    int w, h, err;
    const char *fmt;
    /* Size first: refuse a huge one before its pixels are allocated. */
    err = image_info_memory(buf, len, &w, &h, &fmt);
    if (err == 0 && (int64_t)w * h > max)
        err = IMAGE_ETOOBIG;
    struct image *im = err == 0 ? image_load_memory(buf, len, &err) : NULL;
    if (!im) {
        lua_pushnil(L);
        lua_pushstring(L, image_strerror(err));
        return 2;
    }
    struct luaimg *img = lua_newuserdatauv(L, sizeof *img, 0);
    img->im = im;
    img->px = im->pixels;
    img->w = im->width;
    img->h = im->height;
    luaL_setmetatable(L, IMAGE_MT);
    lua_pushinteger(L, img->w);
    lua_pushinteger(L, img->h);
    lua_pushstring(L, im->format);
    return 4;                               /* image, width, height, format */
}

/* ---- Images: size, turning, scaling (gfx 1.6) ------------------------ */

static struct luaimg *checkimg(lua_State *L)
{
    struct luaimg *img = luaL_checkudata(L, 1, IMAGE_MT);
    if (!img->px)
        luaL_error(L, "the image was freed");
    return img;
}

/* img:size() -> width, height */
static int l_image_size(lua_State *L)
{
    struct luaimg *img = checkimg(L);
    lua_pushinteger(L, img->w);
    lua_pushinteger(L, img->h);
    return 2;
}

/* img:pixel(x, y) -> r, g, b, a (0..255 each), or nothing outside it */
static int l_image_pixel(lua_State *L)
{
    struct luaimg *img = checkimg(L);
    lua_Integer x = luaL_checkinteger(L, 2), y = luaL_checkinteger(L, 3);
    if (x < 0 || y < 0 || x >= img->w || y >= img->h)
        return 0;
    const uint8_t *p = img->px + ((size_t)y * img->w + (size_t)x) * 4;
    for (int i = 0; i < 4; i++)
        lua_pushinteger(L, p[i]);
    return 4;
}

/* The image's pixels replaced by px (w x h), the old ones freed. */
static void image_replace(struct luaimg *img, uint8_t *px, int w, int h)
{
    free(img->im->pixels);
    img->im->pixels = img->px = px;
    img->im->width = img->w = w;
    img->im->height = img->h = h;
}

/* img:rotate(quarters) -> img. Turned clockwise by that many quarter
   turns (negative: anticlockwise), in place. */
static int l_image_rotate(lua_State *L)
{
    struct luaimg *img = checkimg(L);
    int q = (int)(((luaL_checkinteger(L, 2) % 4) + 4) % 4);
    if (q) {
        int w = img->w, h = img->h;
        int nw = q == 2 ? w : h, nh = q == 2 ? h : w;
        uint32_t *dst = malloc((size_t)w * h * 4);
        if (!dst)
            return luaL_error(L, "out of memory");
        const uint32_t *src = (const uint32_t *)img->px;
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int dx, dy;
                if (q == 1) {           /* clockwise: the left column becomes the top row */
                    dx = h - 1 - y;
                    dy = x;
                } else if (q == 2) {
                    dx = w - 1 - x;
                    dy = h - 1 - y;
                } else {
                    dx = y;
                    dy = w - 1 - x;
                }
                dst[(size_t)dy * nw + dx] = src[(size_t)y * w + x];
            }
        image_replace(img, (uint8_t *)dst, nw, nh);
    }
    lua_settop(L, 1);
    return 1;
}

/* img:flip("h" | "v") -> img. Mirrored left-right (h) or top-bottom (v). */
static int l_image_flip(lua_State *L)
{
    struct luaimg *img = checkimg(L);
    const char *how = luaL_checkstring(L, 2);
    uint32_t *px = (uint32_t *)img->px;
    int w = img->w, h = img->h;
    if (!strcmp(how, "h")) {
        for (int y = 0; y < h; y++)
            for (uint32_t *a = px + (size_t)y * w, *b = a + w - 1; a < b; a++, b--) {
                uint32_t t = *a;
                *a = *b;
                *b = t;
            }
    } else if (!strcmp(how, "v")) {
        for (int y = 0; y < h / 2; y++)
            for (int x = 0; x < w; x++) {
                uint32_t *a = px + (size_t)y * w + x, *b = px + (size_t)(h - 1 - y) * w + x;
                uint32_t t = *a;
                *a = *b;
                *b = t;
            }
    } else {
        return luaL_argerror(L, 2, "\"h\" or \"v\"");
    }
    lua_settop(L, 1);
    return 1;
}

/* One axis of a resampling: for each of the dn new pixels, the old ones
   that make it and their weights (in 1/65536, summing to 65536). Smaller:
   each new pixel is the average of the area it covers (a box filter, with
   the edges counted by how much of them it covers). Larger: bilinear
   between the two nearest. */
struct taps {
    int *first, *count;
    uint32_t *weight;               /* count[i] weights from offset[i] */
    int *offset;
};

static int make_taps(struct taps *t, int sn, int dn)
{
    double scale = (double)sn / dn;
    int per = scale > 1 ? (int)scale + 3 : 2;
    t->first = malloc(sizeof(int) * (size_t)dn);
    t->count = malloc(sizeof(int) * (size_t)dn);
    t->offset = malloc(sizeof(int) * (size_t)dn);
    t->weight = malloc(sizeof(uint32_t) * (size_t)dn * (size_t)per);
    if (!t->first || !t->count || !t->offset || !t->weight)
        return -1;
    int k = 0;
    for (int i = 0; i < dn; i++) {
        t->offset[i] = k;
        if (scale > 1) {
            double a = i * scale, b = (i + 1) * scale;
            int j0 = (int)a, j1 = (int)ceil(b);
            if (j1 > sn)
                j1 = sn;
            uint32_t sum = 0;
            t->first[i] = j0;
            t->count[i] = j1 - j0;
            for (int j = j0; j < j1; j++) {
                double lo = j < a ? a : j, hi = j + 1 > b ? b : j + 1;
                uint32_t wgt = (uint32_t)((hi - lo) / scale * 65536.0 + 0.5);
                t->weight[k++] = wgt;
                sum += wgt;
            }
            t->weight[k - 1] += 65536 - sum;     /* rounding goes to the last */
        } else {
            double x = (i + 0.5) * scale - 0.5;
            if (x < 0)
                x = 0;
            int j = (int)x;
            if (j >= sn - 1) {
                t->first[i] = sn - 1;
                t->count[i] = 1;
                t->weight[k++] = 65536;
            } else {
                uint32_t f = (uint32_t)((x - j) * 65536.0 + 0.5);
                t->first[i] = j;
                t->count[i] = 2;
                t->weight[k++] = 65536 - f;
                t->weight[k++] = f;
            }
        }
    }
    return 0;
}

static void free_taps(struct taps *t)
{
    free(t->first);
    free(t->count);
    free(t->offset);
    free(t->weight);
}

/* One line of RGBA through the taps: src has a pixel every sstep bytes,
   dst every dstep. Colours are weighted by their alpha, so a transparent
   pixel's colour does not bleed into its neighbours. */
static void resample_line(const struct taps *t, int dn, const uint8_t *src, size_t sstep, uint8_t *dst,
                          size_t dstep)
{
    for (int i = 0; i < dn; i++, dst += dstep) {
        uint64_t r = 0, g = 0, b = 0, a = 0;
        const uint32_t *wgt = t->weight + t->offset[i];
        const uint8_t *p = src + (size_t)t->first[i] * sstep;
        for (int k = 0; k < t->count[i]; k++, p += sstep) {
            uint64_t wa = (uint64_t)wgt[k] * p[3];
            r += wa * p[0];
            g += wa * p[1];
            b += wa * p[2];
            a += wa;
        }
        if (a) {
            dst[0] = (uint8_t)((r + a / 2) / a);
            dst[1] = (uint8_t)((g + a / 2) / a);
            dst[2] = (uint8_t)((b + a / 2) / a);
        } else {
            dst[0] = dst[1] = dst[2] = 0;
        }
        dst[3] = (uint8_t)((a + 32768) >> 16);
    }
}

/* img:scale(width, height) -> a new image, smoothly scaled (the original
   stays). For a picture shown smaller than it is, this looks much better
   than w:blit's own scaling, which picks the nearest pixel. */
static int l_image_scale(lua_State *L)
{
    struct luaimg *img = checkimg(L);
    lua_Integer dw = luaL_checkinteger(L, 2), dh = luaL_checkinteger(L, 3);
    luaL_argcheck(L, dw > 0 && dw <= 16384, 2, "between 1 and 16384");
    luaL_argcheck(L, dh > 0 && dh <= 16384, 3, "between 1 and 16384");
    luaL_argcheck(L, dw * dh <= 50000000, 3, "too many pixels");
    int sw = img->w, sh = img->h;
    struct taps tx = { 0 }, ty = { 0 };
    struct image *out = malloc(sizeof *out);
    uint8_t *mid = malloc((size_t)dw * sh * 4);         /* across first, then down */
    uint8_t *px = malloc((size_t)dw * dh * 4);
    if (!out || !mid || !px || make_taps(&tx, sw, (int)dw) < 0 || make_taps(&ty, sh, (int)dh) < 0) {
        free(out);
        free(mid);
        free(px);
        free_taps(&tx);
        free_taps(&ty);
        return luaL_error(L, "out of memory");
    }
    for (int y = 0; y < sh; y++)
        resample_line(&tx, (int)dw, img->px + (size_t)y * sw * 4, 4, mid + (size_t)y * dw * 4, 4);
    for (int x = 0; x < dw; x++)
        resample_line(&ty, (int)dh, mid + (size_t)x * 4, (size_t)dw * 4, px + (size_t)x * 4, (size_t)dw * 4);
    free(mid);
    free_taps(&tx);
    free_taps(&ty);
    out->width = (int)dw;
    out->height = (int)dh;
    out->pixels = px;
    out->format = img->im->format;      /* a string constant of libimage */
    struct luaimg *n = lua_newuserdatauv(L, sizeof *n, 0);
    n->im = out;
    n->px = px;
    n->w = (int)dw;
    n->h = (int)dh;
    luaL_setmetatable(L, IMAGE_MT);
    return 1;
}

/* gfx.screenshot(["screen" | "window"]) -> image, width, height, or nil,
   message (gfx 1.7): the pixels from the display server (gfx_screenshot),
   made an image like loadimage's, so it can be drawn, scaled or saved. */
static int l_screenshot(lua_State *L)
{
    static const char *const kinds[] = { "screen", "window", NULL };
    int what = luaL_checkoption(L, 1, "screen", kinds) == 1 ? WIN_SHOT_ACTIVE : WIN_SHOT_SCREEN;
    int w, h;
    int r = gfx_screenshot_size(what, &w, &h);
    uint32_t *px = NULL;
    struct image *im = NULL;
    if (r == 0) {
        px = malloc((size_t)w * h * 4);
        im = malloc(sizeof *im);
        if (!px || !im) {
            free(px);
            free(im);
            return luaL_error(L, "out of memory");
        }
        r = gfx_screenshot(what, px, (size_t)w * h, &w, &h);
    }
    if (r < 0) {
        free(px);
        free(im);
        lua_pushnil(L);
        lua_pushstring(L, r == RAT_EPERM ? "only the desktop's user may take screenshots"
                          : r == RAT_EBUSY ? "not while the password prompt is up"
                          : r == RAT_EINVAL ? "the screen changed size, try again"
                          : "no display");
        return 2;
    }
    uint8_t *b = (uint8_t *)px;             /* XRGB words to RGBA bytes, in place */
    for (size_t i = 0; i < (size_t)w * h; i++) {
        uint32_t v = px[i];
        b[i * 4 + 0] = (uint8_t)(v >> 16);
        b[i * 4 + 1] = (uint8_t)(v >> 8);
        b[i * 4 + 2] = (uint8_t)v;
        b[i * 4 + 3] = 255;
    }
    im->width = w;
    im->height = h;
    im->pixels = b;                         /* image_free frees both: same malloc */
    im->format = "screen";
    struct luaimg *img = lua_newuserdatauv(L, sizeof *img, 0);
    img->im = im;
    img->px = b;
    img->w = w;
    img->h = h;
    luaL_setmetatable(L, IMAGE_MT);
    lua_pushinteger(L, w);
    lua_pushinteger(L, h);
    return 3;
}

/* img:savepng(path) -> true, or nil, message (gfx 1.7) */
static int l_image_savepng(lua_State *L)
{
    struct luaimg *img = checkimg(L);
    const char *path = luaL_checkstring(L, 2);
    int r = image_save_png(path, img->w, img->h, img->px, 0);
    if (r != 0) {
        lua_pushnil(L);
        lua_pushstring(L, image_strerror(r));
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

/* gfx.clipimage() -> image, width, height: the picture on the clipboard
   (clip.h), or nil when it holds none (gfx 1.91) */
static int l_clipimage(lua_State *L)
{
    struct luaimg *img = lua_newuserdatauv(L, sizeof *img, 0);
    memset(img, 0, sizeof *img);
    luaL_setmetatable(L, IMAGE_MT);
    struct clip_data d;
    if (clip_open(&d, CLIP_KIND_IMAGE) != CLIP_KIND_IMAGE)
        return 0;
    size_t n = (size_t)d.info.width * d.info.height * 4;
    struct image *im = malloc(sizeof *im);
    uint8_t *px = malloc(n);
    if (im && px)
        memcpy(px, d.pixels, n);
    int w = (int)d.info.width, h = (int)d.info.height;
    clip_close(&d);
    if (!im || !px) {
        free(im);
        free(px);
        return luaL_error(L, "out of memory");
    }
    im->width = w;
    im->height = h;
    im->pixels = px;                        /* image_free frees both: same malloc */
    im->format = "clipboard";
    img->im = im;
    img->px = px;
    img->w = w;
    img->h = h;
    lua_pushinteger(L, w);
    lua_pushinteger(L, h);
    return 3;
}

/* img:copy() -> true, or nil, message: onto the clipboard (gfx 1.91) */
static int l_image_copy(lua_State *L)
{
    struct luaimg *img = checkimg(L);
    int64_t r = clip_set_image(img->px, (uint32_t)img->w, (uint32_t)img->h, 0);
    if (r < 0) {
        lua_pushnil(L);
        lua_pushstring(L, r == RAT_ENOSPC ? "larger than the clipboard holds (32 MB)"
                        : r == RAT_EPERM ? "another user's clipboard" : "no clipboard service");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_image_gc(lua_State *L)
{
    struct luaimg *img = luaL_checkudata(L, 1, IMAGE_MT);
    if (img->im) {
        image_free(img->im);
        img->im = NULL;
        img->px = NULL;
    }
    return 0;
}

/* gfx.pickcolor([initial]) -> color (0xRRGGBB), or nil if cancelled.
   Shows the system colour dialog (modal; the colorpick form). */
/* ---- System dialogs ------------------------------------------------------
 * Each spawns a dialog program and blocks until the user closes it (modal).
 * Cancel gives nil; a dialog that could not be started gives nil, message. */

/* Push the result of a dialog that fills a string: 0 = OK, 1 = cancelled. */
static int push_dlg_string(lua_State *L, int r, const char *out)
{
    if (r == 0 && out[0]) { lua_pushstring(L, out); return 1; }
    lua_pushnil(L);
    if (r < 0) { lua_pushfstring(L, "dialog failed (%d)", r); return 2; }
    return 1;
}

/* A file-dialog filter: ".png,.bmp" or "*"; nil means every file. */
static const char *opt_filter(lua_State *L, int i)
{
    return luaL_optstring(L, i, "*");
}

/* gfx.openfile([filter [, startdir]]) -> path | nil */
static int l_openfile(lua_State *L)
{
    const char *filter = opt_filter(L, 1);
    const char *startdir = luaL_optstring(L, 2, NULL);
    char out[1024];
    return push_dlg_string(L, gfx_open_file(filter, startdir, out, sizeof out), out);
}

/* gfx.savefile([filter [, startdir]]) -> path | nil */
static int l_savefile(lua_State *L)
{
    const char *filter = opt_filter(L, 1);
    const char *startdir = luaL_optstring(L, 2, NULL);
    char out[1024];
    return push_dlg_string(L, gfx_save_file(filter, startdir, out, sizeof out), out);
}

/* gfx.pickfolder([startdir]) -> path | nil */
static int l_pickfolder(lua_State *L)
{
    const char *startdir = luaL_optstring(L, 1, NULL);
    char out[1024];
    return push_dlg_string(L, gfx_pick_folder(startdir, out, sizeof out), out);
}

/* gfx.input(prompt [, initial]) -> text | nil. OK on an empty box gives "". */
static int l_input(lua_State *L)
{
    const char *prompt = luaL_checkstring(L, 1);
    const char *initial = luaL_optstring(L, 2, "");
    char out[1024];
    int r = gfx_input(prompt, initial, out, sizeof out);
    if (r == 0) { lua_pushstring(L, out); return 1; }
    return push_dlg_string(L, r, "");
}

/* gfx.message(text [, level [, buttons]]) -> true (OK/Yes) | false (Cancel/No)
   level: "info" (default) | "warning" | "error";
   buttons: "ok" (default) | "okcancel" | "yesno". */
static int l_message(lua_State *L)
{
    const char *msg = luaL_checkstring(L, 1);
    static const char *const levels[] = { "info", "warning", "error", NULL };
    static const char *const buttons[] = { "ok", "okcancel", "yesno", "continueabort", NULL };
    int lv = luaL_checkoption(L, 2, "info", levels);
    int bt = luaL_checkoption(L, 3, "ok", buttons);
    int r = gfx_message(levels[lv], buttons[bt], msg);
    if (r < 0) { lua_pushnil(L); lua_pushfstring(L, "dialog failed (%d)", r); return 2; }
    lua_pushboolean(L, r == 0);
    return 1;
}

/* gfx.info(text), gfx.warning(text), gfx.error(text): an OK-only box. */
static int msg_ok(lua_State *L, const char *level)
{
    int r = gfx_message(level, "ok", luaL_checkstring(L, 1));
    if (r < 0) { lua_pushnil(L); lua_pushfstring(L, "dialog failed (%d)", r); return 2; }
    return 0;
}
static int l_info(lua_State *L)    { return msg_ok(L, "info"); }
static int l_warning(lua_State *L) { return msg_ok(L, "warning"); }
static int l_error(lua_State *L)   { return msg_ok(L, "error"); }

/* gfx.confirm(text) -> true (Yes) | false (No) */
static int l_confirm(lua_State *L)
{
    int r = gfx_message("warning", "yesno", luaL_checkstring(L, 1));
    if (r < 0) { lua_pushnil(L); lua_pushfstring(L, "dialog failed (%d)", r); return 2; }
    lua_pushboolean(L, r == 0);
    return 1;
}

/* gfx.pickcolor([initial]) -> 0xRRGGBB | nil */
static int l_pickcolor(lua_State *L)
{
    uint32_t initial = (uint32_t)luaL_optinteger(L, 1, 0);
    uint32_t out = 0;
    int r = gfx_pick_color(initial, &out);
    if (r == 0) { lua_pushinteger(L, out); return 1; }
    return push_dlg_string(L, r, "");
}

/* gfx.pickfont([baked [, filter]]) -> path | nil. By default the font's
   source file (a .ttf, for gfx.loadfont at any size); with baked = true, the
   fixed-size bitmap .rfn the dialog bakes from it (for w:setfont-style bitmap
   use). `filter` (".ttf") limits the fonts offered: an app that draws with
   gfx.loadfont asks for ".ttf", since the .rfn/.rfn2 bitmap fonts do not load
   there. Baked mode ignores it (it takes every font). */
static int l_pickfont(lua_State *L)
{
    int baked = lua_toboolean(L, 1);
    const char *filter = luaL_optstring(L, 2, NULL);
    char out[1024];
    int r = baked ? gfx_pick_font(out, sizeof out)
                  : gfx_pick_font_src_filter(filter, out, sizeof out);
    return push_dlg_string(L, r, out);
}

/* gfx.pickfontstyle([style]) -> style | nil
   style = { family = path or "" (built-in), size = px, bold = bool,
             italic = bool, color = 0xRRGGBB or nil (no colour) }.
   The table passed in seeds the dialog and is not changed; a new one is
   returned on OK. style.filter (".ttf") limits the fonts offered; it is
   read, never returned. */
static int l_pickfontstyle(lua_State *L)
{
    struct gfx_font_style st = { 0 };
    st.size = 16;
    char filter[64] = "";
    if (!lua_isnoneornil(L, 1)) {
        luaL_checktype(L, 1, LUA_TTABLE);
        if (lua_getfield(L, 1, "family") == LUA_TSTRING) {
            const char *f = lua_tostring(L, -1);
            size_t i = 0;
            for (; f[i] && i < sizeof st.family - 1; i++) st.family[i] = f[i];
            st.family[i] = '\0';
        }
        lua_pop(L, 1);
        if (lua_getfield(L, 1, "size") == LUA_TNUMBER) st.size = (int)lua_tointeger(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 1, "bold");   st.bold = lua_toboolean(L, -1);   lua_pop(L, 1);
        lua_getfield(L, 1, "italic"); st.italic = lua_toboolean(L, -1); lua_pop(L, 1);
        if (lua_getfield(L, 1, "color") == LUA_TNUMBER) {
            st.color_on = 1;
            st.color = (uint32_t)lua_tointeger(L, -1) & 0xFFFFFFu;
        }
        lua_pop(L, 1);
        if (lua_getfield(L, 1, "filter") == LUA_TSTRING)
            snprintf(filter, sizeof filter, "%s", lua_tostring(L, -1));
        lua_pop(L, 1);
    }
    int r = gfx_pick_font_style_filter(&st, filter);
    if (r != 0) return push_dlg_string(L, r, "");

    lua_createtable(L, 0, 5);
    lua_pushstring(L, st.family);    lua_setfield(L, -2, "family");
    lua_pushinteger(L, st.size);     lua_setfield(L, -2, "size");
    lua_pushboolean(L, st.bold);     lua_setfield(L, -2, "bold");
    lua_pushboolean(L, st.italic);   lua_setfield(L, -2, "italic");
    if (st.color_on) { lua_pushinteger(L, st.color); lua_setfield(L, -2, "color"); }
    return 1;
}

/* gfx.properties(path): the file-properties window; returns when closed. */
/* gfx.form(ui [, valuesfile]) -> { name = "value", ... } | nil [, message] */
static int l_form(lua_State *L)
{
    const char *ui = luaL_checkstring(L, 1);
    const char *values = luaL_optstring(L, 2, NULL);
    static char out[16 * 1024];
    int r = gfx_form(ui, values, out, sizeof out);
    if (r == 1) { lua_pushnil(L); return 1; }               /* cancelled */
    if (r != 0) {
        lua_pushnil(L);
        if (r == -2) lua_pushstring(L, "the form could not be read (the dialog said why)");
        else lua_pushfstring(L, "dialog failed (%d)", r);
        return 2;
    }
    lua_newtable(L);
    for (const char *p = out; *p; ) {                       /* name=value lines */
        const char *eol = p;
        while (*eol && *eol != '\n') eol++;
        const char *eq = p;
        while (eq < eol && *eq != '=') eq++;
        if (eq < eol && eq > p) {
            lua_pushlstring(L, p, (size_t)(eq - p));
            lua_pushlstring(L, eq + 1, (size_t)(eol - eq - 1));
            lua_settable(L, -3);
        }
        p = *eol ? eol + 1 : eol;
    }
    return 1;
}

static int l_properties(lua_State *L)
{
    const char *path = luaL_checkstring(L, 1);
    if (path[0] != '/') return luaL_argerror(L, 1, "absolute path expected");
    int r = gfx_show_properties(path);
    if (r < 0) { lua_pushnil(L); lua_pushfstring(L, "dialog failed (%d)", r); return 2; }
    lua_pushboolean(L, 1);
    return 1;
}

/* ---- game pads (gfx 1.8) ---- */

static int64_t pad_input = -1;

static int64_t pad_call(const void *req, size_t len, void *reply, size_t rlen)
{
    if (pad_input < 0)
        pad_input = sys_lookup("input");
    if (pad_input < 0)
        return RAT_ENOENT;
    int64_t n = sys_call((uint64_t)pad_input, req, len, reply, rlen);
    if (n < (int64_t)sizeof(int64_t)) {
        pad_input = -1;
        return RAT_ENOENT;
    }
    return *(int64_t *)reply;
}

static const char *pad_type_name(int t)
{
    switch (t) {
    case PAD_TYPE_XBOX360: return "xbox360";
    case PAD_TYPE_XBOXONE: return "xboxone";
    case PAD_TYPE_PS4: return "ps4";
    case PAD_TYPE_PS5: return "ps5";
    case PAD_TYPE_MAPPED: return "mapped";
    }
    return "hid";
}

/* The flags of pad id (PAD_F_*), from a fresh list; -1: no such pad. */
static int pad_flags(uint32_t id)
{
    static struct pad_list l;
    struct pad_request rq = { .op = PAD_LIST };
    if (pad_call(&rq, sizeof rq, &l, sizeof l) < 0)
        return -1;
    for (uint32_t i = 0; i < l.n && i < PADS_MAX; i++)
        if (l.pad[i].id == id)
            return l.pad[i].flags;
    return -1;
}

static int l_pads(lua_State *L)
{
    static struct pad_list l;
    struct pad_request rq = { .op = PAD_LIST };
    lua_newtable(L);
    if (pad_call(&rq, sizeof rq, &l, sizeof l) < 0)
        return 1;                       /* none: no service, or not allowed */
    for (uint32_t i = 0; i < l.n && i < PADS_MAX; i++) {
        const struct pad_info *p = &l.pad[i];
        lua_createtable(L, 0, 9);
        lua_pushinteger(L, p->id);
        lua_setfield(L, -2, "id");
        char name[PAD_NAME_MAX + 1];
        memcpy(name, p->name, PAD_NAME_MAX);
        name[PAD_NAME_MAX] = '\0';
        lua_pushstring(L, name);
        lua_setfield(L, -2, "name");
        lua_pushstring(L, pad_type_name(p->type));
        lua_setfield(L, -2, "type");
        lua_pushboolean(L, p->flags & PAD_F_STANDARD);
        lua_setfield(L, -2, "standard");
        lua_pushboolean(L, p->flags & PAD_F_RUMBLE);
        lua_setfield(L, -2, "rumble");
        lua_pushinteger(L, p->nbuttons);
        lua_setfield(L, -2, "buttons");
        lua_pushinteger(L, p->naxes);
        lua_setfield(L, -2, "axes");
        lua_pushinteger(L, p->vendor);
        lua_setfield(L, -2, "vendor");
        lua_pushinteger(L, p->product);
        lua_setfield(L, -2, "product");
        lua_rawseti(L, -2, (lua_Integer)i + 1);
    }
    return 1;
}

static void set_bool(lua_State *L, const char *k, int v)
{
    lua_pushboolean(L, v != 0);
    lua_setfield(L, -2, k);
}

static void set_num(lua_State *L, const char *k, double v)
{
    lua_pushnumber(L, v);
    lua_setfield(L, -2, k);
}

static double stick(int16_t v)
{
    return v < 0 ? v / 32768.0 : v / 32767.0;
}

static int l_pad(lua_State *L)
{
    uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    struct pad_request rq = { .op = PAD_STATE, .id = id };
    struct pad_state s;
    if (pad_call(&rq, sizeof rq, &s, sizeof s) < 0) {
        lua_pushnil(L);
        return 1;
    }
    /* standard or not: the list says (asked again at most once a second) */
    static uint32_t known_serial;
    static int known_flags;
    static double known_at;
    double now = (double)sys_clock() / 1e6;
    if (s.serial != known_serial || now - known_at > 1000) {
        known_flags = pad_flags(id);
        known_serial = s.serial;
        known_at = now;
    }
    const struct pad_raw *r = &s.raw;
    lua_createtable(L, 0, 24);
    lua_createtable(L, r->nbuttons, 0);
    for (int b = 0; b < r->nbuttons && b < PAD_RAW_BUTTONS; b++) {
        lua_pushboolean(L, (r->buttons >> b) & 1);
        lua_rawseti(L, -2, b + 1);
    }
    lua_setfield(L, -2, "buttons");
    lua_createtable(L, r->naxes, 0);
    for (int a = 0; a < r->naxes && a < PAD_RAW_AXES; a++) {
        lua_pushnumber(L, stick(r->axis[a]));
        lua_rawseti(L, -2, a + 1);
    }
    lua_setfield(L, -2, "axes");
    set_bool(L, "up", r->hat & PAD_HAT_UP);
    set_bool(L, "down", r->hat & PAD_HAT_DOWN);
    set_bool(L, "left", r->hat & PAD_HAT_LEFT);
    set_bool(L, "right", r->hat & PAD_HAT_RIGHT);
    if (known_flags >= 0 && (known_flags & PAD_F_STANDARD)) {
        static const char *const names[] = { "a", "b", "x", "y", "lb", "rb", "back",
                                             "start", "ls", "rs", "guide", "misc" };
        for (int b = 0; b < 12; b++)
            set_bool(L, names[b], (r->buttons >> b) & 1);
        set_num(L, "lx", stick(r->axis[PAD_AXIS_LX]));
        set_num(L, "ly", stick(r->axis[PAD_AXIS_LY]));
        set_num(L, "rx", stick(r->axis[PAD_AXIS_RX]));
        set_num(L, "ry", stick(r->axis[PAD_AXIS_RY]));
        set_num(L, "lt", (r->axis[PAD_AXIS_LT] + 32768) / 65535.0);
        set_num(L, "rt", (r->axis[PAD_AXIS_RT] + 32768) / 65535.0);
    }
    return 1;
}

/* gfx.notify(title [, body [, icon [, app [, ms]]]]): a notification (a
   toast from the session's notifyd). true, or nil and why. */
static int l_notify(lua_State *L)
{
    const char *title = luaL_checkstring(L, 1);
    const char *body = luaL_optstring(L, 2, NULL);
    const char *icon = luaL_optstring(L, 3, NULL);
    const char *app = luaL_optstring(L, 4, NULL);
    int ms = (int)luaL_optinteger(L, 5, 0);
    int r = gfx_notify_full(app, title, body, icon, ms);
    if (r < 0) {
        lua_pushnil(L);
        lua_pushstring(L, r == RAT_ENOENT ? "no notification service" : "refused");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int l_rumble(lua_State *L)
{
    uint32_t id = (uint32_t)luaL_checkinteger(L, 1);
    double strong = luaL_checknumber(L, 2), weak = luaL_checknumber(L, 3);
    lua_Integer ms = luaL_optinteger(L, 4, 300);
    strong = strong < 0 ? 0 : strong > 1 ? 1 : strong;
    weak = weak < 0 ? 0 : weak > 1 ? 1 : weak;
    struct pad_rumble rq = { .op = PAD_RUMBLE, .id = id, .strong = (uint16_t)(strong * 65535),
                             .weak = (uint16_t)(weak * 65535),
                             .ms = (uint32_t)(ms < 0 ? 0 : ms > 10000 ? 10000 : ms) };
    struct pad_reply r;
    int64_t st = pad_call(&rq, sizeof rq, &r, sizeof r);
    if (st < 0) {
        lua_pushnil(L);
        lua_pushstring(L, st == RAT_ENOENT ? "no such pad" : st == RAT_EPERM ? "not allowed"
                                                                            : "it cannot rumble");
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

int luaopen_gfx(lua_State *L)
{
    static const luaL_Reg methods[] = {
        { "fill", l_fill },         { "text", l_text },
        { "textwidth", l_textwidth },
        { "show", l_show },         { "size", l_size },
        { "focus", l_focus },       { "setfont", l_setfont },
        { "uifont", l_uifont },
        { "blit", l_blit },
        { "trapezoid", l_trapezoid }, { "ellipse", l_ellipse },
        { "clip", l_clip },
        { "wait", l_wait },         { "close", l_close },
        { NULL, NULL },
    };
    luaL_newmetatable(L, WINDOW_MT);
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");         /* mt.__index = mt */
    lua_pushcfunction(L, l_close);
    lua_setfield(L, -2, "__gc");            /* close on collection */
    luaL_setfuncs(L, methods, 0);
    lua_pop(L, 1);

    luaL_newmetatable(L, FONT_MT);          /* just a tag for luaL_checkudata */
    lua_pop(L, 1);

    static const luaL_Reg image_methods[] = {
        { "size", l_image_size },     { "rotate", l_image_rotate },
        { "flip", l_image_flip },     { "scale", l_image_scale },
        { "pixel", l_image_pixel },   { "savepng", l_image_savepng },
        { "copy", l_image_copy },
        { NULL, NULL },
    };
    luaL_newmetatable(L, IMAGE_MT);         /* frees the decoded pixels on __gc */
    lua_pushvalue(L, -1);
    lua_setfield(L, -2, "__index");
    luaL_setfuncs(L, image_methods, 0);
    lua_pushcfunction(L, l_image_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);

    static const luaL_Reg functions[] = {
        { "pads", l_pads },         { "pad", l_pad },
        { "rumble", l_rumble },     { "notify", l_notify },
        { "open", l_open },         { "loadfont", l_loadfont },
        { "clock", l_clock },       { "wait", l_gwait },
        { "theme", l_theme },
        { "loadimage", l_loadimage }, { "clipimage", l_clipimage },
        { "screen", l_screen },       { "modes", l_modes },
        { "setmode", l_setmode },     { "screenshot", l_screenshot },
        /* system dialogs */
        { "openfile", l_openfile },   { "savefile", l_savefile },
        { "pickfolder", l_pickfolder },
        { "message", l_message },     { "confirm", l_confirm },
        { "info", l_info },           { "warning", l_warning },
        { "error", l_error },         { "input", l_input },
        { "pickcolor", l_pickcolor }, { "pickfont", l_pickfont },
        { "pickfontstyle", l_pickfontstyle },
        { "properties", l_properties },
        { "form", l_form },
        { NULL, NULL },
    };
    luaL_newlib(L, functions);
    lua_pushliteral(L, LUAMOD_GFX_VERSION);
    lua_setfield(L, -2, "_VERSION");
    return 1;
}
