/*
 * simcalc: the Calculator pack, run in the simulator and typed into.
 *
 *   simkernel siminit --lapp calc.lapp --driver simcalc     (make sim-check)
 *
 * siminit runs the pack as applaunch would (packfs at /apps/calc, /bin/lua
 * --pack, as jack) and starts this driver beside it, as root, with the
 * app's pid and mount point. It waits for the calculator's window, types
 * 12+30 and Enter as simscreen would feed the keys, then q, which quits
 * it. Screenshots go to $LEPTOS_SIM_SHOTS (calc-open.png, calc-sum.png),
 * to look at. PASS/FAIL lines; the exit code is the failures.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rat/fs.h>
#include <rat/input.h>
#include <rat/window.h>
#include "fs.h"
#include "gfx.h"
#include "rat.h"
#include "simpng.h"

#define C_DISP_BG 0x1b2530          /* calc.lua's display panel */

static int failures;

static void check(int ok, const char *what)
{
    printf("%s simcalc: %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok)
        failures++;
}

static uint32_t *shot;
static int shot_w, shot_h;

static int grab(void)
{
    int w = 0, h = 0;
    if (gfx_screenshot_size(WIN_SHOT_SCREEN, &w, &h) != 0 || w <= 0 || h <= 0)
        return -1;
    free(shot);
    shot = malloc((size_t)w * (size_t)h * 4);
    return shot && gfx_screenshot(WIN_SHOT_SCREEN, shot, (size_t)w * (size_t)h, &shot_w, &shot_h) == 0
           ? 0 : -1;
}

static void save(const char *name)
{
    const char *dir = getenv("LEPTOS_SIM_SHOTS");
    if (!dir || !shot)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/%s.png", dir, name);
    simpng_write(path, shot, shot_w, shot_h, shot_w);
}

/* Pixels of colour c on the screen now. */
static long count(uint32_t c)
{
    long n = 0;
    for (long i = 0; i < (long)shot_w * shot_h; i++)
        n += (shot[i] & 0xFFFFFF) == c;
    return n;
}

/* Wait (up to `ms`) until the calculator's display panel (220x54 at most)
   is on the screen (`shown`), or gone (!shown). */
static int wait_window(int shown, int ms)
{
    for (int t = 0; t < ms; t += 100) {
        if (grab() == 0 && (count(C_DISP_BG) > 200 * 40) == shown)
            return 1;
        sys_sleep(100);
    }
    return 0;
}

static int64_t input;

static void key(uint8_t code, int pressed)
{
    struct input_feed f = { .kind = INPUT_FEED_KEY, .scancode = code, .pressed = (uint8_t)pressed };
    int64_t st;
    sys_call((uint64_t)input, &f, sizeof f, &st, sizeof st);
    sys_sleep(20);
}

static void type(uint8_t code)
{
    key(code, 1);
    key(code, 0);
}

int main(int argc, char **argv)
{
    const char *mount = argc >= 3 ? argv[2] : "/apps/calc";
    char path[300];
    struct fs_stat st;
    snprintf(path, sizeof path, "%s/share/calc/calc.lua", mount);
    check(fs_stat(path, &st) == 0 && st.type == FS_TYPE_FILE && st.mode == 0444,
          "the pack's script, served by packfs (0444)");
    snprintf(path, sizeof path, "%s/manifest.json", mount);
    check(fs_open(path, FS_WRITE_ACCESS, 0, NULL) == RAT_EPERM, "a pack cannot be written");

    input = sys_lookup("input");
    check(wait_window(1, 15000), "the calculator's window is on the screen");
    save("calc-open");
    long display_before = count(C_DISP_BG);

    type(0x02);                         /* 1 */
    type(0x03);                         /* 2 */
    key(0x2A, 1);                       /* Shift + = : + */
    type(0x0D);
    key(0x2A, 0);
    type(0x04);                         /* 3 */
    type(0x0B);                         /* 0 */
    type(0x1C);                         /* Enter */
    sys_sleep(500);
    check(grab() == 0, "a screenshot after typing");
    save("calc-sum");
    check(count(C_DISP_BG) != display_before, "the display changed (12+30 = 42)");

    type(0x10);                         /* q: quit */
    check(wait_window(0, 5000), "q closes it");

    printf("simcalc: %d failure(s)\n", failures);
    return failures;
}
