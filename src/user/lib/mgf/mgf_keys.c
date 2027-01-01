/*
 * mgf_keys.c - the keyboard beyond the focused widget: what the window
 * does with a key no widget used (Tab moves the focus, Enter clicks the
 * default button, Esc the cancel button), and shortcuts (Alt and the
 * letter an & marks in a label, button or check box).
 */
#include "mgf_internal.h"

#define SC_ESC   0x01
#define SC_TAB   0x0F
#define SC_ENTER 0x1C
#define SC_F10   0x44

uint32_t mgf_mnemonic(const char *text)
{
    if (!text) return 0;
    for (const char *s = text; *s; s++) {
        if (*s != '&') continue;
        if (s[1] == '&') { s++; continue; }     /* "&&": an & */
        uint32_t c = mgf_first_char(s + 1);
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        return c;
    }
    return 0;
}

/* Press what a click would (a button that can be pressed now). */
static int press(MgfWidget *b)
{
    if (!b || !mgf_visible(b) || !mgf_enabled(b)) return 0;
    mgf_emit(b, MGF_CLICKED);
    return 1;
}

int mgf_window_key(struct mgf_window *win, const MgfEvent *ev)
{
    if (!ev->pressed) return 0;
    if (mgf_shortcuts_try(win, ev)) return 1;
    if (ev->scancode == SC_F10 && !ev->mods && win->menubar) {
        mgf_menubar_open(win->menubar, 0);
        return 1;
    }
    if (ev->scancode == SC_TAB && !ev->extended && !(ev->mods & (MGF_MOD_CTRL | MGF_MOD_ALT))) {
        MgfWidget *next = mgf_focus_next(win->root, win->focus, (ev->mods & MGF_MOD_SHIFT) != 0);
        if (next) mgf_set_focus(next);
        return 1;
    }
    if (ev->scancode == SC_ENTER && !(ev->mods & (MGF_MOD_CTRL | MGF_MOD_ALT)))
        return press(win->default_button);
    if (ev->scancode == SC_ESC && !ev->extended)
        return press(win->cancel_button);
    return 0;
}

/* The first visible, enabled widget at or below w whose text's shortcut
   is ch. */
static MgfWidget *find_mnemonic(MgfWidget *w, uint32_t ch)
{
    if (!(w->state & MGF_S_VISIBLE) || !(w->state & MGF_S_ENABLED)) return NULL;
    if (mgf_tabs_mnemonic(w, ch)) return w;     /* a tab's title: it went to the page */
    if (w->parent && mgf_mnemonic(mgf_text(w)) == ch) return w;    /* not a window's title */
    for (MgfWidget *c = w->first; c; c = c->next) {
        MgfWidget *f = find_mnemonic(c, ch);
        if (f) return f;
    }
    return NULL;
}

int mgf_window_mnemonic(struct mgf_window *win, uint32_t ch)
{
    if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    if (win->menubar && mgf_menubar_mnemonic(win->menubar, ch)) return 1;
    MgfWidget *w = find_mnemonic(win->root, ch);
    if (!w) return 0;
    mgf_mnemonic_activate(w);
    return 1;
}
