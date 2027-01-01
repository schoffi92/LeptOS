/*
 * deskedit: a tiny editor for a new .desktop launcher.
 *
 * Two fields -- a Name and a Command (the Exec line) -- and Save/Cancel. Save
 * writes ~/Desktop/<Name>.desktop; the desktop shows the new icon when it next
 * refreshes (it reloads on regaining focus). The desktop launches this from its
 * right-click menu. Native, so it can find the home directory without newlib.
 */

#include <rat/input.h>

#include "rat.h"
#include "gfx.h"
#include "textfield.h"
#include "fs.h"
#include "userdir.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define WIDTH  380
#define HEIGHT 210

#define NAME_MAX_LEN 48
#define EXEC_MAX_LEN 96

#define NAME_Y   58
#define EXEC_Y  108
#define FIELD_X  120
#define FIELD_W  236
#define FIELD_H   26
#define BTN_Y   158
#define BTN_W   110
#define BTN_H    34
#define SAVE_X   24
#define CANCEL_X (WIDTH - 24 - BTN_W)

static struct gfx_window win;
static char name[NAME_MAX_LEN];
static char exec[EXEC_MAX_LEN];
static int  active;                 /* 0 = Name, 1 = Command */
static struct textfield tfs[2];     /* editing name and exec */
static char status[64];

static int in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void field(int y, const char *label, struct textfield *tf, int focused)
{
    static const struct tf_style style = { 0x101418, 0xBFD8F5, 0x101418, 0x3A74C0, 1, 2 };
    gfx_text(&win, 20, y + 5, label, 0x303840, 2);
    gfx_fill(&win, FIELD_X, y, FIELD_W, FIELD_H, 0xFFFFFF);
    gfx_fill(&win, FIELD_X, y, FIELD_W, 2, focused ? 0x3A74C0 : 0xB8C0C8);
    tf_draw(&win, tf, FIELD_X + 6, y + 4, FIELD_W - 12, FIELD_H - 8, &style, focused);
}

static void draw(void)
{
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, 0xEDEFF2);
    gfx_text(&win, 20, 18, _("New desktop file"), 0x202830, 2);
    field(NAME_Y, _("Name"), &tfs[0], active == 0);
    field(EXEC_Y, _("Command"), &tfs[1], active == 1);

    gfx_fill(&win, SAVE_X, BTN_Y, BTN_W, BTN_H, 0x3A74C0);
    gfx_text(&win, SAVE_X + (BTN_W - gfx_text_width(&win, _("Save"), 2)) / 2, BTN_Y + 9,
             _("Save"), 0xFFFFFF, 2);
    gfx_fill(&win, CANCEL_X, BTN_Y, BTN_W, BTN_H, 0xC6CCD2);
    gfx_text(&win, CANCEL_X + (BTN_W - gfx_text_width(&win, _("Cancel"), 2)) / 2, BTN_Y + 9,
             _("Cancel"), 0x202830, 2);

    if (status[0])
        gfx_text(&win, 20, HEIGHT - 18, status, 0xB03A2E, 1);
    gfx_show(&win);
}

/* Write ~/Desktop/<Name>.desktop. Returns 0, or -1 with why in `status`
   (nothing there: the user keeps the launcher that has this name). */
static int save(void)
{
    char home[256];
    const char *env_home = rat_getenv("HOME");
    if (env_home && env_home[0])
        rat_snprintf(home, sizeof home, "%s", env_home);
    else if (!user_home(home, sizeof home))
        rat_snprintf(home, sizeof home, "/home");

    /* A filename from the name: drop path separators, keep it simple. */
    char fname[NAME_MAX_LEN];
    int n = 0;
    for (int i = 0; name[i] && n < (int)sizeof(fname) - 1; i++)
        if (name[i] != '/' && name[i] != '\\')
            fname[n++] = name[i];
    fname[n] = '\0';
    status[0] = '\0';
    if (n == 0) {
        rat_snprintf(status, sizeof status, "%s", _("Give it a name first."));
        return -1;
    }

    char path[320];
    rat_snprintf(path, sizeof path, "%s/Desktop/%s.desktop", home, fname);

    char body[256];
    int len = rat_snprintf(body, sizeof body,
                           "[Desktop Entry]\nType=Application\nName=%s\nExec=%s\n",
                           name, exec);
    int64_t h = fs_open(path, FS_CREATE | FS_EXCL | FS_WRITE_ACCESS, 0644, NULL);
    if (h == RAT_EEXIST) {
        char msg[160];
        rat_snprintf(msg, sizeof msg, _("%s is there already. Replace it?"), fname);
        if (!gfx_confirm(msg))
            return -1;
        h = fs_open(path, FS_WRITE_ACCESS, 0644, NULL);
        if (h >= 0)
            fs_truncate((uint32_t)h);
    }
    int64_t w = h < 0 ? h : fs_write((uint32_t)h, 0, body, (size_t)len);
    if (h >= 0)
        fs_close((uint32_t)h);
    if (w == len)
        return 0;
    rat_snprintf(status, sizeof status, "%s", _("It could not be saved."));
    return -1;
}

static void type(struct input_key *k)
{
    if (k->scancode == 0x0F) {                  /* Tab: next field */
        active ^= 1;
    } else if (k->scancode == 0x1C) {           /* Enter: save */
        goto do_save;
    } else if (k->scancode == 0x01) {           /* Esc: cancel */
        gfx_close(&win);
        sys_exit(0);
    } else if (!tf_key(&tfs[active], k)) {
        return;
    }
    draw();
    return;

do_save:
    if (save() == 0) {
        gfx_close(&win);
        sys_exit(0);
    }
    draw();
}

static void click(int x, int y)
{
    if (in_rect(x, y, SAVE_X, BTN_Y, BTN_W, BTN_H)) {
        if (save() == 0) { gfx_close(&win); sys_exit(0); }
    } else if (in_rect(x, y, CANCEL_X, BTN_Y, BTN_W, BTN_H)) {
        gfx_close(&win);
        sys_exit(0);
    } else {
        return;
    }
    draw();
}

int main(void)
{
    textdomain("deskedit");
    if (gfx_open(&win, WIDTH, HEIGHT, _("New desktop file")) < 0)
        return 1;
    tf_init(&tfs[0], name, sizeof name);
    tf_init(&tfs[1], exec, sizeof exec);
    draw();

    for (;;) {
        struct gfx_event ev;
        gfx_wait(&win, &ev);
        if (ev.type == WIN_EVENT_CLOSE)
            break;
        if (ev.type == WIN_EVENT_KEY && ev.key.pressed)
            type(&ev.key);
        else if (ev.type == WIN_EVENT_MOUSE) {
            /* A press in a field focuses it and places the caret there. */
            if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_LEFT))
                for (int i = 0; i < 2; i++)
                    if (i != active && tf_hit(&tfs[i], ev.x, ev.y))
                        active = i;
            if (tf_mouse(&tfs[active], &ev))
                draw();
            else if (ev.kind == WIN_MOUSE_PRESS && (ev.buttons & INPUT_BUTTON_LEFT))
                click(ev.x, ev.y);
        }
    }
    gfx_close(&win);
    return 0;
}
