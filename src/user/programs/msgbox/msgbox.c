/*
 * msgbox - an information / warning / error / question dialog.
 *
 *   msgbox <info|warning|error> <ok|okcancel|yesno|continueabort> <message>
 *
 * It shows the message with a matching icon and returns the button pressed as
 * its exit code: 0 = OK/Yes/Continue, 1 = Cancel/No/Abort. A "\n" in the
 * message starts a new line; the window grows to fit a long message. The
 * libgfx helpers gfx_info, gfx_warning, gfx_error and gfx_confirm wrap it.
 *
 * The title and the buttons are in the user's language (domain "msgbox",
 * src/locale/msgbox); a button grows to fit a longer word. The message is
 * the caller's, translated by the caller.
 */

#include "rat.h"
#include "libintl.h"
#include "gfx.h"
#include "uifont.h"
#include "uitheme.h"

#define WIDTH   360
#define MIN_H   170                         /* the height of a short message */
#define MAX_H   600                         /* a long one grows up to this */
#define TEXT_Y  26
#define LINE_H  18
#define BTN_W   88                          /* at least; wider for a long label */
#define BTN_H   26
#define BTN_Y   (height - BTN_H - 10)
#define B0_X    (WIDTH - b0_w - 10)         /* primary  (exit 0) */
#define B1_X    (B0_X - b1_w - 10)          /* secondary (exit 1) */

#define _(s) gettext(s)

static struct gfx_window win;
static struct gfx_font uifont;
static int two;                             /* two buttons? */
static const char *b0, *b1 = "";
static int b0_w = BTN_W, b1_w = BTN_W;
static int finished, rc;
static int height = MIN_H;
static struct ui_theme T;
static const char *level = "info", *msg = "";

/* Greedy word-wrap to a pixel width, measured in the current font. Draws
   only when `draw`; returns the y just below the last line either way, so a
   first pass can size the window. */
static int wrap_text(int x, int y, int maxw, const char *s, int draw)
{
    int sc = gfx_font_scale(&win);
    char line[128];
    int ll = 0, ly = y;
    while (*s) {
        const char *w = s;
        int wl = 0;
        while (w[wl] && w[wl] != ' ' && w[wl] != '\n')
            wl++;
        char cand[160];                     /* line + space + word, to measure */
        int cl = 0;
        for (int i = 0; i < ll; i++) cand[cl++] = line[i];
        if (ll > 0) cand[cl++] = ' ';
        for (int i = 0; i < wl && cl < (int)sizeof(cand) - 1; i++) cand[cl++] = w[i];
        cand[cl] = 0;
        if (ll > 0 && gfx_text_width(&win, cand, sc) > maxw) {
            line[ll] = 0; if (draw && ly + LINE_H <= BTN_Y) gfx_text(&win, x, ly, line, T.text, sc); ly += LINE_H;
            ll = 0;
            for (int i = 0; i < wl && ll < (int)sizeof(line) - 1; i++) line[ll++] = w[i];
            line[ll] = 0;
        } else if (cl < (int)sizeof(line)) {
            memcpy(line, cand, cl + 1); ll = cl;
        }
        s += wl;
        if (*s == '\n') { line[ll] = 0; if (draw && ly + LINE_H <= BTN_Y) gfx_text(&win, x, ly, line, T.text, sc); ly += LINE_H; ll = 0; s++; }
        else if (*s == ' ') s++;
    }
    if (ll > 0) { line[ll] = 0; if (draw && ly + LINE_H <= BTN_Y) gfx_text(&win, x, ly, line, T.text, sc); ly += LINE_H; }
    return ly;
}

static void button(int x, int w, const char *label, int primary)
{
    ui_button(&win, &T, x, BTN_Y, w, BTN_H, label, primary, gfx_font_scale(&win));
}

/* A button wide enough for its label in the current font. */
static int button_width(const char *label)
{
    int w = gfx_text_width(&win, label, gfx_font_scale(&win)) + 24;
    return w > BTN_W ? w : BTN_W;
}

/* The whole box: the icon in the theme's colour for the level, the text,
   the buttons. */
static void paint(void)
{
    uint32_t accent = T.info;
    const char *glyph = "i";
    if (!strcmp(level, "warning")) { accent = T.warning; glyph = "!"; }
    else if (!strcmp(level, "error")) { accent = T.danger; glyph = "x"; }
    gfx_fill(&win, 0, 0, WIDTH, height, T.bg);
    ui_badge(&win, &T, 18, 22, 40, 40, accent);         /* the icon */
    gfx_text(&win, 32, 30, glyph, T.mark_text, 3);
    wrap_text(74, TEXT_Y, WIDTH - 86, msg, 1);
    button(B0_X, b0_w, b0, 1);
    if (two)
        button(B1_X, b1_w, b1, 0);
    gfx_show(&win);
}

int main(int argc, char **argv)
{
    if (argc > 1) level = argv[1];
    const char *buttons = argc > 2 ? argv[2] : "ok";
    if (argc > 3) msg = argv[3];

    textdomain("msgbox");
    b0 = _("OK");
    if (!strcmp(buttons, "yesno"))        { b0 = _("Yes"); b1 = _("No");     two = 1; }
    else if (!strcmp(buttons, "okcancel")){ b1 = _("Cancel"); two = 1; }
    else if (!strcmp(buttons, "continueabort")) { b0 = _("Continue"); b1 = _("Abort"); two = 1; }

    ui_theme_load(&T);
    /* TRANSLATORS: the title of a message box. */
    const char *title = !strcmp(level, "warning") ? _("Warning") :
                        !strcmp(level, "error") ? _("Error") : _("Information");

    if (gfx_open_modal(&win, WIDTH, MIN_H, title) < 0)
        return 2;
    gfx_default_font(&win, &uifont);
    gfx_request_focus(&win);
    b0_w = button_width(b0);
    if (two)
        b1_w = button_width(b1);

    /* A long message: measure it, then reopen the window tall enough. */
    int need = wrap_text(74, TEXT_Y, WIDTH - 86, msg, 0) + 14 + BTN_H + 10;
    if (need > MIN_H) {
        height = need < MAX_H ? need : MAX_H;
        gfx_close(&win);
        if (gfx_open_modal(&win, WIDTH, height, title) < 0)
            return 2;
        gfx_default_font(&win, &uifont);
        gfx_request_focus(&win);
    }

    paint();

    while (!finished) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_KEY && ev.key.pressed) {
            if (ev.key.scancode == 0x1C) { rc = 0; finished = 1; }           /* Enter */
            else if (ev.key.scancode == 0x01) { rc = two ? 1 : 0; finished = 1; } /* Esc */
        } else if (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_PRESS &&
                   (ev.buttons & INPUT_BUTTON_LEFT) && ev.y >= BTN_Y && ev.y < BTN_Y + BTN_H) {
            if (ev.x >= B0_X && ev.x < B0_X + b0_w) { rc = 0; finished = 1; }
            else if (two && ev.x >= B1_X && ev.x < B1_X + b1_w) { rc = 1; finished = 1; }
        } else if (ev.type == WIN_EVENT_CLOSE) {
            rc = two ? 1 : 0; finished = 1;
        } else if (ev.type == WIN_EVENT_LOOK) {    /* the session's theme changed */
            ui_theme_use(&T, ev.theme);
            paint();
        }
    }
    gfx_close(&win);
    return rc;
}
