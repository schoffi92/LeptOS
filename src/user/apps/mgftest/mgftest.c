/*
 * mgftest - checks libmgf.so (MGF, lib/mgf) at boot, without a display:
 * an offscreen window, a tree of test widgets, input fed as the display
 * would send it, and the pixels painted.
 *
 *   window 200x120
 *     A box (10,10 100x60), blue
 *       B box (20,10 40x30), green
 *       C box (40,20 40x30), red: over B where they meet; clicks
 *         E box (5,5 10x10), yellow, focusable, passes keys up
 *       F box (90,50 50x50), magenta: reaches out of A
 *       D box (0,0 100x60), hidden, covers all of A
 *     G box (150,5 20x20): draws text wider than itself
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "mgf.h"
#include <stdlib.h>
#include "gfx.h"
#include "uitheme.h"

static int fails;
static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) fails++;
}

/* ---- A test widget ------------------------------------------------------ */

struct box {
    uint32_t color;
    const char *text;       /* drawn at 0,0 if set */
    int presses, releases, moves, enters, leaves, keys, focus_ins;
    int eat_keys;           /* 1: keys stop here */
    int clicks_inside;      /* emits MGF_CLICKED on a release inside */
};

static void box_paint(MgfWidget *w, MgfPainter *p)
{
    struct box *b = mgf_priv(w);
    mgf_paint_fill(p, 0, 0, mgf_paint_width(p), mgf_paint_height(p), b->color);
    if (b->text) mgf_paint_text(p, 0, 0, b->text, 0xFF0000);
}

static int box_event(MgfWidget *w, const MgfEvent *ev)
{
    struct box *b = mgf_priv(w);
    switch (ev->type) {
    case MGF_EV_PRESS:   b->presses++; return 1;
    case MGF_EV_RELEASE:
        b->releases++;
        if (b->clicks_inside && ev->x >= 0 && ev->y >= 0 &&
            ev->x < mgf_geometry(w).w && ev->y < mgf_geometry(w).h)
            mgf_emit(w, MGF_CLICKED);
        return 1;
    case MGF_EV_MOVE:    b->moves++; return 1;
    case MGF_EV_ENTER:   b->enters++; return 1;
    case MGF_EV_LEAVE:   b->leaves++; return 1;
    case MGF_EV_KEY:     b->keys++; return b->eat_keys;
    case MGF_EV_FOCUS_IN: b->focus_ins++; return 1;
    }
    return 0;
}

static const MgfClass box_class = { "box", sizeof(struct box), NULL, NULL, box_paint, box_event,
                                    NULL, NULL, NULL };

static MgfWidget *box(MgfWidget *parent, const char *name, int x, int y, int w, int h,
                      uint32_t color)
{
    MgfWidget *b = mgf_widget_new(parent, &box_class);
    mgf_set_name(b, name);
    mgf_set_geometry(b, x, y, w, h);
    ((struct box *)mgf_priv(b))->color = color;
    return b;
}

static struct box *B_(MgfWidget *w) { return mgf_priv(w); }

static uint32_t pixel(MgfWidget *win, int x, int y)
{
    int w, h;
    const uint32_t *px = mgf_window_pixels(win, &w, &h);
    return px[y * w + x] & 0xFFFFFF;
}

/* ---- Signals ------------------------------------------------------------ */

static char order[16];
static void note_a(MgfWidget *w, void *d) { (void)w; (void)d; strcat(order, "a"); }
static void note_b(MgfWidget *w, void *d) { (void)w; (void)d; strcat(order, "b"); }
static void veto(MgfWidget *w, void *d) { (void)d; mgf_cancel(w); }
static int clicked;
static void on_click(MgfWidget *w, void *d) { (void)w; (void)d; clicked++; }
static void destroy_me(MgfWidget *w, void *d) { (void)d; mgf_destroy(w); }
static int fired;
static void on_timer(void *d) { (void)d; fired++; }
static int changed;
static void on_changed(MgfWidget *w, void *d) { (void)w; (void)d; changed++; }

static int same(const int *a, const int *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a[i] != b[i]) return 0;
    return 1;
}

/* mgf_distribute (mgf_dist.c) against what it should give. */
static void dist(const char *what, int n, const int *pref, const int *stretch, int spacing,
                 int avail, const int *want_pos, const int *want_size)
{
    int pos[8], size[8];
    mgf_distribute(n, pref, stretch, spacing, avail, pos, size);
    int ok = same(pos, want_pos, n) && same(size, want_size, n);
    check(ok, what);
    if (!ok) {
        printf("     got sizes");
        for (int i = 0; i < n; i++) printf(" %d", size[i]);
        printf(", positions");
        for (int i = 0; i < n; i++) printf(" %d", pos[i]);
        printf("\n");
    }
}

static void click(MgfWidget *win, MgfWidget *w)
{
    mgf_layout(win);
    MgfRect r = mgf_window_rect(w);
    mgf_feed_mouse(win, 1, r.x + r.w / 2, r.y + r.h / 2, 1, 0);
    mgf_feed_mouse(win, 2, r.x + r.w / 2, r.y + r.h / 2, 0, 0);
}

/* Type a string into the focused widget, a key per character. */
static void type(MgfWidget *win, const char *s)
{
    char t[2] = { 0, 0 };
    for (; *s; s++) {
        t[0] = *s;
        mgf_feed_key(win, 0x10, 0, 1, 0, t);
        mgf_feed_key(win, 0x10, 0, 0, 0, "");
    }
}

static void key(MgfWidget *win, int scancode, int extended, int mods)
{
    mgf_feed_key(win, scancode, extended, 1, mods, "");
    mgf_feed_key(win, scancode, extended, 0, mods, "");
}

static int activated;
static void on_activated(MgfWidget *w, void *d) { (void)w; (void)d; activated++; }
static int cancelled;
static void on_cancel(MgfWidget *w, void *d) { (void)w; (void)d; cancelled++; }

/* W3: the input controls, the focus order, shortcuts, default and cancel. */
static void test_input(void)
{
    MgfWidget *win = mgf_window_offscreen(360, 400);
    MgfWidget *col = mgf_vbox(win);
    MgfWidget *form = mgf_form(col);
    MgfWidget *name = mgf_lineedit(form, "Rat");
    mgf_form_row(form, "&Name:", name);
    MgfWidget *pass = mgf_lineedit(form, "");
    mgf_form_row(form, "&Password:", pass);
    MgfWidget *spin = mgf_spinbox(form, 0, 10, 3);
    mgf_form_row(form, "&Count:", spin);
    MgfWidget *grp = mgf_groupbox(col, "More");
    MgfWidget *slider = mgf_slider(grp, 0, 100, 50, 0);
    MgfWidget *notes = mgf_textedit(grp, "one\ntwo");
    MgfWidget *prog = mgf_progress(col, 200);
    MgfWidget *lone = mgf_label(col, "&Lone label");
    MgfWidget *row = mgf_hbox(col);
    mgf_spacer(row);
    MgfWidget *ok = mgf_button(row, "&OK");
    MgfWidget *off = mgf_button(row, "O&ff");
    MgfWidget *cancel = mgf_button(row, "Cancel");
    mgf_button_set_default(ok, 1);
    mgf_button_set_cancel(cancel, 1);
    mgf_set_enabled(off, 0);
    mgf_layout(win);
    (void)lone;

    {
        char t[] = "Telep\xc3\xadt\xc3\xa9s \xc5\x91 \xc5\xb1 \xc3\x9f \xc3\xb7 \xc5\xbe \xc4\x8d \xc3\xbf \xe2\x82\xac";
        ui_capitals(t);
        check(!strcmp(t, "TELEP\xc3\x8dT\xc3\x89S \xc5\x90 \xc5\xb0 \xc3\x9f \xc3\xb7 \xc5\xbd \xc4\x8c \xc5\xb8 \xe2\x82\xac"),
              "capitals: accented letters too, others as they are");
    }

    /* A theme that writes buttons in capitals gives them the room. */
    {
        static struct ui_theme look;
        int small, capitals, h;
        ui_theme_load(&look);
        mgf_set_text(off, "install into");
        mgf_size_hint(off, &small, &h);
        mgf_set_text(off, "INSTALL INTO");
        mgf_size_hint(off, &capitals, &h);
        check(!look.uppercase || small == capitals, "a button: as wide as its capitals need");
        mgf_set_text(off, "O&ff");
        mgf_layout(win);
    }

    /* The focus order. */
    check(mgf_focus_next(win, NULL, 0) == name, "focus: from nothing, the first field");
    check(mgf_focus_next(win, NULL, 1) == cancel, "focus: backward from nothing, the last button");
    check(mgf_focus_next(win, name, 0) == pass && mgf_focus_next(win, pass, 0) == spin,
          "focus: Tab order is the order they were made");
    check(mgf_focus_next(win, spin, 0) == slider, "focus: into a group box");
    check(mgf_focus_next(win, notes, 0) == ok, "focus: past a progress bar and a label (not focusable)");
    check(mgf_focus_next(win, ok, 0) == cancel, "focus: a disabled button is skipped");
    check(mgf_focus_next(win, cancel, 0) == name && mgf_focus_next(win, name, 1) == cancel,
          "focus: round from the end to the start, and back");
    check(mgf_focus_next(win, lone, 0) == ok && mgf_focus_next(win, lone, 1) == notes,
          "focus: from a label, the next and the one before");
    mgf_set_visible(grp, 0);
    check(mgf_focus_next(win, spin, 0) == ok, "focus: a hidden group's children are skipped");
    mgf_set_visible(grp, 1);
    mgf_set_enabled(grp, 0);
    check(mgf_focus_next(win, spin, 0) == ok, "focus: so are a disabled group's");
    mgf_set_enabled(grp, 1);
    {
        MgfWidget *w2 = mgf_window_offscreen(100, 100);
        MgfWidget *l2 = mgf_label(w2, "only");
        MgfWidget *b2 = mgf_button(w2, "B");
        check(mgf_focus_next(w2, NULL, 0) == b2 && mgf_focus_next(w2, b2, 0) == b2 &&
              mgf_focus_next(w2, b2, 1) == b2,
              "focus: with one candidate, Tab stays on it");
        mgf_destroy(b2);
        check(mgf_focus_next(w2, NULL, 0) == NULL && mgf_focus_next(w2, l2, 0) == NULL,
              "focus: a window with nothing to focus gives NULL");
        mgf_close(w2);
    }

    /* Tab and Shift-Tab through the keyboard. */
    mgf_set_focus(name);
    key(win, 0x0F, 0, 0);
    check(mgf_focus(win) == pass, "Tab moves the focus on");
    key(win, 0x0F, 0, MGF_MOD_SHIFT);
    check(mgf_focus(win) == name, "Shift-Tab moves it back");

    /* The line edit. */
    check(strcmp(mgf_text(name), "Rat") == 0, "a line edit starts with its text");
    changed = 0;
    mgf_on(name, MGF_CHANGED, on_changed, NULL);
    mgf_on(name, MGF_ACTIVATED, on_activated, NULL);
    type(win, "ty");
    check(strcmp(mgf_text(name), "Ratty") == 0 && changed == 2, "typing adds to its text (MGF_CHANGED)");
    key(win, 0x0E, 0, 0);
    check(strcmp(mgf_text(name), "Ratt") == 0 && changed == 3, "Backspace takes a character off");
    key(win, 0x47, 1, MGF_MOD_SHIFT);
    type(win, "Hare");
    check(strcmp(mgf_text(name), "Hare") == 0, "Shift-Home selects; typing replaces the selection");
    mgf_set_text(name, "Lept");
    type(win, "OS");
    check(strcmp(mgf_text(name), "LeptOS") == 0, "mgf_set_text: the caret at the end of the new text");
    clicked = 0;
    mgf_on(ok, MGF_CLICKED, on_click, NULL);
    key(win, 0x1C, 0, 0);
    check(activated == 1 && clicked == 1, "Enter in a line edit: MGF_ACTIVATED, then the default button");
    mgf_on(cancel, MGF_CLICKED, on_cancel, NULL);
    key(win, 0x01, 0, 0);
    check(cancelled == 1, "Esc clicks the cancel button");
    mgf_lineedit_set_max(pass, 4);
    mgf_set_focus(pass);
    type(win, "secret");
    check(strcmp(mgf_text(pass), "secr") == 0, "a line edit's limit");
    char *lots = malloc(20001);
    memset(lots, 'm', 20000);
    lots[20000] = '\0';
    mgf_set_text(name, lots);
    int cut = (int)strlen(mgf_text(name));
    mgf_lineedit_set_room(name, 30000);
    mgf_set_text(name, lots);
    mgf_set_focus(name);
    type(win, "!");
    mgf_process(0);
    check(cut == 1023 && strlen(mgf_text(name)) == 20001 && mgf_text(name)[20000] == '!', "a line edit with more room");
    mgf_set_text(name, "LeptOS");
    free(lots);

    /* Shortcuts. */
    mgf_feed_key(win, 0x2E, 0, 1, MGF_MOD_ALT, "c");
    check(mgf_focus(win) == spin, "Alt and a label's letter: the focus goes to its field");
    mgf_feed_key(win, 0x26, 0, 1, MGF_MOD_ALT, "L");
    check(mgf_focus(win) == ok, "a label without a field: to the next widget that takes the focus");
    clicked = 0;
    mgf_feed_key(win, 0x18, 0, 1, MGF_MOD_ALT, "o");
    check(clicked == 1, "Alt-O clicks the button marked &OK");
    mgf_feed_key(win, 0x21, 0, 1, MGF_MOD_ALT, "f");
    check(mgf_focus(win) == ok, "a disabled button's shortcut does nothing");
    check(mgf_mnemonic("Save &As") == 'a' && mgf_mnemonic("R&&D") == 0 && mgf_mnemonic("&&x&Y") == 'y',
          "mgf_mnemonic: the letter after a lone &, lower case");
    mgf_feed_key(win, 0x38, 0, 1, 0, "");
    check(mgf_repaint(win) == 1, "holding Alt underlines the shortcuts (paints)");
    mgf_feed_key(win, 0x38, 0, 0, 0, "");

    /* The spin box. */
    changed = 0;
    mgf_on(spin, MGF_CHANGED, on_changed, NULL);
    mgf_set_focus(spin);
    key(win, 0x48, 1, 0);
    check(mgf_value(spin) == 4 && changed == 1, "a spin box: Up steps it (MGF_CHANGED)");
    for (int i = 0; i < 20; i++) key(win, 0x48, 1, 0);
    check(mgf_value(spin) == 10, "it stops at its maximum");
    key(win, 0x47, 1, MGF_MOD_SHIFT);          /* select it all, then type */
    type(win, "7x");
    key(win, 0x1C, 0, 0);
    check(mgf_value(spin) == 7, "typing a number and Enter sets it (letters refused)");
    type(win, "99");
    mgf_set_focus(name);
    check(mgf_value(spin) == 10, "a number typed out of range is kept in it, when the focus leaves");
    MgfRect sr = mgf_window_rect(spin);
    mgf_feed_mouse(win, 1, sr.x + sr.w - 3, sr.y + sr.h - 3, 1, 0);
    mgf_feed_mouse(win, 2, sr.x + sr.w - 3, sr.y + sr.h - 3, 0, 0);
    check(mgf_value(spin) == 9, "its lower arrow steps it down");
    mgf_set_range(spin, 0, 5);
    check(mgf_value(spin) == 5, "a smaller range pulls the value in");

    /* The slider. */
    changed = 0;
    mgf_on(slider, MGF_CHANGED, on_changed, NULL);
    MgfRect sl = mgf_window_rect(slider);
    mgf_feed_mouse(win, 1, sl.x + sl.w - 1, sl.y + sl.h / 2, 1, 0);
    mgf_feed_mouse(win, 2, sl.x + sl.w - 1, sl.y + sl.h / 2, 0, 0);
    check(mgf_value(slider) == 100 && mgf_focus(win) == slider, "a slider: a click at the end of its track");
    mgf_feed_mouse(win, 1, sl.x + sl.w - 1, sl.y + sl.h / 2, 1, 0);
    mgf_feed_mouse(win, 0, sl.x, sl.y + sl.h / 2, 1, 0);
    mgf_feed_mouse(win, 2, sl.x, sl.y + sl.h / 2, 0, 0);
    check(mgf_value(slider) == 0, "dragging its thumb to the start");
    key(win, 0x4D, 1, 0);
    key(win, 0x49, 1, 0);
    check(mgf_value(slider) == 11, "Right steps by one, Page Up by a tenth");
    key(win, 0x4F, 1, 0);
    check(mgf_value(slider) == 100 && changed >= 4, "End: to the maximum");

    /* The progress bar. */
    mgf_set_value(prog, 50);
    check(mgf_value(prog) == 50, "a progress bar keeps its value");
    mgf_set_value(prog, 500);
    check(mgf_value(prog) == 200, "within its range");
    check(mgf_repaint(win) == 1, "the input dialog paints");
    {
        MgfRect pr = mgf_window_rect(prog);
        uint32_t full = pixel(win, pr.x + 4, pr.y + pr.h / 2);
        mgf_set_value(prog, 0);
        mgf_repaint(win);
        check(pixel(win, pr.x + 4, pr.y + pr.h / 2) != full, "a full bar and an empty one differ");
    }

    /* The many-line edit. */
    changed = 0;
    mgf_on(notes, MGF_CHANGED, on_changed, NULL);
    mgf_set_focus(notes);
    key(win, 0x4F, 1, MGF_MOD_CTRL);           /* Ctrl-End: the end */
    key(win, 0x1C, 0, 0);
    type(win, "three");
    check(strcmp(mgf_text(notes), "one\ntwo\nthree") == 0 && changed == 6,
          "a text edit: Enter starts a line (and is not the default button's)");
    key(win, 0x48, 1, 0);                      /* Up: to "two", same column (end) */
    key(win, 0x48, 1, 0);                      /* Up: "one" */
    type(win, "!");
    check(strcmp(mgf_text(notes), "one!\ntwo\nthree") == 0, "Up keeps to the column");
    key(win, 0x50, 1, MGF_MOD_SHIFT);          /* Shift-Down: selects to the next line */
    key(win, 0x4F, 1, MGF_MOD_SHIFT);          /* Shift-End: to its end */
    key(win, 0x0E, 0, 0);
    check(strcmp(mgf_text(notes), "one!\nthree") == 0, "Shift-Down/End select, Backspace removes it");
    key(win, 0x47, 1, MGF_MOD_CTRL);
    key(win, 0x53, 1, 0);
    check(strcmp(mgf_text(notes), "ne!\nthree") == 0, "Ctrl-Home and Delete");
    key(win, 0x0F, 0, 0);
    check(mgf_focus(win) == ok, "Tab leaves a text edit");
    mgf_textedit_set_readonly(notes, 1);
    mgf_set_focus(notes);
    type(win, "zz");
    check(strcmp(mgf_text(notes), "ne!\nthree") == 0, "a read-only text edit");
    mgf_set_text(notes, "a\nb\nc");
    check(strcmp(mgf_text(notes), "a\nb\nc") == 0, "mgf_set_text on a text edit");
    check(mgf_repaint(win) == 1, "it paints");

    /* Wrapped: the lines go on below, the text stays as it is. */
    mgf_textedit_set_readonly(notes, 0);
    char *many = malloc(4001);
    for (int i = 0; many && i < 4000; i++) many[i] = i % 8 == 7 ? ' ' : 'a' + i / 8 % 26;
    if (many) {
        many[4000] = '\0';
        mgf_set_text(notes, many);
        mgf_textedit_set_wrap(notes, 1);
        mgf_textedit_set_caret(notes, 0);
        key(win, 0x50, 1, 0);                  /* Down: a word further on, not the end */
        type(win, "#");
        const char *mark = strchr(mgf_text(notes), '#');
        long at = mark ? mark - mgf_text(notes) : -1;
        check(at > 0 && at < 1000 && at % 8 == 0, "wrapped: Down goes to the text below, at a word");
        key(win, 0x4F, 1, 0);                  /* End: of the wrapped line */
        type(win, "%");
        const char *end = strchr(mgf_text(notes), '%');
        long gap = end ? end - mgf_text(notes) - at : -1;
        check(gap > 0 && gap < 1000 && end[1] == ' ', "End: before the space it broke at");
        key(win, 0x47, 1, 0);
        type(win, "!");
        check(at > 0 && !strncmp(mgf_text(notes) + at, "!#", 2), "Home: where the line begins");
        check(strlen(mgf_text(notes)) == 4003 && !strchr(mgf_text(notes), '\n'), "no line ends were put in");
        check(mgf_repaint(win) == 1, "it paints wrapped");
        mgf_textedit_set_wrap(notes, 0);
        mgf_textedit_set_caret(notes, 0);
        key(win, 0x50, 1, 0);
        type(win, "?");
        check(mgf_text(notes)[0] == '?', "not wrapped: one line again");
        free(many);
    }

    /* The default button forgotten when destroyed. */
    mgf_destroy(ok);
    clicked = 0;
    mgf_set_focus(name);
    key(win, 0x1C, 0, 0);
    check(clicked == 0, "a destroyed default button is not clicked");
    mgf_close(win);
}

/* ---- W4 ----------------------------------------------------------------- */

static int sgn(int v) { return v < 0 ? -1 : v > 0 ? 1 : 0; }

static void nat(const char *a, const char *b, int want)
{
    char what[96];
    int got = sgn(mgf_compare_natural(a, b));
    snprintf(what, sizeof what, "natural: \"%s\" %s \"%s\"", a ? a : "NULL",
             want < 0 ? "<" : want > 0 ? ">" : "==", b ? b : "NULL");
    check(got == want, what);
}

/* A list's row height and its rows' top, as mgf_list.c works them out
   (the default theme: a 1-pixel frame). */
static int list_rh(void) { int h = mgf_text_height() + 4; return h < 18 ? 18 : h; }

static void click_at(MgfWidget *win, int x, int y)
{
    mgf_feed_mouse(win, 1, x, y, 1, 0);
    mgf_feed_mouse(win, 2, x, y, 0, 0);
}

static void click_row(MgfWidget *win, MgfWidget *list, int header, int vis_row)
{
    MgfRect r = mgf_window_rect(list);
    int top = r.y + 1 + (header ? mgf_text_height() + 8 : 0);
    click_at(win, r.x + 30, top + vis_row * list_rh() + list_rh() / 2);
}

static char vbuf[32];
static const char *vcell(MgfWidget *l, int row, int col, void *d)
{
    (void)l; (void)d;
    snprintf(vbuf, sizeof vbuf, "%c%d", col ? 'c' : 'r', row);
    return vbuf;
}

static int sorted, expanding;
static void on_sorted(MgfWidget *w, void *d) { (void)w; (void)d; sorted++; }
static void on_expanding(MgfWidget *w, void *d)
{
    (void)d;
    MgfTreeItem *it = mgf_tree_event_item(w);
    expanding++;
    if (strcmp(mgf_tree_text(it), "Music") == 0) {
        mgf_tree_add(w, it, "Song 10");
        mgf_tree_add(w, it, "Song 9");
    }
}

static const uint8_t icon16[16 * 16 * 4] = { 0 };

/* W4: lists, combo boxes, trees, the scroll area. */
static void test_lists(void)
{
    nat("file2", "file10", -1);
    nat("File3", "file10", -1);
    nat("a", "B", -1);
    nat("b", "A", 1);
    nat("x9", "x09y", -1);
    nat("img12b", "img12c", -1);
    nat("v1.10", "v1.9", 1);
    nat("", "a", -1);
    nat(NULL, "", 0);
    nat("Rat", "rat", -1);
    nat("a07", "a7", -1);
    nat("same", "same", 0);
    nat("99999999999999999999", "100000000000000000000", -1);
    nat("1a", "a", -1);
    nat("\xC3\x93ra", "Zene", -1);               /* accents aside: O acute, o */
    nat("\xC3\x93ra", "oxigen", -1);
    nat("ora", "\xC3\x93ra", -1);                /* ... but for a tie */
    nat("O\xCC\x81ra", "orb", -1);               /* the accent a character of its own */
    nat("\xC5\x91r2", "\xC3\x96r10", -1);        /* o double acute, O diaeresis */

    MgfWidget *win = mgf_window_offscreen(700, 360);
    MgfWidget *col = mgf_hbox(win);
    MgfWidget *lb = mgf_listbox(col);
    const char *names[] = { "Apple", "Banana", "Cherry", "Date", "Elder" };
    for (int i = 0; i < 5; i++) mgf_list_add(lb, names[i]);
    mgf_layout(win);
    check(mgf_list_count(lb) == 5 && strcmp(mgf_list_cell(lb, 2, 0), "Cherry") == 0 &&
          mgf_list_current(lb) == -1, "a list box keeps its rows; nothing current at first");

    /* Clicking, keys. */
    changed = 0;
    mgf_on(lb, MGF_CHANGED, on_changed, NULL);
    click_row(win, lb, 0, 1);
    check(mgf_list_current(lb) == 1 && mgf_list_selected(lb, 1) && changed == 1 &&
          mgf_focus(win) == lb, "a click on a row: current, selected (MGF_CHANGED), focused");
    key(win, 0x50, 1, 0);
    check(mgf_list_current(lb) == 2 && !mgf_list_selected(lb, 1) && mgf_list_selected(lb, 2),
          "Down moves the current row and the selection");
    key(win, 0x4F, 1, 0);
    check(mgf_list_current(lb) == 4, "End: the last row");
    key(win, 0x47, 1, 0);
    check(mgf_list_current(lb) == 0, "Home: the first");
    type(win, "d");
    check(mgf_list_current(lb) == 3, "a letter: the next row starting with it");
    activated = 0;
    mgf_on(lb, MGF_ACTIVATED, on_activated, NULL);
    key(win, 0x1C, 0, 0);
    check(activated == 1, "Enter: MGF_ACTIVATED");
    click_row(win, lb, 0, 4);
    click_row(win, lb, 0, 4);
    check(activated == 2 && mgf_list_current(lb) == 4, "a double click: MGF_ACTIVATED");

    /* Several selected. */
    mgf_list_set_multi(lb, 1);
    mgf_list_set_current(lb, 1);
    mgf_feed_key(win, 0x2A, 0, 1, MGF_MOD_SHIFT, "");
    click_row(win, lb, 0, 3);
    mgf_feed_key(win, 0x2A, 0, 0, 0, "");
    check(mgf_list_selected(lb, 1) && mgf_list_selected(lb, 2) && mgf_list_selected(lb, 3) &&
          !mgf_list_selected(lb, 4), "Shift-click selects a range");
    mgf_feed_key(win, 0x1D, 0, 1, MGF_MOD_CTRL, "");
    click_row(win, lb, 0, 2);
    click_row(win, lb, 0, 0);       /* not a double click: another row */
    mgf_feed_key(win, 0x1D, 0, 0, 0, "");
    check(!mgf_list_selected(lb, 2) && mgf_list_selected(lb, 0) && mgf_list_selected(lb, 3),
          "Ctrl-click toggles one row");
    mgf_list_remove(lb, 0);
    check(mgf_list_count(lb) == 4 && strcmp(mgf_list_cell(lb, 0, 0), "Banana") == 0 &&
          mgf_list_selected(lb, 0) && mgf_list_selected(lb, 2) && !mgf_list_selected(lb, 1),
          "removing a row: the others move up with their selection");

    /* Scrolling. */
    mgf_list_clear(lb);
    mgf_list_set_multi(lb, 0);
    char t[16];
    for (int i = 0; i < 100; i++) { snprintf(t, sizeof t, "Row %d", i); mgf_list_add(lb, t); }
    mgf_set_focus(lb);
    key(win, 0x4F, 1, 0);
    click_row(win, lb, 0, 0);
    check(mgf_list_current(lb) > 50, "after End the list has scrolled: its top row is far down");
    mgf_feed_mouse(win, 3, mgf_window_rect(lb).x + 20, mgf_window_rect(lb).y + 20, 0, -100);
    click_row(win, lb, 0, 0);
    check(mgf_list_current(lb) == 0, "the wheel scrolls it back to the start");

    /* A list view: columns, sorting. */
    MgfWidget *lv = mgf_listview(col);
    mgf_list_add_column(lv, "Name", 120);
    mgf_list_add_column(lv, "Size", -1);
    const char *files[] = { "file10", "file2", "File1", "readme" };
    const char *sizes[] = { "300", "20", "1000", "5" };
    for (int i = 0; i < 4; i++) {
        int r = mgf_list_add(lv, files[i]);
        mgf_list_set_cell(lv, r, 1, sizes[i]);
    }
    mgf_list_set_icon(lv, 0, icon16, 16, 16);
    mgf_layout(win);
    mgf_list_set_current(lv, 1);                    /* file2 */
    sorted = 0;
    mgf_on(lv, MGF_SORTED, on_sorted, NULL);
    MgfRect vr = mgf_window_rect(lv);
    click_at(win, vr.x + 30, vr.y + 4);             /* the Name header */
    int desc;
    check(sorted == 1 && mgf_list_sort_column(lv, &desc) == 0 && !desc,
          "a header click sorts by its column (MGF_SORTED)");
    check(strcmp(mgf_list_cell(lv, 0, 0), "File1") == 0 && strcmp(mgf_list_cell(lv, 1, 0), "file2") == 0 &&
          strcmp(mgf_list_cell(lv, 2, 0), "file10") == 0, "sorted as people sort: File1, file2, file10");
    check(strcmp(mgf_list_cell(lv, mgf_list_current(lv), 0), "file2") == 0,
          "the current row stays on the same item");
    check(strcmp(mgf_list_cell(lv, 2, 1), "300") == 0, "a row's other cells move with it");
    click_at(win, vr.x + 30, vr.y + 4);
    check(mgf_list_sort_column(lv, &desc) == 0 && desc && strcmp(mgf_list_cell(lv, 0, 0), "readme") == 0,
          "a second click: the other way round");
    click_at(win, vr.x + 130, vr.y + 4);
    check(mgf_list_sort_column(lv, &desc) == 1 && strcmp(mgf_list_cell(lv, 0, 1), "5") == 0 &&
          strcmp(mgf_list_cell(lv, 3, 1), "1000") == 0, "numbers sort by value");
    mgf_feed_mouse(win, 1, vr.x + 1 + 120, vr.y + 4, 1, 0);       /* the Name column's edge */
    mgf_feed_mouse(win, 0, vr.x + 1 + 150, vr.y + 4, 1, 0);
    mgf_feed_mouse(win, 2, vr.x + 1 + 150, vr.y + 4, 0, 0);
    click_at(win, vr.x + 140, vr.y + 4);           /* now inside Name */
    check(mgf_list_sort_column(lv, NULL) == 0, "dragging a column's edge widens it");
    check(mgf_repaint(win) == 1, "lists paint (icons, header, scroll bar)");

    /* Virtual. */
    MgfWidget *vl = mgf_listview(col);
    mgf_list_add_column(vl, "Row", 80);
    mgf_list_add_column(vl, "Other", -1);
    mgf_list_set_virtual(vl, 1000000, vcell, NULL);
    mgf_layout(win);
    check(mgf_list_count(vl) == 1000000 && strcmp(mgf_list_cell(vl, 123456, 1), "c123456") == 0,
          "a virtual list: a million rows, asked for");
    mgf_set_focus(vl);
    key(win, 0x4F, 1, 0);
    check(mgf_list_current(vl) == 999999 && mgf_list_selected(vl, 999999), "End in it");
    check(mgf_repaint(win) == 1, "it paints only the rows in view");
    sorted = 0;
    mgf_on(vl, MGF_SORTED, on_sorted, NULL);
    click_at(win, mgf_window_rect(vl).x + 20, mgf_window_rect(vl).y + 4);
    check(sorted == 1 && mgf_list_sort_column(vl, NULL) == 0,
          "a virtual list's header click: MGF_SORTED, for the program to sort");
    mgf_close(win);

    /* Combo box. */
    win = mgf_window_offscreen(300, 240);
    MgfWidget *v = mgf_vbox(win);
    MgfWidget *cb = mgf_combobox(v);
    mgf_spacer(v);
    MgfWidget *behind = mgf_button(v, "Behind");
    mgf_combo_add(cb, "Red");
    mgf_combo_add(cb, "Green");
    mgf_combo_add(cb, "Blue");
    mgf_layout(win);
    check(mgf_combo_current(cb) == 0 && strcmp(mgf_text(cb), "Red") == 0,
          "a combo box: the first item chosen");
    changed = 0;
    mgf_on(cb, MGF_CHANGED, on_changed, NULL);
    click(win, cb);
    check(mgf_combo_is_open(cb), "a click drops its list down");
    key(win, 0x50, 1, 0);
    key(win, 0x1C, 0, 0);
    check(!mgf_combo_is_open(cb) && mgf_combo_current(cb) == 1 && strcmp(mgf_text(cb), "Green") == 0 &&
          changed == 1, "Down and Enter in it: chosen, closed (MGF_CHANGED)");
    click(win, cb);
    key(win, 0x50, 1, 0);
    key(win, 0x01, 0, 0);
    check(!mgf_combo_is_open(cb) && mgf_combo_current(cb) == 1, "Esc closes it, nothing chosen");
    clicked = 0;
    mgf_on(behind, MGF_CLICKED, on_click, NULL);
    click(win, cb);
    MgfRect br = mgf_window_rect(behind);
    click_at(win, br.x + br.w - 3, br.y + br.h - 3);
    check(!mgf_combo_is_open(cb) && clicked == 0,
          "a click outside closes it, and goes no further");
    click(win, cb);
    {
        MgfWidget *pop = mgf_popup_top();               /* the list: a window of its own */
        int y = 1 + 2 * list_rh() + list_rh() / 2;      /* its third row */
        check(pop && mgf_geometry(pop).w == mgf_geometry(cb).w, "the list drops down in a popup window, as wide");
        mgf_feed_mouse(pop, 0, 20, y, 0, 0);
        click_at(pop, 20, y);
    }
    check(!mgf_combo_is_open(cb) && mgf_combo_current(cb) == 2 && strcmp(mgf_text(cb), "Blue") == 0,
          "a click on an item in the list chooses it");
    mgf_set_focus(cb);
    key(win, 0x48, 1, 0);
    check(mgf_combo_current(cb) == 1, "Up on a closed combo box chooses the item before");
    click(win, cb);
    check(mgf_repaint(win) == 1, "an open combo box paints");
    mgf_destroy(cb);
    check(mgf_repaint(win) == 1, "destroying it while open takes its list away");
    mgf_close(win);

    /* Tree. */
    win = mgf_window_offscreen(300, 300);
    MgfWidget *tr = mgf_tree(mgf_vbox(win));
    MgfTreeItem *docs = mgf_tree_add(tr, NULL, "Docs");
    MgfTreeItem *b10 = mgf_tree_add(tr, docs, "b10");
    mgf_tree_add(tr, docs, "b2");
    MgfTreeItem *a = mgf_tree_add(tr, docs, "a");
    MgfTreeItem *music = mgf_tree_add(tr, NULL, "Music");
    MgfTreeItem *empty = mgf_tree_add(tr, NULL, "Empty");
    mgf_tree_set_expandable(music, 1);
    mgf_tree_set_expandable(empty, 1);
    mgf_tree_set_icon(tr, docs, icon16, 16, 16);
    mgf_layout(win);
    check(mgf_tree_parent(b10) == docs && mgf_tree_parent(docs) == NULL &&
          mgf_tree_first_child(tr, NULL) == docs && mgf_tree_next_sibling(docs) == music,
          "a tree: items under items");
    changed = expanding = 0;
    mgf_on(tr, MGF_CHANGED, on_changed, NULL);
    mgf_on(tr, MGF_EXPANDING, on_expanding, NULL);
    mgf_set_focus(tr);
    key(win, 0x50, 1, 0);
    check(mgf_tree_current(tr) == docs && changed == 1, "Down: the first item current (MGF_CHANGED)");
    key(win, 0x4D, 1, 0);
    check(mgf_tree_expanded(docs) && expanding == 1, "Right opens it (MGF_EXPANDING)");
    key(win, 0x4D, 1, 0);
    check(mgf_tree_current(tr) == b10, "Right again: to its first child");
    key(win, 0x50, 1, 0);
    key(win, 0x50, 1, 0);
    key(win, 0x50, 1, 0);
    check(mgf_tree_current(tr) == music, "Down past the last child: the next top item");
    key(win, 0x4D, 1, 0);
    check(mgf_tree_expanded(music) && strcmp(mgf_tree_text(mgf_tree_first_child(tr, music)), "Song 10") == 0,
          "a lazy item fills itself in when opened");
    mgf_tree_sort(tr, music);
    check(strcmp(mgf_tree_text(mgf_tree_first_child(tr, music)), "Song 9") == 0,
          "sorting an item's children (Song 9 before Song 10)");
    mgf_tree_sort(tr, docs);
    check(mgf_tree_first_child(tr, docs) == a && mgf_tree_next_sibling(mgf_tree_next_sibling(a)) == b10,
          "a, b2, b10");
    mgf_tree_expand(tr, empty, 1);
    check(!mgf_tree_expanded(empty), "an expandable item that stays empty does not open");
    mgf_tree_set_current(tr, b10);
    key(win, 0x4B, 1, 0);
    check(mgf_tree_current(tr) == docs, "Left on a child: to its parent");
    key(win, 0x4B, 1, 0);
    check(!mgf_tree_expanded(docs), "Left again: closes it");
    mgf_tree_set_current(tr, b10);
    check(mgf_tree_expanded(docs) && mgf_tree_current(tr) == b10, "setting a hidden item current opens its parents");
    mgf_tree_expand(tr, docs, 0);
    check(mgf_tree_current(tr) == docs, "closing the item above the current one makes it current");
    activated = 0;
    mgf_on(tr, MGF_ACTIVATED, on_activated, NULL);
    {
        MgfRect r = mgf_window_rect(tr);
        int y = r.y + 1 + 1 * list_rh() + list_rh() / 2;      /* row 1: Music */
        click_at(win, r.x + 100, y);
        check(mgf_tree_current(tr) == music, "a click on an item");
        click_at(win, r.x + 100, y);
        check(!mgf_tree_expanded(music), "a double click on an open item closes it");
        int ind = mgf_text_height() + 2;
        click_at(win, r.x + 1 + 2 + ind / 2, y);
        check(mgf_tree_expanded(music), "a click on its mark opens it");
    }
    mgf_tree_set_current(tr, mgf_tree_first_child(tr, music));
    mgf_tree_remove(tr, music);
    check(mgf_tree_current(tr) == NULL && mgf_tree_next_sibling(docs) == empty,
          "removing an item takes its children (and the current one) with it");
    check(mgf_repaint(win) == 1, "a tree paints");
    mgf_close(win);

    /* Scroll area. */
    win = mgf_window_offscreen(220, 160);
    MgfWidget *area = mgf_scrollarea(win);
    MgfWidget *content = mgf_vbox(win);
    MgfWidget *btns[20];
    for (int i = 0; i < 20; i++) { snprintf(t, sizeof t, "Button %d", i); btns[i] = mgf_button(content, t); }
    mgf_scrollarea_set_widget(area, content);
    mgf_layout(win);
    MgfRect ar = mgf_geometry(area), cr = mgf_geometry(content);
    check(ar.w == 220 && ar.h == 160 && cr.h > 160 && cr.w < 220,
          "a scroll area fills the window; its content is taller, narrowed by the scroll bar");
    mgf_scrollarea_scroll_to(area, 0, 100);
    int ox, oy;
    mgf_scrollarea_offset(area, &ox, &oy);
    check(oy == 100 && mgf_geometry(content).y == -100, "scroll_to moves the content up");
    clicked = 0;
    mgf_on(btns[10], MGF_CLICKED, on_click, NULL);
    mgf_scrollarea_scroll_to(area, 0, mgf_geometry(btns[10]).y - 20);
    MgfRect b = mgf_window_rect(btns[10]);
    if (b.y + b.h / 2 > 0 && b.y + b.h / 2 < 160) click(win, btns[10]);
    check(clicked == 1, "a button scrolled into view takes clicks where it shows");
    mgf_feed_mouse(win, 3, 50, 50, 0, 100);
    mgf_scrollarea_offset(area, &ox, &oy);
    check(oy == cr.h - mgf_geometry(area).h || oy > 100, "the wheel over the content scrolls the area");
    mgf_scrollarea_scroll_to(area, 0, 1 << 20);
    mgf_scrollarea_offset(area, &ox, &oy);
    check(oy + 160 <= cr.h + 1, "it does not scroll past the end");
    check(mgf_repaint(win) == 1, "a scroll area paints");
    mgf_close(win);
}

/* ---- W5 ----------------------------------------------------------------- */

static void sc(const char *text, int ok, int mods, uint32_t ch, int scancode, int extended)
{
    MgfKeyCombo k;
    char what[96];
    int r = mgf_parse_shortcut(text, &k);
    snprintf(what, sizeof what, "shortcut: \"%s\" %s", text ? text : "NULL", ok ? "reads" : "is refused");
    if (!ok) { check(r == -1, what); return; }
    check(r == 0 && k.mods == mods && k.ch == ch && k.scancode == scancode && k.extended == extended, what);
}

static int chosen_new, chosen_quit, chosen_recent, chosen_ctx, chosen_undo, saved, copied;
static void on_new(MgfMenuItem *it, void *d) { (void)it; (void)d; chosen_new++; }
static void on_quit(MgfMenuItem *it, void *d) { (void)it; (void)d; chosen_quit++; }
static void on_recent(MgfMenuItem *it, void *d) { (void)d; if (strcmp(mgf_menu_item_text(it), "&b.txt") == 0) chosen_recent++; }
static void on_ctx(MgfMenuItem *it, void *d) { (void)it; (void)d; chosen_ctx++; }
static void on_undo(MgfMenuItem *it, void *d) { (void)it; (void)d; chosen_undo++; }
static void on_save(MgfWidget *w, void *d) { (void)w; (void)d; saved++; }
static void on_copy(MgfWidget *w, void *d) { (void)w; (void)d; copied++; }

static int menu_ih(void) { return mgf_text_height() + 8; }

/* Dialog runs: what a timer does while mgf_dialog_run waits. */
static MgfWidget *dlg, *dlg_edit, *main_tool, *main_win;
static int script;
static void dialog_script(void *d)
{
    (void)d;
    if (script == 1) {
        click(main_win, main_tool);                     /* the main window: blocked */
        mgf_set_focus(dlg_edit);
        type(dlg, "hi");
        key(dlg, 0x1C, 0, 0);                           /* Enter: OK, the default */
    } else {
        key(dlg, 0x01, 0, 0);                           /* Esc: Cancel */
    }
}

/* W5: menus, shortcuts, the bars, tabs, splitter, dialogs. */
static void test_frame(void)
{
    sc("Ctrl+S", 1, MGF_MOD_CTRL, 's', 0, 0);
    sc("ctrl+shift+z", 1, MGF_MOD_CTRL | MGF_MOD_SHIFT, 'z', 0, 0);
    sc("Alt+F4", 1, MGF_MOD_ALT, 0, 0x3E, 0);
    sc("Del", 1, 0, 0, 0x53, 1);
    sc("Shift+PgDn", 1, MGF_MOD_SHIFT, 0, 0x51, 1);
    sc("Ctrl+1", 1, MGF_MOD_CTRL, '1', 0, 0);
    sc("SHIFT+alt+home", 1, MGF_MOD_SHIFT | MGF_MOD_ALT, 0, 0x47, 1);
    sc(NULL, 0, 0, 0, 0, 0);
    sc("", 0, 0, 0, 0, 0);
    sc("Ctrl++", 0, 0, 0, 0, 0);
    sc("+S", 0, 0, 0, 0, 0);
    sc("Ctrl+", 0, 0, 0, 0, 0);
    sc("Ctrl", 0, 0, 0, 0, 0);
    sc("Ctrl+Shift", 0, 0, 0, 0, 0);
    sc("S+Ctrl", 0, 0, 0, 0, 0);
    sc("Ctrl+Ctrl+S", 0, 0, 0, 0, 0);
    sc("Ctrl+Foo", 0, 0, 0, 0, 0);
    sc("F13", 0, 0, 0, 0, 0);
    sc("Ctrl+!", 0, 0, 0, 0, 0);

    MgfWidget *win = mgf_window_offscreen(480, 320);
    MgfWidget *tb = mgf_toolbar(win);
    MgfWidget *bar = mgf_menubar(win);                  /* made after: still on top */
    MgfMenu *file = mgf_menu_new(), *recent = mgf_menu_new(), *edit = mgf_menu_new();
    mgf_menu_add(file, "&New", "Ctrl+N", on_new, NULL);
    mgf_menu_add(file, "&Open...", "Ctrl+O", NULL, NULL);
    mgf_menu_add_separator(file);
    mgf_menu_add(recent, "&a.txt", NULL, on_recent, NULL);
    mgf_menu_add(recent, "&b.txt", NULL, on_recent, NULL);
    mgf_menu_add_submenu(file, "&Recent", recent);
    mgf_menu_add(file, "&Quit", "Ctrl+Q", on_quit, NULL);
    MgfMenuItem *undo = mgf_menu_add(edit, "&Undo", "Ctrl+Z", on_undo, NULL);
    MgfMenuItem *wrap = mgf_menu_add(edit, "&Word wrap", NULL, NULL, NULL);
    mgf_menu_item_set_enabled(undo, 0);
    mgf_menu_item_set_checkable(wrap, 1);
    mgf_menubar_add(bar, "&File", file);
    mgf_menubar_add(bar, "&Edit", edit);
    main_tool = mgf_toolbar_add(tb, "Save", icon16, 16, 16);
    mgf_toolbar_add_separator(tb);
    mgf_toolbar_add(tb, NULL, icon16, 16, 16);
    MgfWidget *sb = mgf_statusbar(win);
    mgf_statusbar_message(sb, "Ready");
    MgfWidget *col = mgf_vbox(win);
    MgfWidget *tabs = mgf_tabs(col);
    mgf_set_stretch(tabs, 1);
    MgfWidget *p1 = mgf_tabs_add(tabs, "&General");
    MgfWidget *p2 = mgf_tabs_add(tabs, "&Advanced");
    MgfWidget *name = mgf_lineedit(p1, "text");
    MgfWidget *adv = mgf_checkbox(p2, "Expert", 0);
    mgf_layout(win);

    /* The frame. */
    MgfRect br = mgf_geometry(bar), tr = mgf_geometry(tb), sr = mgf_geometry(sb), cr = mgf_geometry(col);
    check(br.y == 0 && br.w == 480 && tr.y == br.h && tr.w == 480,
          "frame: the menu bar on top, the toolbar under it");
    check(sr.y + sr.h == 320 && sr.w == 480, "frame: the status bar along the bottom");
    check(cr.y == tr.y + tr.h && cr.y + cr.h == sr.y, "frame: the layout fills what is between");
    check(mgf_repaint(win) == 1, "frame: it paints");

    /* Menus with the mouse and the keys. */
    MgfRect bw = mgf_window_rect(bar);
    click_at(win, bw.x + 20, bw.y + bw.h / 2);
    MgfWidget *fm = mgf_popup_top();
    check(fm != NULL, "menu: a click on a title drops its menu down");
    key(win, 0x50, 1, 0);           /* keys sent to the window go to the menu */
    check(mgf_popup_top() == fm, "menu: it stays open while moving in it");
    key(win, 0x1C, 0, 0);
    check(chosen_new == 1 && mgf_popup_top() == NULL, "menu: Down and Enter choose the first item, closing it");
    mgf_feed_key(win, 0x21, 0, 1, MGF_MOD_ALT, "f");
    fm = mgf_popup_top();
    check(fm != NULL, "menu: Alt and a title's letter opens it");
    key(win, 0x01, 0, 0);
    check(mgf_popup_top() == NULL, "menu: Esc closes it");
    key(win, 0x31, 0, MGF_MOD_CTRL);                    /* the N key: text "" */
    check(chosen_new == 2, "menu: an item's shortcut works with the menu closed");
    mgf_feed_key(win, 0x10, 0, 1, MGF_MOD_CTRL, "\x11");  /* Ctrl+Q as a control character */
    check(chosen_quit == 1, "menu: Ctrl+Q, typed as a control character, too");

    /* A submenu. */
    mgf_feed_key(win, 0x21, 0, 1, MGF_MOD_ALT, "f");
    fm = mgf_popup_top();
    int recent_y = 1 + 2 * menu_ih() + 7 + menu_ih() / 2;
    mgf_feed_mouse(fm, 0, 20, recent_y, 0, 0);
    MgfWidget *rm = mgf_popup_top();
    check(rm != NULL && rm != fm, "menu: the pointer over a submenu's item opens it");
    key(win, 0x4B, 1, 0);
    check(mgf_popup_top() == fm, "menu: Left closes the submenu");
    key(win, 0x4D, 1, 0);
    rm = mgf_popup_top();
    check(rm != fm, "menu: Right opens it again");
    key(win, 0x50, 1, 0);
    key(win, 0x1C, 0, 0);
    check(chosen_recent == 1 && mgf_popup_top() == NULL, "menu: an item in it, chosen: all the menus close");

    /* From one menu to the next; disabled and checkable items. */
    mgf_feed_key(win, 0x21, 0, 1, MGF_MOD_ALT, "f");
    fm = mgf_popup_top();
    key(win, 0x4D, 1, 0);                               /* on New: no submenu, so the next menu */
    MgfWidget *em = mgf_popup_top();
    check(em != NULL && em != fm && mgf_geometry(em).h < mgf_geometry(fm).h,
          "menu: Right on a plain item goes to the next menu");
    key(win, 0x1C, 0, 0);                               /* Undo is off: Word wrap is lit */
    check(chosen_undo == 0 && mgf_menu_item_checked(wrap), "menu: a disabled item is passed over; a checkable one ticks");
    key(win, 0x5A, 0, MGF_MOD_CTRL);
    check(chosen_undo == 0, "menu: a disabled item's shortcut does nothing");

    /* A press elsewhere closes the menus and goes no further. */
    clicked = 0;
    mgf_on(main_tool, MGF_CLICKED, on_click, NULL);
    click_at(win, bw.x + 20, bw.y + bw.h / 2);
    check(mgf_popup_top() != NULL, "menu: open again");
    click(win, main_tool);
    check(mgf_popup_top() == NULL && clicked == 0, "menu: a click in the window closes it, nothing more");
    click(win, main_tool);
    check(clicked == 1, "toolbar: a tool button clicks");
    mgf_feed_key(win, 0x44, 0, 1, 0, "");
    check(mgf_popup_top() != NULL, "menu: F10 opens the first menu");
    key(win, 0x01, 0, 0);

    /* A context menu. */
    MgfMenu *ctx = mgf_menu_new();
    mgf_menu_add(ctx, "&Cut", NULL, on_ctx, NULL);
    mgf_menu_add(ctx, "C&opy", NULL, on_ctx, NULL);
    mgf_menu_popup(ctx, name, 10, 5);
    MgfWidget *cm = mgf_popup_top();
    check(cm != NULL, "context menu: pops up");
    int y2 = 1 + menu_ih() + menu_ih() / 2;
    mgf_feed_mouse(cm, 0, 20, y2, 0, 0);
    click_at(cm, 20, y2);
    check(chosen_ctx == 1 && mgf_popup_top() == NULL, "context menu: a click on an item chooses it");
    mgf_menu_popup(ctx, name, 10, 5);
    type(win, "o");
    check(chosen_ctx == 2, "context menu: an item's letter chooses it");
    mgf_menu_free(ctx);

    /* Shortcuts and the focused widget. */
    mgf_shortcut(win, "Ctrl+Shift+S", on_save, NULL);
    mgf_shortcut(win, "Ctrl+C", on_copy, NULL);
    check(mgf_shortcut(win, "Ctrl+Nope", on_save, NULL) == -1, "shortcut: a bad one is refused");
    mgf_set_focus(main_tool);
    key(win, 0x1F, 0, MGF_MOD_CTRL | MGF_MOD_SHIFT);
    check(saved == 1, "shortcut: a window's own");
    mgf_set_focus(name);
    key(win, 0x2E, 0, MGF_MOD_CTRL);
    check(copied == 0, "shortcut: a line edit keeps Ctrl+C for itself");

    /* Tabs. */
    check(mgf_tabs_current(tabs) == 0 && mgf_visible(name) && !mgf_visible(adv), "tabs: the first page shows");
    changed = 0;
    mgf_on(tabs, MGF_CHANGED, on_changed, NULL);
    key(win, 0x0F, 0, MGF_MOD_CTRL);
    check(mgf_tabs_current(tabs) == 1 && mgf_visible(adv) && !mgf_visible(name) && changed == 1,
          "tabs: Ctrl+Tab from inside a page (MGF_CHANGED)");
    check(mgf_focus(win) == tabs, "tabs: the focus leaves the page that went");
    mgf_feed_key(win, 0x22, 0, 1, MGF_MOD_ALT, "g");
    check(mgf_tabs_current(tabs) == 0, "tabs: Alt and a tab's letter");
    {
        MgfRect t = mgf_window_rect(tabs);
        MgfRect g = mgf_geometry(p1);
        (void)g;
        int x = 2 + mgf_text_width("General") + 2 * (mgf_text_height() / 2 + 4) + 10;
        click_at(win, t.x + x, t.y + 6);
    }
    check(mgf_tabs_current(tabs) == 1, "tabs: a click on a tab");
    mgf_layout(win);                                    /* lazy: the page just shown */
    MgfRect pg = mgf_geometry(p2);
    check(pg.y > 0 && pg.w > 0 && mgf_geometry(adv).x >= 8, "tabs: a page fills the tabs under the strip");
    check(mgf_repaint(win) == 1, "tabs: they paint");
    mgf_close(win);

    /* Splitter. */
    win = mgf_window_offscreen(400, 200);
    MgfWidget *sp = mgf_splitter(mgf_vbox(win), 0);
    MgfWidget *left = mgf_listbox(sp), *right = mgf_listbox(sp);
    mgf_set_stretch(sp, 1);
    mgf_set_size_hint(left, 120, 50);
    mgf_layout(win);
    check(mgf_splitter_pos(sp) == 120 && mgf_geometry(left).w == 120 &&
          mgf_geometry(right).x == 126 && mgf_geometry(right).x + mgf_geometry(right).w == mgf_geometry(sp).w,
          "splitter: the first pane at its preferred width, the second the rest");
    MgfRect spr = mgf_window_rect(sp);
    changed = 0;
    mgf_on(sp, MGF_CHANGED, on_changed, NULL);
    mgf_feed_mouse(win, 1, spr.x + 123, spr.y + 50, 1, 0);
    mgf_feed_mouse(win, 0, spr.x + 203, spr.y + 50, 1, 0);
    mgf_feed_mouse(win, 2, spr.x + 203, spr.y + 50, 0, 0);
    check(mgf_splitter_pos(sp) == 200 && mgf_geometry(left).w == 200 && changed >= 1,
          "splitter: dragging the bar (MGF_CHANGED)");
    mgf_splitter_set_pos(sp, 5);
    check(mgf_splitter_pos(sp) == 2 * mgf_text_height(), "splitter: a pane keeps a least size");
    check(mgf_repaint(win) == 1, "splitter: it paints");
    mgf_close(win);

    /* A modal dialog. */
    win = main_win = mgf_window_offscreen(300, 200);
    tb = mgf_toolbar(win);
    main_tool = mgf_toolbar_add(tb, "Tool", NULL, 0, 0);
    mgf_layout(win);
    clicked = 0;
    mgf_on(main_tool, MGF_CLICKED, on_click, NULL);
    dlg = mgf_dialog(win, "Name", 240, 120);
    MgfWidget *dc = mgf_vbox(dlg);
    dlg_edit = mgf_lineedit(dc, "");
    mgf_dialog_buttons(dlg, dc, MGF_OK | MGF_CANCEL);
    mgf_layout(dlg);
    script = 1;
    mgf_timer(20, 0, dialog_script, NULL);
    int r = mgf_dialog_run(dlg);
    check(r == 1 && strcmp(mgf_text(dlg_edit), "hi") == 0, "dialog: typed into, Enter: run returns 1 (OK)");
    check(clicked == 0, "dialog: while it ran, the main window took no clicks");
    script = 2;
    mgf_timer(20, 0, dialog_script, NULL);
    check(mgf_dialog_run(dlg) == 0, "dialog: Esc: run returns 0 (Cancel)");
    mgf_close(dlg);
    click(win, main_tool);
    check(clicked == 1, "dialog: closed, the main window takes clicks again");
    mgf_close(win);
}

/* W6: Qt Designer forms. */
static void split(const char *h, size_t size, int want, const char *wname)
{
    char w[64] = "untouched";
    int r = mgf_ui_split_handler(h, w, size);
    char what[120];
    snprintf(what, sizeof what, "handler name '%s' (%d bytes)", h ? h : "(null)", (int)size);
    check(r == want && (want < 0 || strcmp(w, wname) == 0), what);
}

static int ui_go, ui_size, ui_name, ui_slot;
static void on_ui_go(MgfWidget *w, void *d) { (void)w; (void)d; ui_go++; }
static void on_ui_size(MgfWidget *w, void *d) { (void)w; (void)d; ui_size++; }
static void on_ui_name(MgfWidget *w, void *d) { (void)w; (void)d; ui_name++; }
static void on_ui_slot(MgfWidget *w, void *d) { (void)w; (void)d; ui_slot++; }

static const char form_ui[] =
    "<?xml version='1.0'?><ui version='4.0'>"
    "<widget class='QDialog' name='Form'>"
    "<property name='windowTitle'><string>Test form</string></property>"
    "<layout class='QVBoxLayout' name='top'>"
    " <item><layout class='QFormLayout' name='form'>"
    "  <item row='0' column='0'><widget class='QLabel' name='nameLabel'><property name='text'><string>&amp;Name</string></property></widget></item>"
    "  <item row='0' column='1'><widget class='QLineEdit' name='name'><property name='text'><string>Rat</string></property>"
    "    <property name='maxLength'><number>8</number></property></widget></item>"
    "  <item row='1' column='0'><widget class='QLabel' name='sizeLabel'><property name='text'><string>Size</string></property></widget></item>"
    "  <item row='1' column='1'><widget class='QSpinBox' name='size'><property name='minimum'><number>1</number></property>"
    "    <property name='maximum'><number>50</number></property><property name='value'><number>5</number></property></widget></item>"
    "  <item row='2' column='1'><widget class='QCheckBox' name='bold'><property name='text'><string>Bold</string></property>"
    "    <property name='checked'><bool>true</bool></property></widget></item>"
    "  <item row='3' column='1'><widget class='QComboBox' name='colour'><property name='currentIndex'><number>1</number></property>"
    "    <item><property name='text'><string>Red</string></property></item>"
    "    <item><property name='text'><string>Green</string></property></item></widget></item>"
    "  <item row='4' column='1'><widget class='QSlider' name='level'><property name='maximum'><number>100</number></property>"
    "    <property name='value'><number>30</number></property><property name='orientation'><enum>Qt::Horizontal</enum></property>"
    "    <property name='color' stdset='0'><string>C03030</string></property></widget></item>"
    "  <item row='5' column='1'><widget class='QLineEdit' name='col'><property name='leptos' stdset='0'><string>color</string></property>"
    "    <property name='text'><string>123456</string></property></widget></item>"
    " </layout></item>"
    " <item><layout class='QHBoxLayout' name='radios'>"
    "  <item><widget class='QRadioButton' name='small'><property name='text'><string>Small</string></property></widget></item>"
    "  <item><widget class='QRadioButton' name='big'><property name='text'><string>Big</string></property>"
    "    <property name='checked'><bool>true</bool></property></widget></item>"
    " </layout></item>"
    " <item><widget class='QFrame' name='pal'><property name='leptos' stdset='0'><string>palette</string></property>"
    "   <property name='target' stdset='0'><string>col</string></property>"
    "   <property name='colors' stdset='0'><string>000000 ffffff</string></property></widget></item>"
    " <item><widget class='QFrame' name='pv'><property name='leptos' stdset='0'><string>preview</string></property>"
    "   <property name='color' stdset='0'><string>col</string></property></widget></item>"
    " <item><widget class='QTabWidget' name='tabs'><property name='currentIndex'><number>0</number></property>"
    "  <widget class='QWidget' name='page1'><attribute name='title'><string>One</string></attribute>"
    "   <layout class='QVBoxLayout'><item><widget class='QLineEdit' name='search'>"
    "    <property name='filters' stdset='0'><string>pick</string></property></widget></item>"
    "   <item><widget class='QListWidget' name='pick'>"
    "    <item><property name='text'><string>one</string></property><property name='size'><string>1 KB</string></property></item>"
    "    <item><property name='text'><string>two</string></property><property name='size'><string>2 KB</string></property></item>"
    "    <item><property name='text'><string>three</string></property><property name='size'><string>3 KB</string></property></item>"
    "   </widget></item>"
    "   <item><widget class='QLabel' name='info'><property name='text'><string>{text}: {size}</string></property>"
    "    <property name='list' stdset='0'><string>pick</string></property></widget></item></layout></widget>"
    "  <widget class='QWidget' name='page2'><attribute name='title'><string>Two</string></attribute>"
    "   <layout class='QVBoxLayout'><item><widget class='QPlainTextEdit' name='notes'>"
    "    <property name='plainText'><string>a\nb</string></property></widget></item>"
    "   <item><widget class='QProgressBar' name='prog'><property name='value'><number>40</number></property></widget></item>"
    "   </layout></widget>"
    " </widget></item>"
    " <item><widget class='QPushButton' name='go'><property name='text'><string>Go</string></property></widget></item>"
    " <item><widget class='QPushButton' name='other'><property name='text'><string>Other</string></property></widget></item>"
    " <item><widget class='QDialogButtonBox' name='bb'><property name='standardButtons'>"
    "   <set>QDialogButtonBox::Cancel|QDialogButtonBox::Ok</set></property></widget></item>"
    "</layout></widget>"
    "<connections><connection><sender>other</sender><signal>clicked()</signal>"
    " <receiver>Form</receiver><slot>doIt()</slot></connection></connections>"
    "</ui>";

static int value_is(MgfUi *ui, const char *name, const char *want)
{
    char v[256];
    return mgf_ui_get(ui, name, v, sizeof v) == 0 && strcmp(v, want) == 0;
}

static MgfWidget *ui_dlg;
static MgfUi *ui_dlg_form;
static int ui_script;
static void ui_dialog_script(void *d)
{
    (void)d;
    if (ui_script == 1) key(ui_dlg, 0x1C, 0, 0);                    /* Enter: OK */
    else click(ui_dlg, mgf_ui_widget(ui_dlg_form, "go"));          /* a push button ends it */
}

static void test_ui(void)
{
    split("on_save_clicked", 64, MGF_CLICKED, "save");
    split("on_font_size_valueChanged", 64, MGF_CHANGED, "font_size");
    split("on_files_activated", 64, MGF_ACTIVATED, "files");
    split("on_ok_clicked", 3, MGF_CLICKED, "ok");
    split("on_ok_clicked", 2, -1, NULL);
    split("on__clicked", 64, -1, NULL);
    split("on_save_pressed", 64, -1, NULL);
    split("on_save", 64, -1, NULL);
    split("save_clicked", 64, -1, NULL);
    split("on_clicked", 64, -1, NULL);
    split(NULL, 64, -1, NULL);
    check(mgf_ui_signal("toggled", 7) == MGF_CHANGED && mgf_ui_signal("clicked()", 7) == MGF_CLICKED &&
          mgf_ui_signal("bogus", 5) == -1, "Qt signal names as MGF's");

    MgfWidget *win = mgf_window_offscreen(520, 700);
    int line = 0;
    check(mgf_ui_load(win, "<ui><widget class='QDialog'><layout class='QVBoxLayout'>"
                           "<item><widget class='QCalendarWidget' name='c'/></item></layout></widget></ui>") == NULL &&
          strstr(mgf_ui_error(&line), "QCalendarWidget") && line == 1,
          "ui: an unsupported widget is an error naming it and its line");
    check(mgf_ui_load(win, "<ui><widget") == NULL && mgf_ui_error(NULL)[0], "ui: broken XML is an error");
    check(mgf_ui_load(win, "/no/such/form.ui") == NULL, "ui: a missing file is an error");
    check(mgf_first_child(win) == NULL, "ui: a failed form leaves nothing behind");

    MgfUi *ui = mgf_ui_load(win, form_ui);
    check(ui != NULL, "ui: a form loads");
    if (!ui) { printf("[mgftest] ui error: %s\n", mgf_ui_error(&line)); mgf_close(win); return; }
    mgf_layout(win);
    check(strcmp(mgf_ui_title(ui), "Test form") == 0 && mgf_parent(mgf_ui_root(ui)) == win, "ui: title, root");
    MgfWidget *name = mgf_ui_widget(ui, "name");
    check(name && mgf_ui_widget(ui, "pick") && mgf_ui_widget(ui, "page2") && mgf_ui_widget(ui, "nameLabel") &&
          mgf_find(win, "go") == mgf_ui_widget(ui, "go"), "ui: widgets are named after the form's");
    check(value_is(ui, "name", "Rat") && value_is(ui, "size", "5") && value_is(ui, "bold", "1") &&
          value_is(ui, "colour", "Green") && value_is(ui, "level", "30") && value_is(ui, "col", "123456") &&
          value_is(ui, "small", "0") && value_is(ui, "big", "1") && value_is(ui, "pick", "one") &&
          value_is(ui, "notes", "a\nb") && value_is(ui, "prog", "40") && value_is(ui, "go", "0"),
          "ui: the form's defaults, as text");
    char v[64];
    check(mgf_ui_get(ui, "nosuch", v, sizeof v) == -1 && mgf_ui_set(ui, "nosuch", "1") == -1,
          "ui: no such field: -1");
    mgf_ui_set(ui, "size", "200");
    mgf_ui_set(ui, "colour", "Red");
    mgf_ui_set(ui, "col", "#00FF00");
    mgf_ui_set(ui, "small", "1");
    mgf_ui_set(ui, "name", "Ratatouille");
    check(value_is(ui, "size", "50") && value_is(ui, "colour", "Red") && value_is(ui, "col", "00FF00") &&
          value_is(ui, "small", "1") && value_is(ui, "big", "0") && value_is(ui, "name", "Ratatoui"),
          "ui: set: kept in range, an item by its text, #rrggbb, one radio on, maxLength");
    mgf_ui_set(ui, "col", "nothex");
    check(value_is(ui, "col", "00FF00"), "ui: a bad colour is ignored");

    static const MgfUiHandler handlers[] = {
        { "on_go_clicked", on_ui_go }, { "on_size_valueChanged", on_ui_size },
        { "on_name_textChanged", on_ui_name }, { "on_gone_clicked", on_ui_go },
        { "doIt", on_ui_slot }, { "notahandler", on_ui_go }, { NULL, NULL } };
    mgf_ui_set(ui, "name", "Rat");                      /* room to type again */
    check(mgf_ui_connect(ui, handlers, NULL) == 4, "ui: handlers connected by name (and a Designer slot)");
    ui_go = ui_size = ui_name = ui_slot = 0;
    click(win, mgf_ui_widget(ui, "go"));
    click(win, mgf_ui_widget(ui, "other"));
    mgf_set_focus(name);
    type(win, "x");
    mgf_ui_set(ui, "size", "7");
    check(ui_go == 1 && ui_slot == 1 && ui_name == 1 && ui_size == 1, "ui: the handlers are called");

    MgfWidget *pick = mgf_ui_widget(ui, "pick"), *info = mgf_ui_widget(ui, "info");
    check(strcmp(mgf_text(info), "one: 1 KB") == 0, "ui: a live label shows its list's item");
    mgf_set_focus(mgf_ui_widget(ui, "search"));
    type(win, "t");
    check(mgf_list_count(pick) == 2 && value_is(ui, "pick", "two") && strcmp(mgf_text(info), "two: 2 KB") == 0,
          "ui: a search box filters its list; the label follows");
    key(win, 0x50, 1, 0);                               /* Down, in the search box */
    check(value_is(ui, "pick", "three") && strcmp(mgf_text(info), "three: 3 KB") == 0,
          "ui: Down in the search box moves in the list");
    type(win, "w");
    check(mgf_list_count(pick) == 1 && value_is(ui, "pick", "two"), "ui: the current item goes: the first shown");
    type(win, "q");
    check(mgf_list_count(pick) == 0 && value_is(ui, "pick", ""), "ui: nothing matches: no value");

    MgfWidget *pal = mgf_ui_widget(ui, "pal");
    mgf_layout(win);
    MgfRect pr = mgf_window_rect(pal);
    mgf_feed_mouse(win, 1, pr.x + 6, pr.y + 6, 1, 0);
    mgf_feed_mouse(win, 2, pr.x + 6, pr.y + 6, 0, 0);
    check(value_is(ui, "col", "000000"), "ui: a palette sets its colour field");
    check(mgf_repaint(win) == 1, "ui: the form paints");
    char all[2048];
    check(mgf_ui_values(ui, all, sizeof all) > 0 && strstr(all, "notes=a\\nb\n") && strstr(all, "size=7\n") &&
          strstr(all, "go=0\n") && !strstr(all, "pal="), "ui: all values as lines; many lines written with \\n");

    /* A values file: loaded over the defaults, saved keeping other lines. */
    const char *vf = "/tmp/mgftest.values";
    FILE *fp = fopen(vf, "w");
    if (fp) { fputs("theme=retro\nsize=12\nnotes=x\\\\y\\nz\ncol=0xabcdef\n", fp); fclose(fp); }
    check(mgf_ui_load_values(ui, vf) == 0 && value_is(ui, "size", "12") && value_is(ui, "notes", "x\\y\nz") &&
          value_is(ui, "col", "abcdef"), "ui: a values file loads (\\n, \\\\, 0x colours)");
    mgf_ui_set(ui, "size", "13");
    check(mgf_ui_save_values(ui, vf) == 0, "ui: the values file saves");
    char back[2048] = "";
    fp = fopen(vf, "r");
    if (fp) { back[fread(back, 1, sizeof back - 1, fp)] = '\0'; fclose(fp); }
    check(strncmp(back, "theme=retro\nsize=13\nnotes=x\\\\y\\nz\ncol=abcdef\n", 45) == 0 &&
          strstr(back, "name=") && !strstr(back, "go=") && !strstr(back, "prog="),
          "ui: saving keeps other lines and their order, adds the rest, not buttons");
    remove(vf);
    mgf_close(win);                                     /* the MgfUi goes with it */

    /* A dialog of a form. */
    win = mgf_window_offscreen(300, 200);
    ui_dlg = mgf_ui_dialog(win, form_ui, MGF_UI_BUTTONS_END, &ui_dlg_form);
    check(ui_dlg && ui_dlg_form && strcmp(mgf_text(ui_dlg), "Test form") == 0 &&
          mgf_find(ui_dlg, "ok") && mgf_find(ui_dlg, "cancel"), "ui dialog: titled, with OK and Cancel");
    if (ui_dlg) {
        int dw, dh;
        mgf_window_pixels(ui_dlg, &dw, &dh);
        int fw, fh;
        mgf_size_hint(mgf_ui_root(ui_dlg_form), &fw, &fh);
        check(dw >= fw && dh > fh, "ui dialog: sized to the form");
        ui_script = 1;
        mgf_timer(20, 0, ui_dialog_script, NULL);
        check(mgf_dialog_run(ui_dlg) == 1 && value_is(ui_dlg_form, "go", "0"), "ui dialog: Enter is OK");
        ui_script = 2;
        mgf_timer(20, 0, ui_dialog_script, NULL);
        check(mgf_dialog_run(ui_dlg) == 1 && value_is(ui_dlg_form, "go", "1") &&
              value_is(ui_dlg_form, "other", "0"), "ui dialog: a push button ends it and reads 1");
        mgf_close(ui_dlg);
    }
    mgf_close(win);
}

/* W2: sharing out space, layouts, the basic controls. */
/* W8: context menus (a right click, the Menu key, Shift+F10), a list's row
   at a point, a splitter with one pane shown, drawing with libgfx. */
static int contexts, ctx_x, ctx_y;
static MgfWidget *context_w;
static void on_context(MgfWidget *w, void *d)
{
    (void)d;
    contexts++;
    context_w = w;
    mgf_context_pos(w, &ctx_x, &ctx_y);
}

static void gfx_paint(MgfWidget *w, MgfPainter *p)
{
    (void)w;
    struct gfx_window sw;
    int dx, dy;
    struct gfx_window *g = mgf_paint_gfx_begin(p, &sw, &dx, &dy);
    if (!g) return;
    gfx_fill(g, dx + 2, dy + 3, 4, 4, 0xFF0000);
    mgf_paint_gfx_end(p);
}

static void gfx_hint(MgfWidget *w, int *width, int *height)
{
    (void)w;
    *width = 20;
    *height = 20;
}

static const MgfClass gfx_class = { "gfxpaint", 0, NULL, NULL, gfx_paint, NULL, gfx_hint, NULL,
                                    NULL };

/* ---- The stream control (and libgfx's gfx_scale under it) --------------- */

static void test_stream(void)
{
    MgfWidget *win = mgf_window_offscreen(80, 60);
    MgfWidget *s = mgf_stream(win);
    mgf_set_geometry(s, 0, 0, 80, 60);
    /* 4x2, 5 pixels a row (the fifth is not the picture's): red, green,
       blue, white over the same, darker; the top byte is rubbish. */
    uint32_t px[10] = { 0xFFFF0000, 0xFF00FF00, 0xFF0000FF, 0xFFFFFFFF, 0xFF123456,
                        0xFF800000, 0xFF008000, 0xFF000080, 0xFF808080, 0xFF123456 };
    mgf_stream_set_border(s, 0x010203);
    check(mgf_stream_set_pixels(s, px, 4, 2, 5) == 0 && mgf_stream_set_pixels(s, px, 4, 2, 3) == -1 &&
          mgf_stream_set_pixels(win, px, 4, 2, 5) == -1, "stream: takes pixels, refuses bad sizes");
    int w, h, x, y;
    mgf_size_hint(s, &w, &h);
    check(w == 4 && h == 2, "stream: it would like the picture's size");

    mgf_stream_set_scale(s, MGF_SCALE_NONE);
    mgf_repaint(win);
    check(pixel(win, 38, 29) == 0xFF0000 && pixel(win, 41, 30) == 0x808080 &&
          pixel(win, 37, 29) == 0x010203 && pixel(win, 42, 29) == 0x010203 &&
          pixel(win, 40, 28) == 0x010203, "stream, no scaling: its own size, in the middle");

    mgf_stream_set_scale(s, MGF_SCALE_KEEP | MGF_SCALE_SHARP);
    mgf_repaint(win);
    check(pixel(win, 0, 10) == 0xFF0000 && pixel(win, 19, 29) == 0xFF0000 &&
          pixel(win, 20, 29) == 0x00FF00 && pixel(win, 79, 49) == 0x808080 &&
          pixel(win, 0, 9) == 0x010203 && pixel(win, 79, 50) == 0x010203,
          "stream, proportions kept: 80x40 in 80x60, bars above and below");
    check(mgf_stream_at(s, 21, 30, &x, &y) && x == 1 && y == 1 && !mgf_stream_at(s, 21, 9, &x, &y),
          "stream: which of its pixels is at a point; none on the bars");

    mgf_stream_set_scale(s, MGF_SCALE_FILL | MGF_SCALE_SHARP);
    mgf_repaint(win);
    check(pixel(win, 0, 0) == 0xFF0000 && pixel(win, 79, 29) == 0xFFFFFF &&
          pixel(win, 79, 30) == 0x808080 && pixel(win, 0, 59) == 0x800000, "stream, filling: all of it");

    mgf_stream_set_scale(s, MGF_SCALE_FILL);
    mgf_repaint(win);
    uint32_t mid = pixel(win, 20, 0);           /* half way from red to green */
    int r = mid >> 16 & 255, g = mid >> 8 & 255;
    check(pixel(win, 0, 0) == 0xFF0000 && pixel(win, 79, 59) == 0x808080 && r > 110 && r < 145 &&
          g > 110 && g < 145 && (mid & 255) == 0 && !(mid >> 24),
          "stream, smooth: colours in between, the corners exact");

    px[0] = 0x00FFFF00;
    mgf_repaint(win);
    check(pixel(win, 0, 0) == 0xFF0000, "stream: a frame being drawn is not seen");
    mgf_stream_show(s);
    mgf_repaint(win);
    check(pixel(win, 0, 0) == 0xFFFF00, "stream: until it is shown");

    /* Painting a part gives the same as painting it whole. */
    static uint32_t whole[80 * 60];
    memcpy(whole, mgf_window_pixels(win, &w, &h), sizeof whole);
    mgf_update_rect(s, 33, 17, 9, 11);
    mgf_repaint(win);
    check(memcmp(whole, mgf_window_pixels(win, &w, &h), sizeof whole) == 0,
          "stream: a part painted alone matches the rest");

    /* Bigger than the control, and every size: nothing outside is touched. */
    static uint32_t big[300 * 200];
    for (int i = 0; i < 300 * 200; i++) big[i] = 0x445566;
    mgf_set_geometry(s, 10, 10, 50, 40);
    mgf_stream_set_pixels(s, big, 300, 200, 0);
    int ok = 1;
    for (int mode = 0; mode < 3; mode++)
        for (int sharp = 0; sharp < 2; sharp++) {
            mgf_stream_set_scale(s, mode | (sharp ? MGF_SCALE_SHARP : 0));
            mgf_repaint(win);
            ok &= pixel(win, 35, 30) == 0x445566 && pixel(win, 9, 30) == mgf_color(MGF_COLOR_BG) &&
                  pixel(win, 60, 30) == mgf_color(MGF_COLOR_BG) && pixel(win, 35, 50) == mgf_color(MGF_COLOR_BG);
        }
    check(ok, "stream: a bigger picture is cut off or made smaller, in all three ways");
    mgf_stream_set_pixels(s, NULL, 0, 0, 0);
    mgf_repaint(win);
    check(pixel(win, 35, 30) == 0x010203, "stream: with no picture, the border's colour");
    mgf_close(win);

    /* How long a full-screen frame takes: Doom's picture on 1920x1080. */
    struct gfx_window gw;
    memset(&gw, 0, sizeof gw);
    gw.width = 1728; gw.height = 1080;
    gw.pixels = malloc((size_t)gw.width * gw.height * 4);
    uint32_t *src = calloc(640 * 400, 4);
    if (gw.pixels && src) {
        for (int smooth = 0; smooth < 2; smooth++) {
            struct timespec a, b;
            clock_gettime(CLOCK_MONOTONIC, &a);
            for (int i = 0; i < 20; i++)
                gfx_scale(&gw, NULL, 0, 0, gw.width, gw.height, src, 640, 400, 640, smooth);
            clock_gettime(CLOCK_MONOTONIC, &b);
            printf("mgftest: 640x400 to 1728x1080, %s: %ld us a frame\n", smooth ? "smooth" : "sharp",
                   ((b.tv_sec - a.tv_sec) * 1000000L + (b.tv_nsec - a.tv_nsec) / 1000) / 20);
        }
    }
    free(gw.pixels);
    free(src);
}

/* ---- Destroying things while they are in use ----------------------------- */

static MgfWidget *victim, *victim2;
static int ends, listened;
static MgfTreeItem *tree_victim;
static void destroy_both(MgfWidget *w, void *d) { (void)w; (void)d; mgf_destroy(victim); mgf_destroy(victim2); }
static void count_int(MgfWidget *w, void *d) { (void)w; ++*(int *)d; }
static void on_end(MgfWidget *w, void *d) { (void)w; (void)d; ends++; }
static void listen_count(MgfWidget *w, void *d) { (void)w; (void)d; listened++; }
static void take_away(MgfWidget *w, void *d)
{
    listened++;
    mgf_off(w, MGF_CLICKED, take_away, d);
    mgf_off(w, MGF_CLICKED, listen_count, NULL);
}
static int seen_first, seen_find, seen_second;
static void destroy_and_look(MgfWidget *w, void *d)
{
    (void)w;
    MgfWidget *box = d;
    mgf_destroy(mgf_find(box, "one"));
    seen_find = mgf_find(box, "one") != NULL;
    seen_first = mgf_first_child(box) && strcmp(mgf_name(mgf_first_child(box)), "one") == 0;
    seen_second = mgf_first_child(box) && strcmp(mgf_name(mgf_first_child(box)), "two") == 0;
}
static void close_dialog(MgfWidget *w, void *d) { (void)w; mgf_close(d); }
static void done_and_close(MgfWidget *w, void *d) { (void)w; mgf_dialog_done(d, 7); mgf_close(d); }
static int dialog_result = -5;
static MgfWidget *in_dialog;
static void press_in_dialog(void *d) { (void)d; click(mgf_window_of(in_dialog), in_dialog); }
static void run_closed_dialog(MgfWidget *w, void *d)
{
    MgfWidget *dlg = mgf_dialog(w, "D", 100, 60);
    in_dialog = mgf_button(mgf_vbox(dlg), "Close");
    mgf_on(in_dialog, MGF_CLICKED, d ? done_and_close : close_dialog, dlg);
    mgf_timer(1, 0, press_in_dialog, NULL);
    dialog_result = mgf_dialog_run(dlg);
}
static void remove_item(MgfWidget *w, void *d) { (void)d; if (tree_victim) mgf_tree_remove(w, tree_victim); tree_victim = NULL; }
static void clear_tree(MgfWidget *w, void *d) { (void)d; if (mgf_tree_current(w)) mgf_tree_clear(w); }

/* The last column of w's rectangle that is not the background. */
static int inked(MgfWidget *win, MgfRect r, int from)
{
    int pw, ph, n = 0;
    const uint32_t *px = mgf_window_pixels(win, &pw, &ph);
    for (int y = r.y + 4; y < r.y + 4 + mgf_text_height(); y++)
        for (int x = r.x + from; x < r.x + r.w - 6; x++)
            if (px[y * pw + x] != px[(r.y + r.h - 6) * pw + r.x + r.w - 6]) n++;
    return n;
}

static void test_ends(void)
{
    MgfWidget *win = mgf_window_offscreen(300, 240);
    MgfWidget *col = mgf_vbox(win);
    MgfWidget *go = mgf_button(col, "Go");
    victim2 = mgf_vbox(col);
    victim = mgf_label(victim2, "child");
    mgf_on(victim, MGF_DESTROYED, on_end, NULL);
    mgf_on(victim2, MGF_DESTROYED, on_end, NULL);
    mgf_on(go, MGF_CLICKED, destroy_both, NULL);
    click(win, go);
    check(ends == 2, "a child and its parent destroyed in one event: each ends once");

    MgfWidget *b = mgf_button(col, "Listeners");
    mgf_on(b, MGF_CLICKED, take_away, NULL);
    mgf_on(b, MGF_CLICKED, listen_count, NULL);
    mgf_emit(b, MGF_CLICKED);
    check(listened == 1, "mgf_off in a listener: that and the next one are gone at once");
    mgf_emit(b, MGF_CLICKED);
    check(listened == 1, "and stay gone");

    MgfWidget *box = mgf_vbox(col), *l = mgf_button(col, "Look");
    mgf_set_name(mgf_label(box, "1"), "one");
    mgf_set_name(mgf_label(box, "2"), "two");
    mgf_on(l, MGF_CLICKED, destroy_and_look, box);
    click(win, l);
    check(!seen_find && !seen_first && seen_second, "a destroyed widget is not found in the same event");
    mgf_close(win);

    /* A signal the program causes outside an event. */
    win = mgf_window_offscreen(100, 60);
    b = mgf_button(mgf_vbox(win), "Me");
    mgf_on(b, MGF_CLICKED, destroy_me, NULL);
    mgf_on(b, MGF_CLICKED, listen_count, NULL);
    mgf_emit(b, MGF_CLICKED);
    check(listened == 2, "a widget destroyed in its own signal: the other listeners still run");
    mgf_close(win);

    /* A running dialog closed in a handler ends its loop. */
    win = mgf_window_offscreen(200, 100);
    b = mgf_button(mgf_vbox(win), "Dialog");
    mgf_on(b, MGF_CLICKED, run_closed_dialog, NULL);
    click(win, b);
    check(dialog_result == 0, "mgf_close of a running dialog in a handler: as Cancel");
    mgf_close(win);
    win = mgf_window_offscreen(200, 100);
    b = mgf_button(mgf_vbox(win), "Dialog");
    mgf_on(b, MGF_CLICKED, run_closed_dialog, &dialog_result);
    click(win, b);
    check(dialog_result == 7, "mgf_dialog_done and mgf_close: the result stays");
    mgf_close(win);

    /* A tab's page and a scroll area's content. */
    win = mgf_window_offscreen(300, 200);
    MgfWidget *tabs = mgf_tabs(mgf_vbox(win));
    mgf_set_stretch(tabs, 1);
    mgf_tabs_add(tabs, "A");
    MgfWidget *pb = mgf_tabs_add(tabs, "B"), *pc = mgf_tabs_add(tabs, "C");
    mgf_tabs_set_current(tabs, 1);
    mgf_layout(win);
    mgf_destroy(pb);
    check(mgf_tabs_current(tabs) == 1 && mgf_visible(pc), "a tab's page destroyed: the next one shows");
    mgf_destroy(pc);
    mgf_layout(win);
    check(mgf_tabs_current(tabs) == 0 && mgf_repaint(win) == 1, "the last one destroyed: the one before");
    mgf_close(win);
    win = mgf_window_offscreen(200, 100);
    MgfWidget *area = mgf_scrollarea(mgf_vbox(win));
    mgf_set_stretch(area, 1);
    MgfWidget *content = mgf_vbox(win);
    mgf_scrollarea_set_widget(area, content);
    mgf_layout(win);
    mgf_destroy(content);
    mgf_layout(win);
    mgf_repaint(win);
    MgfWidget *again = mgf_vbox(win);
    mgf_scrollarea_set_widget(area, again);
    mgf_layout(win);
    check(mgf_geometry(again).w > 0, "a scroll area's content destroyed, and another put in");
    mgf_close(win);

    /* Tree items removed in the tree's own signals. */
    win = mgf_window_offscreen(200, 200);
    MgfWidget *tree = mgf_tree(mgf_vbox(win));
    mgf_set_stretch(tree, 1);
    tree_victim = mgf_tree_add(tree, NULL, "lazy");
    mgf_tree_set_expandable(tree_victim, 1);
    MgfTreeItem *stays = mgf_tree_add(tree, NULL, "stays");
    mgf_on(tree, MGF_EXPANDING, remove_item, NULL);
    mgf_layout(win);
    mgf_tree_expand(tree, tree_victim, 1);
    check(mgf_tree_first_child(tree, NULL) == stays, "a tree item removed while it opens");
    tree_victim = mgf_tree_add(tree, stays, "child");
    mgf_on(tree, MGF_CHANGED, clear_tree, NULL);
    MgfRect tr = mgf_window_rect(tree);
    for (int i = 0; i < 2; i++) {
        mgf_feed_mouse(win, 1, tr.x + 60, tr.y + 6, 1, 0);
        mgf_feed_mouse(win, 2, tr.x + 60, tr.y + 6, 0, 0);
    }
    check(mgf_tree_first_child(tree, NULL) == NULL, "the tree cleared when an item is chosen");
    mgf_close(win);

    /* Keys: the layout's letter, not also the US key's. */
    win = mgf_window_offscreen(100, 60);
    int zs = 0, ys = 0;
    mgf_shortcut(win, "Ctrl+Y", count_int, &ys);
    mgf_shortcut(win, "Ctrl+Z", count_int, &zs);
    mgf_feed_key(win, 0x15, 0, 1, MGF_MOD_CTRL, "\x1a");    /* the US Y key is Z on a German one */
    check(zs == 1 && ys == 0, "Ctrl+Z on a QWERTZ keyboard");
    mgf_feed_key(win, 0x2C, 0, 1, MGF_MOD_CTRL, "\x19");
    check(zs == 1 && ys == 1, "Ctrl+Y on a QWERTZ keyboard");
    mgf_feed_key(win, 0x15, 0, 1, MGF_MOD_CTRL, "");
    check(zs == 1 && ys == 2, "a key without text: the US letter");
    mgf_close(win);

    /* Labels: a late & with Alt held, and bytes that are no UTF-8. */
    char junk[1600];
    memset(junk, 'x', sizeof junk);
    memcpy(junk + 700, "&y", 2);
    junk[sizeof junk - 1] = '\0';
    win = mgf_window_offscreen(200, 200);
    MgfWidget *row = mgf_vbox(win);
    mgf_label(row, junk);
    memset(junk, 0x80, sizeof junk - 1);
    junk[0] = 'a';
    MgfWidget *wl = mgf_label(row, junk);
    mgf_label_set_wrap(wl, 3);
    mgf_layout(win);
    mgf_feed_key(win, 0x38, 0, 1, MGF_MOD_ALT, "");
    check(mgf_repaint(win) == 1, "labels: a late &, and bytes that are no text");
    mgf_close(win);

    /* A line longer than 511 bytes is drawn to its end. */
    static char longline[3001];
    memset(longline, 'm', 3000);
    win = mgf_window_offscreen(300, 80);
    MgfWidget *te = mgf_textedit(mgf_vbox(win), longline);
    mgf_set_stretch(te, 1);
    mgf_layout(win);
    mgf_set_focus(te);
    key(win, 0x4F, 1, 0);               /* End */
    mgf_repaint(win);
    check(inked(win, mgf_window_rect(te), 8) > 200, "text edit: the end of a line of 3000 letters shows");
    mgf_close(win);
}

static void test_combo_bar(void)
{
    MgfWidget *win = mgf_window_offscreen(300, 400);
    MgfWidget *combo = mgf_combobox(mgf_vbox(win));
    for (int i = 0; i < 40; i++) mgf_combo_add(combo, "item");
    mgf_combo_set_current(combo, 0);
    mgf_layout(win);
    click(win, combo);
    check(mgf_combo_is_open(combo), "combo: open");
    MgfWidget *pop = mgf_popup_top();
    MgfRect r = mgf_geometry(pop);
    int x = r.w - 6;
    mgf_repaint(pop);
    mgf_feed_mouse(pop, 1, x, r.h - 8, 1, 0);           /* its scroll bar: a page down */
    mgf_feed_mouse(pop, 0, x - 40, r.h - 8, 1, 0);      /* slipping off it */
    mgf_feed_mouse(pop, 2, x - 40, r.h - 8, 0, 0);
    check(mgf_combo_is_open(combo) && mgf_combo_current(combo) == 0,
          "combo: its scroll bar neither chooses nor closes");
    mgf_feed_mouse(pop, 1, 10, 8, 1, 0);
    mgf_feed_mouse(pop, 2, 10, 8, 0, 0);
    check(!mgf_combo_is_open(combo) && mgf_combo_current(combo) > 5, "combo: then a row further down");
    mgf_close(win);
}

static MgfWidget *under;
static void dialog_release(void *d)
{
    (void)d;
    mgf_feed_mouse(under, 2, 5, 5, 0, 0);       /* the release comes to the window below */
    mgf_dialog_done(in_dialog, 1);
}
static void run_from_press(MgfWidget *w, void *d)
{
    (void)w; (void)d;
    in_dialog = mgf_dialog(under, "D", 100, 60);
    mgf_timer(1, 0, dialog_release, NULL);
    mgf_dialog_run(in_dialog);
    mgf_close(in_dialog);
}

/* A double click opens a dialog: the next click is not lost. */
static void test_modal_release(void)
{
    under = mgf_window_offscreen(200, 200);
    MgfWidget *col = mgf_vbox(under), *list = mgf_listbox(col), *b = mgf_button(col, "Next");
    mgf_set_stretch(list, 1);
    mgf_list_add(list, "row");
    mgf_on(list, MGF_ACTIVATED, run_from_press, NULL);
    mgf_on(b, MGF_CLICKED, listen_count, NULL);
    mgf_layout(under);
    MgfRect r = mgf_window_rect(list);
    mgf_feed_mouse(under, 1, r.x + 10, r.y + 6, 1, 0);
    mgf_feed_mouse(under, 2, r.x + 10, r.y + 6, 0, 0);
    mgf_feed_mouse(under, 1, r.x + 10, r.y + 6, 1, 0);
    int before = listened;
    click(under, b);
    check(listened == before + 1, "the first click after a dialog opened by a double click");
    mgf_close(under);
}

static void test_w8(void)
{
    MgfWidget *win = mgf_window_offscreen(300, 240);
    MgfWidget *col = mgf_vbox(win);
    MgfWidget *list = mgf_listbox(col);
    mgf_set_stretch(list, 1);
    const char *names[] = { "ant", "bee", "cat", "dog", "eel" };
    for (int i = 0; i < 5; i++) mgf_list_add(list, names[i]);
    MgfWidget *btn = mgf_button(col, "Button");
    mgf_on(col, MGF_CONTEXT, on_context, NULL);
    mgf_on(list, MGF_CONTEXT, on_context, NULL);
    mgf_layout(win);
    MgfRect r = mgf_window_rect(list);
    int y2 = -1;
    for (int y = 0; y < r.h && y2 < 0; y++)
        if (mgf_list_row_at(list, 10, y) == 2) y2 = y;
    check(y2 > 0 && mgf_list_row_at(list, 10, r.h - 3) == -1 && mgf_list_row_at(btn, 1, 1) == -1,
          "mgf_list_row_at: a row, below the rows, not a list");

    mgf_feed_mouse(win, 1, r.x + 10, r.y + y2 + 2, 2, 0);      /* a right click on row 2 */
    mgf_feed_mouse(win, 2, r.x + 10, r.y + y2 + 2, 0, 0);
    check(contexts == 1 && context_w == list && mgf_list_current(list) == 2,
          "MGF_CONTEXT: a right click on a row, which becomes current");
    check(ctx_x == 10 && ctx_y == y2 + 2 && mgf_list_row_at(list, ctx_x, ctx_y) == 2,
          "mgf_context_pos: where it was asked for, in the list");
    mgf_feed_mouse(win, 1, r.x + 10, r.y + r.h - 3, 2, 0);     /* below the rows */
    mgf_feed_mouse(win, 2, r.x + 10, r.y + r.h - 3, 0, 0);
    check(contexts == 2 && mgf_list_current(list) == 2 &&
          mgf_list_row_at(list, ctx_x, ctx_y) == -1, "MGF_CONTEXT: below the rows, none current changes");
    MgfRect b = mgf_window_rect(btn);
    mgf_feed_mouse(win, 1, b.x + 5, b.y + 5, 2, 0);             /* the button does not listen */
    mgf_feed_mouse(win, 2, b.x + 5, b.y + 5, 0, 0);
    check(contexts == 3 && context_w == col, "MGF_CONTEXT: to the nearest parent that listens");

    mgf_set_focus(list);
    mgf_list_set_current(list, 0);
    key(win, 0x5D, 1, 0);                                       /* the Menu key */
    check(contexts == 4 && context_w == list && mgf_list_row_at(list, ctx_x, ctx_y) == 0,
          "MGF_CONTEXT: the Menu key, at the current row");
    mgf_list_set_current(list, 3);
    key(win, 0x44, 0, MGF_MOD_SHIFT);                           /* Shift+F10 */
    check(contexts == 5 && mgf_list_row_at(list, ctx_x, ctx_y) == 3, "MGF_CONTEXT: Shift+F10");
    mgf_set_focus(btn);
    key(win, 0x5D, 1, 0);
    check(contexts == 6 && context_w == col, "MGF_CONTEXT: a key on a widget that does not listen");
    mgf_close(win);

    /* A splitter with one pane shown: that pane takes it all. */
    win = mgf_window_offscreen(400, 200);
    MgfWidget *sp = mgf_splitter(mgf_vbox(win), 0);
    MgfWidget *a = mgf_listbox(sp), *bb = mgf_listbox(sp);
    mgf_set_stretch(sp, 1);
    mgf_layout(win);
    mgf_set_visible(a, 0);
    mgf_layout(win);
    check(mgf_geometry(bb).x == 0 && mgf_geometry(bb).w == mgf_geometry(sp).w,
          "splitter: the second pane alone fills it");
    mgf_set_visible(a, 1);
    mgf_set_visible(bb, 0);
    mgf_layout(win);
    check(mgf_geometry(a).x == 0 && mgf_geometry(a).w == mgf_geometry(sp).w,
          "splitter: the first pane alone fills it");
    mgf_set_visible(bb, 1);
    mgf_layout(win);
    check(mgf_geometry(a).w < mgf_geometry(sp).w && mgf_geometry(bb).x > 0,
          "splitter: both again, side by side");
    check(mgf_repaint(win) == 1, "splitter: it paints");
    mgf_close(win);

    /* A class drawing with libgfx (mgf_paint_gfx_begin). */
    win = mgf_window_offscreen(60, 40);
    MgfWidget *row = mgf_hbox(win);
    mgf_set_margins(row, 0);
    MgfWidget *g = mgf_widget_new(row, &gfx_class);
    mgf_set_stretch(g, 0);
    mgf_layout(win);
    mgf_repaint(win);
    int pw, ph;
    const uint32_t *px = mgf_window_pixels(win, &pw, &ph);
    MgfRect gr = mgf_window_rect(g);
    uint32_t in = px[(gr.y + 4) * pw + gr.x + 3] & 0xFFFFFF;
    uint32_t out = px[(gr.y + 1) * pw + gr.x + 1] & 0xFFFFFF;
    check(in == 0xFF0000 && out != 0xFF0000, "mgf_paint_gfx_begin: libgfx draws at the widget's place");
    mgf_close(win);
}

static void test_layouts(void)
{
    { int p[] = {50, 30, 20}, st[] = {0, 1, 1}, wp[] = {0, 55, 110}, ws[] = {50, 50, 40};
      dist("distribute: the extra shared by stretch (1:1)", 3, p, st, 5, 150, wp, ws); }
    { int p[] = {10, 10, 10}, st[] = {1, 2, 0}, wp[] = {0, 13, 30}, ws[] = {13, 17, 10};
      dist("distribute: 1:2, the pixel left over to the last stretching item", 3, p, st, 0, 40, wp, ws); }
    { int p[] = {20, 20}, st[] = {0, 0}, wp[] = {0, 24}, ws[] = {20, 20};
      dist("distribute: nothing stretches, the rest stays empty", 2, p, st, 4, 100, wp, ws); }
    { int p[] = {10, 20}, st[] = {1, 1}, wp[] = {0, 12}, ws[] = {10, 20};
      dist("distribute: an exact fit", 2, p, st, 2, 32, wp, ws); }
    { int p[] = {50, 30, 20}, st[] = {0, 1, 1}, wp[] = {0, 30, 50}, ws[] = {25, 15, 10};
      dist("distribute: too little room, shrunk in proportion", 3, p, st, 5, 60, wp, ws); }
    { int p[] = {10, 10, 10}, st[] = {0, 0, 0}, wp[] = {0, 6, 12}, ws[] = {6, 6, 8};
      dist("distribute: shrinking, the pixels left over to the last item", 3, p, st, 0, 20, wp, ws); }
    { int p[] = {10, 10, 10}, st[] = {1, 1, 1}, wp[] = {0, 10, 20}, ws[] = {0, 0, 0};
      dist("distribute: not even room for the spacing, all 0", 3, p, st, 10, 15, wp, ws); }
    { int pos[1], size[1];
      mgf_distribute(0, NULL, NULL, 5, 100, pos, size);
      check(1, "distribute: no items"); }

    MgfWidget *win = mgf_window_offscreen(300, 220);
    MgfWidget *col = mgf_vbox(win);
    MgfWidget *title = mgf_label(col, "Settings");
    MgfWidget *form = mgf_form(col);
    MgfWidget *cb = mgf_checkbox(form, "On", 0);
    MgfWidget *flabel = mgf_form_row(form, "&Enabled:", cb);
    MgfWidget *grp = mgf_groupbox(col, "Size");
    MgfWidget *r1 = mgf_radio(grp, "Small");
    MgfWidget *r2 = mgf_radio(grp, "Large");
    MgfWidget *sep = mgf_separator(col);
    MgfWidget *row = mgf_hbox(col);
    mgf_spacer(row);
    MgfWidget *ok = mgf_button(row, "&OK");
    MgfWidget *cancel = mgf_button(row, "Cancel");
    mgf_button_set_default(ok, 1);
    mgf_set_stretch(grp, 1);
    mgf_layout(win);

    MgfRect c = mgf_geometry(col);
    check(c.x == 0 && c.y == 0 && c.w == 300 && c.h == 220, "a vbox made in a window fills it");
    MgfRect t = mgf_geometry(title);
    int tw, th;
    mgf_size_hint(title, &tw, &th);
    check(t.x == 8 && t.y == 8 && t.w == 284 && t.h == th, "its first child: inside the margins, full width");
    MgfRect f = mgf_geometry(form);
    check(f.y == t.y + t.h + 6, "the next one 6 pixels below");
    MgfRect rw = mgf_geometry(row);
    check(rw.y + rw.h == 220 - 8, "the group box stretches: the buttons' row ends at the bottom margin");
    MgfRect okr = mgf_geometry(ok), car = mgf_geometry(cancel);
    check(car.x + car.w == rw.w && okr.x + okr.w + 6 == car.x,
          "the spacer pushes OK and Cancel to the right end of their row");
    int bw, bh;
    mgf_size_hint(ok, &bw, &bh);
    check(okr.w == bw && bw >= 5 * mgf_text_height(), "a button at its preferred width");
    MgfRect fl = mgf_geometry(flabel), cbr = mgf_geometry(cb);
    int lw;
    mgf_size_hint(flabel, &lw, NULL);
    check(fl.x == 0 && fl.w == lw && cbr.x == lw + 6 && cbr.x + cbr.w == f.w,
          "a form: the labels' column as wide as its label, the fields' column takes the rest");
    int sw, sh;
    mgf_size_hint(sep, &sw, &sh);
    check(sh > 0 && mgf_geometry(sep).w == 284, "a separator: a line across the vbox");
    MgfRect g = mgf_geometry(grp), r1r = mgf_geometry(r1);
    check(r1r.x == 8 && r1r.y > mgf_text_height() && r1r.w == g.w - 16, "a group box lays its children out inside its frame");

    check(mgf_repaint(win) == 1, "the dialog paints");

    /* The controls. */
    mgf_on(cb, MGF_CHANGED, on_changed, NULL);
    click(win, cb);
    check(mgf_checked(cb) && changed == 1 && mgf_focus(win) == cb, "a click ticks the check box (MGF_CHANGED), focusing it");
    mgf_feed_key(win, 0x39, 0, 1, 0, " ");
    check(!mgf_checked(cb) && changed == 2, "Space clears it again");
    check(mgf_checked(r1) && !mgf_checked(r2), "the first radio button starts on");
    click(win, r2);
    check(mgf_checked(r2) && !mgf_checked(r1), "clicking another turns the first off");
    clicked = 0;
    mgf_on(ok, MGF_CLICKED, on_click, NULL);
    click(win, ok);
    mgf_feed_key(win, 0x1C, 0, 1, 0, "");
    check(clicked == 2, "a button: clicked, then Enter while it has the focus");
    mgf_set_enabled(ok, 0);
    click(win, ok);
    check(clicked == 2, "a disabled button does nothing");
    mgf_set_text(title, "A much longer title than before");
    mgf_layout(win);
    mgf_size_hint(title, &tw, NULL);
    check(tw > 200, "a label's size follows its text");
    mgf_set_visible(grp, 0);
    mgf_layout(win);
    MgfRect sr = mgf_geometry(sep);
    check(sr.y == f.y + f.h + 6 && mgf_geometry(row).y == sr.y + sr.h + 6,
          "a hidden child takes no room");
    mgf_close(win);
}

int main(int argc, char **argv)
{
    mgf_init(argc, argv);
    MgfWidget *win = mgf_window_offscreen(200, 120);
    check(win != NULL, "an offscreen window");
    if (!win) return 1;
    uint32_t bg = mgf_color(MGF_COLOR_BG);

    MgfWidget *A = box(win, "A", 10, 10, 100, 60, 0x0000FF);
    MgfWidget *B = box(A, "B", 20, 10, 40, 30, 0x00FF00);
    MgfWidget *C = box(A, "C", 40, 20, 40, 30, 0xFF0000);
    MgfWidget *E = box(C, "E", 5, 5, 10, 10, 0xFFFF00);
    MgfWidget *F = box(A, "F", 90, 50, 50, 50, 0xFF00FF);
    MgfWidget *D = box(A, "D", 0, 0, 100, 60, 0x000000);
    MgfWidget *G = box(win, "G", 150, 5, 20, 20, bg);
    mgf_set_visible(D, 0);
    mgf_set_flags(E, MGF_FOCUSABLE, 1);
    B_(C)->clicks_inside = 1;
    B_(C)->eat_keys = 1;
    B_(G)->text = "WWWWWWWW";
    (void)F;

    /* The tree and its properties. */
    check(mgf_find(win, "E") == E && mgf_find(win, "nothing") == NULL, "mgf_find by name");
    check(mgf_parent(E) == C && mgf_window_of(E) == win && mgf_first_child(A) == B &&
          mgf_next_sibling(B) == C, "the tree: parent, window, children in order");
    MgfRect er = mgf_window_rect(E);
    check(er.x == 55 && er.y == 35 && er.w == 10 && er.h == 10, "mgf_window_rect adds up the parents");
    mgf_set_text(B, "hello");
    check(strcmp(mgf_text(B), "hello") == 0 && strcmp(mgf_text(A), "") == 0, "mgf_set_text / mgf_text");
    check(!mgf_visible(D) && mgf_visible(E), "mgf_visible");

    /* Hit testing (mgf_hit.c). */
    int lx = -1, ly = -1;
    check(mgf_widget_at(win, 0, 0, &lx, &ly) == win && lx == 0 && ly == 0,
          "hit: the window itself where nothing is (0,0)");
    check(mgf_widget_at(win, 15, 15, &lx, &ly) == A && lx == 5 && ly == 5,
          "hit: A, with the point in A's coordinates (5,5)");
    check(mgf_widget_at(win, 35, 25, &lx, &ly) == B && lx == 5 && ly == 5, "hit: B inside A");
    check(mgf_widget_at(win, 55, 45, &lx, &ly) == C && lx == 5 && ly == 15,
          "hit: C where it covers B (the later child wins)");
    check(mgf_widget_at(win, 57, 37, &lx, &ly) == E && lx == 2 && ly == 2, "hit: E, a grandchild");
    check(mgf_widget_at(win, 105, 65, &lx, &ly) == F && lx == 5 && ly == 5,
          "hit: F inside A, not the hidden D over it");
    check(mgf_widget_at(win, 130, 80, &lx, &ly) == win,
          "hit: the window where F reaches out of A (children stay inside their parent)");
    check(mgf_widget_at(win, 200, 10, NULL, NULL) == NULL && mgf_widget_at(win, -1, 10, NULL, NULL) == NULL,
          "hit: NULL outside the window");
    check(mgf_widget_at(B, 5, 5, NULL, NULL) == B && mgf_widget_at(B, 40, 5, NULL, NULL) == NULL,
          "hit: from a widget, in its coordinates; NULL lx, ly are fine");
    mgf_set_visible(A, 0);
    check(mgf_widget_at(win, 35, 25, NULL, NULL) == win && mgf_widget_at(A, 5, 5, NULL, NULL) == NULL,
          "hit: nothing inside a hidden widget");
    mgf_set_visible(A, 1);

    /* Painting. */
    check(mgf_repaint(win) == 1, "the first repaint paints");
    check(pixel(win, 2, 2) == bg && pixel(win, 15, 15) == 0x0000FF && pixel(win, 35, 25) == 0x00FF00,
          "painted: the window's background, A, B");
    check(pixel(win, 55, 45) == 0xFF0000 && pixel(win, 57, 37) == 0xFFFF00, "painted: C over B, E inside C");
    check(pixel(win, 105, 65) == 0xFF00FF && pixel(win, 130, 80) == bg,
          "painted: F only inside A; the hidden D not at all");
    int red_in = 0, red_out = 0;
    for (int y = 0; y < 40; y++)
        for (int x = 140; x < 200; x++) {
            int inside = x >= 150 && x < 170 && y >= 5 && y < 25;
            if (pixel(win, x, y) == 0xFF0000) { if (inside) red_in++; else red_out++; }
        }
    check(red_in > 0 && red_out == 0, "text is clipped to its widget");
    check(mgf_repaint(win) == 0, "nothing more to paint");
    mgf_update(B);
    check(mgf_repaint(win) == 1, "mgf_update: painted again");

    /* Signals. */
    mgf_on(B, MGF_SIGNAL_USER, note_a, NULL);
    mgf_on(B, MGF_SIGNAL_USER, note_b, NULL);
    mgf_emit(B, MGF_SIGNAL_USER);
    check(strcmp(order, "ab") == 0, "listeners are called in the order connected");
    mgf_off(B, MGF_SIGNAL_USER, note_a, NULL);
    order[0] = '\0';
    mgf_emit(B, MGF_SIGNAL_USER);
    check(strcmp(order, "b") == 0, "mgf_off");
    check(mgf_emit(B, MGF_CHANGED) == 0, "a signal no one cancels");
    mgf_on(B, MGF_CLOSE, veto, NULL);
    check(mgf_emit(B, MGF_CLOSE) == 1, "mgf_cancel");

    /* The mouse. */
    mgf_on(C, MGF_CLICKED, on_click, NULL);
    mgf_feed_mouse(win, 0, 35, 25, 0, 0);
    check(B_(B)->enters == 1 && mgf_hovered(B), "moving onto B: it is entered and hovered");
    mgf_feed_mouse(win, 0, 70, 50, 0, 0);
    check(B_(B)->leaves == 1 && !mgf_hovered(B) && B_(C)->enters == 1, "and onto C: B left, C entered");
    mgf_feed_mouse(win, 1, 70, 50, 1, 0);
    check(B_(C)->presses == 1 && mgf_pressed(C), "a press goes to C, which shows pressed");
    mgf_feed_mouse(win, 0, 15, 15, 1, 0);
    check(B_(C)->moves >= 1 && B_(A)->presses == 0, "moving with the button held: still C's");
    mgf_feed_mouse(win, 2, 15, 15, 0, 0);
    check(B_(C)->releases == 1 && clicked == 0 && !mgf_pressed(C),
          "the release goes to C too; outside it, no click");
    mgf_feed_mouse(win, 1, 70, 50, 1, 0);
    mgf_feed_mouse(win, 2, 70, 50, 0, 0);
    check(clicked == 1, "pressed and released over C: MGF_CLICKED");
    mgf_set_enabled(C, 0);
    mgf_feed_mouse(win, 1, 70, 50, 1, 0);
    mgf_feed_mouse(win, 2, 70, 50, 0, 0);
    check(B_(C)->presses == 2 && B_(A)->presses == 0, "a disabled widget gets nothing, and passes nothing up");
    mgf_set_enabled(C, 1);

    /* Focus and keys. */
    mgf_feed_mouse(win, 1, 57, 37, 1, 0);
    mgf_feed_mouse(win, 2, 57, 37, 0, 0);
    check(mgf_focus(win) == E && mgf_focused(E) && B_(E)->focus_ins == 1, "clicking a focusable widget focuses it");
    mgf_feed_key(win, 0x1E, 0, 1, 0, "a");
    check(B_(E)->keys == 1 && B_(C)->keys == 1 && B_(A)->keys == 0,
          "a key goes to the focus, and up the tree until one uses it");
    mgf_set_visible(C, 0);
    check(mgf_focus(win) == NULL, "hiding the focused widget's parent takes the focus away");
    mgf_set_visible(C, 1);

    /* Destroying from inside a listener. */
    MgfWidget *H = box(win, "H", 150, 60, 40, 40, 0x808080);
    B_(H)->clicks_inside = 1;
    mgf_on(H, MGF_CLICKED, destroy_me, NULL);
    mgf_feed_mouse(win, 1, 160, 70, 1, 0);
    mgf_feed_mouse(win, 2, 160, 70, 0, 0);
    check(mgf_find(win, "H") == NULL, "a widget destroyed by its own listener is gone after the event");
    mgf_repaint(win);
    check(pixel(win, 160, 70) == bg, "and what was under it is painted again");

    /* Timers. */
    mgf_timer(20, 0, on_timer, NULL);
    int rep = mgf_timer(10, 1, on_timer, NULL);
    for (int i = 0; i < 100 && fired < 4; i++)
        mgf_process(50);
    mgf_timer_stop(rep);
    check(fired >= 4, "timers fire through mgf_process (once and repeating)");

    mgf_close(win);
    check(mgf_process(0) == 1, "with its window closed, mgf_process says it is done");

    test_layouts();
    test_input();
    test_lists();
    test_frame();
    test_ui();
    test_ends();
    test_combo_bar();
    test_modal_release();
    test_w8();
    test_stream();

    printf("mgftest: %s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
