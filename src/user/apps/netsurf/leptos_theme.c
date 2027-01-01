/*
 * NetSurf's toolbar, status bar and scrollbars in the user's theme.
 *
 * The framebuffer frontend's toolkit (fbtk) draws its furniture in fixed
 * colours from fbtk.h: FB_FRAME_COLOUR (the toolbar, status bar, scroll
 * thumbs), FB_SCROLL_COLOUR (the scroll wells), and black and white (text,
 * the address box). The NetSurf sources stay unmodified, so instead of
 * changing them the link wraps each fbtk_create_* call that takes colours
 * (ld --wrap, see src/user/Makefile): __wrap_fbtk_create_fill swaps those
 * four colours for the theme's and calls the real __real_fbtk_create_fill.
 * Any other colour passes through. The calls come from gui.c and
 * corewindow.c into fbtk's own object files, which is what --wrap catches.
 *
 * The theme is read once, at the first widget: the one named in the user's
 * appearance settings, or the built-in Light. When the session's theme
 * changes (WIN_EVENT_LOOK, passed on by leptos_surface.c),
 * leptos_theme_relook() walks fbtk's widget tree and swaps each widget's
 * colours from the old theme's to the new one's, then asks for a redraw.
 * The walk reads fbtk's own widget struct (fbtk/widget.h, included as it
 * is), so this file is built with NetSurf's include paths.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <pwd.h>

#include <libnsfb.h>
#include "netsurf/types.h"
#include "framebuffer/gui.h"         /* bbox_t, which fbtk.h uses */
#include "framebuffer/fbtk.h"
#include "framebuffer/fbtk/widget.h"

#include "appearance.h"
#include "theme.h"
#include "leptos_theme.h"

/* The four fixed colours, and what each is in the theme now. */
enum { FRAME, SCROLL, BLACK, WHITE, NFIXED };
static const colour fixed[NFIXED] = {
    FB_FRAME_COLOUR, FB_SCROLL_COLOUR, FB_COLOUR_BLACK, FB_COLOUR_WHITE,
};
static colour now[NFIXED];
static int loaded;
static fbtk_widget_t *root;             /* fbtk's root: it lives as long as NetSurf */

/* A theme colour (0x00RRGGBB) as an opaque fbtk colour (0xFFBBGGRR). */
static colour fb(uint32_t rgb)
{
    return 0xFF000000u | (rgb & 0xFF) << 16 | (rgb & 0xFF00) | (rgb >> 16 & 0xFF);
}

/* Read the theme `codename`, or with NULL the one in the appearance file. */
static void load(const char *codename)
{
    static struct theme theme;              /* static: it is big */
    struct appearance look;
    appearance_defaults(&look);
    if (!codename) {
        char path[512];
        const char *la = getenv("LOCALAPPDATA");
        if (la && la[0]) {
            snprintf(path, sizeof path, "%s/appearance", la);
        } else {
            struct passwd *pw = getpwuid(getuid());
            snprintf(path, sizeof path, "%s/.config/appearance",
                     pw && pw->pw_dir ? pw->pw_dir : "/home");
        }
        appearance_load(path, &look);
        codename = look.theme_name;
    }
    theme_open(&theme, codename);           /* failing: the built-in Light */
    now[FRAME] = fb(theme_color(&theme, THEME_C_STRIP));
    now[SCROLL] = fb(theme_color(&theme, THEME_C_SCROLL_TRACK));
    now[BLACK] = fb(theme_color(&theme, THEME_C_TEXT));
    now[WHITE] = fb(theme_color(&theme, THEME_C_FIELD));
    loaded = 1;
}

static colour map(colour c)
{
    if (!loaded) load(NULL);
    for (int i = 0; i < NFIXED; i++)
        if (c == fixed[i])
            return now[i];
    return c;
}

/* Every widget in the tree under w: a colour that was the old theme's i-th
   becomes the new theme's i-th. */
static void swap_colours(fbtk_widget_t *w, const colour *was)
{
    for (; w; w = w->next) {
        for (int i = 0; i < NFIXED; i++) {
            if (w->bg == was[i]) { w->bg = now[i]; break; }
        }
        for (int i = 0; i < NFIXED; i++) {
            if (w->fg == was[i]) { w->fg = now[i]; break; }
        }
        swap_colours(w->first_child, was);
    }
}

void leptos_theme_relook(const char *codename)
{
    if (!loaded || !root)
        return;                             /* nothing drawn yet: it reads the file */
    colour was[NFIXED];
    for (int i = 0; i < NFIXED; i++)
        was[i] = now[i];
    load(codename);
    swap_colours(root, was);
    fbtk_request_redraw(root);
}

/* From the first widget made, find the root (a widget itself may be
   destroyed later; the root is not). */
static fbtk_widget_t *seen(fbtk_widget_t *w)
{
    if (w && !root)
        root = fbtk_get_root_widget(w);
    return w;
}

fbtk_widget_t *__real_fbtk_create_window(fbtk_widget_t *, int, int, int, int, colour);
fbtk_widget_t *__wrap_fbtk_create_window(fbtk_widget_t *p, int x, int y, int w, int h, colour bg)
{
    return seen(__real_fbtk_create_window(p, x, y, w, h, map(bg)));
}

fbtk_widget_t *__real_fbtk_create_fill(fbtk_widget_t *, int, int, int, int, colour);
fbtk_widget_t *__wrap_fbtk_create_fill(fbtk_widget_t *p, int x, int y, int w, int h, colour c)
{
    return seen(__real_fbtk_create_fill(p, x, y, w, h, map(c)));
}

fbtk_widget_t *__real_fbtk_create_hscroll(fbtk_widget_t *, int, int, int, int, colour, colour,
                                          fbtk_callback, void *);
fbtk_widget_t *__wrap_fbtk_create_hscroll(fbtk_widget_t *p, int x, int y, int w, int h, colour fg,
                                          colour bg, fbtk_callback cb, void *ctx)
{
    return seen(__real_fbtk_create_hscroll(p, x, y, w, h, map(fg), map(bg), cb, ctx));
}

fbtk_widget_t *__real_fbtk_create_vscroll(fbtk_widget_t *, int, int, int, int, colour, colour,
                                          fbtk_callback, void *);
fbtk_widget_t *__wrap_fbtk_create_vscroll(fbtk_widget_t *p, int x, int y, int w, int h, colour fg,
                                          colour bg, fbtk_callback cb, void *ctx)
{
    return seen(__real_fbtk_create_vscroll(p, x, y, w, h, map(fg), map(bg), cb, ctx));
}

fbtk_widget_t *__real_fbtk_create_bitmap(fbtk_widget_t *, int, int, int, int, colour,
                                         struct fbtk_bitmap *);
fbtk_widget_t *__wrap_fbtk_create_bitmap(fbtk_widget_t *p, int x, int y, int w, int h, colour c,
                                         struct fbtk_bitmap *image)
{
    return seen(__real_fbtk_create_bitmap(p, x, y, w, h, map(c), image));
}

fbtk_widget_t *__real_fbtk_create_button(fbtk_widget_t *, int, int, int, int, colour,
                                         struct fbtk_bitmap *, fbtk_callback, void *);
fbtk_widget_t *__wrap_fbtk_create_button(fbtk_widget_t *p, int x, int y, int w, int h, colour c,
                                         struct fbtk_bitmap *image, fbtk_callback click, void *pw)
{
    return seen(__real_fbtk_create_button(p, x, y, w, h, map(c), image, click, pw));
}

fbtk_widget_t *__real_fbtk_create_text(fbtk_widget_t *, int, int, int, int, colour, colour, bool);
fbtk_widget_t *__wrap_fbtk_create_text(fbtk_widget_t *p, int x, int y, int w, int h, colour bg,
                                       colour fg, bool outline)
{
    return seen(__real_fbtk_create_text(p, x, y, w, h, map(bg), map(fg), outline));
}

fbtk_widget_t *__real_fbtk_create_text_button(fbtk_widget_t *, int, int, int, int, colour, colour,
                                              fbtk_callback, void *);
fbtk_widget_t *__wrap_fbtk_create_text_button(fbtk_widget_t *p, int x, int y, int w, int h,
                                              colour bg, colour fg, fbtk_callback click, void *pw)
{
    return seen(__real_fbtk_create_text_button(p, x, y, w, h, map(bg), map(fg), click, pw));
}

fbtk_widget_t *__real_fbtk_create_writable_text(fbtk_widget_t *, int, int, int, int, colour, colour,
                                                bool, fbtk_enter_t, void *);
fbtk_widget_t *__wrap_fbtk_create_writable_text(fbtk_widget_t *p, int x, int y, int w, int h,
                                                colour bg, colour fg, bool outline,
                                                fbtk_enter_t enter, void *pw)
{
    fbtk_widget_t *t = seen(__real_fbtk_create_writable_text(p, x, y, w, h, map(bg), map(fg),
                                                             outline, enter, pw));
    leptos_text_keys(t);                /* Delete, and no junk from other keys */
    return t;
}
