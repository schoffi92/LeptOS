/*
 * mgf_shortcut.c - keyboard shortcuts: a window's own (mgf_shortcut) and
 * its menu bar's. Tried when the focused widget did not use a key, so a
 * line edit keeps Ctrl+C and the arrows (mgf_keys.c).
 */
#include <stdlib.h>
#include "mgf_internal.h"

struct mgf_shortcut {
    MgfKeyCombo keys;
    MgfHandler fn;
    void *data;
    struct mgf_shortcut *next;
};

/* The US layout's letters and digits, for keys whose text says nothing
   useful (Ctrl held: control characters, or none). */
static uint32_t us_char(int scancode)
{
    static const char row1[] = "1234567890", row2[] = "qwertyuiop", row3[] = "asdfghjkl",
                      row4[] = "zxcvbnm";
    if (scancode >= 0x02 && scancode <= 0x0B) return (uint32_t)row1[scancode - 0x02];
    if (scancode >= 0x10 && scancode <= 0x19) return (uint32_t)row2[scancode - 0x10];
    if (scancode >= 0x1E && scancode <= 0x26) return (uint32_t)row3[scancode - 0x1E];
    if (scancode >= 0x2C && scancode <= 0x32) return (uint32_t)row4[scancode - 0x2C];
    return 0;
}

int mgf_keys_match(const MgfKeyCombo *k, const MgfEvent *ev)
{
    if (ev->type != MGF_EV_KEY || !ev->pressed) return 0;
    if ((ev->mods & (MGF_MOD_SHIFT | MGF_MOD_CTRL | MGF_MOD_ALT)) != k->mods) return 0;
    if (k->ch) {
        uint32_t c = ev->ch;
        if (c >= 1 && c <= 26) c += 'a' - 1;            /* Ctrl-A..Ctrl-Z */
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (c == k->ch) return 1;
        /* The layout's letter or digit decides: Ctrl and the key marked Z is
           Ctrl+Z on every keyboard, never also the US one's Ctrl+Y. */
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) return 0;
        /* It said nothing useful (Shift turned 1 into !): the US key. */
        return !ev->extended && us_char(ev->scancode) == k->ch;
    }
    if (!k->scancode || ev->scancode != k->scancode) return 0;
    /* The keypad's Home, arrows... are the same keys without the extended
       flag, when Num Lock is off (they type nothing then). */
    return ev->extended == k->extended || (k->extended && ev->ch == 0);
}

int mgf_shortcut(MgfWidget *window, const char *keys, MgfHandler fn, void *data)
{
    struct mgf_window *win = window ? window->win : NULL;
    MgfKeyCombo k;
    if (!win || !fn || mgf_parse_shortcut(keys, &k) != 0) return -1;
    struct mgf_shortcut *s = calloc(1, sizeof *s);
    if (!s) return -1;
    s->keys = k;
    s->fn = fn;
    s->data = data;
    s->next = win->shortcuts;
    win->shortcuts = s;
    return 0;
}

int mgf_shortcuts_try(struct mgf_window *win, const MgfEvent *ev)
{
    for (struct mgf_shortcut *s = win->shortcuts; s; s = s->next)
        if (mgf_keys_match(&s->keys, ev)) {
            s->fn(win->root, s->data);
            return 1;
        }
    return win->menubar ? mgf_menubar_shortcut(win->menubar, ev) : 0;
}

void mgf_shortcuts_free(struct mgf_window *win)
{
    while (win->shortcuts) {
        struct mgf_shortcut *s = win->shortcuts;
        win->shortcuts = s->next;
        free(s);
    }
}
