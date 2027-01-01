/*
 * doomgeneric backend for LeptOS.
 *
 * doomgeneric (github.com/ozkl/doomgeneric, GPLv2) is the Doom engine with
 * all platform code reduced to six functions. This file implements those on
 * LeptOS: a libgfx window for the picture, its keyboard events and a game pad
 * (inputd's pad service) for input, and the rat system calls for time. Sound effects go to the playback service
 * (sound.c); music is not played yet. Achievements are watched from
 * outside the engine (achieve.c).
 *
 * F11 switches between the window and the full screen (gfx_scale: the
 * picture as big as it fits, its proportions kept); -fullscreen starts so.
 *
 * Doom's game data (a WAD) is not part of LeptOS: the user puts it in
 * ~/.local/share/doom (find_wad). Without it a message says so.
 *
 * What its Options menu sets is kept in ~/.config/doom ("name value" lines):
 * doomgeneric has the engine's own saving of it compiled out.
 *
 * Run:  doom [-iwad FILE] [the engine's other options]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <dirent.h>
#include <sys/stat.h>
#include <libintl.h>
#include "rat.h"
#include "gfx.h"
#include "doomgeneric.h"
#include "doomkeys.h"
#include "d_event.h"
#include "m_controls.h"
#include "doomstat.h"
#include "i_system.h"
#include "m_argv.h"
#include <rat/pad.h>
#include "achieve.h"

/* Doom's BSP renderer and savegame code recurse; give it room. The opt-in
   bigger stack (posix/posix.c) runs main() on an mmap'd stack this big. */
const size_t posix_stack_size = 4 * 1024 * 1024;

static struct gfx_window win;
static int full;                /* on the whole desktop area, not in a window */
static int bars;                /* the black beside the picture is to be drawn */

/* ------------------------------------------------------------------------ */
/* Keyboard: window events -> a queue DG_GetKey drains                      */
/* ------------------------------------------------------------------------ */
#define KEYQ 64
static struct { int pressed; unsigned char key; } keyq[KEYQ];
static int kq_head, kq_tail;
static unsigned char held[256];         /* the keys Doom thinks are down */

static void push_key(int pressed, unsigned char key)
{
    int next = (kq_tail + 1) % KEYQ;
    if (next == kq_head)
        return;                 /* full: drop it rather than block the game */
    keyq[kq_tail].pressed = pressed;
    keyq[kq_tail].key = key;
    kq_tail = next;
    held[key] = pressed != 0;
    if (pressed)
        achieve_key(key);
}

/* A LeptOS key -> a Doom key code (doomkeys.h). Arrows and the modifier keys
   are known by their scancode; the rest come through as ASCII, which is what
   Doom's menus want (y/n, letters, digits). In the game the row of digits
   chooses weapons, whatever the layout writes with it (French: & for 1);
   in the menu (a saved game's name) a key is what it writes. */
extern boolean chat_on;                 /* hu_stuff.c: typing to the others */

static unsigned char to_doom(const struct input_key *k)
{
    if (!k->extended && k->scancode >= 0x3B && k->scancode <= 0x44)
        return (unsigned char)(KEY_F1 + (k->scancode - 0x3B));      /* F1-F10 */
    if (!k->extended && k->scancode >= 0x02 && k->scancode <= 0x0B &&
        gamestate == GS_LEVEL && !menuactive && !chat_on)
        return k->scancode == 0x0B ? '0' : (unsigned char)('1' + (k->scancode - 0x02));
    if (k->extended) {
        switch (k->scancode) {
        case 0x48: return KEY_UPARROW;
        case 0x50: return KEY_DOWNARROW;
        case 0x4B: return KEY_LEFTARROW;
        case 0x4D: return KEY_RIGHTARROW;
        case 0x1D: return KEY_FIRE;         /* right Ctrl */
        case 0x38: return KEY_RALT;         /* right Alt */
        }
    }
    switch (k->scancode) {
    case 0x1D: return KEY_FIRE;             /* left Ctrl: fire */
    case 0x38: return KEY_RALT;             /* left Alt: strafe */
    case 0x2A: case 0x36: return KEY_RSHIFT;/* Shift: run */
    case 0x39: return KEY_USE;              /* Space: use/open */
    case 0x01: return KEY_ESCAPE;
    case 0x1C: return KEY_ENTER;
    case 0x0F: return KEY_TAB;
    case 0x0E: return KEY_BACKSPACE;
    }
    char a = k->ascii;
    if (a >= 'A' && a <= 'Z')
        a = (char)(a - 'A' + 'a');
    if (a >= ' ' && a < 127)
        return (unsigned char)a;            /* letters, digits, punctuation */
    return 0;
}

/* ------------------------------------------------------------------------ */
/* A game pad: inputd's pad service -> Doom's joystick events               */
/* ------------------------------------------------------------------------ */
/*
 * The first pad in the list is Doom's. A pad in the standard layout
 * (Xbox, PlayStation, ...):
 *
 *   left stick      move and strafe        right stick X   turn
 *   D-pad           move and turn (as the arrow keys)
 *   A, RT           fire (and select in the menu)
 *   B               strafe while held (and back in the menu)
 *   LT, L3          run                    X               use (doors)
 *   LB, RB          previous, next weapon  Start           the menu (Esc)
 *   Back / View     the map (Tab)          Y               the map too
 *
 * Doom's joystick buttons are numbered by its config (joyb_fire 0,
 * joyb_strafe 1, joyb_speed 2, joyb_use 3 by default); the weapons get 4
 * and 5 when its config has not bound them. A pad in a raw layout gives
 * its buttons 1-4 and its first two axes as they are.
 *
 * It asks for the state each frame (PAD_STATE) and for the list once a
 * second (a pad plugged in while Doom runs), never PAD_WATCH: those
 * messages would arrive among the window's events.
 */
#define PAD_DEAD 12000                  /* a stick this far off centre counts */

static int64_t input = -1;
static int pad_id = -1;
static uint32_t pad_serial, pad_flags;
static int64_t pad_listed;
static struct pad_raw pad_last;
static int pad_sent_buttons, pad_sent_x, pad_sent_y, pad_sent_strafe;

static int64_t pad_call(const void *req, size_t len, void *reply, size_t rlen)
{
    if (input < 0)
        input = sys_lookup("input");
    if (input < 0)
        return RAT_ENOENT;
    int64_t n = sys_call((uint64_t)input, req, len, reply, rlen);
    if (n < (int64_t)sizeof(int64_t)) {
        input = -1;
        return RAT_ENOENT;
    }
    return *(int64_t *)reply;
}

static void pad_pick(void)
{
    static struct pad_list l;
    struct pad_request rq = { .op = PAD_LIST };
    pad_id = -1;
    if (pad_call(&rq, sizeof rq, &l, sizeof l) < 0 || l.n == 0)
        return;
    pad_id = l.pad[0].id;
    pad_serial = l.pad[0].serial;
    pad_flags = l.pad[0].flags;
    memset(&pad_last, 0, sizeof pad_last);
    if (joybprevweapon < 0 && joybnextweapon < 0) {
        joybprevweapon = 4;
        joybnextweapon = 5;
    }
}

/* -1, 0 or 1: a stick axis past the dead zone. */
static int dir(int v)
{
    return v < -PAD_DEAD ? -1 : v > PAD_DEAD ? 1 : 0;
}

static void pad_key(uint32_t now, uint32_t before, uint32_t bit, unsigned char key)
{
    if ((now ^ before) & bit)
        push_key((now & bit) ? 1 : 0, key);
}

static void pad_poll(void)
{
    int64_t t = sys_clock();
    if (pad_id < 0 || t - pad_listed > 1000000000LL) {
        if (pad_id < 0)
            pad_pick();
        pad_listed = t;
    }
    if (pad_id < 0)
        return;
    struct pad_request rq = { .op = PAD_STATE, .id = (uint32_t)pad_id };
    struct pad_state s;
    if (pad_call(&rq, sizeof rq, &s, sizeof s) < 0 || s.serial != pad_serial) {
        pad_id = -1;                    /* gone: let everything go */
        memset(&s.raw, 0, sizeof s.raw);
    }
    const struct pad_raw *r = &s.raw;
    int buttons = 0, x, y, strafe;
    if (pad_flags & PAD_F_STANDARD) {
        uint32_t b = r->buttons;
        int trig_l = r->axis[PAD_AXIS_LT] > 0, trig_r = r->axis[PAD_AXIS_RT] > 0;
        if ((b & PAD_A) || trig_r)
            buttons |= 1 << 0;
        if (b & PAD_B)
            buttons |= 1 << 1;
        if ((b & PAD_LSTICK) || trig_l)
            buttons |= 1 << 2;
        if (b & PAD_X)
            buttons |= 1 << 3;
        if (b & PAD_LB)
            buttons |= 1 << 4;
        if (b & PAD_RB)
            buttons |= 1 << 5;
        x = dir(r->axis[PAD_AXIS_RX]);
        y = dir(r->axis[PAD_AXIS_LY]);
        strafe = dir(r->axis[PAD_AXIS_LX]);
        pad_key(b, pad_last.buttons, PAD_START, KEY_ESCAPE);
        pad_key(b, pad_last.buttons, PAD_BACK, KEY_TAB);
        pad_key(b, pad_last.buttons, PAD_Y, KEY_TAB);
    } else {
        buttons = (int)(r->buttons & 0x0F);
        x = dir(r->axis[0]);
        y = dir(r->axis[1]);
        strafe = 0;
    }
    if (r->hat & PAD_HAT_UP)
        y = -1;
    if (r->hat & PAD_HAT_DOWN)
        y = 1;
    if (r->hat & PAD_HAT_LEFT)
        x = -1;
    if (r->hat & PAD_HAT_RIGHT)
        x = 1;
    pad_last = *r;
    if (buttons == pad_sent_buttons && x == pad_sent_x && y == pad_sent_y &&
        strafe == pad_sent_strafe)
        return;
    pad_sent_buttons = buttons;
    pad_sent_x = x;
    pad_sent_y = y;
    pad_sent_strafe = strafe;
    event_t ev = { .type = ev_joystick, .data1 = buttons, .data2 = x, .data3 = y,
                   .data4 = strafe };
    D_PostEvent(&ev);
}

/* Let go of every key: their releases will go to another window. */
static void release_keys(void)
{
    for (int k = 0; k < 256; k++)
        if (held[k])
            push_key(0, (unsigned char)k);
}

/* A window of the picture's size, or one without a frame over the desktop
   area (below the strip at the top). 0, or a negative error. */
static int open_window(int whole)
{
    int w, h, r = -1;
    if (whole && gfx_screen_size(&w, &h) == 0)
        r = gfx_open_plain(&win, 0, WIN_STRIP_HEIGHT, w, h, "DOOM");
    full = r == 0;
    if (r != 0)
        r = gfx_open(&win, DOOMGENERIC_RESX, DOOMGENERIC_RESY, "DOOM");
    bars = 1;
    if (r == 0)
        gfx_request_focus(&win);        /* a new window has no keyboard focus */
    return r;
}

static void toggle_full(void)
{
    release_keys();
    gfx_close(&win);
    if (open_window(!full) != 0) {
        fprintf(stderr, "doom: the display gave no window\n");
        sys_exit(1);
    }
}

/* A key of the window. What a key was when it went down is what is let go
   when it comes up: a release has no letter with it, and Shift or the menu
   may have changed what the key means. */
static void key_event(const struct input_key *k)
{
    static unsigned char sent[256];
    unsigned char *s = &sent[(k->scancode & 0x7F) | (k->extended ? 0x80 : 0)];
    if (k->pressed) {
        unsigned char dk = to_doom(k);
        if (*s && *s != dk)
            push_key(0, *s);
        *s = dk;
        if (dk)
            push_key(1, dk);
    } else if (*s) {
        push_key(0, *s);
        *s = 0;
    }
}

/* Drain every window event waiting right now. gfx_wait_timeout(...,0) would
   wait forever, so we poll with 1 ms: the game never blocks on input. */
static void pump_events(void)
{
    static int f11_down;
    for (;;) {
        struct gfx_event ev;
        gfx_wait_timeout(&win, &ev, 1);
        if (ev.type == GFX_EVENT_TIMEOUT)
            break;
        if (ev.type == WIN_EVENT_KEY && ev.key.scancode == 0x57 && !ev.key.extended) {
            if (ev.key.pressed && !f11_down)
                toggle_full();
            f11_down = ev.key.pressed;  /* held, it repeats: once is enough */
        } else if (ev.type == WIN_EVENT_KEY) {
            key_event(&ev.key);
        } else if (ev.type == WIN_EVENT_FOCUS && !ev.focused) {
            release_keys();
        } else if (ev.type == WIN_EVENT_RESIZE) {
            bars = 1;                   /* the screen mode changed */
        } else if (ev.type == WIN_EVENT_CLOSE) {
            gfx_close(&win);
            I_Quit();                   /* as its menu's Quit */
            exit(0);                    /* save_settings */
        }
    }
}

/* ------------------------------------------------------------------------ */
/* The six functions doomgeneric calls                                      */
/* ------------------------------------------------------------------------ */
void DG_Init(void)
{
    if (open_window(M_CheckParm("-fullscreen") > 0) != 0) {
        fprintf(stderr, "doom: the display gave no window\n");
        sys_exit(1);
    }
    gfx_show(&win);
}

void DG_DrawFrame(void)
{
    pump_events();
    pad_poll();
    achieve_tick();             /* achievements: what the frame changed */

    /* DG_ScreenBuffer is DOOMGENERIC_RESX x RESY, 32-bit XRGB -- the same
       layout as the window's pixels: as big as it fits in the window (a
       plain copy when that is its own size). It is Doom's 320x200 already
       doubled, so smoothing only softens the edges of its pixels. */
    if (bars) {
        gfx_fill(&win, 0, 0, win.width, win.height, 0);
        bars = 0;
    }
    int x, y, w, h;
    gfx_fit(DOOMGENERIC_RESX, DOOMGENERIC_RESY, win.width, win.height, GFX_FIT_KEEP,
            &x, &y, &w, &h);
    gfx_scale(&win, NULL, x, y, w, h, DG_ScreenBuffer, DOOMGENERIC_RESX, DOOMGENERIC_RESY,
              DOOMGENERIC_RESX, 1);
    gfx_show(&win);
}

void DG_SleepMs(uint32_t ms)
{
    sys_sleep(ms);
}

uint32_t DG_GetTicksMs(void)
{
    return (uint32_t)(sys_clock() / 1000000ull);    /* ns -> ms */
}

int DG_GetKey(int *pressed, unsigned char *doomKey)
{
    if (kq_head == kq_tail)
        return 0;                           /* nothing queued */
    *pressed = keyq[kq_head].pressed;
    *doomKey = keyq[kq_head].key;
    kq_head = (kq_head + 1) % KEYQ;
    return 1;
}

void DG_SetWindowTitle(const char *title)
{
    (void)title;                            /* libgfx has no retitle yet */
}

/* ------------------------------------------------------------------------ */
/* Entry                                                                    */
/* ------------------------------------------------------------------------ */
#define _(s) gettext(s)

/* The game data the engine knows (d_iwad.c), the larger games first. The
   engine tells the game by the file's name. */
static const char *const wads[] = {
    "doom.wad", "doom2.wad", "plutonia.wad", "tnt.wad",
    "freedoom1.wad", "freedoom2.wad", "freedm.wad", "doom1.wad",
};
#define NWADS (int)(sizeof(wads) / sizeof(wads[0]))

/* The best of `wads` in the folder `dir`, in small or capital letters.
   Returns 1 with its path in `out`. */
static int find_wad(const char *dir, char *out, size_t n)
{
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    int best = NWADS;
    struct dirent *e;
    while ((e = readdir(d)) != NULL)
        for (int i = 0; i < best; i++)
            if (strcasecmp(e->d_name, wads[i]) == 0) {
                best = i;
                snprintf(out, n, "%s/%s", dir, e->d_name);
            }
    closedir(d);
    return best < NWADS;
}

/* ---- The settings ---- */
extern int sfxVolume, musicVolume, screenblocks, detailLevel, showMessages, mouseSensitivity;
extern int usegamma;

static const struct { const char *name; int *value, least, most; } settings[] = {
    { "sfx_volume", &sfxVolume, 0, 15 },       { "music_volume", &musicVolume, 0, 15 },
    { "screenblocks", &screenblocks, 3, 11 },  { "detaillevel", &detailLevel, 0, 1 },
    { "show_messages", &showMessages, 0, 1 },  { "mouse_sensitivity", &mouseSensitivity, 0, 9 },
    { "usegamma", &usegamma, 0, 4 },
};
#define NSETTINGS (sizeof settings / sizeof settings[0])

static int settings_path(char *out, size_t n)
{
    const char *home = getenv("HOME");
    if (!home || snprintf(out, n, "%s/.config", home) >= (int)n - 6)
        return -1;
    mkdir(out, 0755);
    strcat(out, "/doom");
    return 0;
}

/* Before the engine starts: it takes the variables as they are. */
static void load_settings(void)
{
    char path[300], name[32];
    int v;
    FILE *f = settings_path(path, sizeof path) == 0 ? fopen(path, "r") : NULL;
    if (!f)
        return;
    while (fscanf(f, "%31s %d", name, &v) == 2)
        for (size_t i = 0; i < NSETTINGS; i++)
            if (!strcmp(name, settings[i].name) && v >= settings[i].least && v <= settings[i].most)
                *settings[i].value = v;
    fclose(f);
}

/* At the end, however it comes (atexit). */
static void save_settings(void)
{
    char path[300], part[310];
    if (settings_path(path, sizeof path) != 0)
        return;
    snprintf(part, sizeof part, "%s.new", path);
    FILE *f = fopen(part, "w");
    if (!f)
        return;
    for (size_t i = 0; i < NSETTINGS; i++)
        fprintf(f, "%s %d\n", settings[i].name, *settings[i].value);
    int ok = !ferror(f);
    if (fclose(f) != 0 || !ok || rename(part, path) != 0)
        remove(part);
}

int main(int argc, char **argv)
{
    achieve_init();

    int have = 0;
    for (int i = 1; i < argc; i++)
        if (strcasecmp(argv[i], "-iwad") == 0)
            have = 1;
    if (!have) {
        static char wad[512];
        char dir[256];
        const char *home = getenv("HOME");
        snprintf(dir, sizeof dir, "%s/.local/share/doom", home ? home : "");
        if (!find_wad(dir, wad, sizeof wad) &&
            !find_wad("/usr/local/share/doom", wad, sizeof wad)) {
            bindtextdomain("doom", "/apps/doom/locale");
            textdomain("doom");
            char msg[1024];
            /* TRANSLATORS: %s is a folder. The line breaks are free. */
            snprintf(msg, sizeof msg, _("Doom needs its game data, which is not part of LeptOS.\n\n"
                     "Put a file such as doom1.wad (the free first episode), doom.wad, "
                     "doom2.wad or freedoom1.wad in this folder, then start Doom again:\n\n%s"), dir);
            fprintf(stderr, "%s\n", msg);
            gfx_message("info", "ok", msg);
            return 1;
        }
        char **args = calloc((size_t)argc + 3, sizeof *args);
        if (!args)
            return 1;
        memcpy(args, argv, (size_t)argc * sizeof *args);
        args[argc++] = "-iwad";
        args[argc++] = wad;
        argv = args;
    }
    load_settings();
    atexit(save_settings);
    doomgeneric_Create(argc, argv);

    for (;;)
        doomgeneric_Tick();                 /* one frame; never returns */
    return 0;
}
