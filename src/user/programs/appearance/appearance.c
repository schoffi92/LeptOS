/*
 * appearance: the desktop look -- theme, colours and the default font.
 *
 * The settings are a form (/usr/share/forms/appearance.ui), shown by the
 * standard form dialog like every other settings dialog: this program only
 * translates between the form and ~/.config/appearance.
 *
 *   1. read ~/.config/appearance (struct appearance, lib/appearance.c);
 *   2. write it as the form's values (theme=Light, desktop=rrggbb, ...) to a
 *      temporary file, so the dialog opens showing the current look;
 *   3. show the form; on Save, read the result back. A TrueType font is
 *      baked (by /bin/fontbake) into ~/.config/font.rfn2, an already baked
 *      one copied there -- the display and the terminal are native and can
 *      draw only baked fonts, and the copy survives a reboot;
 *   4. save ~/.config/appearance; the language, if changed, goes in
 *      <LOCALAPPDATA>/locale (userdir.h), which the greeter reads at the
 *      next login to set LANG.
 *
 * After saving, it tells the desktop (APPEARANCE_MSG_CHANGED), which reads
 * the file again and pushes it to the display: the wallpaper, the theme's
 * desktop and every title bar change at once. The display then sends every
 * window WIN_EVENT_LOOK, and the programs that handle it (the terminal,
 * Files, Paint, the Clock, the Kernel journal, NetSurf, the dialogs) redraw
 * in the new theme.
 *
 * Native, not POSIX: the dialog plumbing in libgfx (gfx_form) uses
 * rat_snprintf, which POSIX apps do not link.
 */

#include "libintl.h"                    /* its messages: domain "appearance" */
#include "rat.h"
#include "gfx.h"
#include "fs.h"
#include "appearance.h"
#include "userdir.h"
#include "theme.h"               /* a theme's wallpaper */

#define _(s) gettext(s)

#define FORM "/usr/share/forms/appearance.ui"

static struct appearance look;
static char home[256];
static char appdata[300];        /* where settings live: LOCALAPPDATA, or ~/.config */

/* The wallpaper a theme suggests: its `desktop` colour (the built-in Light's
   if the theme cannot be read). Static: a struct theme is large. */
static uint32_t theme_wallpaper(const char *codename)
{
    static struct theme t;
    theme_open(&t, codename);
    return theme_color(&t, THEME_C_DESKTOP);
}

static int ends_with(const char *s, const char *suf)
{
    size_t n = strlen(s), m = strlen(suf);
    return n >= m && !strcmp(s + n - m, suf);
}

/* Copy src to dst through the filesystem. */
static int copy_file(const char *src, const char *dst)
{
    struct fs_stat st;
    int64_t s = fs_open(src, FS_READ_ACCESS, 0, &st);
    if (s < 0)
        return (int)s;
    int64_t d = fs_open(dst, FS_CREATE | FS_WRITE_ACCESS, 0644, NULL);
    if (d < 0) { fs_close((uint32_t)s); return (int)d; }
    fs_truncate((uint32_t)d);

    char buf[4096];
    uint64_t off = 0;
    int rc = 0;
    for (;;) {
        int64_t n = fs_read((uint32_t)s, off, buf, sizeof buf);
        if (n < 0) { rc = (int)n; break; }
        if (n == 0) break;
        uint64_t w = 0;
        while (w < (uint64_t)n) {
            int64_t m = fs_write((uint32_t)d, off + w, buf + w, (size_t)((uint64_t)n - w));
            if (m < 0) { rc = (int)m; goto done; }
            w += (uint64_t)m;
        }
        off += (uint64_t)n;
    }
done:
    fs_close((uint32_t)s);
    fs_close((uint32_t)d);
    return rc;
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

/* "rrggbb" -> colour; keeps *out if the text is not six hex digits. */
static void parse_color(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    int k = 0;
    for (; k < 6 && s[k]; k++) {
        char c = s[k];
        int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
        if (d < 0) return;
        v = v * 16 + (uint32_t)d;
    }
    if (k == 6)
        *out = v;
}

/* The chosen font -> look.font. "" is the built-in font; the font we saved
   last time stays as it is; anything else becomes ~/.config/font.rfn2. */
static int take_font(const char *chosen)
{
    if (!chosen[0]) {
        look.font[0] = '\0';
        return 0;
    }
    if (!strcmp(chosen, look.font))
        return 0;
    char dst[320];
    fs_mkdir(appdata, 0755);                     /* ignore "already exists" */
    rat_snprintf(dst, sizeof dst, "%s/font.rfn2", appdata);
    /* The desktop's text is proportional: the font keeps its own widths. */
    int rc = ends_with(chosen, ".ttf") ? gfx_bake_font(chosen, dst, 0) : copy_file(chosen, dst);
    if (rc != 0)
        return rc;
    rat_snprintf(look.font, sizeof look.font, "%s", dst);
    return 0;
}

int main(void)
{
    textdomain("appearance");
    if (!user_home(home, sizeof home))
        rat_snprintf(home, sizeof home, "/home");

    /* Settings live under LOCALAPPDATA when the session set it; otherwise the
       old default, ~/.config. */
    const char *la = rat_getenv("LOCALAPPDATA");
    if (la && la[0])
        rat_snprintf(appdata, sizeof appdata, "%s", la);
    else
        rat_snprintf(appdata, sizeof appdata, "%s/.config", home);

    char cfg[320];
    rat_snprintf(cfg, sizeof cfg, "%s/appearance", appdata);
    appearance_load(cfg, &look);                 /* defaults if absent */

    /* The current look, as the form's values. */
    char lang[LANG_CODE_MAX];
    user_lang(appdata, rat_getenv("LANG"), lang, sizeof lang);
    char values[FS_PATH_MAX], text[512];
    rat_snprintf(values, sizeof values, "/tmp/.appearance-%ld", (long)sys_getpid());
    rat_snprintf(text, sizeof text,
                 "theme=%s\ndesktop=%06x\ntitlebar=%06x\ntitletext=%06x\nfont=%s\nlang=%s\n",
                 look.theme_name,
                 (unsigned)look.desktop_bg, (unsigned)look.titlebar,
                 (unsigned)look.titlebar_text, look.font, lang);
    if (write_text(values, text) < 0)
        values[0] = '\0';                        /* then the form opens with its defaults */

    char out[1024], v[FS_PATH_MAX];
    int r = gfx_form(FORM, values[0] ? values : NULL, out, sizeof out);
    if (values[0])
        fs_delete(values);
    if (r != 0)
        return r == 1 ? 0 : 1;                   /* Cancel, or the form could not be shown */

    uint32_t old_bg = look.desktop_bg;
    char old_theme[APPEARANCE_THEME_NAME_MAX];
    rat_snprintf(old_theme, sizeof old_theme, "%s", look.theme_name);
    /* The theme box lists the installed themes (leptos=themes) by name; its
       value is the chosen one's codename. */
    if (gfx_form_get(out, "theme", v, sizeof v))
        appearance_set_theme(&look, v, strlen(v));
    if (gfx_form_get(out, "desktop", v, sizeof v))   parse_color(v, &look.desktop_bg);
    if (gfx_form_get(out, "titlebar", v, sizeof v))  parse_color(v, &look.titlebar);
    if (gfx_form_get(out, "titletext", v, sizeof v)) parse_color(v, &look.titlebar_text);
    /* The wallpaper follows the theme: switching brings the new theme's
       `desktop` colour -- unless the wallpaper was changed in the same visit,
       or earlier to one of the user's own (not the old theme's colour). */
    if (strcmp(look.theme_name, old_theme) && look.desktop_bg == old_bg &&
        old_bg == theme_wallpaper(old_theme))
        look.desktop_bg = theme_wallpaper(look.theme_name);
    if (gfx_form_get(out, "font", v, sizeof v) && take_font(v) != 0)
        gfx_error(_("Could not use that font; the old one is kept."));

    fs_mkdir(appdata, 0755);
    if (appearance_save(cfg, &look) != 0) {
        gfx_error(_("Could not save the settings."));
        return 1;
    }
    /* The language: kept for the next login (a running session's LANG
       cannot change under the programs already started). */
    int lang_changed = 0;
    if (gfx_form_get(out, "lang", v, sizeof v) && lang_code_ok(v) && strcmp(v, lang)) {
        if (user_lang_save(appdata, v) != 0)
            gfx_error(_("Could not save the language."));
        else
            lang_changed = 1;
    }
    int64_t desktop = sys_lookup(APPEARANCE_DESKTOP_NAME);
    if (desktop >= 0) {
        struct rat_message m = { .type = APPEARANCE_MSG_CHANGED };
        sys_send((uint64_t)desktop, &m);
    }
    gfx_message("info", "ok", lang_changed
                ? _("Saved. The new look applies now; the language from the next login.")
                : _("Saved. The new look applies now; a few programs "
                    "(the games) take it when reopened."));
    return 0;
}
