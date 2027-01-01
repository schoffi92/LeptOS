/*
 * simscreen: the simulated machine's monitor, keyboard and mouse -- one
 * window on the PC, drawn with SDL 2 (simscreen.h).
 *
 *   simscreen [--screen WxH] [--scale N] [--title TEXT]
 *
 * It shows the framebuffer the display server hands it (SIMSCREEN_ATTACH),
 * scaled by N (the window grows with a screen mode: N x the mode). The
 * PC's keys are fed to inputd by their place on the keyboard, as PC
 * set-1 scancodes (the layout is LeptOS's, chosen in its Input settings,
 * not the PC's); the mouse buttons and wheel to inputd too, its place to
 * the display server (WIN_POINTER). Text on the clipboard goes both ways
 * between the PC's and LeptOS's (clipd). Closing the window powers the
 * simulated machine off.
 *
 * Runs as root (siminit starts it): feeding inputd and placing the pointer
 * are root's.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "SDL.h"
#include "clip.h"
#include "rat.h"
#include <rat/input.h>
#include <rat/window.h>
#include "simscreen.h"
#include "simpng.h"

static int scale = 1;
static uint32_t width = 1024, height = 768;
static const char *title = "LeptOS";

static SDL_Window *window;
static SDL_Renderer *renderer;
static SDL_Texture *texture;
static const struct simscreen_fb *fb;   /* we write only its lock and flags */
static uint64_t fb_address;
static int64_t display_pid = -1, input_pid = -1;

/* ---- the clipboard ----------------------------------------------------- */

/* LeptOS's clipboard (clipd) and the PC's, kept in step: text copied on
   either side can be pasted on the other. Looked at every 250 ms; what was
   last seen on each side says which one changed. (A path copied in Files
   stays LeptOS's own.) */
static char clip_host[CLIP_TEXT_MAX + 1];
static uint64_t clip_serial;            /* the last item of LeptOS's we looked at */

static void clip_sync(void)
{
    static char text[CLIP_TEXT_MAX + 1];
    if (SDL_HasClipboardText()) {
        char *t = SDL_GetClipboardText();
        if (t) {                        /* Windows's line ends, as LeptOS has them */
            char *to = t;
            for (const char *from = t; *from; from++)
                if (from[0] != '\r' || from[1] != '\n')
                    *to++ = *from;
            *to = 0;
        }
        /* Longer than LeptOS's holds: it keeps what it has. */
        if (t && strlen(t) <= CLIP_TEXT_MAX && strcmp(t, clip_host) != 0 &&
            clip_set_text(t, strlen(t)) == 0) {
            struct clip_info in;
            strcpy(clip_host, t);
            if (clip_get_info(&in) == 0)
                clip_serial = in.serial;
        }
        if (t)
            SDL_free(t);
    }
    struct clip_info in;
    if (clip_get_info(&in) < 0 || in.serial == clip_serial)
        return;
    clip_serial = in.serial;
    if (in.kind == CLIP_KIND_TEXT && clip_get_text(text, sizeof text) > 0 &&
        strcmp(text, clip_host) != 0 && SDL_SetClipboardText(text) == 0)
        strcpy(clip_host, text);
}

/* ---------------------------------------------------------------------- */
/* The PC's keys as PC set-1 scancodes: SDL names keys by their place (USB */
/* usage), so this is the same table for every PC keyboard layout.       */
/* ---------------------------------------------------------------------- */

#define E0 0x100

static int set1(SDL_Scancode s)
{
    static const uint8_t letters[26] = {
        0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
        0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C,
    };
    if (s >= SDL_SCANCODE_A && s <= SDL_SCANCODE_Z)
        return letters[s - SDL_SCANCODE_A];
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_0)
        return 0x02 + (s - SDL_SCANCODE_1);
    if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F10)
        return 0x3B + (s - SDL_SCANCODE_F1);
    static const uint8_t keypad[9] = { 0x4F, 0x50, 0x51, 0x4B, 0x4C, 0x4D, 0x47, 0x48, 0x49 };
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9)
        return keypad[s - SDL_SCANCODE_KP_1];
    switch (s) {
    case SDL_SCANCODE_RETURN:       return 0x1C;
    case SDL_SCANCODE_ESCAPE:       return 0x01;
    case SDL_SCANCODE_BACKSPACE:    return 0x0E;
    case SDL_SCANCODE_TAB:          return 0x0F;
    case SDL_SCANCODE_SPACE:        return 0x39;
    case SDL_SCANCODE_MINUS:        return 0x0C;
    case SDL_SCANCODE_EQUALS:       return 0x0D;
    case SDL_SCANCODE_LEFTBRACKET:  return 0x1A;
    case SDL_SCANCODE_RIGHTBRACKET: return 0x1B;
    case SDL_SCANCODE_BACKSLASH:    return 0x2B;
    case SDL_SCANCODE_NONUSHASH:    return 0x2B;
    case SDL_SCANCODE_SEMICOLON:    return 0x27;
    case SDL_SCANCODE_APOSTROPHE:   return 0x28;
    case SDL_SCANCODE_GRAVE:        return 0x29;
    case SDL_SCANCODE_COMMA:        return 0x33;
    case SDL_SCANCODE_PERIOD:       return 0x34;
    case SDL_SCANCODE_SLASH:        return 0x35;
    case SDL_SCANCODE_CAPSLOCK:     return 0x3A;
    case SDL_SCANCODE_F11:          return 0x57;
    case SDL_SCANCODE_F12:          return 0x58;
    case SDL_SCANCODE_PRINTSCREEN:  return E0 | 0x37;
    case SDL_SCANCODE_SYSREQ:       return 0x54;
    case SDL_SCANCODE_SCROLLLOCK:   return 0x46;
    case SDL_SCANCODE_INSERT:       return E0 | 0x52;
    case SDL_SCANCODE_HOME:         return E0 | 0x47;
    case SDL_SCANCODE_PAGEUP:       return E0 | 0x49;
    case SDL_SCANCODE_DELETE:       return E0 | 0x53;
    case SDL_SCANCODE_END:          return E0 | 0x4F;
    case SDL_SCANCODE_PAGEDOWN:     return E0 | 0x51;
    case SDL_SCANCODE_RIGHT:        return E0 | 0x4D;
    case SDL_SCANCODE_LEFT:         return E0 | 0x4B;
    case SDL_SCANCODE_DOWN:         return E0 | 0x50;
    case SDL_SCANCODE_UP:           return E0 | 0x48;
    case SDL_SCANCODE_NUMLOCKCLEAR: return 0x45;
    case SDL_SCANCODE_KP_DIVIDE:    return E0 | 0x35;
    case SDL_SCANCODE_KP_MULTIPLY:  return 0x37;
    case SDL_SCANCODE_KP_MINUS:     return 0x4A;
    case SDL_SCANCODE_KP_PLUS:      return 0x4E;
    case SDL_SCANCODE_KP_ENTER:     return E0 | 0x1C;
    case SDL_SCANCODE_KP_0:         return 0x52;
    case SDL_SCANCODE_KP_PERIOD:    return 0x53;
    case SDL_SCANCODE_NONUSBACKSLASH: return 0x56;
    case SDL_SCANCODE_APPLICATION:  return E0 | 0x5D;
    case SDL_SCANCODE_LCTRL:        return 0x1D;
    case SDL_SCANCODE_LSHIFT:       return 0x2A;
    case SDL_SCANCODE_LALT:         return 0x38;
    case SDL_SCANCODE_LGUI:         return E0 | 0x5B;
    case SDL_SCANCODE_RCTRL:        return E0 | 0x1D;
    case SDL_SCANCODE_RSHIFT:       return 0x36;
    case SDL_SCANCODE_RALT:         return E0 | 0x38;
    case SDL_SCANCODE_RGUI:         return E0 | 0x5C;
    default:                        return 0;
    }
}

/* ---------------------------------------------------------------------- */
/* To inputd and the display server                                       */
/* ---------------------------------------------------------------------- */

static int64_t service(int64_t *pid, const char *name)
{
    if (*pid < 0)
        *pid = sys_lookup(name);
    return *pid;
}

static void feed(const struct input_feed *f)
{
    int64_t status;
    if (service(&input_pid, "input") >= 0 &&
        sys_call((uint64_t)input_pid, f, sizeof *f, &status, sizeof status) < 0)
        input_pid = -1;                 /* gone: look it up again next time */
}

static void feed_key(SDL_Scancode s, int pressed)
{
    int code = set1(s);
    if (!code)
        return;
    struct input_feed f = { .kind = INPUT_FEED_KEY, .scancode = (uint8_t)code,
                            .extended = (code & E0) != 0, .pressed = (uint8_t)pressed };
    feed(&f);
}

static uint8_t buttons(uint32_t sdl)
{
    return (uint8_t)((sdl & SDL_BUTTON_LMASK ? INPUT_BUTTON_LEFT : 0) |
                     (sdl & SDL_BUTTON_RMASK ? INPUT_BUTTON_RIGHT : 0) |
                     (sdl & SDL_BUTTON_MMASK ? INPUT_BUTTON_MIDDLE : 0));
}

static void feed_mouse(uint32_t sdl_buttons, int wheel)
{
    struct input_feed f = { .kind = INPUT_FEED_MOUSE };
    f.mouse.buttons = buttons(sdl_buttons);
    f.mouse.wheel = (int8_t)wheel;
    feed(&f);
}

/* The pointer to (x, y) on the LeptOS screen. */
static void place_pointer(int x, int y)
{
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= (int)width) x = (int)width - 1;
    if (y >= (int)height) y = (int)height - 1;
    struct win_pointer_request q = {
        .op = WIN_POINTER,
        .x = (uint32_t)((uint64_t)x * WIN_POINTER_RANGE / (width > 1 ? width - 1 : 1)),
        .y = (uint32_t)((uint64_t)y * WIN_POINTER_RANGE / (height > 1 ? height - 1 : 1)),
    };
    struct win_pointer_reply r;
    if (service(&display_pid, "display") >= 0 &&
        sys_call((uint64_t)display_pid, &q, sizeof q, &r, sizeof r) < 0)
        display_pid = -1;
}

/* ---------------------------------------------------------------------- */
/* The window                                                             */
/* ---------------------------------------------------------------------- */

static int make_texture(uint32_t w, uint32_t h)
{
    if (texture)
        SDL_DestroyTexture(texture);
    texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                (int)w, (int)h);
    if (!texture)
        return -1;
    SDL_RenderSetLogicalSize(renderer, (int)w, (int)h);    /* mouse: LeptOS pixels */
    SDL_SetWindowSize(window, (int)w * scale, (int)h * scale);
    return 0;
}

/* Bring the window up to date with the framebuffer: the changed part, or
   all of it. */
static void show(int all)
{
    if (!fb)
        return;
    int x0 = 0, y0 = 0, x1 = (int)fb->width, y1 = (int)fb->height;
    struct simscreen_fb *f = (struct simscreen_fb *)fb;
    __atomic_store_n(&f->pending, 0, __ATOMIC_RELEASE);     /* tell me again */
    simscreen_lock(&f->lock);   /* the lock word: the only one we write */
    if (!all) {
        x0 = f->x0; y0 = f->y0; x1 = f->x1; y1 = f->y1;
    }
    f->x1 = f->x0;              /* nothing changed since */
    simscreen_unlock(&f->lock);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > (int)fb->width) x1 = (int)fb->width;
    if (y1 > (int)fb->height) y1 = (int)fb->height;
    if (x1 > x0 && y1 > y0) {
        const uint32_t *px = (const uint32_t *)((const uint8_t *)fb + SIMSCREEN_HEADER);
        SDL_Rect r = { x0, y0, x1 - x0, y1 - y0 };
        SDL_UpdateTexture(texture, &r, px + (size_t)y0 * fb->stride + x0, (int)fb->stride * 4);
    }
    SDL_RenderClear(renderer);
    SDL_RenderCopy(renderer, texture, NULL, NULL);
    SDL_RenderPresent(renderer);
}

static void capture(uint64_t to)
{
    int64_t differ = -1;
    int ow = 0, oh = 0;
    if (fb && SDL_GetRendererOutputSize(renderer, &ow, &oh) == 0 && ow > 0 && oh > 0) {
        show(0);
        uint32_t *px = malloc((size_t)ow * (size_t)oh * 4);
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        if (px && SDL_RenderReadPixels(renderer, NULL, SDL_PIXELFORMAT_ARGB8888, px, ow * 4) == 0) {
            const uint32_t *src = (const uint32_t *)((const uint8_t *)fb + SIMSCREEN_HEADER);
            differ = 0;
            for (uint32_t y = 0; y < fb->height; y++)
                for (uint32_t x = 0; x < fb->width; x++) {
                    uint32_t sx = (uint32_t)((uint64_t)x * (uint32_t)ow / fb->width);
                    uint32_t sy = (uint32_t)((uint64_t)y * (uint32_t)oh / fb->height);
                    differ += ((px[(size_t)sy * (size_t)ow + sx] ^ src[(size_t)y * fb->stride + x])
                               & 0xFFFFFF) != 0;
                }
            const char *path = getenv("LEPTOS_SIM_CAPTURE");
            if (path && *path && simpng_write(path, px, ow, oh, ow) != 0)
                fprintf(stderr, "simscreen: cannot write %s\n", path);
        }
        SDL_RenderPresent(renderer);
        free(px);
    }
    struct rat_message m = { .type = SIMSCREEN_CAPTURED };
    memcpy(m.data, &differ, sizeof differ);
    sys_send(to, &m);
}

static void attach(uint64_t client, uint32_t uid, const struct simscreen_request *rq)
{
    struct simscreen_reply rp = { .status = RAT_EPERM };
    struct rat_shm info;
    int64_t a;
    if (uid != RAT_ROOT_UID || rq->width == 0 || rq->height == 0 || rq->width > 8192 ||
        rq->height > 8192) {
        rp.status = uid != RAT_ROOT_UID ? RAT_EPERM : RAT_EINVAL;
    } else if ((a = sys_shm_map_info(rq->shm_id | RAT_SHM_WRITABLE, &info)) < 0) {
        rp.status = a;
    } else {
        const struct simscreen_fb *nfb = (const struct simscreen_fb *)(uintptr_t)a;
        if (info.size < SIMSCREEN_HEADER + (uint64_t)rq->width * rq->height * 4 ||
            nfb->magic != SIMSCREEN_MAGIC || nfb->width != rq->width ||
            nfb->height != rq->height || nfb->stride < nfb->width ||
            info.size < SIMSCREEN_HEADER + (uint64_t)nfb->stride * nfb->height * 4 ||
            make_texture(rq->width, rq->height) != 0) {
            sys_shm_unmap((uint64_t)a);
            rp.status = RAT_EINVAL;
        } else {
            if (fb_address)
                sys_shm_unmap(fb_address);
            fb = nfb;
            fb_address = (uint64_t)a;
            width = rq->width;
            height = rq->height;
            display_pid = (int64_t)client;
            rp.status = 0;
            show(1);
        }
    }
    rp.width = width;
    rp.height = height;
    sys_reply(client, &rp, sizeof rp);
}

/* SDL's events: keys and buttons to inputd, the pointer to the display. */
static void pump(void)
{
    SDL_Event e;
    int moved = 0, mx = 0, my = 0;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT:
            fprintf(stderr, "simscreen: the window was closed\n");
            sys_power(RAT_POWER_OFF);
            exit(0);
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            if (!e.key.repeat)          /* inputd repeats held keys itself */
                feed_key(e.key.keysym.scancode, e.type == SDL_KEYDOWN);
            break;
        case SDL_MOUSEMOTION:
            moved = 1;
            mx = e.motion.x;
            my = e.motion.y;
            break;
        case SDL_MOUSEBUTTONDOWN:
        case SDL_MOUSEBUTTONUP:
            place_pointer(e.button.x, e.button.y);  /* there first, then click */
            moved = 0;
            feed_mouse(SDL_GetMouseState(NULL, NULL), 0);
            break;
        case SDL_MOUSEWHEEL:
            /* SDL: positive is away from the user; LeptOS: towards. */
            if (e.wheel.y)
                feed_mouse(SDL_GetMouseState(NULL, NULL),
                           e.wheel.direction == SDL_MOUSEWHEEL_FLIPPED ? e.wheel.y : -e.wheel.y);
            break;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_EXPOSED)
                show(1);
            break;
        default:
            break;
        }
    }
    if (moved)
        place_pointer(mx, my);          /* only where it ended up */
}

int main(int argc, char **argv)
{
    for (int i = 1; i < argc; i++) {
        unsigned w, h;
        if (strcmp(argv[i], "--screen") == 0 && i + 1 < argc &&
            sscanf(argv[i + 1], "%ux%u", &w, &h) == 2 && w >= 320 && h >= 200 &&
            w <= 8192 && h <= 8192) {
            width = w;
            height = h;
            i++;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            scale = atoi(argv[++i]);
            if (scale < 1 || scale > 4)
                scale = 1;
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            title = argv[++i];
        }
    }

    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "nearest");
    SDL_SetHint(SDL_HINT_GRAB_KEYBOARD, "1");   /* Alt+Tab, Super: LeptOS's */
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        fprintf(stderr, "simscreen: %s\n", SDL_GetError());
        return 1;
    }
    window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                              (int)width * scale, (int)height * scale, 0);
    renderer = window ? SDL_CreateRenderer(window, -1, 0) : NULL;
    if (!renderer || make_texture(width, height) != 0) {
        fprintf(stderr, "simscreen: %s\n", SDL_GetError());
        return 1;
    }
    SDL_ShowCursor(SDL_DISABLE);        /* the display server draws LeptOS's */
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    SDL_RenderPresent(renderer);
    if (sys_register(SIMSCREEN_NAME) != 0) {
        fprintf(stderr, "simscreen: the name is taken\n");
        return 1;
    }
    fprintf(stderr, "simscreen: %ux%u, x%d (SDL video: %s)\n", width, height, scale,
            SDL_GetCurrentVideoDriver());

    /* Tests: something on the PC's clipboard from the start (SDL's dummy
       video driver keeps a clipboard of its own). */
    const char *seed = getenv("LEPTOS_SIM_CLIPBOARD");
    if (seed)
        SDL_SetClipboardText(seed);
    uint32_t clip_checked = 0;

    static uint8_t buf[256];
    for (;;) {
        uint64_t len;
        uint32_t uid, gid;
        /* Calls and messages for 8 ms (the display server), then the PC's
           events: input reaches LeptOS within 8 ms. */
        int64_t client = sys_accept_timeout(buf, sizeof buf, &len, 1, &uid, &gid, 8);
        if (client == RAT_EMSG) {
            struct rat_message m;
            int64_t from = sys_receive(&m);
            if (from >= 0 && m.type == SIMSCREEN_DAMAGE)
                show(0);
            else if (from > 0 && m.type == SIMSCREEN_CAPTURE)
                capture((uint64_t)from);
        } else if (client >= 0) {
            struct simscreen_request rq;
            memset(&rq, 0, sizeof rq);
            memcpy(&rq, buf, len < sizeof rq ? len : sizeof rq);
            if (rq.op == SIMSCREEN_INFO) {
                struct simscreen_reply rp = { .status = 0, .width = width, .height = height };
                sys_reply((uint64_t)client, &rp, sizeof rp);
            } else if (rq.op == SIMSCREEN_ATTACH && len == sizeof rq) {
                attach((uint64_t)client, uid, &rq);
            } else {
                int64_t st = RAT_EINVAL;
                sys_reply((uint64_t)client, &st, sizeof st);
            }
        }
        if (fb && __atomic_load_n(&fb->pending, __ATOMIC_ACQUIRE))
            show(0);                    /* told while busy: look anyway */
        pump();
        if (SDL_GetTicks() - clip_checked >= 250) {
            clip_checked = SDL_GetTicks();
            clip_sync();
        }
    }
}
