/*
 * simdriver: drives an app in the simulator from a script, for tests.
 *
 *   simkernel siminit --app FOLDER --driver simdriver      (make sim-check)
 *
 * siminit starts it beside the app, as root, with the app's pid and mount
 * point; it reads <mount>/driver.txt, or the PC's file $LEPTOS_SIM_SCRIPT
 * if it is set (the devkit's leptos-sim --test), and does what each line
 * says:
 *
 *   wait              until a window is active that was not when the last
 *                     key went (a dialog opened, or another took its place)
 *                     and it has held still for 300 ms (10 s at most)
 *   type TEXT         type it (US keys: letters, digits, space, . , - / _ :)
 *   key NAME          enter, esc, tab, backspace, up, down, left, right,
 *                     home, end, delete, or a character; with ctrl+, alt+
 *                     and shift+ before it: ctrl+c, ctrl+shift+v
 *   drag X1 Y1 X2 Y2  the left button pressed at X1 Y1 and let go at X2 Y2,
 *                     in pixels from the active window's corner
 *   clip TEXT         put TEXT on the clipboard
 *   clipped TEXT      PASS if the clipboard holds TEXT
 *   sleep MS
 *   shot NAME         the screen, as $LEPTOS_SIM_SHOTS/NAME.png
 *   file PATH TEXT    PASS if the file holds TEXT (and a newline at most)
 *   rm PATH           delete it, if it is there (a clean start)
 *
 * Blank lines and lines starting with # are skipped. PASS/FAIL lines; the
 * exit code is the failures.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <rat/fs.h>
#include <rat/input.h>
#include <rat/window.h>
#include "clip.h"
#include "fs.h"
#include "gfx.h"
#include "rat.h"
#include "simport.h"
#include "simpng.h"

static int failures;

static void check(int ok, const char *what)
{
    printf("%s simdriver: %s\n", ok ? "PASS" : "FAIL", what);
    fflush(stdout);
    if (!ok)
        failures++;
}

/* ---- the screen -------------------------------------------------------- */

/* A picture of the active window (which = WIN_SHOT_ACTIVE) or the screen. */
struct shot {
    int w, h;
    uint32_t *px;
};

static int take(int which, struct shot *s)
{
    free(s->px);
    *s = (struct shot){ 0 };
    int w = 0, h = 0;
    if (gfx_screenshot_size(which, &w, &h) != 0 || w <= 0 || h <= 0)
        return -1;
    s->px = malloc((size_t)w * (size_t)h * 4);
    if (!s->px || gfx_screenshot(which, s->px, (size_t)w * (size_t)h, &s->w, &s->h) != 0) {
        free(s->px);
        *s = (struct shot){ 0 };
        return -1;
    }
    return 0;
}

static int same(const struct shot *a, const struct shot *b)
{
    return a->w == b->w && a->h == b->h &&
           (!a->px || !memcmp(a->px, b->px, (size_t)a->w * (size_t)a->h * 4));
}

static struct shot acted;               /* the active window when the last key went */

static int wait_window(void)
{
    struct shot now = { 0 }, still = { 0 };
    int still_ms = 0;
    for (int t = 0; t < 10000; t += 50) {
        if (take(WIN_SHOT_ACTIVE, &now) == 0 && !same(&now, &acted)) {
            if (same(&now, &still)) {
                if ((still_ms += 50) >= 300) {
                    free(now.px);
                    free(still.px);
                    return 1;
                }
            } else {
                free(still.px);
                still = (struct shot){ now.w, now.h, malloc((size_t)now.w * (size_t)now.h * 4) };
                if (still.px)
                    memcpy(still.px, now.px, (size_t)now.w * (size_t)now.h * 4);
                still_ms = 0;
            }
        } else {
            still_ms = 0;
        }
        sys_sleep(50);
    }
    free(now.px);
    free(still.px);
    return 0;
}

/* ---- the keyboard ------------------------------------------------------ */

static int64_t input;

static void key_ext(uint8_t code, int extended, int pressed)
{
    struct input_feed f = { .kind = INPUT_FEED_KEY, .scancode = code,
                            .extended = (uint8_t)extended, .pressed = (uint8_t)pressed };
    int64_t st;
    sys_call((uint64_t)input, &f, sizeof f, &st, sizeof st);
    sys_sleep(15);
}

static void key(uint8_t code, int pressed) { key_ext(code, 0, pressed); }

static void buttons(uint8_t down)
{
    struct input_feed f = { .kind = INPUT_FEED_MOUSE };
    f.mouse.buttons = down;
    int64_t st;
    sys_call((uint64_t)input, &f, sizeof f, &st, sizeof st);
    sys_sleep(30);
}

/* The pointer to x, y from the active window's corner. */
static void point(int x, int y)
{
    int64_t display = sys_lookup("display");
    struct win_shot_request q = { .op = WIN_SHOT, .what = WIN_SHOT_ACTIVE };
    struct win_shot_reply r = { .status = -1 };
    int sw = 0, sh = 0;
    gfx_screenshot_size(WIN_SHOT_SCREEN, &sw, &sh);
    if (display < 0 || sys_call((uint64_t)display, &q, sizeof q, &r, sizeof r) < 0 || r.status < 0 || sw < 2 || sh < 2)
        return;
    struct win_pointer_request p = {        /* rounded up: the server rounds down */
        .op = WIN_POINTER,
        .x = (uint32_t)(((uint64_t)(r.x + x) * WIN_POINTER_RANGE + (uint64_t)sw - 2) / (uint64_t)(sw - 1)),
        .y = (uint32_t)(((uint64_t)(r.y + y) * WIN_POINTER_RANGE + (uint64_t)sh - 2) / (uint64_t)(sh - 1)),
    };
    struct win_pointer_reply pr;
    sys_call((uint64_t)display, &p, sizeof p, &pr, sizeof pr);
    sys_sleep(30);
}

static void press(uint8_t code, int shift)
{
    if (!acted.px)
        take(WIN_SHOT_ACTIVE, &acted);  /* what `wait` waits to see change */
    if (shift)
        key(0x2A, 1);
    key(code, 1);
    key(code, 0);
    if (shift)
        key(0x2A, 0);
}

/* A character's PC set-1 scancode (US layout), and whether it needs Shift. */
static int scancode(char c, int *shift)
{
    static const char *const rows[] = { "1234567890-=", "qwertyuiop[]", "asdfghjkl;'", "zxcvbnm,./" };
    static const char *const shifted[] = { "!@#$%^&*()_+", "QWERTYUIOP{}", "ASDFGHJKL:\"", "ZXCVBNM<>?" };
    static const int first[] = { 0x02, 0x10, 0x1E, 0x2C };
    if (c == ' ') {
        *shift = 0;
        return 0x39;
    }
    if (c == '\\' || c == '|' || c == '`' || c == '~') {   /* the keys off the rows */
        *shift = c == '|' || c == '~';
        return c == '\\' || c == '|' ? 0x2B : 0x29;
    }
    for (int r = 0; r < 4; r++) {
        const char *p = strchr(rows[r], c);
        if (p && c) {
            *shift = 0;
            return first[r] + (int)(p - rows[r]);
        }
        p = strchr(shifted[r], c);
        if (p && c) {
            *shift = 1;
            return first[r] + (int)(p - shifted[r]);
        }
    }
    return -1;
}

static const struct { const char *name; uint8_t code, extended; } named[] = {
    { "enter", 0x1C, 0 }, { "esc", 0x01, 0 }, { "tab", 0x0F, 0 }, { "backspace", 0x0E, 0 },
    { "up", 0x48, 0 }, { "down", 0x50, 0 }, { "left", 0x4B, 1 }, { "right", 0x4D, 1 },
    { "home", 0x47, 1 }, { "end", 0x4F, 1 }, { "delete", 0x53, 1 },
};

/* "ctrl+shift+v": 0, or -1 if there is no such key. */
static int chord(const char *name)
{
    static const struct { const char *name; uint8_t code; } mods[] = {
        { "ctrl+", 0x1D }, { "alt+", 0x38 }, { "shift+", 0x2A },
    };
    unsigned held = 0;
    for (size_t i = 0; i < 3; i++)
        if (!strncmp(name, mods[i].name, strlen(mods[i].name)) && name[strlen(mods[i].name)]) {
            held |= 1u << i;
            name += strlen(mods[i].name);
            i = (size_t)-1;                 /* the next one, in any order */
        }
    int code = -1, extended = 0, shift = 0;
    for (size_t i = 0; i < sizeof named / sizeof named[0]; i++)
        if (!strcmp(name, named[i].name)) {
            code = named[i].code;
            extended = named[i].extended;
        }
    if (code < 0 && name[0] && !name[1])
        code = scancode(name[0], &shift);
    if (code < 0)
        return -1;
    if (shift)
        held |= 4;
    if (!acted.px)
        take(WIN_SHOT_ACTIVE, &acted);
    for (int i = 0; i < 3; i++)
        if (held & 1u << i)
            key(mods[i].code, 1);
    key_ext((uint8_t)code, extended, 1);
    key_ext((uint8_t)code, extended, 0);
    for (int i = 2; i >= 0; i--)
        if (held & 1u << i)
            key(mods[i].code, 0);
    return 0;
}

/* ---- the script -------------------------------------------------------- */

static int file_holds(const char *path, const char *want)
{
    struct fs_stat st;
    int64_t h = fs_open(path, FS_READ_ACCESS, 0, &st);
    if (h < 0)
        return 0;
    char buf[512] = { 0 };
    int64_t n = fs_read((uint32_t)h, 0, buf, sizeof buf - 1);
    fs_close((uint32_t)h);
    if (n < 0)
        return 0;
    if (n > 0 && buf[n - 1] == '\n')
        buf[--n] = '\0';
    return !strcmp(buf, want);
}

static void step(char *line, int number)
{
    char *arg = strchr(line, ' ');
    if (arg)
        *arg++ = '\0';
    char what[160];
    if (!strcmp(line, "wait")) {
        snprintf(what, sizeof what, "line %d: a window to act on", number);
        check(wait_window(), what);
        free(acted.px);
        acted = (struct shot){ 0 };
    } else if (!strcmp(line, "type") && arg) {
        for (const char *c = arg; *c; c++) {
            int shift, code = scancode(*c, &shift);
            if (code >= 0)
                press((uint8_t)code, shift);
        }
    } else if (!strcmp(line, "key") && arg) {
        if (chord(arg) != 0) {
            snprintf(what, sizeof what, "line %d: no key '%.40s'", number, arg);
            check(0, what);
        }
    } else if (!strcmp(line, "drag") && arg) {
        int at[4];
        if (sscanf(arg, "%d %d %d %d", &at[0], &at[1], &at[2], &at[3]) == 4) {
            point(at[0], at[1]);
            buttons(INPUT_BUTTON_LEFT);
            point(at[2], at[3]);
            buttons(0);
        } else {
            snprintf(what, sizeof what, "line %d: drag X1 Y1 X2 Y2", number);
            check(0, what);
        }
    } else if (!strcmp(line, "clip") && arg) {
        snprintf(what, sizeof what, "line %d: the clipboard", number);
        if (clip_set_text(arg, strlen(arg)) < 0)
            check(0, what);
    } else if (!strcmp(line, "clipped") && arg) {
        static char held[CLIP_TEXT_MAX + 1];
        int64_t n = clip_get_text(held, sizeof held);
        snprintf(what, sizeof what, "the clipboard holds \"%.60s\"", arg);
        check(n >= 0 && !strcmp(held, arg), what);
        if (n < 0 || strcmp(held, arg))
            printf("simdriver: it holds (%lld) \"%.200s\"\n", (long long)n, n < 0 ? "" : held);
    } else if (!strcmp(line, "sleep") && arg) {
        sys_sleep((uint64_t)strtoul(arg, NULL, 10));
    } else if (!strcmp(line, "shot") && arg) {
        struct shot s = { 0 };
        const char *dir = getenv("LEPTOS_SIM_SHOTS");
        if (dir && take(WIN_SHOT_SCREEN, &s) == 0) {
            char path[512];
            snprintf(path, sizeof path, "%s/%s.png", dir, arg);
            simpng_write(path, s.px, s.w, s.h, s.w);
        }
        free(s.px);
    } else if (!strcmp(line, "rm") && arg) {
        int64_t r = fs_delete(arg);
        snprintf(what, sizeof what, "rm %.60s", arg);
        if (r < 0 && r != RAT_ENOENT)
            check(0, what);
    } else if (!strcmp(line, "file") && arg) {
        char *text = strchr(arg, ' ');
        if (text)
            *text++ = '\0';
        snprintf(what, sizeof what, "%.60s holds \"%.60s\"", arg, text ? text : "");
        check(file_holds(arg, text ? text : ""), what);
    } else {
        snprintf(what, sizeof what, "line %d: cannot do '%.40s'", number, line);
        check(0, what);
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: simdriver <app pid> <mount>\n");
        return 1;
    }
    input = sys_lookup("input");
    static char script[16384];
    int64_t n;
    const char *pc = getenv("LEPTOS_SIM_SCRIPT");
    if (pc && *pc) {
        FILE *f = fopen(pc, "rb");             /* on the PC, not in LeptOS */
        n = f ? (int64_t)fread(script, 1, sizeof script - 1, f) : -1;
        if (f)
            fclose(f);
        check(n > 0, "the script (LEPTOS_SIM_SCRIPT)");
    } else {
        char path[300];
        snprintf(path, sizeof path, "%s/driver.txt", argv[2]);
        int64_t h = fs_open(path, FS_READ_ACCESS, 0, NULL);
        n = h < 0 ? h : fs_read((uint32_t)h, 0, script, sizeof script - 1);
        if (h >= 0)
            fs_close((uint32_t)h);
        check(n > 0, "the app's driver.txt");
    }
    if (n <= 0)
        return failures;
    script[n] = '\0';

    int number = 0;
    for (char *p = script, *line; (line = strsep(&p, "\n")); ) {
        number++;
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\r' || line[len - 1] == ' '))
            line[--len] = '\0';
        if (len && line[0] != '#')
            step(line, number);
    }
    printf("simdriver: %d failure(s)\n", failures);
    return failures;
}
