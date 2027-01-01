/*
 * displayset: the Display settings -- the screen's resolution, and after how
 * many idle minutes the screen locks.
 *
 * Like Input and Appearance, a form (/usr/share/forms/display.ui) shown by
 * the standard form dialog; this program translates between the form, the
 * display server and ~/.config/display (lib/displaycfg.c):
 *
 *   1. ask the display server which modes it can show (WIN_MODES) and put
 *      them into the form's resolution box, the current one chosen;
 *   2. show the form; on Save, switch to the chosen mode at once;
 *   3. ask "Keep this resolution?" for 15 seconds: a mode the monitor
 *      cannot show would leave the user unable to click anything, so
 *      without a yes the old mode comes back;
 *   4. kept: save ~/.config/display (the desktop applies it at every login;
 *      the login screen keeps /etc/display's, or the boot mode). The lock
 *      time goes in the same file; the desktop reads it as it checks how
 *      long the user has been away.
 *
 * A screen with one mode (no driver for the card) still gets the form, for
 * the lock time: its box holds that one mode.
 *
 * Native, like inputset: gfx_form's plumbing uses rat_snprintf.
 */
#include "rat.h"
#include "gfx.h"
#include "fs.h"
#include "uiform.h"
#include "uifont.h"
#include "userdir.h"
#include "displaycfg.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define FORM "/usr/share/forms/display.ui"
#define KEEP_SECONDS 15

static char tmpl[8192], ui[16384], items[4096];
static struct win_modes_reply modes;

static int read_file(const char *path, char *buf, size_t cap)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return (int)h;
    uint64_t got = 0;
    while (got < cap - 1) {
        int64_t n = fs_read((uint32_t)h, got, buf + got, cap - 1 - got);
        if (n <= 0)
            break;
        got += (uint64_t)n;
    }
    fs_close((uint32_t)h);
    buf[got] = '\0';
    return got < st.size ? -1 : 0;
}

static int write_text(const char *path, const char *text)
{
    int64_t h = fs_open(path, FS_CREATE | FS_WRITE_ACCESS, 0600, NULL);
    if (h < 0)
        return (int)h;
    fs_truncate((uint32_t)h);
    int64_t n = fs_write((uint32_t)h, 0, text, strlen(text));
    fs_close((uint32_t)h);
    return n == (int64_t)strlen(text) ? 0 : -1;
}

/* "1280 x 1024" -> 1280, 1024; 0 if it is not that. */
static int parse_mode(const char *s, int *w, int *h)
{
    int a = 0, b = 0;
    while (*s >= '0' && *s <= '9')
        a = a * 10 + (*s++ - '0');
    if (s[0] != ' ' || s[1] != 'x' || s[2] != ' ')
        return 0;
    s += 3;
    while (*s >= '0' && *s <= '9')
        b = b * 10 + (*s++ - '0');
    *w = a;
    *h = b;
    return *s == '\0' && a > 0 && b > 0;
}

/* The form, its {{modes}} item made into one item per mode. The item's
   text sits inside <string>...</string>, so between modes we close that
   item and open the next (as appman does with its apps). */
static int build_form(void)
{
    if (read_file(FORM, tmpl, sizeof tmpl) < 0)
        return -1;
    size_t o = 0;
    items[0] = '\0';
    for (uint32_t i = 0; i < modes.count; i++) {
        char one[96];
        rat_snprintf(one, sizeof one, "%s%u x %u",
                     i ? "</string></property></item><item><property name=\"text\"><string>" : "",
                     modes.mode[i].width, modes.mode[i].height);
        size_t n = strlen(one);
        if (o + n + 1 > sizeof items)
            break;
        memcpy(items + o, one, n + 1);
        o += n;
    }
    char note[160];
    if (modes.count < 2)
        rat_snprintf(note, sizeof note, "%s",
                     _("One resolution only: no driver for this graphics card (in VirtualBox, choose VMSVGA)."));
    else
        rat_snprintf(note, sizeof note, _("The screen changes at once; keep it within %d seconds."),
                     KEEP_SECONDS);
    const char *kv[] = { "modes", items, "note", note, 0 };
    return uf_fill(ui, sizeof ui, tmpl, kv) < 0 ? -1 : 0;
}

/* ---- Keep this resolution? ---------------------------------------------- */

#define ASK_W 340
#define ASK_H 130
#define BTN_W 130
#define BTN_H 30
#define BTN_Y (ASK_H - BTN_H - 16)
#define KEEP_X 20
#define BACK_X (ASK_W - BTN_W - 20)

static void draw_button(struct gfx_window *w, int x, const char *label, int scale, uint32_t bg)
{
    gfx_fill(w, x, BTN_Y, BTN_W, BTN_H, bg);
    int tw = gfx_text_width(w, label, scale);
    gfx_text(w, x + (BTN_W - tw) / 2, BTN_Y + (BTN_H - 8 * (scale > 1 ? scale : 2)) / 2 + 2,
             label, 0xFFFFFF, scale);
}

static void draw_ask(struct gfx_window *w, int left)
{
    int scale = gfx_font_scale(w);
    char line[64];
    gfx_fill(w, 0, 0, ASK_W, ASK_H, 0x20262E);
    gfx_text(w, 20, 18, _("Keep this resolution?"), 0xFFFFFF, scale);
    rat_snprintf(line, sizeof line, ngettext("Going back in %d second.", "Going back in %d seconds.",
                                             (unsigned long)left), left);
    gfx_text(w, 20, 46, line, 0xC8D0DA, scale);
    draw_button(w, KEEP_X, _("Keep"), scale, 0x2E7D4F);
    draw_button(w, BACK_X, _("Go back"), scale, 0x5A6470);
    gfx_show(w);
}

static int in_button(int x, int y, int bx)
{
    return x >= bx && x < bx + BTN_W && y >= BTN_Y && y < BTN_Y + BTN_H;
}

/* 1 = keep, 0 = go back (asked to, closed, or no answer in time). */
static int ask_keep(void)
{
    struct gfx_window w;
    static struct gfx_font font;
    if (gfx_open_dialog(&w, ASK_W, ASK_H, _("Display")) < 0)
        return 0;                       /* no way to ask: safer to go back */
    gfx_default_font(&w, &font);
    gfx_request_focus(&w);

    uint64_t end = (uint64_t)sys_clock() / 1000000 + KEEP_SECONDS * 1000;
    int answer = -1;
    while (answer < 0) {
        uint64_t now = (uint64_t)sys_clock() / 1000000;
        if (now >= end)
            break;
        int left = (int)((end - now + 999) / 1000);
        draw_ask(&w, left);
        struct gfx_event ev;
        uint64_t to_tick = (end - now) % 1000;
        gfx_wait_timeout(&w, &ev, to_tick ? to_tick : 1000);
        if (ev.type == WIN_EVENT_CLOSE) {
            answer = 0;
        } else if (ev.type == WIN_EVENT_KEY && ev.key.pressed) {
            if (ev.key.scancode == 0x1C || ev.key.scancode == 0x39)     /* Enter, Space */
                answer = 1;
            else if (ev.key.scancode == 0x01)                           /* Esc */
                answer = 0;
        } else if (ev.type == WIN_EVENT_MOUSE && ev.kind == WIN_MOUSE_PRESS) {
            if (in_button(ev.x, ev.y, KEEP_X))
                answer = 1;
            else if (in_button(ev.x, ev.y, BACK_X))
                answer = 0;
        }
    }
    gfx_close(&w);
    return answer == 1;
}

/* ------------------------------------------------------------------------ */

int main(void)
{
    textdomain("displayset");
    if (gfx_screen_modes(&modes) < 0) {
        gfx_error(_("The display server did not answer."));
        return 1;
    }
    if (modes.count == 0) {                 /* a display that lists none: its own one */
        modes.mode[0].width = (uint16_t)modes.width;
        modes.mode[0].height = (uint16_t)modes.height;
        modes.count = 1;
    }

    char home[256], appdata[300], cfg[320];
    if (!user_home(home, sizeof home))
        rat_snprintf(home, sizeof home, "/home");
    const char *la = rat_getenv("LOCALAPPDATA");
    if (la && la[0])
        rat_snprintf(appdata, sizeof appdata, "%s", la);
    else
        rat_snprintf(appdata, sizeof appdata, "%s/.config", home);
    rat_snprintf(cfg, sizeof cfg, "%s/display", appdata);

    if (build_form() < 0) {
        char m[160];
        rat_snprintf(m, sizeof m, _("The Display form (%s) is missing or too big."), FORM);
        gfx_error(m);
        return 1;
    }

    /* The current mode and lock time, as the form's values. */
    int old_w = modes.width, old_h = modes.height;
    struct display_settings saved;
    display_settings_load(cfg, &saved);     /* no file: lock_after 0 */
    char values[FS_PATH_MAX], text[96];
    rat_snprintf(values, sizeof values, "/tmp/.display-%ld", (long)sys_getpid());
    rat_snprintf(text, sizeof text, "resolution=%d x %d\nlockAfter=%d\n", old_w, old_h, saved.lock_after);
    if (write_text(values, text) < 0)
        values[0] = '\0';

    char out[256], v[32];
    int r = gfx_form(ui, values[0] ? values : NULL, out, sizeof out);
    if (values[0])
        fs_delete(values);
    if (r != 0)
        return r == 1 ? 0 : 1;              /* Cancel, or no form */

    int w, h;
    if (!gfx_form_get(out, "resolution", v, sizeof v) || !parse_mode(v, &w, &h))
        return 1;
    int lock = 0;
    if (gfx_form_get(out, "lockAfter", v, sizeof v))
        for (const char *c = v; *c >= '0' && *c <= '9'; c++)
            lock = lock * 10 + (*c - '0');
    if (lock > DISPLAY_LOCK_MAX)
        lock = DISPLAY_LOCK_MAX;
    struct display_settings ds = { .width = w, .height = h, .lock_after = lock };

    if (w != old_w || h != old_h) {
        int sr = gfx_set_screen_mode(w, h);
        if (sr < 0) {
            gfx_error(sr == RAT_EPERM ? _("Only the logged-in user may change the resolution.")
                                      : _("The display could not switch to that resolution."));
            return 1;
        }
        if (!ask_keep()) {
            gfx_set_screen_mode(old_w, old_h);
            return 0;                       /* nothing saved */
        }
    }

    fs_mkdir(appdata, 0755);                /* ignore "already exists" */
    if (display_settings_save(cfg, &ds) != 0) {
        gfx_error(_("Could not save the settings: the resolution lasts until you log out."));
        return 1;
    }
    return 0;
}
