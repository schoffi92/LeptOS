/*
 * inputbox - a one-line text prompt that returns what was typed.
 *
 *   inputbox <prompt> <initial> <outpath>
 *
 * It shows the prompt and an editable field (prefilled with <initial>) and, on
 * OK, writes the text to <outpath> and exits 0; Cancel exits 1. The libgfx
 * helper gfx_input wraps it. This is the casual text prompt -- the trusted
 * password prompt is a different thing, drawn by the display server itself.
 *
 * Its title and buttons are in the user's language (domain "inputbox",
 * src/locale/inputbox); the prompt is the caller's.
 */

#include "rat.h"
#include "libintl.h"
#include "gfx.h"
#include "textfield.h"
#include "fs.h"
#include "uifont.h"
#include "uitheme.h"

#define WIDTH   380
#define HEIGHT  132
#define FIELD_Y 54
#define FIELD_H 22
#define BTN_W   88                          /* at least; wider for a long label */
#define BTN_H   26
#define BTN_Y   (HEIGHT - BTN_H - 10)
#define OK_X    (WIDTH - ok_w - 10)
#define CANCEL_X (OK_X - cancel_w - 10)
#define FIELD_MAX 120

#define _(s) gettext(s)

static struct gfx_window win;
static struct gfx_font uifont;
static char field[FIELD_MAX];
static struct textfield tf;
static char outpath[FS_PATH_MAX];
static int  finished, rc = 1;
static struct ui_theme T;
static const char *ok_label, *cancel_label;
static int ok_w = BTN_W, cancel_w = BTN_W;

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

static void draw(const char *prompt)
{
    int sc = gfx_font_scale(&win);
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, T.bg);
    gfx_text(&win, 14, 18, prompt, T.text, sc);
    ui_textfield(&win, &T, &tf, 14, FIELD_Y, WIDTH - 28, FIELD_H, sc, 1);
    button(OK_X, ok_w, ok_label, 1);
    button(CANCEL_X, cancel_w, cancel_label, 0);
    gfx_show(&win);
}

static void accept(void)
{
    if (outpath[0]) {
        int64_t h = fs_open(outpath, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
        if (h >= 0) {
            fs_truncate((uint32_t)h);
            fs_write((uint32_t)h, 0, field, strlen(field));
            fs_close((uint32_t)h);
        }
    }
    rc = 0;
    finished = 1;
}

int main(int argc, char **argv)
{
    const char *prompt = argc > 1 ? argv[1] : "";
    if (argc > 2) rat_snprintf(field, sizeof field, "%s", argv[2]);
    tf_init(&tf, field, sizeof field);
    if (argc > 3) rat_snprintf(outpath, sizeof outpath, "%s", argv[3]);

    textdomain("inputbox");
    ok_label = _("OK");
    cancel_label = _("Cancel");
    ui_theme_load(&T);
    /* TRANSLATORS: the title of the text prompt. */
    if (gfx_open_modal(&win, WIDTH, HEIGHT, _("Input")) < 0)
        return 2;
    gfx_default_font(&win, &uifont);
    gfx_request_focus(&win);
    ok_w = button_width(ok_label);
    cancel_w = button_width(cancel_label);
    draw(prompt);

    while (!finished) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_KEY && ev.key.pressed) {
            struct input_key *k = &ev.key;
            if (k->scancode == 0x1C) accept();                      /* Enter */
            else if (k->scancode == 0x01) finished = 1;             /* Esc: cancel */
            else if (!tf_key(&tf, k)) continue;                     /* the field's */
            draw(prompt);
        } else if (ev.type == WIN_EVENT_MOUSE && tf_mouse(&tf, &ev)) {
            draw(prompt);
        } else if (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_PRESS &&
                   (ev.buttons & INPUT_BUTTON_LEFT) && ev.y >= BTN_Y && ev.y < BTN_Y + BTN_H) {
            if (ev.x >= OK_X && ev.x < OK_X + BTN_W) accept();
            else if (ev.x >= CANCEL_X && ev.x < CANCEL_X + BTN_W) finished = 1;
        } else if (ev.type == WIN_EVENT_CLOSE) {
            finished = 1;
        } else if (ev.type == WIN_EVENT_LOOK) {    /* the session's theme changed */
            ui_theme_use(&T, ev.theme);
            draw(prompt);
        }
    }
    gfx_close(&win);
    return rc;
}
