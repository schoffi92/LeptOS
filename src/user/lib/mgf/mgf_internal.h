#pragma once

/*
 * mgf_internal.h - what the files of libmgf share; not installed. A
 * program sees MgfWidget only as a handle (mgf.h).
 */

#include "mgf.h"
#include "gfx.h"
#include "uitheme.h"

/* Widget state bits (MgfWidget.state). */
#define MGF_S_VISIBLE  0x01     /* shown (its parents may still hide it) */
#define MGF_S_ENABLED  0x02
#define MGF_S_HOVER    0x04     /* the pointer is over it */
#define MGF_S_PRESSED  0x08     /* a mouse button went down on it, still held */
#define MGF_S_FOCUS    0x10     /* it has the keyboard focus */
#define MGF_S_DYING    0x20     /* mgf_destroy is under way */
#define MGF_S_DOOMED   0x40     /* destroyed within an event: gone for the program,
                                   freed when the event is over (mgf_reap) */

struct mgf_listener {
    int signal;
    MgfHandler fn;
    void *data;
    struct mgf_listener *next;
};

struct MgfWidget {
    const MgfClass *cls;
    struct mgf_window *win;     /* the window it belongs to */

    /* The tree. Children are in a list, first to last; later ones are
       drawn after (on top of) earlier ones. */
    MgfWidget *parent;
    MgfWidget *first, *last;    /* children */
    MgfWidget *prev, *next;     /* siblings */

    MgfRect r;                  /* in the parent's coordinates */
    int state;                  /* MGF_S_* */
    int flags;                  /* MGF_FOCUSABLE... */

    char *text;                 /* NULL: "" */
    char *name;                 /* NULL: none */
    void *user;
    void *priv;                 /* cls->priv_size bytes */
    struct mgf_listener *listeners;
    int emitting;               /* mgf_emit is going through them... */
    int listeners_dead;         /* ...and mgf_off took some away meanwhile */

    /* How a layout places it (mgf_layout.c). */
    int stretch;                /* share of the space left over */
    int align;                  /* MGF_ALIGN_* */
    int row, col, rowspan, colspan;     /* in a grid */
    int hint_w, hint_h;         /* mgf_set_size_hint; -1: the class's */
    int dock;                   /* MGF_DOCK_*: a window's bars */
};

#define MGF_DOCK_NONE   0
#define MGF_DOCK_TOP    1       /* menu bar, toolbar: across the top, in order */
#define MGF_DOCK_BOTTOM 2       /* status bar */

/* A window: the root widget's class data (mgf_priv of the root). */
struct mgf_window {
    MgfWidget *root;
    struct gfx_window gw;       /* gw.pixels: an offscreen window's own memory */
    int offscreen;
    int open;
    int style;                  /* mgf_window's flags: how to open it again (a resize) */
    MgfWidget *focus;
    MgfWidget *hover;           /* the widget the pointer is over */
    MgfWidget *capture;         /* a button went down on it: it gets the release */
    int buttons;                /* held, as last reported */
    /* What needs painting, in window coordinates (dirty_w 0: nothing). */
    int dirty_x, dirty_y, dirty_w, dirty_h;
    int need_layout;            /* lay out before painting */
    MgfWidget *default_button;  /* Enter */
    MgfWidget *cancel_button;   /* Esc */
    int alt_held;               /* shortcut letters are underlined */
    int mods;                   /* MGF_MOD_* held, from the keys: mouse events carry them */
    /* A popup (a drop-down list, a menu): a plain window over the others,
       on the popup stack (mgf_window.c). */
    int is_popup;
    MgfWidget *popup_owner;     /* the widget it drops from */
    void (*popup_closed)(MgfWidget *owner);
    int sx, sy;                 /* an offscreen window's place "on screen" */
    int focused;                /* the display says it has the focus */
    int swallow;                /* a press closed the popups: ignore until all buttons are up */
    MgfWidget *menubar;         /* mgf_menubar: Alt and its letters, F10, its shortcuts */
    struct mgf_shortcut *shortcuts;
    /* A modal dialog (mgf_dialog_run). */
    MgfWidget *dialog_owner;
    int modal_running, modal_done, modal_result;
    struct mgf_window *next_win;
};

/* mgf_window.c */
extern struct mgf_window *mgf_windows;          /* the open ones */
extern struct ui_theme mgf_theme;
extern struct gfx_font *mgf_font;               /* NULL: the built-in font */
void mgf_window_damage(struct mgf_window *win, int x, int y, int w, int h);
void mgf_window_forget(struct mgf_window *win, MgfWidget *w);   /* w is going */

/* mgf_core.c: destroying is put off while an event is handled. */
extern int mgf_busy;
void mgf_reap(void);
/* w (or a widget around it) is destroyed: whoever holds a pointer to it
   lets it go - tabs their page, a scroll area its content, a running
   dialog's loop its dialog. (A label checks its buddy when it needs it.) */
void mgf_tabs_forget(MgfWidget *page);
void mgf_scroll_forget(MgfWidget *content);
void mgf_dialog_forget(MgfWidget *root);

/* mgf_layout.c */
void mgf_relayout(MgfWidget *w);        /* its window needs laying out */
/* Someone listens to w's signal. */
int mgf_listens(const MgfWidget *w, int signal);
/* Emit MGF_CONTEXT at (x, y) in the window: on w or its nearest parent
   that listens. */
void mgf_context(MgfWidget *w, int x, int y);
/* Where a key's context menu goes in a list: its current row (window
   coordinates); 0 if w is not a list. */
int mgf_list_context_point(MgfWidget *w, int *x, int *y);
void mgf_layout_window(struct mgf_window *win);
/* A column of children inside insets (left, top, right, bottom): what a
   vbox and a group box do. */
void mgf_box_place(MgfWidget *w, int vertical, int spacing, int l, int t, int r, int b);
void mgf_box_hint(MgfWidget *w, int vertical, int spacing, int l, int t, int r, int b,
                  int *width, int *height);

/* 1 a vbox, 0 an hbox, -1 not a box. */
int mgf_box_vertical(const MgfWidget *w);

/* mgf_controls.c: a label's text without its & marks; text with its
   shortcut underlined (while Alt is held); a shortcut's action. */
void mgf_strip_mnemonic(const char *s, char *out, size_t cap);
int  mgf_paint_label(MgfWidget *w, MgfPainter *p, int x, int y, const char *text,
                     uint32_t color);
void mgf_mnemonic_activate(MgfWidget *w);
int  mgf_is_label(const MgfWidget *w);

/* mgf_core.c: set w->text without telling the class (an edit's own). */
void mgf_store_text(MgfWidget *w, const char *text);
/* UTF-8 -> the first code point. */
uint32_t mgf_first_char(const char *s);

/* mgf_core.c: move w to the end of new_parent's children (same window). */
void mgf_reparent(MgfWidget *w, MgfWidget *new_parent);

/* mgf_window.c: popups. mgf_popup_open makes a plain window at (sx, sy)
   on screen, width x height, above any popups open already, and returns
   its root; content (made in it by the caller) gets its keys.
   mgf_popup_close closes it and every popup above it, calling each one's
   closed(owner). mgf_screen_origin: where a window's (0, 0) is on screen. */
MgfWidget *mgf_popup_open(MgfWidget *owner, int sx, int sy, int width, int height,
                          void (*closed)(MgfWidget *owner));
void mgf_popup_set_content(MgfWidget *popup, MgfWidget *content);
void mgf_popup_close(MgfWidget *popup);
void mgf_popups_close_all(void);
int  mgf_popup_level(const struct mgf_window *win);      /* -1: not a popup */
void mgf_screen_origin(const struct mgf_window *win, int *x, int *y);
void mgf_screen_size(int *width, int *height);
/* The window a modal dialog is running in (NULL: none). */
struct mgf_window *mgf_modal_window(void);
void mgf_window_off(struct mgf_window *win);         /* mgf_window.c: off the screen at once */
MgfWidget *mgf_dialog_styled(MgfWidget *owner, const char *title, int width, int height, int flags);   /* mgf_dialog, with MGF_MODAL */

/* mgf_scroll.c: a scroll bar a widget draws and drives itself (lists,
   trees, the scroll area). Units are the widget's own (rows, pixels). */
struct mgf_sbar {
    int vertical;
    int total, page, pos;       /* the whole, how much shows, the first shown */
    int x, y, len;              /* where it is, in the widget (set by the owner) */
    int drag;                   /* dragging the thumb: 1 + where it was taken */
    int drag_pos;
};
int  mgf_sbar_thickness(void);
int  mgf_sbar_needed(const struct mgf_sbar *s);         /* total > page */
void mgf_sbar_set(struct mgf_sbar *s, int total, int page);    /* keeps pos in range */
int  mgf_sbar_scroll(struct mgf_sbar *s, int pos);       /* 1 if pos changed */
void mgf_sbar_paint(const struct mgf_sbar *s, MgfPainter *p);
int  mgf_sbar_hit(const struct mgf_sbar *s, int x, int y);
/* Mouse events in the owner's coordinates; each returns 1 if pos changed. */
int  mgf_sbar_press(struct mgf_sbar *s, int x, int y);
int  mgf_sbar_move(struct mgf_sbar *s, int x, int y);
void mgf_sbar_release(struct mgf_sbar *s);

/* Milliseconds since boot. */
uint64_t mgf_now_ms(void);
/* A double click: a second press within 400 ms on the same thing. */
int mgf_double_click(uint64_t *last_ms, int *last_key, int key);

/* mgf_keyname.c: the keys with names (Del, F5...). */
struct mgf_key_name { const char *name; int scancode, extended; };
extern const struct mgf_key_name mgf_key_names[];

/* mgf_shortcut.c */
int  mgf_keys_match(const MgfKeyCombo *k, const MgfEvent *ev);
int  mgf_shortcuts_try(struct mgf_window *win, const MgfEvent *ev);  /* 1: one ran */
void mgf_shortcuts_free(struct mgf_window *win);

/* mgf_menu.c: what the window passes its menu bar. */
int  mgf_menubar_shortcut(MgfWidget *bar, const MgfEvent *ev);
int  mgf_menubar_mnemonic(MgfWidget *bar, uint32_t ch);
void mgf_menubar_open(MgfWidget *bar, int index);

/* mgf_frame.c: Alt and a tab's letter. */
int  mgf_tabs_mnemonic(MgfWidget *w, uint32_t ch);

/* mgf_keys.c: what the window does with a key no widget used, and with
   Alt and a letter. Returns 1 if it used it. */
int mgf_window_key(struct mgf_window *win, const MgfEvent *ev);
int mgf_window_mnemonic(struct mgf_window *win, uint32_t ch);

/* mgf_paint.c */
struct MgfPainter {
    struct gfx_window *gw;      /* the window's pixels */
    int ox, oy;                 /* the widget's top-left, in the window */
    int width, height;          /* the widget's size */
    MgfRect clip;               /* in window coordinates: draw only here */
};
void mgf_paint_tree(struct mgf_window *win, MgfRect area);
/* (mgf_paint_gfx_begin / mgf_paint_gfx_end: mgf.h.) */
/* A painter clipped further, to a rectangle in widget coordinates. */
MgfPainter mgf_paint_sub(const MgfPainter *p, int x, int y, int width, int height);

/* Rectangles. */
MgfRect mgf_rect_intersect(MgfRect a, MgfRect b);
int     mgf_rect_contains(MgfRect r, int x, int y);
