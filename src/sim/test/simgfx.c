/*
 * simgfx: the simulator's screen, tested through libgfx.
 *
 *   simkernel siminit simgfx OUTDIR       (make sim-check)
 *
 * A window from the real libgfx on the real display server: its pixels
 * and frame on the screen (WIN_SHOT), keys fed to inputd as simscreen
 * feeds them, the pointer placed and clicked as simscreen does, a screen
 * mode change, and simscreen's own picture against the framebuffer.
 * Screenshots go to OUTDIR as PNGs, to look at. Runs as root (it feeds
 * inputd). PASS/FAIL lines; the exit code is the number of failures.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gfx.h"
#include "rat.h"
#include <rat/input.h>
#include <rat/window.h>
#include "simpng.h"
#include "simscreen.h"

static int failures;
static const char *outdir = ".";

static void check(int ok, const char *what)
{
    printf("%s simgfx: %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok)
        failures++;
}

static uint32_t *shot;
static int shot_w, shot_h;

/* The whole screen now, also saved as OUTDIR/name.png. */
static int take(const char *name)
{
    int w = 0, h = 0;
    if (gfx_screenshot_size(WIN_SHOT_SCREEN, &w, &h) != 0 || w <= 0 || h <= 0)
        return -1;
    free(shot);
    shot = malloc((size_t)w * (size_t)h * 4);
    if (!shot || gfx_screenshot(WIN_SHOT_SCREEN, shot, (size_t)w * (size_t)h, &shot_w, &shot_h) != 0)
        return -1;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.png", outdir, name);
    simpng_write(path, shot, shot_w, shot_h, shot_w);
    return 0;
}

static uint32_t at(int x, int y)
{
    if (!shot || x < 0 || y < 0 || x >= shot_w || y >= shot_h)
        return 0xDEADBEEF;
    return shot[(size_t)y * (size_t)shot_w + (size_t)x] & 0xFFFFFF;
}

static int64_t input_pid;

static void feed_key(uint8_t code, int extended, int pressed)
{
    struct input_feed f = { .kind = INPUT_FEED_KEY, .scancode = code,
                            .extended = (uint8_t)extended, .pressed = (uint8_t)pressed };
    int64_t st;
    sys_call((uint64_t)input_pid, &f, sizeof f, &st, sizeof st);
}

static void feed_buttons(uint8_t buttons)
{
    struct input_feed f = { .kind = INPUT_FEED_MOUSE };
    f.mouse.buttons = buttons;
    int64_t st;
    sys_call((uint64_t)input_pid, &f, sizeof f, &st, sizeof st);
}

/* The whole screen's size (gfx_screen_size is the part below the strip). */
static void full_size(int *sw, int *sh)
{
    *sw = *sh = 0;
    gfx_screenshot_size(WIN_SHOT_SCREEN, sw, sh);
}

static void place(struct gfx_window *w, int x, int y)
{
    int sw = 0, sh = 0;
    full_size(&sw, &sh);
    struct win_pointer_request q = {
        .op = WIN_POINTER,
        .x = (uint32_t)((uint64_t)x * WIN_POINTER_RANGE / (uint64_t)(sw - 1)),
        .y = (uint32_t)((uint64_t)y * WIN_POINTER_RANGE / (uint64_t)(sh - 1)),
    };
    struct win_pointer_reply r;
    sys_call(w->display, &q, sizeof q, &r, sizeof r);
}

/* The next event of `type` for w (others are skipped), within 2 s. */
static int next(struct gfx_window *w, int type, struct gfx_event *ev)
{
    for (int i = 0; i < 20; i++) {
        gfx_wait_timeout(w, ev, 100);
        if (ev->type == type)
            return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc >= 2)
        outdir = argv[1];
    int sw = 0, sh = 0, uw = 0, uh = 0;
    full_size(&sw, &sh);
    check(sw == 1024 && sh == 768 && gfx_screen_size(&uw, &uh) == 0 && uw == 1024 &&
          uh > 700 && uh < 768, "the screen is simscreen's, 1024x768 (the strip above)");

    struct gfx_window w;
    check(gfx_open_at(&w, 120, 140, 320, 200, "simgfx") == 0, "gfx_open_at");
    gfx_fill(&w, 0, 0, 160, 200, 0xFF0000);
    gfx_fill(&w, 160, 0, 160, 200, 0x0000FF);
    gfx_fill(&w, 20, 150, 280, 30, 0xFFFFFF);
    gfx_text(&w, 28, 158, "LeptOS simulator", 0x000000, 2);
    gfx_show(&w);
    sys_sleep(300);

    check(take("simgfx-window") == 0 && shot_w == 1024 && shot_h == 768, "a screenshot (WIN_SHOT)");
    check(at(w.x + 10, w.y + 10) == 0xFF0000 && at(w.x + 310, w.y + 10) == 0x0000FF,
          "the window's pixels, where the server put it");
    uint32_t bar = at(w.x + 60, w.y - 8), outside = at(w.x - 40, w.y + 100);
    check(bar != 0xFF0000 && bar != 0x0000FF && bar != outside,
          "the server drew its frame (the title bar above the content)");
    int text = 0;
    for (int x = w.x + 20; x < w.x + 300; x++)
        for (int y = w.y + 150; y < w.y + 180; y++)
            text += at(x, y) == 0x000000;
    check(text > 50, "the text");

    /* simscreen's own picture: what SDL drew, against the framebuffer. */
    int64_t screen = sys_lookup(SIMSCREEN_NAME);
    struct rat_message m = { .type = SIMSCREEN_CAPTURE };
    sys_send((uint64_t)screen, &m);
    int64_t differ = -2;
    for (int i = 0; i < 40 && differ == -2; i++)
        if (sys_receive_timeout(&m, 100) == screen && m.type == SIMSCREEN_CAPTURED)
            memcpy(&differ, m.data, sizeof differ);
    printf("  simscreen: %lld pixels differ\n", (long long)differ);
    check(differ >= 0 && differ < 1024 * 768 / 200,
          "simscreen shows the framebuffer (the pointer aside)");

    /* Keys: fed to inputd by place, typed by LeptOS's layout. */
    input_pid = sys_lookup("input");
    struct gfx_event ev;
    feed_key(0x1E, 0, 1);
    feed_key(0x1E, 0, 0);
    check(next(&w, WIN_EVENT_KEY, &ev) && ev.key.pressed && ev.key.ch == 'a',
          "a key fed to inputd reaches the window: a");
    feed_key(0x2A, 0, 1);
    feed_key(0x1E, 0, 1);
    feed_key(0x1E, 0, 0);
    feed_key(0x2A, 0, 0);
    int big = 0;
    for (int i = 0; i < 6 && !big; i++)
        big = next(&w, WIN_EVENT_KEY, &ev) && ev.key.pressed && ev.key.ch == 'A';
    check(big, "Shift and a: A");
    feed_key(0x48, 1, 1);
    feed_key(0x48, 1, 0);
    int up = 0;
    for (int i = 0; i < 6 && !up; i++)
        up = next(&w, WIN_EVENT_KEY, &ev) && ev.key.pressed && ev.key.extended &&
             ev.key.scancode == 0x48;
    check(up, "an E0 key: Up");

    /* The pointer: placed as simscreen places it, then a click. */
    place(&w, w.x + 40, w.y + 30);
    feed_buttons(INPUT_BUTTON_LEFT);
    feed_buttons(0);
    int click = 0;
    for (int i = 0; i < 10 && !click; i++)
        click = next(&w, WIN_EVENT_MOUSE, &ev) && ev.kind == WIN_MOUSE_PRESS &&
                ev.x >= 38 && ev.x <= 42 && ev.y >= 28 && ev.y <= 32;
    check(click, "the pointer placed, a click where it is");

    /* A screen mode: simscreen gets a new framebuffer. */
    check(gfx_set_screen_mode(800, 600) == 0, "set the screen mode to 800x600");
    sys_sleep(300);
    full_size(&sw, &sh);
    check(sw == 800 && sh == 600, "the screen is 800x600");
    check(take("simgfx-800x600") == 0 && shot_w == 800 && shot_h == 600, "a screenshot at 800x600");
    m = (struct rat_message){ .type = SIMSCREEN_CAPTURE };
    sys_send((uint64_t)screen, &m);
    differ = -2;
    for (int i = 0; i < 40 && differ == -2; i++)
        if (sys_receive_timeout(&m, 100) == screen && m.type == SIMSCREEN_CAPTURED)
            memcpy(&differ, m.data, sizeof differ);
    check(differ >= 0 && differ < 800 * 600 / 200, "simscreen follows the new mode");

    gfx_close(&w);
    printf("simgfx: %d failed\n", failures);
    return failures;
}
