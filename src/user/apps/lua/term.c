/*
 * term - a Lua module for full-screen terminal programs (the editor).
 *
 *   term.raw()        raw mode: no echo, no line editing, every key at once
 *                     (output keeps "\n" -> "\r\n")
 *   term.restore()    back to normal (line) mode
 *   term.readkey()    the next key: a name and its bytes, or nil at the end
 *   term.size()       columns, rows
 *   term.isatty()     is stdin a terminal?
 *   term.keys(on)     (1.1) ask the terminal for keys with their modifiers
 *                     and the F-keys (ESC [ ? 2027 h); off again on restore
 *
 * Key names: a printable character is itself ("a", "A", "5", " ", or a
 * UTF-8 one such as "ő", its 2-4 bytes); the
 * others are "enter", "tab", "backspace", "escape", "up", "down", "left",
 * "right", "home", "end", "insert", "delete", "pageup", "pagedown", and
 * "ctrl-a" ... "ctrl-z". With term.keys(true) also "f1" ... "f12",
 * "shift-tab", and the keys above with what was held, in the order
 * ctrl-, alt-, shift-: "shift-up", "ctrl-right", "ctrl-shift-end",
 * "shift-f3" (xterm's ESC [ 1 ; m X, m = 1 + Shift + 2 Alt + 4 Ctrl).
 * A sequence we do not know is "unknown"; the second result always holds
 * the raw bytes.
 *
 * Keys arrive as bytes: the terminal window turns the Up arrow into the
 * three bytes ESC [ A, and Escape alone into one ESC. The window sends a
 * key's bytes in one write, so a read that returns ESC alone was the
 * Escape key. Several keys may come in one read (fast typing): the rest
 * waits in `pending` for the next call.
 *
 * Lua's io.read must not be mixed with readkey: io.read keeps its own
 * buffer of stdin, and each would miss what the other already took.
 *
 * Linked into /bin/lua (there is no dlopen), and found by require("term")
 * through package.preload (main.c).
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/termios.h>
#include <unistd.h>

#include "lauxlib.h"
#include "lua.h"
#include "luamods.h"

static struct termios saved;    /* the mode before raw() */
static int is_raw, keys_on;

static void say(const char *s)
{
    ssize_t n;
    do {
        n = write(1, s, strlen(s));
    } while (n < 0 && errno == EINTR);
}

static int restore_mode(void)
{
    if (keys_on) {
        say("\x1b[?2027l");             /* plain keys again, for the shell */
        keys_on = 0;
    }
    if (is_raw && tcsetattr(0, TCSANOW, &saved) != 0)
        return -1;
    is_raw = 0;
    return 0;
}

/* The safety net: a hidden object in the registry whose finalizer puts the
   terminal back when Lua closes, even when a script ended with an error.
   Otherwise the shell would be left with no echo and no line editing. */
static int guard_gc(lua_State *L)
{
    (void)L;
    restore_mode();
    return 0;
}

static void make_guard(lua_State *L)
{
    if (lua_getfield(L, LUA_REGISTRYINDEX, "term.guard") != LUA_TNIL) {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);
    lua_newuserdatauv(L, 1, 0);
    lua_newtable(L);
    lua_pushcfunction(L, guard_gc);
    lua_setfield(L, -2, "__gc");
    lua_setmetatable(L, -2);
    lua_setfield(L, LUA_REGISTRYINDEX, "term.guard");
}

static int term_raw(lua_State *L)
{
    if (!is_raw) {
        struct termios raw;
        if (tcgetattr(0, &saved) != 0)
            return luaL_fileresult(L, 0, "stdin");
        raw = saved;
        cfmakeraw(&raw);
        /* Raw input, but keep "\n" -> "\r\n" on output: print and Lua's
           error messages then still start at the left edge. (cfmakeraw
           turns this off too; a full-screen program moves the cursor
           itself and loses nothing.) */
        raw.c_oflag |= OPOST | ONLCR;
        if (tcsetattr(0, TCSANOW, &raw) != 0)
            return luaL_fileresult(L, 0, "stdin");
        is_raw = 1;
        make_guard(L);
    }
    lua_pushboolean(L, 1);
    return 1;
}

static int term_restore(lua_State *L)
{
    if (restore_mode() != 0)
        return luaL_fileresult(L, 0, "stdin");
    lua_pushboolean(L, 1);
    return 1;
}

/* term.keys(on): the terminal sends Shift+Up as ESC [ 1 ; 2 A, F1 as
   ESC O P, ... once asked; without asking, programs that know only the
   plain keys (the shell, less, Links) get only those. */
static int term_keys(lua_State *L)
{
    int on = lua_toboolean(L, 1);
    say(on ? "\x1b[?2027h" : "\x1b[?2027l");
    keys_on = on;
    if (on)
        make_guard(L);                  /* switched off again when Lua closes */
    lua_pushboolean(L, 1);
    return 1;
}

static int term_size(lua_State *L)
{
    struct winsize ws;
    if (tcgetwinsize(0, &ws) != 0)
        return luaL_fileresult(L, 0, "stdin");
    lua_pushinteger(L, ws.ws_col);
    lua_pushinteger(L, ws.ws_row);
    return 2;
}

static int term_isatty(lua_State *L)
{
    lua_pushboolean(L, isatty(0));
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Keys                                                                     */
/* ------------------------------------------------------------------------ */

static unsigned char pending[64];
static int pending_len;

/* Read more bytes after what is pending; > 0, or 0 at the end, -1 on error. */
static int read_more(void)
{
    if (pending_len == (int)sizeof(pending))
        return 1;
    ssize_t n;
    do {
        n = read(0, pending + pending_len, sizeof(pending) - (size_t)pending_len);
    } while (n < 0 && errno == EINTR);
    if (n > 0)
        pending_len += (int)n;
    return (int)n;
}

/* An escape sequence starting at pending[0] = ESC, pending[1] = '[' or 'O':
   ESC [ <number> [; <modifier>] <final>. Sets *len to its length (reading
   more if the window's bytes were split), and returns the key's name, in
   `buf` when it carries a modifier. */
static const char *escape_sequence(int *len, char *buf, size_t size)
{
    int i = 2, n[2] = { 0, 0 }, k = 0;
    for (;;) {
        while (i >= pending_len)
            if (read_more() <= 0) {
                *len = pending_len;
                return "unknown";
            }
        unsigned char c = pending[i];
        if (c >= '0' && c <= '9') {
            n[k] = n[k] * 10 + (c - '0');
            i++;
            continue;
        }
        if (c == ';') {                 /* the modifier follows */
            k = 1;
            i++;
            continue;
        }
        *len = i + 1;
        const char *key = NULL;
        switch (c) {
        case 'A': key = "up"; break;
        case 'B': key = "down"; break;
        case 'C': key = "right"; break;
        case 'D': key = "left"; break;
        case 'H': key = "home"; break;
        case 'F': key = "end"; break;
        case 'P': key = "f1"; break;
        case 'Q': key = "f2"; break;
        case 'R': key = "f3"; break;
        case 'S': key = "f4"; break;
        case 'Z': return "shift-tab";
        case '~':
            switch (n[0]) {
            case 1: case 7: key = "home"; break;
            case 2: key = "insert"; break;
            case 3: key = "delete"; break;
            case 4: case 8: key = "end"; break;
            case 5: key = "pageup"; break;
            case 6: key = "pagedown"; break;
            case 11: key = "f1"; break;
            case 12: key = "f2"; break;
            case 13: key = "f3"; break;
            case 14: key = "f4"; break;
            case 15: key = "f5"; break;
            case 17: key = "f6"; break;
            case 18: key = "f7"; break;
            case 19: key = "f8"; break;
            case 20: key = "f9"; break;
            case 21: key = "f10"; break;
            case 23: key = "f11"; break;
            case 24: key = "f12"; break;
            }
            break;
        }
        if (!key)
            return "unknown";
        int m = n[1] > 1 ? n[1] - 1 : 0;   /* Shift 1, Alt 2, Ctrl 4 */
        if (!m)
            return key;
        snprintf(buf, size, "%s%s%s%s", (m & 4) ? "ctrl-" : "", (m & 2) ? "alt-" : "",
                 (m & 1) ? "shift-" : "", key);
        return buf;
    }
}

static int term_readkey(lua_State *L)
{
    if (pending_len == 0) {
        int r = read_more();
        if (r == 0) {
            lua_pushnil(L);         /* end of input: the terminal is gone */
            return 1;
        }
        if (r < 0)
            return luaL_fileresult(L, 0, "stdin");
    }

    unsigned char c = pending[0];
    int len = 1;
    char name[32];
    const char *key = name;

    if (c == 0x1B) {
        if (pending_len > 1 && (pending[1] == '[' || pending[1] == 'O'))
            key = escape_sequence(&len, name, sizeof name);
        else
            key = "escape";         /* ESC alone, or ESC + key (Alt): Escape */
    } else if (c == '\r' || c == '\n') {
        key = "enter";
    } else if (c == '\t') {
        key = "tab";
    } else if (c == 0x7F || c == '\b') {
        key = "backspace";
    } else if (c >= 1 && c <= 26) {
        strcpy(name, "ctrl-a");
        name[5] = (char)('a' + c - 1);
    } else if (c < 32) {
        strcpy(name, "ctrl-?");
        name[5] = (char)(c + 64);   /* ctrl-@ ctrl-[ ctrl-\ ctrl-] ctrl-^ ctrl-_ */
    } else if (c >= 0xC2 && c <= 0xF4) {
        /* A UTF-8 character of 2-4 bytes (ő, €): the key is all of them. */
        len = c >= 0xF0 ? 4 : c >= 0xE0 ? 3 : 2;
        while (pending_len < len && read_more() > 0)
            ;
        int i = 1;
        while (i < len && i < pending_len && (pending[i] & 0xC0) == 0x80)
            i++;
        len = i;                    /* cut short: just what there was */
        memcpy(name, pending, (size_t)len);
        name[len] = '\0';
    } else {
        name[0] = (char)c;          /* the character itself */
        name[1] = '\0';
    }

    lua_pushstring(L, key);
    lua_pushlstring(L, (const char *)pending, (size_t)len);
    memmove(pending, pending + len, (size_t)(pending_len - len));
    pending_len -= len;
    return 2;
}

int luaopen_term(lua_State *L)
{
    static const luaL_Reg functions[] = {
        { "raw", term_raw },         { "restore", term_restore },
        { "readkey", term_readkey }, { "size", term_size },
        { "isatty", term_isatty },   { "keys", term_keys },
        { NULL, NULL },
    };
    luaL_newlib(L, functions);
    lua_pushliteral(L, LUAMOD_TERM_VERSION);
    lua_setfield(L, -2, "_VERSION");
    return 1;
}
