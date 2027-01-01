/*
 * clock - a window with the time, the date and how long the system runs.
 *
 * The time comes from the rtc driver (a call) in the system's time zone
 * (lib/tzclock.c), the uptime from the kernel (sys_clock). The window
 * waits for events with a timeout: every 250 ms it asks for the time and
 * redraws only if the second has changed.
 * Its colours are the theme's clock_* colours. The time and the date are
 * written the user's language's way (lib/intlfmt.c: 3:04:05 PM, 15:04:05;
 * the long date, or a short one if that does not fit).
 */

#include "rat.h"
#include "libintl.h"
#include "gfx.h"
#include "fs.h"
#include "appearance.h"
#include "theme.h"
#include "userdir.h"
#include "tz.h"

#define _(s)  gettext(s)

#define WIDTH  260
#define HEIGHT 120

static struct gfx_window win;
static struct theme theme;          /* static: it is big */
static uint32_t c_background, c_time, c_dim;  /* from the theme */

/* s centred at y, at the biggest scale from `scale` down to `least` that
   fits the window; 0 if not even that does. */
static int centred(const char *s, int y, uint32_t color, int scale, int least)
{
    while (scale > least && gfx_text_width(&win, s, scale) > WIDTH - 12)
        scale--;
    int w = gfx_text_width(&win, s, scale);
    if (w > WIDTH - 4)
        return 0;
    gfx_text(&win, (WIDTH - w) / 2, y, s, color, scale);
    return 1;
}

static void draw(const struct intl_time *it, int have_time)
{
    char buf[96];
    gfx_fill(&win, 0, 0, WIDTH, HEIGHT, c_background);

    if (have_time) {
        centred(intl_time_str(buf, sizeof buf, it, 1), 14, c_time, 6, 3);
        /* The weekday from the date: the RTC's own register is often wrong. */
        if (!centred(intl_date_long(buf, sizeof buf, it), 72, c_dim, 2, 1))
            centred(intl_strftime(buf, sizeof buf, "%a %x", it), 72, c_dim, 2, 1);
    } else {
        gfx_text(&win, 20, 30, _("no rtc driver"), c_time, 3);
    }

    uint64_t up = (uint64_t)sys_clock() / 1000000000;
    rat_snprintf(buf, sizeof(buf), _("up %lu:%02lu:%02lu"), up / 3600, up / 60 % 60, up % 60);
    centred(buf, 100, c_dim, 1, 1);
}

/* The theme's colours: the theme `codename` (from WIN_EVENT_LOOK), or with
   NULL the one in the appearance file (the built-in ones if none). */
static void load_colors(const char *codename)
{
    struct appearance look;
    appearance_defaults(&look);
    char home[256], path[FS_PATH_MAX];
    if (!codename && user_home(home, sizeof home)) {
        rat_snprintf(path, sizeof path, "%s/.config/appearance", home);
        appearance_load(path, &look);
    }
    theme_open(&theme, codename ? codename : look.theme_name);
    c_background = theme_color(&theme, THEME_C_CLOCK_BACKGROUND);
    c_time = theme_color(&theme, THEME_C_CLOCK_TIME);
    c_dim = theme_color(&theme, THEME_C_CLOCK_DIM);
}

int main(void)
{
    /* Its words: the pack's own catalogs (domain = the pack's name). */
    bindtextdomain("clock", "/apps/clock/locale");
    textdomain("clock");
    load_colors(NULL);
    int sw = 1024, sh = 768;            /* the bottom right corner: the icons begin at the top left */
    gfx_screen_size(&sw, &sh);
    if (gfx_open_at(&win, sw - WIDTH - 24, sh - HEIGHT - 24, WIDTH, HEIGHT, _("Clock")) < 0)
        return 1;

    struct intl_time t = { 0 }, shown = { 0 };
    int have_time = 0;

    for (;;) {
        have_time = tz_clock_now(&t, 1) == 0;
        if (!have_time || memcmp(&t, &shown, sizeof(t)) != 0) {
            draw(&t, have_time);
            gfx_show(&win);
            shown = t;
        }

        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, 250);
        if (ev.type == WIN_EVENT_LOOK) {        /* the session's theme changed */
            load_colors(ev.theme);
            memset(&shown, 0, sizeof(shown));   /* so the next pass redraws */
        }
        if (ev.type == WIN_EVENT_CLOSE) {
            gfx_close(&win);
            return 0;
        }
    }
}
