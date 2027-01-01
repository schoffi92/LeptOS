/*
 * luamgf.c - the Lua binding of MGF, LeptOS's widget toolkit (libmgf.so):
 * local mgf = require "mgf".
 *
 *   local mgf = require "mgf"
 *   local win = mgf.window("Hello", 320, 200)
 *   local col = win:vbox()
 *   local name = col:lineedit("")
 *   col:button("&Greet"):on("clicked", function()
 *       mgf.message(win, "info", "ok", "Hello, " .. name:text())
 *   end)
 *   mgf.run()
 *
 * A widget is a userdata with methods (w:text(), w:on(...)); it may also
 * hold fields of the program's own (w.count = 3). Each MGF widget has one
 * userdata, so the same widget always comes back as the same value. When
 * the widget is destroyed (mgf.close, w:destroy, its window closing) the
 * userdata stays but is dead: calling its methods is an error, w:alive()
 * says false.
 *
 * Handlers are Lua functions called with the widget (and, for a menu
 * item, the item's text and whether it is checked). An error in a handler
 * stops the loop: mgf.run (or the dialog's run) raises it, with the
 * handler's traceback.
 *
 * A .ui form: mgf.ui(parent, "form.ui") or mgf.ui_dialog(owner, "form.ui")
 * builds it; ui:connect{ on_save_clicked = function(w) ... end } connects
 * handlers by Qt's names; ui:get, ui:set, ui:values() as text.
 *
 * Signals by name: "clicked", "changed", "activated", "close", "resized",
 * "focus_in", "focus_out", "sorted", "expanding", "context", or Qt's names
 * ("toggled", "valueChanged", "returnPressed"...).
 */
#include <stdlib.h>
#include <string.h>
#include "lua.h"
#include "lauxlib.h"
#include "mgf.h"
#include "luamods.h"

#define WIDGET_MT "mgf.widget"
#define MENU_MT   "mgf.menu"
#define UI_MT     "mgf.ui"
#define WIDGETS   "mgf.widgets"         /* registry: lightuserdata(widget) -> userdata */
#define POPUP     "mgf.popup"           /* registry: the context menu shown last */

struct cb {                             /* a Lua function a widget calls */
    struct cb *next;
    lua_State *L;
    int ref;
};

struct lw {                             /* a widget's userdata */
    MgfWidget *w;
    struct cb *cbs;                     /* unreferenced when the widget goes */
};

struct lmenu {
    MgfMenu *m;
    int owned;                          /* not yet given to a menu bar or a submenu */
    struct cb *cbs;
};

struct lui {
    MgfUi *ui;
    MgfWidget *root;                    /* to know when it went */
};

static lua_State *cur_L;                /* the state handlers run on: the one calling MGF */
static int pending_error = LUA_NOREF;   /* a handler's error, raised when the loop returns */
static int in_loop;                     /* mgf.run, mgf.process or a dialog's run is running */

/* ---- Widgets as userdata ------------------------------------------------- */

static void free_cbs(lua_State *L, struct cb *c)
{
    while (c) {
        struct cb *n = c->next;
        luaL_unref(L, LUA_REGISTRYINDEX, c->ref);
        free(c);
        c = n;
    }
}

static void widget_gone(MgfWidget *w, void *data)
{
    struct lw *u = data;
    lua_State *L = cur_L;
    if (!L) return;
    free_cbs(L, u->cbs);
    u->cbs = NULL;
    u->w = NULL;
    if (lua_getfield(L, LUA_REGISTRYINDEX, WIDGETS) == LUA_TTABLE) {
        lua_pushlightuserdata(L, w);
        lua_pushnil(L);
        lua_rawset(L, -3);
    }
    lua_pop(L, 1);
}

/* Push w's userdata, making it the first time. */
static void push_widget(lua_State *L, MgfWidget *w)
{
    if (!w) { lua_pushnil(L); return; }
    lua_getfield(L, LUA_REGISTRYINDEX, WIDGETS);
    lua_pushlightuserdata(L, w);
    if (lua_rawget(L, -2) != LUA_TNIL) {
        lua_remove(L, -2);
        return;
    }
    lua_pop(L, 1);
    struct lw *u = lua_newuserdatauv(L, sizeof *u, 1);
    u->w = w;
    u->cbs = NULL;
    luaL_setmetatable(L, WIDGET_MT);
    lua_newtable(L);                    /* the program's own fields */
    lua_setiuservalue(L, -2, 1);
    lua_pushlightuserdata(L, w);
    lua_pushvalue(L, -2);
    lua_rawset(L, -4);
    lua_remove(L, -2);
    mgf_on(w, MGF_DESTROYED, widget_gone, u);
}

static struct lw *checklw(lua_State *L, int i)
{
    cur_L = L;
    return luaL_checkudata(L, i, WIDGET_MT);
}

static MgfWidget *checkw(lua_State *L, int i)
{
    struct lw *u = checklw(L, i);
    if (!u->w) luaL_error(L, "mgf: this widget was destroyed");
    return u->w;
}

static MgfWidget *optw(lua_State *L, int i)
{
    return lua_isnoneornil(L, i) ? NULL : checkw(L, i);
}

static int is(MgfWidget *w, const char *cls) { return strcmp(mgf_class(w)->name, cls) == 0; }

/* ---- Handlers -------------------------------------------------------------- */

static int traceback(lua_State *L)
{
    const char *msg = lua_tostring(L, 1);
    luaL_traceback(L, L, msg ? msg : "(error object is not a string)", 1);
    return 1;
}

/* Call the function on top of the stack with nargs arguments under it...
   (function, args): an error is kept for later and stops the loop. */
static void call(lua_State *L, int nargs)
{
    int base = lua_gettop(L) - nargs;
    lua_State *outer = cur_L;
    lua_pushcfunction(L, traceback);
    lua_insert(L, base);
    if (lua_pcall(L, nargs, 0, base) != LUA_OK) {
        if (pending_error == LUA_NOREF) pending_error = luaL_ref(L, LUA_REGISTRYINDEX);
        else lua_pop(L, 1);
        if (in_loop) mgf_quit(1);       /* outside a loop (w:click...) it comes back at once */
    }
    cur_L = outer;                      /* a coroutine the function ran may be over by now */
    lua_remove(L, base);
}

static void raise_pending(lua_State *L)
{
    if (pending_error == LUA_NOREF) return;
    lua_rawgeti(L, LUA_REGISTRYINDEX, pending_error);
    luaL_unref(L, LUA_REGISTRYINDEX, pending_error);
    pending_error = LUA_NOREF;
    lua_error(L);
}

static struct cb *new_cb(lua_State *L, int fn_index, struct cb **list)
{
    luaL_checktype(L, fn_index, LUA_TFUNCTION);
    struct cb *c = malloc(sizeof *c);
    if (!c) luaL_error(L, "mgf: out of memory");
    lua_pushvalue(L, fn_index);
    c->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    c->L = L;
    c->next = *list;
    *list = c;
    return c;
}

static void widget_handler(MgfWidget *w, void *data)
{
    struct cb *c = data;
    lua_State *L = cur_L ? cur_L : c->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, c->ref);
    push_widget(L, w);
    call(L, 1);
}

/* Connect c to w's signal. widget_gone frees c when w is destroyed, so it
   has to be the last to hear of that. */
static void connect(MgfWidget *w, struct lw *u, int sig, struct cb *c)
{
    mgf_on(w, sig, widget_handler, c);
    if (sig == MGF_DESTROYED) {
        mgf_off(w, MGF_DESTROYED, widget_gone, u);
        mgf_on(w, MGF_DESTROYED, widget_gone, u);
    }
}

static const struct { const char *name; int signal; } signal_names[] = {
    { "clicked", MGF_CLICKED }, { "changed", MGF_CHANGED }, { "activated", MGF_ACTIVATED },
    { "close", MGF_CLOSE }, { "resized", MGF_RESIZED }, { "focus_in", MGF_FOCUS_IN },
    { "focus_out", MGF_FOCUS_OUT }, { "destroyed", MGF_DESTROYED }, { "sorted", MGF_SORTED },
    { "expanding", MGF_EXPANDING }, { "context", MGF_CONTEXT },
};

static int check_signal(lua_State *L, int i)
{
    if (lua_type(L, i) == LUA_TNUMBER) return (int)lua_tointeger(L, i);
    size_t n;
    const char *s = luaL_checklstring(L, i, &n);
    for (size_t k = 0; k < sizeof signal_names / sizeof signal_names[0]; k++)
        if (!strcmp(signal_names[k].name, s)) return signal_names[k].signal;
    int sig = mgf_ui_signal(s, n);
    if (sig < 0) luaL_error(L, "mgf: no signal named '%s'", s);
    return sig;
}

/* w:on(signal, fn): fn(w) each time. Returns w (to chain). */
static int w_on(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    struct lw *u = lua_touserdata(L, 1);
    int sig = check_signal(L, 2);
    connect(w, u, sig, new_cb(L, 3, &u->cbs));
    lua_settop(L, 1);
    return 1;
}

/* w:cancel(): inside a "close" handler, keep the window open. */
static int w_cancel(lua_State *L) { mgf_cancel(checkw(L, 1)); return 0; }

static int w_emit(lua_State *L)
{
    lua_pushboolean(L, mgf_emit(checkw(L, 1), check_signal(L, 2)));
    return 1;
}

/* ---- Making widgets ---------------------------------------------------------- */

static int made(lua_State *L, MgfWidget *w)
{
    if (!w) return luaL_error(L, "mgf: the widget could not be made");
    push_widget(L, w);
    return 1;
}

static const char *opts(lua_State *L, int i) { return luaL_optstring(L, i, ""); }

static int w_vbox(lua_State *L)     { return made(L, mgf_vbox(checkw(L, 1))); }
static int w_hbox(lua_State *L)     { return made(L, mgf_hbox(checkw(L, 1))); }
static int w_grid(lua_State *L)     { return made(L, mgf_grid(checkw(L, 1))); }
static int w_form(lua_State *L)     { return made(L, mgf_form(checkw(L, 1))); }
static int w_panel(lua_State *L)    { return made(L, mgf_panel(checkw(L, 1))); }
static int w_label(lua_State *L)    { return made(L, mgf_label(checkw(L, 1), opts(L, 2))); }
static int w_button(lua_State *L)   { return made(L, mgf_button(checkw(L, 1), opts(L, 2))); }
static int w_checkbox(lua_State *L) { return made(L, mgf_checkbox(checkw(L, 1), opts(L, 2), lua_toboolean(L, 3))); }
static int w_radio(lua_State *L)    { return made(L, mgf_radio(checkw(L, 1), opts(L, 2))); }
static int w_lineedit(lua_State *L) { return made(L, mgf_lineedit(checkw(L, 1), opts(L, 2))); }
static int w_textedit(lua_State *L) { return made(L, mgf_textedit(checkw(L, 1), opts(L, 2))); }
static int w_groupbox(lua_State *L) { return made(L, mgf_groupbox(checkw(L, 1), opts(L, 2))); }
static int w_separator(lua_State *L){ return made(L, mgf_separator(checkw(L, 1))); }
static int w_spacer(lua_State *L)   { return made(L, mgf_spacer(checkw(L, 1))); }
static int w_listbox(lua_State *L)  { return made(L, mgf_listbox(checkw(L, 1))); }
static int w_listview(lua_State *L) { return made(L, mgf_listview(checkw(L, 1))); }
static int w_combobox(lua_State *L) { return made(L, mgf_combobox(checkw(L, 1))); }
static int w_tree(lua_State *L)     { return made(L, mgf_tree(checkw(L, 1))); }
static int w_tabs(lua_State *L)     { return made(L, mgf_tabs(checkw(L, 1))); }
static int w_scrollarea(lua_State *L) { return made(L, mgf_scrollarea(checkw(L, 1))); }
static int w_menubar(lua_State *L)  { return made(L, mgf_menubar(checkw(L, 1))); }
static int w_toolbar(lua_State *L)  { return made(L, mgf_toolbar(checkw(L, 1))); }
static int w_statusbar(lua_State *L){ return made(L, mgf_statusbar(checkw(L, 1))); }

static int w_image(lua_State *L)
{
    return made(L, mgf_image(checkw(L, 1), luaL_optstring(L, 2, NULL)));
}

static int w_spinbox(lua_State *L)
{
    MgfWidget *p = checkw(L, 1);
    return made(L, mgf_spinbox(p, (int)luaL_optinteger(L, 2, 0), (int)luaL_optinteger(L, 3, 100),
                               (int)luaL_optinteger(L, 4, 0)));
}

static int w_slider(lua_State *L)
{
    MgfWidget *p = checkw(L, 1);
    return made(L, mgf_slider(p, (int)luaL_optinteger(L, 2, 0), (int)luaL_optinteger(L, 3, 100),
                              (int)luaL_optinteger(L, 4, 0), lua_toboolean(L, 5) ? MGF_VERTICAL : 0));
}

static int w_progress(lua_State *L)
{
    return made(L, mgf_progress(checkw(L, 1), (int)luaL_optinteger(L, 2, 100)));
}

static int w_splitter(lua_State *L)
{
    return made(L, mgf_splitter(checkw(L, 1), lua_toboolean(L, 2) ? MGF_VERTICAL : 0));
}

/* ---- Every widget -------------------------------------------------------------- */

static int w_alive(lua_State *L) { lua_pushboolean(L, checklw(L, 1)->w != NULL); return 1; }
static int w_text(lua_State *L)  { lua_pushstring(L, mgf_text(checkw(L, 1))); return 1; }
static int w_name(lua_State *L)  { lua_pushstring(L, mgf_name(checkw(L, 1)) ? mgf_name(checkw(L, 1)) : ""); return 1; }
static int w_class(lua_State *L) { lua_pushstring(L, mgf_class(checkw(L, 1))->name); return 1; }
static int w_parent(lua_State *L){ push_widget(L, mgf_parent(checkw(L, 1))); return 1; }
static int w_window(lua_State *L){ push_widget(L, mgf_window_of(checkw(L, 1))); return 1; }
static int w_find(lua_State *L)  { push_widget(L, mgf_find(checkw(L, 1), luaL_checkstring(L, 2))); return 1; }
static int w_enabled(lua_State *L) { lua_pushboolean(L, mgf_enabled(checkw(L, 1))); return 1; }
static int w_visible(lua_State *L) { lua_pushboolean(L, mgf_visible(checkw(L, 1))); return 1; }
static int w_focused(lua_State *L) { lua_pushboolean(L, mgf_focused(checkw(L, 1))); return 1; }
static int w_checked(lua_State *L) { lua_pushboolean(L, mgf_checked(checkw(L, 1))); return 1; }

static int w_set_text(lua_State *L) { mgf_set_text(checkw(L, 1), luaL_checkstring(L, 2)); lua_settop(L, 1); return 1; }
static int w_set_name(lua_State *L) { mgf_set_name(checkw(L, 1), luaL_checkstring(L, 2)); lua_settop(L, 1); return 1; }
static int w_set_enabled(lua_State *L) { mgf_set_enabled(checkw(L, 1), lua_toboolean(L, 2)); return 0; }
static int w_set_visible(lua_State *L) { mgf_set_visible(checkw(L, 1), lua_toboolean(L, 2)); return 0; }
static int w_set_checked(lua_State *L) { mgf_set_checked(checkw(L, 1), lua_toboolean(L, 2)); return 0; }
static int w_focus(lua_State *L) { mgf_set_focus(checkw(L, 1)); return 0; }
static int w_update(lua_State *L) { mgf_update(checkw(L, 1)); return 0; }

static int w_destroy(lua_State *L)
{
    struct lw *u = checklw(L, 1);
    if (u->w) mgf_destroy(u->w);
    return 0;
}

static int w_close(lua_State *L)
{
    struct lw *u = checklw(L, 1);
    if (u->w) mgf_close(u->w);
    return 0;
}

/* value: a spin box, slider or progress bar's number; a list's or combo
   box's current row (1-based, nil: none); a tab's page (1-based). */
static int w_value(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    int v;
    if (is(w, "list")) v = mgf_list_current(w);
    else if (is(w, "combobox")) v = mgf_combo_current(w);
    else if (is(w, "tabs")) v = mgf_tabs_current(w);
    else if (is(w, "splitter")) { lua_pushinteger(L, mgf_splitter_pos(w)); return 1; }
    else { lua_pushinteger(L, mgf_value(w)); return 1; }
    if (v < 0) lua_pushnil(L); else lua_pushinteger(L, v + 1);
    return 1;
}

static int w_set_value(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    int v = (int)luaL_checkinteger(L, 2);
    if (is(w, "list")) mgf_list_set_current(w, v - 1);
    else if (is(w, "combobox")) mgf_combo_set_current(w, v - 1);
    else if (is(w, "tabs")) mgf_tabs_set_current(w, v - 1);
    else if (is(w, "splitter")) mgf_splitter_set_pos(w, v);
    else mgf_set_value(w, v);
    return 0;
}

static int w_set_range(lua_State *L)
{
    mgf_set_range(checkw(L, 1), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3));
    return 0;
}

static int w_geometry(lua_State *L)
{
    MgfRect r = mgf_geometry(checkw(L, 1));
    lua_pushinteger(L, r.x); lua_pushinteger(L, r.y);
    lua_pushinteger(L, r.w); lua_pushinteger(L, r.h);
    return 4;
}

static int w_window_rect(lua_State *L)
{
    MgfRect r = mgf_window_rect(checkw(L, 1));
    lua_pushinteger(L, r.x); lua_pushinteger(L, r.y);
    lua_pushinteger(L, r.w); lua_pushinteger(L, r.h);
    return 4;
}

static int w_set_geometry(lua_State *L)
{
    mgf_set_geometry(checkw(L, 1), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3),
                     (int)luaL_checkinteger(L, 4), (int)luaL_checkinteger(L, 5));
    return 0;
}

static int w_size_hint(lua_State *L)
{
    int wd, ht;
    mgf_size_hint(checkw(L, 1), &wd, &ht);
    lua_pushinteger(L, wd);
    lua_pushinteger(L, ht);
    return 2;
}

static int w_set_size_hint(lua_State *L)
{
    mgf_set_size_hint(checkw(L, 1), (int)luaL_optinteger(L, 2, -1), (int)luaL_optinteger(L, 3, -1));
    lua_settop(L, 1);
    return 1;
}

static int w_set_stretch(lua_State *L) { mgf_set_stretch(checkw(L, 1), (int)luaL_checkinteger(L, 2)); lua_settop(L, 1); return 1; }
static int w_set_spacing(lua_State *L) { mgf_set_spacing(checkw(L, 1), (int)luaL_checkinteger(L, 2)); lua_settop(L, 1); return 1; }
static int w_set_margins(lua_State *L) { mgf_set_margins(checkw(L, 1), (int)luaL_checkinteger(L, 2)); lua_settop(L, 1); return 1; }

static int w_set_align(lua_State *L)
{
    static const char *const names[] = { "fill", "start", "center", "end", NULL };
    mgf_set_align(checkw(L, 1), luaL_checkoption(L, 2, "fill", names));
    lua_settop(L, 1);
    return 1;
}

/* A grid's child: w:place(row, col [, rowspan, colspan]), 1-based. */
static int w_place(lua_State *L)
{
    mgf_grid_cell(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1, (int)luaL_checkinteger(L, 3) - 1,
                  (int)luaL_optinteger(L, 4, 1), (int)luaL_optinteger(L, 5, 1));
    lua_settop(L, 1);
    return 1;
}

static int w_col_stretch(lua_State *L)
{
    mgf_grid_col_stretch(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1, (int)luaL_checkinteger(L, 3));
    return 0;
}

static int w_row_stretch(lua_State *L)
{
    mgf_grid_row_stretch(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1, (int)luaL_checkinteger(L, 3));
    return 0;
}

/* form:row(label, field): returns the label. */
static int w_row(lua_State *L)
{
    MgfWidget *f = checkw(L, 1);
    return made(L, mgf_form_row(f, luaL_checkstring(L, 2), checkw(L, 3)));
}

static int w_set_buddy(lua_State *L) { mgf_label_set_buddy(checkw(L, 1), checkw(L, 2)); return 0; }
static int w_set_wrap(lua_State *L)  { mgf_label_set_wrap(checkw(L, 1), (int)luaL_optinteger(L, 2, 3)); return 0; }
static int w_set_default(lua_State *L) { mgf_button_set_default(checkw(L, 1), lua_isnone(L, 2) || lua_toboolean(L, 2)); return 0; }
static int w_set_cancel(lua_State *L)  { mgf_button_set_cancel(checkw(L, 1), lua_isnone(L, 2) || lua_toboolean(L, 2)); return 0; }
static int w_set_password(lua_State *L) { mgf_lineedit_set_password(checkw(L, 1), lua_isnone(L, 2) || lua_toboolean(L, 2)); return 0; }
static int w_set_max(lua_State *L) { mgf_lineedit_set_max(checkw(L, 1), (int)luaL_checkinteger(L, 2)); return 0; }
static int w_set_placeholder(lua_State *L) { mgf_lineedit_set_placeholder(checkw(L, 1), luaL_checkstring(L, 2)); return 0; }
static int w_set_readonly(lua_State *L) { mgf_textedit_set_readonly(checkw(L, 1), lua_isnone(L, 2) || lua_toboolean(L, 2)); return 0; }
static int w_set_color(lua_State *L) { mgf_slider_set_color(checkw(L, 1), (int)luaL_checkinteger(L, 2)); return 0; }
static int w_set_image(lua_State *L) { lua_pushinteger(L, mgf_image_set(checkw(L, 1), luaL_optstring(L, 2, NULL))); return 1; }

/* ---- Lists, combo boxes, tabs, bars: add and friends ---------------------------- */

/* add(text): a list's row or a combo box's item (its 1-based index), a
   tab's page (the page: a column), a toolbar's button, a menu bar's menu
   (add(title, menu)). */
static struct lmenu *checkmenu(lua_State *L, int i) { cur_L = L; return luaL_checkudata(L, i, MENU_MT); }

static int w_add(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    const char *t = luaL_checkstring(L, 2);
    if (is(w, "list")) { lua_pushinteger(L, mgf_list_add(w, t) + 1); return 1; }
    if (is(w, "combobox")) { lua_pushinteger(L, mgf_combo_add(w, t) + 1); return 1; }
    if (is(w, "tabs")) return made(L, mgf_tabs_add(w, t));
    if (is(w, "toolbar")) return made(L, mgf_toolbar_add(w, t, NULL, 0, 0));
    if (is(w, "menubar")) {
        struct lmenu *m = checkmenu(L, 3);
        if (!m->owned) return luaL_error(L, "mgf: this menu is in use already");
        mgf_menubar_add(w, t, m->m);
        m->owned = 0;
        return 0;
    }
    return luaL_error(L, "mgf: a %s has no add", mgf_class(w)->name);
}

static int w_add_separator(lua_State *L) { mgf_toolbar_add_separator(checkw(L, 1)); return 0; }

static int w_clear(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    if (is(w, "list")) mgf_list_clear(w);
    else if (is(w, "combobox")) mgf_combo_clear(w);
    else if (is(w, "tree")) mgf_tree_clear(w);
    return 0;
}

static int w_count(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    lua_pushinteger(L, is(w, "combobox") ? mgf_combo_count(w) : mgf_list_count(w));
    return 1;
}

static int w_add_column(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    lua_pushinteger(L, mgf_list_add_column(w, luaL_checkstring(L, 2), (int)luaL_optinteger(L, 3, -1)) + 1);
    return 1;
}

static int w_cell(lua_State *L)
{
    lua_pushstring(L, mgf_list_cell(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1,
                                    (int)luaL_optinteger(L, 3, 1) - 1));
    return 1;
}

static int w_set_cell(lua_State *L)
{
    mgf_list_set_cell(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1, (int)luaL_checkinteger(L, 3) - 1,
                      luaL_checkstring(L, 4));
    return 0;
}

static int w_remove(lua_State *L) { mgf_list_remove(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1); return 0; }
static int w_set_multi(lua_State *L) { mgf_list_set_multi(checkw(L, 1), lua_isnone(L, 2) || lua_toboolean(L, 2)); return 0; }
/* list:row_at(x, y): the row there (from 1), nil below the rows. */
static int w_row_at(lua_State *L)
{
    int r = mgf_list_row_at(checkw(L, 1), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3));
    if (r < 0) lua_pushnil(L); else lua_pushinteger(L, r + 1);
    return 1;
}

static int w_selected(lua_State *L) { lua_pushboolean(L, mgf_list_selected(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1)); return 1; }
static int w_select(lua_State *L) { mgf_list_select(checkw(L, 1), (int)luaL_checkinteger(L, 2) - 1, lua_isnone(L, 3) || lua_toboolean(L, 3)); return 0; }
static int w_sort(lua_State *L) { mgf_list_sort(checkw(L, 1), (int)luaL_optinteger(L, 2, 1) - 1, lua_toboolean(L, 3)); return 0; }

/* Trees: items are light userdata, good while the item is in the tree. */
static MgfTreeItem *optitem(lua_State *L, int i)
{
    if (lua_isnoneornil(L, i)) return NULL;
    luaL_checktype(L, i, LUA_TLIGHTUSERDATA);
    return lua_touserdata(L, i);
}

static void push_item(lua_State *L, MgfTreeItem *it)
{
    if (it) lua_pushlightuserdata(L, it); else lua_pushnil(L);
}

static int w_add_item(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    push_item(L, mgf_tree_add(w, optitem(L, 2), luaL_checkstring(L, 3)));
    return 1;
}

static int w_item_text(lua_State *L) { checkw(L, 1); lua_pushstring(L, mgf_tree_text(optitem(L, 2))); return 1; }
static int w_set_item_text(lua_State *L) { mgf_tree_set_text(checkw(L, 1), optitem(L, 2), luaL_checkstring(L, 3)); return 0; }
static int w_remove_item(lua_State *L) { mgf_tree_remove(checkw(L, 1), optitem(L, 2)); return 0; }
static int w_expand(lua_State *L) { mgf_tree_expand(checkw(L, 1), optitem(L, 2), lua_isnone(L, 3) || lua_toboolean(L, 3)); return 0; }
static int w_expanded(lua_State *L) { checkw(L, 1); lua_pushboolean(L, mgf_tree_expanded(optitem(L, 2))); return 1; }
static int w_set_expandable(lua_State *L) { checkw(L, 1); mgf_tree_set_expandable(optitem(L, 2), lua_isnone(L, 3) || lua_toboolean(L, 3)); return 0; }
static int w_current_item(lua_State *L) { push_item(L, mgf_tree_current(checkw(L, 1))); return 1; }
static int w_set_current_item(lua_State *L) { mgf_tree_set_current(checkw(L, 1), optitem(L, 2)); return 0; }
static int w_event_item(lua_State *L) { push_item(L, mgf_tree_event_item(checkw(L, 1))); return 1; }
static int w_item_parent(lua_State *L) { checkw(L, 1); push_item(L, mgf_tree_parent(optitem(L, 2))); return 1; }

/* tree:children(item): an array of item's children (nil: the top). */
static int w_children(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    lua_newtable(L);
    int n = 0;
    for (MgfTreeItem *c = mgf_tree_first_child(w, optitem(L, 2)); c; c = mgf_tree_next_sibling(c)) {
        lua_pushlightuserdata(L, c);
        lua_rawseti(L, -2, ++n);
    }
    return 1;
}

static int w_set_widget(lua_State *L) { mgf_scrollarea_set_widget(checkw(L, 1), checkw(L, 2)); return 0; }
static int w_scroll_to(lua_State *L) { mgf_scrollarea_scroll_to(checkw(L, 1), (int)luaL_checkinteger(L, 2), (int)luaL_checkinteger(L, 3)); return 0; }
/* In a "context" handler: where the menu was asked for, in w. */
static int w_context_pos(lua_State *L)
{
    int x, y;
    mgf_context_pos(checkw(L, 1), &x, &y);
    lua_pushinteger(L, x);
    lua_pushinteger(L, y);
    return 2;
}

static int w_message(lua_State *L) { mgf_statusbar_message(checkw(L, 1), luaL_optstring(L, 2, "")); return 0; }

/* win:shortcut("Ctrl+S", fn): fn(win) on the key, anywhere in the window. */
static int w_shortcut(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    struct lw *u = lua_touserdata(L, 1);
    const char *keys = luaL_checkstring(L, 2);
    MgfKeyCombo k;
    if (mgf_parse_shortcut(keys, &k) < 0) return luaL_error(L, "mgf: '%s' is not a shortcut", keys);
    struct cb *c = new_cb(L, 3, &u->cbs);
    mgf_shortcut(w, keys, widget_handler, c);
    return 0;
}

/* w:popup(menu, x, y): a context menu at (x, y) in w. */
static int w_popup(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    struct lmenu *m = checkmenu(L, 2);
    lua_pushvalue(L, 2);                /* not collected while it is open */
    lua_setfield(L, LUA_REGISTRYINDEX, POPUP);
    mgf_menu_popup(m->m, w, (int)luaL_optinteger(L, 3, 0), (int)luaL_optinteger(L, 4, 0));
    return 0;
}

/* ---- Windows ----------------------------------------------------------------- */

static int w_repaint(lua_State *L) { lua_pushboolean(L, mgf_repaint(checkw(L, 1))); return 1; }
static int w_layout(lua_State *L) { mgf_layout(checkw(L, 1)); return 0; }

static int w_resize(lua_State *L)
{
    lua_pushboolean(L, mgf_window_resize(checkw(L, 1), (int)luaL_checkinteger(L, 2),
                                         (int)luaL_checkinteger(L, 3)) == 0);
    return 1;
}

static int w_feed_mouse(lua_State *L)
{
    static const char *const kinds[] = { "move", "press", "release", "wheel", NULL };
    MgfWidget *w = checkw(L, 1);
    mgf_feed_mouse(w, luaL_checkoption(L, 2, NULL, kinds), (int)luaL_checkinteger(L, 3),
                   (int)luaL_checkinteger(L, 4), (int)luaL_optinteger(L, 5, 0), (int)luaL_optinteger(L, 6, 0));
    raise_pending(L);
    return 0;
}

static int w_feed_key(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    mgf_feed_key(w, (int)luaL_checkinteger(L, 2), lua_toboolean(L, 3), lua_isnone(L, 4) || lua_toboolean(L, 4),
                 (int)luaL_optinteger(L, 5, 0), luaL_optstring(L, 6, ""));
    raise_pending(L);
    return 0;
}

/* w:click(): press and release the left button over the middle of w. */
static int w_click(lua_State *L)
{
    MgfWidget *w = checkw(L, 1);
    MgfWidget *win = mgf_window_of(w);
    mgf_layout(win);
    MgfRect r = mgf_window_rect(w);
    mgf_feed_mouse(win, 1, r.x + r.w / 2, r.y + r.h / 2, 1, 0);
    mgf_feed_mouse(win, 2, r.x + r.w / 2, r.y + r.h / 2, 0, 0);
    raise_pending(L);
    return 0;
}

/* dialog:run(): shows it and waits; its result (true for OK, false for
   Cancel; a number given to done other than 0 and 1 comes back as is). */
static void push_result(lua_State *L, int r)
{
    if (r == 0 || r == 1) lua_pushboolean(L, r);
    else lua_pushinteger(L, r);
}

static int w_run(lua_State *L)
{
    MgfWidget *d = checkw(L, 1);
    in_loop++;
    int r = mgf_dialog_run(d);
    in_loop--;
    raise_pending(L);
    push_result(L, r);
    return 1;
}

static int w_done(lua_State *L)
{
    MgfWidget *d = checkw(L, 1);
    int r = lua_isboolean(L, 2) ? lua_toboolean(L, 2) : (int)luaL_optinteger(L, 2, 1);
    mgf_dialog_done(d, r);
    return 0;
}

/* dialog:buttons(parent [, "ok" | "cancel" | "okcancel"]): the row. */
static int w_buttons(lua_State *L)
{
    MgfWidget *d = checkw(L, 1), *p = checkw(L, 2);
    const char *which = luaL_optstring(L, 3, "okcancel");
    int f = (strstr(which, "ok") ? MGF_OK : 0) | (strstr(which, "cancel") ? MGF_CANCEL : 0);
    return made(L, mgf_dialog_buttons(d, p, f));
}

/* Fields of the program's own, and the methods. */
static int w_index(lua_State *L)
{
    struct lw *u = luaL_checkudata(L, 1, WIDGET_MT);
    lua_getiuservalue(L, 1, 1);
    lua_pushvalue(L, 2);
    if (lua_rawget(L, -2) != LUA_TNIL) return 1;
    lua_pop(L, 2);
    (void)u;
    luaL_getmetatable(L, WIDGET_MT);
    lua_getfield(L, -1, "methods");
    lua_pushvalue(L, 2);
    lua_rawget(L, -2);
    return 1;
}

static int w_newindex(lua_State *L)
{
    luaL_checkudata(L, 1, WIDGET_MT);
    lua_getiuservalue(L, 1, 1);
    lua_pushvalue(L, 2);
    lua_pushvalue(L, 3);
    lua_rawset(L, -3);
    return 0;
}

static int w_tostring(lua_State *L)
{
    struct lw *u = luaL_checkudata(L, 1, WIDGET_MT);
    if (!u->w) lua_pushstring(L, "mgf widget (destroyed)");
    else lua_pushfstring(L, "mgf %s '%s'", mgf_class(u->w)->name, mgf_text(u->w));
    return 1;
}

static const luaL_Reg widget_methods[] = {
    { "on", w_on }, { "cancel", w_cancel }, { "emit", w_emit },
    { "vbox", w_vbox }, { "hbox", w_hbox }, { "grid", w_grid }, { "form", w_form }, { "panel", w_panel },
    { "label", w_label }, { "button", w_button }, { "checkbox", w_checkbox }, { "radio", w_radio },
    { "lineedit", w_lineedit }, { "textedit", w_textedit }, { "groupbox", w_groupbox },
    { "separator", w_separator }, { "spacer", w_spacer }, { "image", w_image },
    { "spinbox", w_spinbox }, { "slider", w_slider }, { "progress", w_progress },
    { "listbox", w_listbox }, { "listview", w_listview }, { "combobox", w_combobox }, { "tree", w_tree },
    { "tabs", w_tabs }, { "scrollarea", w_scrollarea }, { "splitter", w_splitter },
    { "menubar", w_menubar }, { "toolbar", w_toolbar }, { "statusbar", w_statusbar },
    { "alive", w_alive }, { "text", w_text }, { "set_text", w_set_text }, { "name", w_name },
    { "set_name", w_set_name }, { "class", w_class }, { "parent", w_parent }, { "window", w_window },
    { "find", w_find }, { "enabled", w_enabled }, { "set_enabled", w_set_enabled },
    { "visible", w_visible }, { "set_visible", w_set_visible }, { "focused", w_focused },
    { "focus", w_focus }, { "update", w_update }, { "destroy", w_destroy }, { "close", w_close },
    { "checked", w_checked }, { "set_checked", w_set_checked }, { "value", w_value },
    { "set_value", w_set_value }, { "set_range", w_set_range }, { "geometry", w_geometry },
    { "window_rect", w_window_rect }, { "set_geometry", w_set_geometry }, { "size_hint", w_size_hint },
    { "set_size_hint", w_set_size_hint }, { "set_stretch", w_set_stretch }, { "set_spacing", w_set_spacing },
    { "set_margins", w_set_margins }, { "set_align", w_set_align }, { "place", w_place },
    { "col_stretch", w_col_stretch }, { "row_stretch", w_row_stretch }, { "row", w_row },
    { "set_buddy", w_set_buddy }, { "set_wrap", w_set_wrap }, { "set_default", w_set_default },
    { "set_cancel", w_set_cancel }, { "set_password", w_set_password }, { "set_max", w_set_max },
    { "set_placeholder", w_set_placeholder }, { "set_readonly", w_set_readonly },
    { "set_color", w_set_color }, { "set_image", w_set_image },
    { "add", w_add }, { "add_separator", w_add_separator }, { "clear", w_clear }, { "count", w_count },
    { "add_column", w_add_column }, { "cell", w_cell }, { "set_cell", w_set_cell }, { "remove", w_remove },
    { "set_multi", w_set_multi }, { "selected", w_selected }, { "row_at", w_row_at }, { "select", w_select }, { "sort", w_sort },
    { "add_item", w_add_item }, { "item_text", w_item_text }, { "set_item_text", w_set_item_text },
    { "remove_item", w_remove_item }, { "expand", w_expand }, { "expanded", w_expanded },
    { "set_expandable", w_set_expandable }, { "current_item", w_current_item },
    { "set_current_item", w_set_current_item }, { "event_item", w_event_item },
    { "item_parent", w_item_parent }, { "children", w_children },
    { "set_widget", w_set_widget }, { "scroll_to", w_scroll_to }, { "message", w_message },
    { "shortcut", w_shortcut }, { "popup", w_popup }, { "context_pos", w_context_pos },
    { "repaint", w_repaint }, { "layout", w_layout }, { "resize", w_resize },
    { "feed_mouse", w_feed_mouse }, { "feed_key", w_feed_key }, { "click", w_click },
    { "run", w_run }, { "done", w_done }, { "buttons", w_buttons },
    { NULL, NULL }
};

/* ---- Menus ------------------------------------------------------------------ */

static void menu_handler(MgfMenuItem *it, void *data)
{
    struct cb *c = data;
    lua_State *L = cur_L ? cur_L : c->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, c->ref);
    lua_pushstring(L, mgf_menu_item_text(it));
    lua_pushboolean(L, mgf_menu_item_checked(it));
    call(L, 2);
}

static int l_menu(lua_State *L)
{
    struct lmenu *m = lua_newuserdatauv(L, sizeof *m, 0);
    m->m = mgf_menu_new();
    m->owned = 1;
    m->cbs = NULL;
    if (!m->m) return luaL_error(L, "mgf: out of memory");
    luaL_setmetatable(L, MENU_MT);
    return 1;
}

/* menu:add(text [, shortcut], fn [, {checkable=, checked=, enabled=}]) */
static int m_add(lua_State *L)
{
    struct lmenu *m = checkmenu(L, 1);
    const char *text = luaL_checkstring(L, 2);
    int fi = 3;
    const char *keys = NULL;
    if (lua_type(L, 3) == LUA_TSTRING) { keys = lua_tostring(L, 3); fi = 4; }
    else if (lua_isnil(L, 3)) fi = 4;
    struct cb *c = lua_isnoneornil(L, fi) ? NULL : new_cb(L, fi, &m->cbs);
    MgfMenuItem *it = mgf_menu_add(m->m, text, keys, c ? menu_handler : NULL, c);
    if (it && lua_istable(L, fi + 1)) {
        if (lua_getfield(L, fi + 1, "checkable") != LUA_TNIL) mgf_menu_item_set_checkable(it, lua_toboolean(L, -1));
        if (lua_getfield(L, fi + 1, "checked") != LUA_TNIL) {
            mgf_menu_item_set_checkable(it, 1);
            mgf_menu_item_set_checked(it, lua_toboolean(L, -1));
        }
        if (lua_getfield(L, fi + 1, "enabled") != LUA_TNIL) mgf_menu_item_set_enabled(it, lua_toboolean(L, -1));
        lua_pop(L, 3);
    }
    if (it) lua_pushlightuserdata(L, it); else lua_pushnil(L);
    return 1;
}

static int m_add_submenu(lua_State *L)
{
    struct lmenu *m = checkmenu(L, 1), *sub = checkmenu(L, 3);
    if (!sub->owned) return luaL_error(L, "mgf: this menu is in use already");
    mgf_menu_add_submenu(m->m, luaL_checkstring(L, 2), sub->m);
    sub->owned = 0;
    return 0;
}

static int m_add_separator(lua_State *L) { mgf_menu_add_separator(checkmenu(L, 1)->m); return 0; }

static MgfMenuItem *checkitem(lua_State *L, int i)
{
    luaL_checktype(L, i, LUA_TLIGHTUSERDATA);
    return lua_touserdata(L, i);
}

static int m_set_enabled(lua_State *L) { checkmenu(L, 1); mgf_menu_item_set_enabled(checkitem(L, 2), lua_toboolean(L, 3)); return 0; }
static int m_set_checked(lua_State *L) { checkmenu(L, 1); mgf_menu_item_set_checked(checkitem(L, 2), lua_toboolean(L, 3)); return 0; }
static int m_checked(lua_State *L) { checkmenu(L, 1); lua_pushboolean(L, mgf_menu_item_checked(checkitem(L, 2))); return 1; }

static int m_gc(lua_State *L)
{
    struct lmenu *m = luaL_checkudata(L, 1, MENU_MT);
    if (m->owned && m->m) {             /* never given away: ours to free */
        mgf_menu_free(m->m);
        free_cbs(L, m->cbs);
    }
    m->m = NULL;
    m->cbs = NULL;
    return 0;
}

static const luaL_Reg menu_methods[] = {
    { "add", m_add }, { "add_submenu", m_add_submenu }, { "add_separator", m_add_separator },
    { "set_enabled", m_set_enabled }, { "set_checked", m_set_checked }, { "checked", m_checked },
    { NULL, NULL }
};

/* ---- .ui forms ------------------------------------------------------------------- */

static void ui_gone(MgfWidget *w, void *data)
{
    (void)w;
    ((struct lui *)data)->ui = NULL;
}

static MgfUi *checkui(lua_State *L, int i)
{
    cur_L = L;
    struct lui *u = luaL_checkudata(L, i, UI_MT);
    if (!u->ui) luaL_error(L, "mgf: this form was destroyed");
    return u->ui;
}

static void push_ui(lua_State *L, MgfUi *ui)
{
    struct lui *u = lua_newuserdatauv(L, sizeof *u, 0);
    u->ui = ui;
    u->root = mgf_ui_root(ui);
    luaL_setmetatable(L, UI_MT);
    mgf_on(u->root, MGF_DESTROYED, ui_gone, u);
    /* Keep the userdata while the form lives: its root holds it. */
    push_widget(L, u->root);
    lua_getiuservalue(L, -1, 1);
    lua_pushvalue(L, -3);
    lua_setfield(L, -2, "__ui");
    lua_pop(L, 2);
}

static int ui_fail(lua_State *L)
{
    int line;
    const char *why = mgf_ui_error(&line);
    lua_pushnil(L);
    if (line > 0) lua_pushfstring(L, "line %d: %s", line, why);
    else lua_pushstring(L, why);
    return 2;
}

/* mgf.ui(parent, path_or_xml) -> form, or nil and why */
static int l_ui(lua_State *L)
{
    MgfWidget *p = checkw(L, 1);
    MgfUi *ui = mgf_ui_load(p, luaL_checkstring(L, 2));
    if (!ui) return ui_fail(L);
    push_ui(L, ui);
    return 1;
}

/* mgf.ui_dialog(owner, path_or_xml [, buttons_end]) -> dialog, form */
static int l_ui_dialog(lua_State *L)
{
    MgfWidget *owner = optw(L, 1);
    MgfUi *ui;
    MgfWidget *d = mgf_ui_dialog(owner, luaL_checkstring(L, 2),
                                 lua_toboolean(L, 3) ? MGF_UI_BUTTONS_END : 0, &ui);
    if (!d) return ui_fail(L);
    push_widget(L, d);
    push_ui(L, ui);
    return 2;
}

static int ui_get(lua_State *L)
{
    MgfUi *ui = checkui(L, 1);
    char buf[4096];
    if (mgf_ui_get(ui, luaL_checkstring(L, 2), buf, sizeof buf) < 0) lua_pushnil(L);
    else lua_pushstring(L, buf);
    return 1;
}

static int ui_set(lua_State *L)
{
    MgfUi *ui = checkui(L, 1);
    const char *v = lua_isboolean(L, 3) ? (lua_toboolean(L, 3) ? "1" : "0") : luaL_tolstring(L, 3, NULL);
    lua_pushboolean(L, mgf_ui_set(ui, luaL_checkstring(L, 2), v) == 0);
    return 1;
}

/* ui:values() -> { name = "text", ... } */
static int ui_values(lua_State *L)
{
    MgfUi *ui = checkui(L, 1);
    size_t cap = 64 * 1024;
    char *buf = malloc(cap);
    if (!buf) return luaL_error(L, "mgf: out of memory");
    mgf_ui_values(ui, buf, cap);
    lua_newtable(L);
    for (char *p = buf; *p; ) {
        char *eol = strchr(p, '\n'), *eq = strchr(p, '=');
        if (!eol) eol = p + strlen(p);
        if (eq && eq < eol) {
            lua_pushlstring(L, p, (size_t)(eq - p));
            lua_pushlstring(L, eq + 1, (size_t)(eol - eq - 1));
            lua_rawset(L, -3);
        }
        p = *eol ? eol + 1 : eol;
    }
    free(buf);
    return 1;
}

static int ui_widget(lua_State *L) { push_widget(L, mgf_ui_widget(checkui(L, 1), luaL_checkstring(L, 2))); return 1; }
static int ui_root(lua_State *L) { push_widget(L, mgf_ui_root(checkui(L, 1))); return 1; }
static int ui_title(lua_State *L) { lua_pushstring(L, mgf_ui_title(checkui(L, 1))); return 1; }
static int ui_load_values(lua_State *L) { lua_pushboolean(L, mgf_ui_load_values(checkui(L, 1), luaL_checkstring(L, 2)) == 0); return 1; }
static int ui_save_values(lua_State *L) { lua_pushboolean(L, mgf_ui_save_values(checkui(L, 1), luaL_checkstring(L, 2)) == 0); return 1; }

/* ui:connect{ on_<name>_<signal> = fn, ... } -> how many it connected.
   (Designer's own slots are C's: mgf_ui_connect.) */
static int ui_connect(lua_State *L)
{
    MgfUi *ui = checkui(L, 1);
    luaL_checktype(L, 2, LUA_TTABLE);
    int n = 0;
    lua_pushnil(L);
    while (lua_next(L, 2)) {
        char wn[128];
        int sig = lua_type(L, -2) == LUA_TSTRING && lua_isfunction(L, -1)
                ? mgf_ui_split_handler(lua_tostring(L, -2), wn, sizeof wn) : -1;
        MgfWidget *w = sig > 0 ? mgf_ui_widget(ui, wn) : NULL;
        if (w) {
            push_widget(L, w);
            struct lw *u = lua_touserdata(L, -1);
            connect(w, u, sig, new_cb(L, -2, &u->cbs));
            lua_pop(L, 1);
            n++;
        }
        lua_pop(L, 1);
    }
    lua_pushinteger(L, n);
    return 1;
}

static const luaL_Reg ui_methods[] = {
    { "get", ui_get }, { "set", ui_set }, { "values", ui_values }, { "widget", ui_widget },
    { "root", ui_root }, { "title", ui_title }, { "load_values", ui_load_values },
    { "save_values", ui_save_values }, { "connect", ui_connect },
    { NULL, NULL }
};

/* ---- The module's functions ------------------------------------------------- */

static int window_flags(lua_State *L, int i)
{
    const char *f = luaL_optstring(L, i, "");
    return (strstr(f, "resizable") ? MGF_RESIZABLE : 0) | (strstr(f, "dialog") ? MGF_DIALOG : 0);
}

/* mgf.window(title, width, height [, "resizable" | "dialog"]) */
static int l_window(lua_State *L)
{
    cur_L = L;
    MgfWidget *w = mgf_window(luaL_checkstring(L, 1), (int)luaL_checkinteger(L, 2),
                              (int)luaL_checkinteger(L, 3), window_flags(L, 4));
    if (!w) { lua_pushnil(L); lua_pushstring(L, "no window could be opened"); return 2; }
    push_widget(L, w);
    return 1;
}

static int l_offscreen(lua_State *L)
{
    cur_L = L;
    return made(L, mgf_window_offscreen((int)luaL_checkinteger(L, 1), (int)luaL_checkinteger(L, 2)));
}

/* mgf.dialog(owner, title, width, height) */
static int l_dialog(lua_State *L)
{
    MgfWidget *owner = optw(L, 1);
    cur_L = L;
    return made(L, mgf_dialog(owner, luaL_checkstring(L, 2), (int)luaL_checkinteger(L, 3),
                              (int)luaL_checkinteger(L, 4)));
}

static int l_run(lua_State *L)
{
    cur_L = L;
    in_loop++;
    int r = mgf_run();
    in_loop--;
    raise_pending(L);
    lua_pushinteger(L, r);
    return 1;
}

static int l_process(lua_State *L)
{
    cur_L = L;
    in_loop++;
    int done = mgf_process((int)luaL_optinteger(L, 1, -1));
    in_loop--;
    raise_pending(L);
    lua_pushboolean(L, done);
    return 1;
}

static int l_quit(lua_State *L) { mgf_quit((int)luaL_optinteger(L, 1, 0)); return 0; }

struct ltimer { lua_State *L; int ref, repeat, id; };

static void timer_fired(void *data)
{
    struct ltimer *t = data;
    lua_State *L = cur_L ? cur_L : t->L;
    lua_rawgeti(L, LUA_REGISTRYINDEX, t->ref);
    lua_pushinteger(L, t->id);
    if (!t->repeat) {                   /* a one-off: done with after this */
        luaL_unref(L, LUA_REGISTRYINDEX, t->ref);
        free(t);
    }
    call(L, 1);
}

/* mgf.timer(ms, fn [, repeat]) -> id; fn(id) */
static int l_timer(lua_State *L)
{
    cur_L = L;
    int ms = (int)luaL_checkinteger(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    struct ltimer *t = malloc(sizeof *t);
    if (!t) return luaL_error(L, "mgf: out of memory");
    lua_pushvalue(L, 2);
    t->ref = luaL_ref(L, LUA_REGISTRYINDEX);
    t->L = L;
    t->repeat = lua_toboolean(L, 3);
    t->id = mgf_timer(ms, t->repeat, timer_fired, t);
    lua_pushinteger(L, t->id);
    return 1;
}

/* A repeating timer's function stays referenced until the program ends:
   mgf_timer_stop only stops it firing. */
static int l_timer_stop(lua_State *L) { mgf_timer_stop((int)luaL_checkinteger(L, 1)); return 0; }

static int l_message(lua_State *L)
{
    MgfWidget *w = optw(L, 1);
    int r = mgf_message(w, luaL_optstring(L, 2, "info"), luaL_optstring(L, 3, "ok"), luaL_checkstring(L, 4));
    lua_pushboolean(L, r == 0);         /* true: OK / Yes */
    return 1;
}

static int l_input(lua_State *L)
{
    MgfWidget *w = optw(L, 1);
    char out[1024];
    if (mgf_input(w, luaL_checkstring(L, 2), luaL_optstring(L, 3, ""), out, sizeof out) == 0)
        lua_pushstring(L, out);
    else
        lua_pushnil(L);
    return 1;
}

static int file_result(lua_State *L, int r, const char *out)
{
    if (r == 0 && out[0]) lua_pushstring(L, out); else lua_pushnil(L);
    return 1;
}

static int l_open_file(lua_State *L)
{
    MgfWidget *w = optw(L, 1);
    char out[1024];
    return file_result(L, mgf_open_file(w, luaL_optstring(L, 2, NULL), luaL_optstring(L, 3, NULL), out, sizeof out), out);
}

static int l_save_file(lua_State *L)
{
    MgfWidget *w = optw(L, 1);
    char out[1024];
    return file_result(L, mgf_save_file(w, luaL_optstring(L, 2, NULL), luaL_optstring(L, 3, NULL), out, sizeof out), out);
}

static int l_pick_folder(lua_State *L)
{
    MgfWidget *w = optw(L, 1);
    char out[1024];
    return file_result(L, mgf_pick_folder(w, luaL_optstring(L, 2, NULL), out, sizeof out), out);
}

static int l_pick_color(lua_State *L)
{
    MgfWidget *w = optw(L, 1);
    uint32_t c;
    if (mgf_pick_color(w, (uint32_t)luaL_optinteger(L, 2, 0), &c) == 0) lua_pushinteger(L, c);
    else lua_pushnil(L);
    return 1;
}

static int l_pick_font(lua_State *L)
{
    MgfWidget *w = optw(L, 1);
    char out[1024];
    return file_result(L, mgf_pick_font(w, luaL_optstring(L, 2, NULL), out, sizeof out), out);
}

static int l_text_width(lua_State *L) { lua_pushinteger(L, mgf_text_width(luaL_checkstring(L, 1))); return 1; }
static int l_text_height(lua_State *L) { lua_pushinteger(L, mgf_text_height()); return 1; }
static int l_focus(lua_State *L) { push_widget(L, mgf_focus(checkw(L, 1))); return 1; }
static int l_popup_top(lua_State *L) { cur_L = L; push_widget(L, mgf_popup_top()); return 1; }

static int l_compare(lua_State *L)
{
    lua_pushinteger(L, mgf_compare_natural(luaL_checkstring(L, 1), luaL_checkstring(L, 2)));
    return 1;
}

static const luaL_Reg mgf_funcs[] = {
    { "window", l_window }, { "offscreen", l_offscreen }, { "dialog", l_dialog },
    { "run", l_run }, { "process", l_process }, { "quit", l_quit },
    { "timer", l_timer }, { "timer_stop", l_timer_stop },
    { "menu", l_menu }, { "ui", l_ui }, { "ui_dialog", l_ui_dialog },
    { "message", l_message }, { "input", l_input }, { "open_file", l_open_file },
    { "save_file", l_save_file }, { "pick_folder", l_pick_folder }, { "pick_color", l_pick_color },
    { "pick_font", l_pick_font }, { "text_width", l_text_width }, { "text_height", l_text_height },
    { "focus", l_focus }, { "popup_top", l_popup_top }, { "compare", l_compare },
    { NULL, NULL }
};

int luaopen_mgf(lua_State *L)
{
    cur_L = L;
    mgf_init(0, NULL);
    lua_newtable(L);
    lua_setfield(L, LUA_REGISTRYINDEX, WIDGETS);

    luaL_newmetatable(L, WIDGET_MT);
    lua_pushcfunction(L, w_index);    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, w_newindex); lua_setfield(L, -2, "__newindex");
    lua_pushcfunction(L, w_tostring); lua_setfield(L, -2, "__tostring");
    luaL_newlib(L, widget_methods);
    lua_setfield(L, -2, "methods");
    lua_pop(L, 1);

    luaL_newmetatable(L, MENU_MT);
    luaL_newlib(L, menu_methods);
    lua_setfield(L, -2, "__index");
    lua_pushcfunction(L, m_gc);
    lua_setfield(L, -2, "__gc");
    lua_pop(L, 1);

    luaL_newmetatable(L, UI_MT);
    luaL_newlib(L, ui_methods);
    lua_setfield(L, -2, "__index");
    lua_pop(L, 1);

    luaL_newlib(L, mgf_funcs);
    lua_pushstring(L, LUAMOD_MGF_VERSION);
    lua_setfield(L, -2, "_VERSION");
    return 1;
}
