/*
 * modetest - boot checks of screen modes (rat/window.h: WIN_MODES,
 * WIN_SET_MODE, WIN_EVENT_SCREEN; docs/display.md).
 *
 * It opens a small window near the right edge, then switches the screen to
 * 800x600 and to 1280x1024 and back, and checks at each step:
 *   - WIN_SET_MODE says yes, and WIN_MODES then reports the new mode;
 *   - the window gets WIN_EVENT_SCREEN with the new usable area, which
 *     WIN_SCREEN also reports;
 *   - after the shrink, the window was moved back on screen (WIN_EVENT_MOVED).
 * A mode the display cannot show is refused and changes nothing.
 *
 * At each mode it prints "modetest: showing WxH" and waits a few seconds,
 * so a script watching the serial log can take a screenshot. On a display
 * with one mode only (no driver for the card) it checks just that and
 * says SKIP for the rest. Root only (WIN_SET_MODE): in the tests pack's sbin.
 */

#include "rat.h"
#include "gfx.h"
#include <rat/window.h>
#include "fs.h"
#include "displaycfg.h"

#define HOLD_MS 15000               /* time for a screenshot (the serial log comes in bursts) */

static int failures;
static int strip;                   /* the strip's height: whole screen - usable area */

static void check(int ok, const char *what)
{
    char line[160];
    rat_snprintf(line, sizeof line, "modetest: %s %s\n", ok ? "PASS" : "FAIL", what);
    print(line);
    failures += !ok;
}

static int has_mode(const struct win_modes_reply *mr, int w, int h)
{
    for (uint32_t i = 0; i < mr->count; i++)
        if (mr->mode[i].width == w && mr->mode[i].height == h)
            return 1;
    return 0;
}

/* The next WIN_EVENT_SCREEN for the window, within 3 seconds; 0 = none. */
static int wait_screen(struct gfx_window *win, int *sw, int *sh)
{
    uint64_t end = (uint64_t)sys_clock() / 1000000 + 3000;
    for (;;) {
        uint64_t now = (uint64_t)sys_clock() / 1000000;
        if (now >= end)
            return 0;
        struct gfx_event ev;
        gfx_wait_timeout(win, &ev, end - now);
        if (ev.type == WIN_EVENT_SCREEN) {
            *sw = ev.width;
            *sh = ev.height;
            return 1;
        }
        if (ev.type == GFX_EVENT_TIMEOUT)
            return 0;
    }
}

static void switch_to(struct gfx_window *win, int w, int h)
{
    char what[96];
    int r = gfx_set_screen_mode(w, h);
    rat_snprintf(what, sizeof what, "switch to %dx%d (%d)", w, h, r);
    check(r == 0, what);

    static struct win_modes_reply mr;
    gfx_screen_modes(&mr);
    rat_snprintf(what, sizeof what, "WIN_MODES now says %dx%d", (int)mr.width, (int)mr.height);
    check(mr.width == w && mr.height == h, what);

    int sw = 0, sh = 0;
    int got = wait_screen(win, &sw, &sh);
    rat_snprintf(what, sizeof what, "WIN_EVENT_SCREEN: %dx%d usable", sw, sh);
    check(got && sw == w && sh == h - strip, what);
    gfx_screen_size(&sw, &sh);
    rat_snprintf(what, sizeof what, "WIN_SCREEN: %dx%d usable", sw, sh);
    check(sw == w && sh == h - strip, what);

    rat_snprintf(what, sizeof what, "modetest: showing %dx%d\n", w, h);
    print(what);
    sys_sleep(HOLD_MS);
}

int main(void)
{
    static struct win_modes_reply mr;
    int r = gfx_screen_modes(&mr);
    check(r == 0 && mr.count >= 1, "WIN_MODES answers");
    if (r != 0)
        return 1;
    int start_w = mr.width, start_h = mr.height;
    int sw, sh;
    gfx_screen_size(&sw, &sh);
    strip = start_h - sh;
    char line[160];
    rat_snprintf(line, sizeof line, "modetest: %u modes, now %dx%d (strip %d)\n",
                 mr.count, start_w, start_h, strip);
    print(line);
    check(has_mode(&mr, start_w, start_h) || mr.count == 1, "the mode it is in is in the list");
    r = (int)sys_display_geometry(800, 600, 3200);
    rat_snprintf(line, sizeof line, "SYS_DISPLAY_GEOMETRY is the display server's only (%d)", r);
    check(r == RAT_EPERM, line);

    if (mr.count < 2 || !has_mode(&mr, 800, 600) || !has_mode(&mr, 1280, 1024)) {
        print("modetest: SKIP the rest: the display has no driver that sets modes\n");
        return failures ? 1 : 0;
    }

    /* A window near the right edge: 800x600 leaves it off screen. */
    struct gfx_window win;
    r = gfx_open_at(&win, start_w - 150, 300, 140, 40, "modetest");
    check(r == 0, "a window to hear the events");
    if (r != 0)
        return 1;
    gfx_fill(&win, 0, 0, 140, 40, 0x336699);
    gfx_text(&win, 8, 12, "modetest", 0xFFFFFF, 2);
    gfx_show(&win);

    switch_to(&win, 800, 600);
    rat_snprintf(line, sizeof line, "the window was moved back on screen (x %d)", win.x);
    check(win.x <= 800 - 40, line);

    switch_to(&win, 1280, 1024);

    r = gfx_set_screen_mode(5000, 5000);
    gfx_screen_modes(&mr);
    rat_snprintf(line, sizeof line, "5000x5000 refused (%d), still %dx%d", r, (int)mr.width, (int)mr.height);
    check(r < 0 && mr.width == 1280 && mr.height == 1024, line);

    /* The settings file (lib/displaycfg.c), as the desktop and the greeter
       use it: written, read back, applied. */
    struct display_settings ds = { .width = 800, .height = 600, .lock_after = 15 }, back;
    r = display_settings_save("/tmp/modetest-display", &ds);
    check(r == 0 && display_settings_load("/tmp/modetest-display", &back) == 0 &&
              back.width == 800 && back.height == 600 && back.lock_after == 15,
          "displaycfg: 800x600 and lock after 15 minutes written and read back");

    /* WIN_IDLE: the time since the last key or mouse movement (the desktop's
       idle lock). Nobody types during the boot: a few seconds at least. */
    uint64_t idle = 0, idle2 = 0;
    int ir = gfx_idle_ms(&idle);
    sys_sleep(50);
    int ir2 = gfx_idle_ms(&idle2);
    rat_snprintf(line, sizeof line, "WIN_IDLE: idle %lu ms, then %lu ms", (unsigned long)idle, (unsigned long)idle2);
    check(ir == 0 && ir2 == 0 && idle2 >= idle + 40, line);
    r = display_settings_apply(&back);
    gfx_screen_modes(&mr);
    check(r == 0 && mr.width == 800 && mr.height == 600, "displaycfg: applied, the screen is 800x600");
    int dw, dh;
    wait_screen(&win, &dw, &dh);            /* its WIN_EVENT_SCREEN, before the next */
    fs_delete("/tmp/modetest-display");
    struct display_settings none;
    check(display_settings_load("/tmp/modetest-display", &none) < 0 && none.width == 0 &&
              display_settings_apply(&none) == 0,
          "displaycfg: no file is no mode, and applying it changes nothing");

    switch_to(&win, start_w, start_h);
    gfx_close(&win);

    print(failures ? "modetest: FAILED\n" : "modetest: all passed\n");
    return failures ? 1 : 0;
}
