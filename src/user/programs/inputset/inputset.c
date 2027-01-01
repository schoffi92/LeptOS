/*
 * inputset: the Input settings -- keyboard layout, mouse speed, which mouse
 * button is the primary one.
 *
 * Like Appearance, a form (/usr/share/forms/input.ui) shown by the standard
 * form dialog; this program translates between the form and
 * ~/.config/input (lib/inputcfg.c):
 *
 *   1. read ~/.config/input;
 *   2. write it as the form's values (layout=Hungarian, speed=5,
 *      primary=Left) to a temporary file, so the dialog opens showing it;
 *   3. show the form; on Save, read the answers back;
 *   4. save ~/.config/input and hand it to the display server, so the new
 *      layout and mouse take effect at once (the desktop sends it again at
 *      every login).
 *
 * Native, like appearance: gfx_form's plumbing uses rat_snprintf.
 */
#include "rat.h"
#include "gfx.h"
#include "fs.h"
#include "inputcfg.h"
#include "keymap.h"
#include "userdir.h"
#include "libintl.h"

#define _(s)  gettext(s)

#define FORM "/usr/share/forms/input.ui"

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

int main(void)
{
    textdomain("inputset");
    char home[256], appdata[300], cfg[320];
    if (!user_home(home, sizeof home))
        rat_snprintf(home, sizeof home, "/home");
    const char *la = rat_getenv("LOCALAPPDATA");
    if (la && la[0])
        rat_snprintf(appdata, sizeof appdata, "%s", la);
    else
        rat_snprintf(appdata, sizeof appdata, "%s/.config", home);
    rat_snprintf(cfg, sizeof cfg, "%s/input", appdata);

    struct input_settings in;
    input_settings_load(cfg, &in);              /* the defaults if absent */
    const struct keymap *km = keymap_find(in.layout);
    if (!km)
        km = keymap_default();

    /* The current settings, as the form's values: the layout by its title. */
    char values[FS_PATH_MAX], text[256];
    rat_snprintf(values, sizeof values, "/tmp/.input-%ld", (long)sys_getpid());
    rat_snprintf(text, sizeof text, "layout=%s\nspeed=%d\nprimary=%s\n",
                 km->title, in.mouse_speed, in.left_handed ? "Right" : "Left");
    if (write_text(values, text) < 0)
        values[0] = '\0';

    char out[512], v[64];
    int r = gfx_form(FORM, values[0] ? values : NULL, out, sizeof out);
    if (values[0])
        fs_delete(values);
    if (r != 0)
        return r == 1 ? 0 : 1;                  /* Cancel, or no form */

    if (gfx_form_get(out, "layout", v, sizeof v))
        for (int i = 0; i < keymap_count(); i++)
            if (!strcmp(keymap_at(i)->title, v))
                rat_snprintf(in.layout, sizeof in.layout, "%s", keymap_at(i)->name);
    if (gfx_form_get(out, "speed", v, sizeof v)) {
        int s = 0;
        for (const char *p = v; *p >= '0' && *p <= '9'; p++)
            s = s * 10 + (*p - '0');
        if (s >= WIN_MOUSE_SPEED_MIN && s <= WIN_MOUSE_SPEED_MAX)
            in.mouse_speed = s;
    }
    if (gfx_form_get(out, "primary", v, sizeof v))
        in.left_handed = !strcmp(v, "Right");

    fs_mkdir(appdata, 0755);                    /* ignore "already exists" */
    if (input_settings_save(cfg, &in) != 0) {
        gfx_error(_("Could not save the settings."));
        return 1;
    }
    if (input_settings_push(&in) != 0) {
        gfx_error(_("Saved, but the display server did not take them: they apply at the next login."));
        return 1;
    }
    return 0;
}
