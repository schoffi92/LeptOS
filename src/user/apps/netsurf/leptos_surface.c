/*
 * The "leptos" surface for libnsfb: NetSurf's framebuffer frontend drawing
 * into a LeptOS window.
 *
 * libnsfb (third_party/netsurf/libnsfb, unmodified) does all the drawing in
 * software into a block of pixels; a surface only says where that block is,
 * how it reaches the screen and where input comes from. Upstream has SDL,
 * X, VNC and Wayland ones; this is ours, registered the way they register
 * (NSFB_SURFACE_DEF, a constructor run before main), so nothing upstream
 * changes. The only other surface linked in is libnsfb's RAM one, which
 * holds decoded images. Given no -f, the frontend takes the surface that
 * registered last, so the Makefile links RAM's ahead of this file.
 *
 *   pixels  libnsfb's XRGB8888 is a 32-bit 0x00RRGGBB, which is what a LeptOS
 *           window holds: libnsfb plots straight into the window's shared
 *           pixels (no copy), and update() tells the display server which
 *           rectangle changed.
 *   input   window events become nsfb events. Keys are sent as the key
 *           itself (unshifted), with Shift, Ctrl and Alt as keys of their
 *           own, because the frontend's toolkit (fbtk) applies Shift itself.
 *   cursor  the display server draws the mouse pointer, so libnsfb must not
 *           paint one into the page: cursor() does nothing.
 */
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "libnsfb.h"
#include "libnsfb_plot.h"
#include "libnsfb_event.h"
#include "nsfb.h"           /* libnsfb's internal headers: what a surface sees */
#include "surface.h"
#include "plot.h"

#include "rat.h"
#include "gfx.h"
#include "utf8.h"
#include "clip.h"
#include "leptos_theme.h"

static struct gfx_window win;
static int win_open;
static uint8_t buttons;         /* the mouse buttons down, as last reported */

/* One window event can make several nsfb events (a click is a move to
   where it happened, then the button): they wait here. */
#define QLEN 16
static nsfb_event_t queue[QLEN];
static int q_head, q_tail;

static void push(enum nsfb_event_type_e type, int code, int x, int y)
{
    int next = (q_tail + 1) % QLEN;
    if (next == q_head) return;                 /* full: drop it */
    nsfb_event_t *e = &queue[q_tail];
    memset(e, 0, sizeof *e);
    e->type = type;
    if (type == NSFB_EVENT_MOVE_ABSOLUTE) {
        e->value.vector.x = x;
        e->value.vector.y = y;
    } else if (type == NSFB_EVENT_RESIZE) {
        e->value.resize.w = x;
        e->value.resize.h = y;
    } else if (type == NSFB_EVENT_CONTROL)
        e->value.controlcode = (enum nsfb_control_e)code;
    else
        e->value.keycode = (enum nsfb_key_code_e)code;
    q_tail = next;
}

/* ---- keys ------------------------------------------------------------------- */

/* PC scancode set 1 -> the nsfb key (its unshifted character, for a key
   that types one). A US layout, the one fbtk's Shift table assumes. */
static const unsigned short plain[0x59] = {
    [0x01] = NSFB_KEY_ESCAPE,
    [0x02] = '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=',
    [0x0E] = NSFB_KEY_BACKSPACE, NSFB_KEY_TAB,
    [0x10] = 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']',
    [0x1C] = NSFB_KEY_RETURN, NSFB_KEY_LCTRL,
    [0x1E] = 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    [0x2A] = NSFB_KEY_LSHIFT, '\\',
    [0x2C] = 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/',
    [0x36] = NSFB_KEY_RSHIFT, NSFB_KEY_KP_MULTIPLY, NSFB_KEY_LALT, NSFB_KEY_SPACE,
    [0x3A] = NSFB_KEY_CAPSLOCK,
    [0x3B] = NSFB_KEY_F1, NSFB_KEY_F2, NSFB_KEY_F3, NSFB_KEY_F4, NSFB_KEY_F5,
             NSFB_KEY_F6, NSFB_KEY_F7, NSFB_KEY_F8, NSFB_KEY_F9, NSFB_KEY_F10,
    [0x45] = NSFB_KEY_NUMLOCK, NSFB_KEY_SCROLLOCK,
    [0x47] = NSFB_KEY_KP7, NSFB_KEY_KP8, NSFB_KEY_KP9, NSFB_KEY_KP_MINUS,
    [0x4B] = NSFB_KEY_KP4, NSFB_KEY_KP5, NSFB_KEY_KP6, NSFB_KEY_KP_PLUS,
    [0x4F] = NSFB_KEY_KP1, NSFB_KEY_KP2, NSFB_KEY_KP3, NSFB_KEY_KP0, NSFB_KEY_KP_PERIOD,
    [0x57] = NSFB_KEY_F11, NSFB_KEY_F12,
};

/* The E0-prefixed keys: the arrows and their block, the right-hand Ctrl and
   Alt, the keypad's Enter and /. */
static int extended(uint8_t sc)
{
    switch (sc) {
    case 0x48: return NSFB_KEY_UP;
    case 0x50: return NSFB_KEY_DOWN;
    case 0x4B: return NSFB_KEY_LEFT;
    case 0x4D: return NSFB_KEY_RIGHT;
    case 0x47: return NSFB_KEY_HOME;
    case 0x4F: return NSFB_KEY_END;
    case 0x49: return NSFB_KEY_PAGEUP;
    case 0x51: return NSFB_KEY_PAGEDOWN;
    case 0x52: return NSFB_KEY_INSERT;
    case 0x53: return NSFB_KEY_DELETE;
    case 0x1D: return NSFB_KEY_RCTRL;
    case 0x38: return NSFB_KEY_RALT;
    case 0x1C: return NSFB_KEY_KP_ENTER;
    case 0x35: return NSFB_KEY_KP_DIVIDE;
    case 0x5B: return NSFB_KEY_LSUPER;
    case 0x5C: return NSFB_KEY_RSUPER;
    }
    return NSFB_KEY_UNKNOWN;
}

/* The keyboard layout. nsfb codes are US keys, and fbtk makes characters
   from them with its own US Shift table -- on a Hungarian keyboard the key
   right of P would type '[', not 'ő'. So each key's character from the
   display server (k->ch, the session's layout) is kept by its code, and the
   fbtk_keycode_to_ucs4 wrapper (leptos_text.c) answers with it. A letter
   key goes as the letter it types, so Ctrl-Z is the key marked Z. */
#define TYPED_MAX 512
static int typed[TYPED_MAX];            /* by nsfb code; 0: not known */
static unsigned short down_code[256];   /* the code a held key went as */

int leptos_key_typed(int code)
{
    return code >= 0 && code < TYPED_MAX ? typed[code] : 0;
}

static void key(const struct input_key *k)
{
    if (!k->extended && k->scancode == 0x40) {  /* F6: to the URL bar */
        if (k->pressed)
            leptos_text_focus_url();
        return;
    }
    int code = k->extended ? extended(k->scancode)
             : k->scancode < sizeof plain / sizeof plain[0] ? plain[k->scancode] : 0;
    unsigned slot = (k->scancode & 0x7F) | (k->extended ? 0x80 : 0);
    if (k->pressed && code >= 0x20 && code < 0x7F) {    /* a key that types */
        uint32_t ch = k->ch;
        if (ch >= 'A' && ch <= 'Z')
            code = (int)(ch - 'A' + 'a');
        else if (ch >= 'a' && ch <= 'z')
            code = (int)ch;
        typed[code] = utf8_printable(ch) ? (int)ch : -1;
        down_code[slot] = (unsigned short)code;
    } else if (!k->pressed && down_code[slot]) {
        code = down_code[slot];         /* let go as it went down */
        down_code[slot] = 0;
    }
    if (code != NSFB_KEY_UNKNOWN)
        push(k->pressed ? NSFB_EVENT_KEY_DOWN : NSFB_EVENT_KEY_UP, code, 0, 0);
}

/* ---- the mouse -------------------------------------------------------------- */

int leptos_mouse_buttons(void)
{
    return (buttons & INPUT_BUTTON_LEFT) ? 1 : 0;
}

void leptos_clip_set(const char *s, size_t n)
{
    clip_set_text(s, n);
}

int leptos_clip_get(char *out, size_t sz)
{
    return (int)clip_get_text(out, sz);
}

static void mouse(const struct gfx_event *ev)
{
    push(NSFB_EVENT_MOVE_ABSOLUTE, 0, ev->x, ev->y);
    static const struct { uint8_t bit; int code; } map[] = {
        { INPUT_BUTTON_LEFT, NSFB_KEY_MOUSE_1 },
        { INPUT_BUTTON_MIDDLE, NSFB_KEY_MOUSE_2 },
        { INPUT_BUTTON_RIGHT, NSFB_KEY_MOUSE_3 },
    };
    uint8_t now = (uint8_t)ev->buttons;
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        if ((now & map[i].bit) && !(buttons & map[i].bit))
            push(NSFB_EVENT_KEY_DOWN, map[i].code, 0, 0);
        else if (!(now & map[i].bit) && (buttons & map[i].bit))
            push(NSFB_EVENT_KEY_UP, map[i].code, 0, 0);
    }
    buttons = now;
    /* The wheel is buttons 4 (up) and 5 (down), as under X: a click of
       one for each notch; NetSurf scrolls 100 pixels for each. */
    if (ev->kind == WIN_MOUSE_WHEEL) {
        int code = ev->wheel < 0 ? NSFB_KEY_MOUSE_4 : NSFB_KEY_MOUSE_5;
        for (int n = ev->wheel < 0 ? -ev->wheel : ev->wheel; n > 0; n--) {
            push(NSFB_EVENT_KEY_DOWN, code, 0, 0);
            push(NSFB_EVENT_KEY_UP, code, 0, 0);
        }
    }
}

/* ---- the surface routines --------------------------------------------------- */

static int leptos_defaults(nsfb_t *nsfb)
{
    nsfb->width = 800;
    nsfb->height = 600;
    nsfb->format = NSFB_FMT_XRGB8888;
    select_plotters(nsfb);
    return 0;
}

/* Before the window opens, any size will do. After, the size is the
   window's: the user maximises or restores it, gfx_wait gives the window
   its new pixels, and NSFB_EVENT_RESIZE has NetSurf (gui_resize) ask for
   that size here. Only it is accepted; the surface follows the pixels. */
static int leptos_geometry(nsfb_t *nsfb, int width, int height, enum nsfb_format_e format)
{
    if (format != NSFB_FMT_ANY && format != NSFB_FMT_XRGB8888)
        return -1;
    if (win_open) {
        if ((width > 0 && width != win.width) || (height > 0 && height != win.height))
            return -1;
        nsfb->width = win.width;
        nsfb->height = win.height;
        nsfb->ptr = (uint8_t *)win.pixels;
        nsfb->linelen = win.width * 4;
        return 0;
    }
    if (width > 0) nsfb->width = width;
    if (height > 0) nsfb->height = height;
    return 0;
}

static int leptos_initialise(nsfb_t *nsfb)
{
    /* No bigger than the screen. */
    int sw, sh;
    if (gfx_screen_size(&sw, &sh) == 0) {
        if (nsfb->width > sw - 40) nsfb->width = sw - 40;
        if (nsfb->height > sh - 80) nsfb->height = sh - 80;
    }
    if (gfx_open_resizable(&win, nsfb->width, nsfb->height, "NetSurf") < 0)
        return -1;
    win_open = 1;
    nsfb->width = win.width;
    nsfb->height = win.height;
    nsfb->ptr = (uint8_t *)win.pixels;
    nsfb->linelen = win.width * 4;
    nsfb->format = NSFB_FMT_XRGB8888;
    select_plotters(nsfb);
    return 0;
}

static int leptos_finalise(nsfb_t *nsfb)
{
    (void)nsfb;
    if (win_open) {
        gfx_close(&win);
        win_open = 0;
    }
    return 0;
}

/* The next event, waiting at most timeout ms (0: none, below 0: forever).
   false: nothing happened in that time. */
static bool leptos_input(nsfb_t *nsfb, nsfb_event_t *event, int timeout)
{
    if (q_head == q_tail && win_open) {
        struct gfx_event ev;
        if (timeout < 0)
            gfx_wait(&win, &ev);
        else                            /* gfx_wait_timeout(0) waits forever */
            gfx_wait_timeout(&win, &ev, timeout > 0 ? (uint64_t)timeout : 1);
        switch (ev.type) {
        case WIN_EVENT_KEY:   key(&ev.key); break;
        case WIN_EVENT_MOUSE: mouse(&ev); break;
        case WIN_EVENT_CLOSE: push(NSFB_EVENT_CONTROL, NSFB_CONTROL_QUIT, 0, 0); break;
        case WIN_EVENT_LOOK:  leptos_theme_relook(ev.theme); break;   /* new theme */
        case WIN_EVENT_RESIZE:          /* the old pixels are gone: follow now */
            leptos_geometry(nsfb, win.width, win.height, NSFB_FMT_ANY);
            nsfb->clip = (nsfb_bbox_t){ 0, 0, win.width, win.height };
            push(NSFB_EVENT_RESIZE, 0, ev.width, ev.height);
            break;
        default: break;                 /* focus, the time running out, ... */
        }
    }
    if (q_head == q_tail)
        return false;
    *event = queue[q_head];
    q_head = (q_head + 1) % QLEN;
    return true;
}

/* Drawing is about to happen in box: nothing to move out of the way. */
static int leptos_claim(nsfb_t *nsfb, nsfb_bbox_t *box)
{
    (void)nsfb; (void)box;
    return 0;
}

/* box has been drawn: send it to the screen. */
static int leptos_update(nsfb_t *nsfb, nsfb_bbox_t *box)
{
    (void)nsfb;
    if (!win_open) return 0;
    gfx_damage(&win, box->x0, box->y0, box->x1 - box->x0, box->y1 - box->y0);
    gfx_show(&win);
    return 0;
}

static int leptos_cursor(nsfb_t *nsfb, struct nsfb_cursor_s *cursor)
{
    (void)nsfb; (void)cursor;
    return true;                        /* the display server draws the pointer */
}

static const nsfb_surface_rtns_t leptos_rtns = {
    .defaults = leptos_defaults,
    .initialise = leptos_initialise,
    .finalise = leptos_finalise,
    .geometry = leptos_geometry,
    .input = leptos_input,
    .claim = leptos_claim,
    .update = leptos_update,
    .cursor = leptos_cursor,
};

/* libnsfb names its surface kinds in a fixed enum and has no "other": we
   take the Linux framebuffer's slot, which no surface in this libnsfb
   fills. */
NSFB_SURFACE_DEF(leptos, NSFB_SURFACE_LINUX, &leptos_rtns)
