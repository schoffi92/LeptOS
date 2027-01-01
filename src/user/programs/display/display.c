/*
 * display - the display server: framebuffer, compositor, windows, pointer.
 *
 * The kernel hands over the screen at boot (see rat/display.h). From then
 * on this process owns it. The picture is composed in a back buffer in
 * ordinary memory, from the bottom up:
 *
 *   1. the desktop background
 *   2. the windows, bottom to top: decorations drawn here, content copied
 *      from the program's own pixels (shared memory, mapped read-only)
 *   3. the password prompt, when root asked for one (see rat/window.h)
 *   4. the strip at the top, which no window may cover: it turns red only
 *      while the real prompt is shown, so a program cannot fake it. Its
 *      right end holds the session's tray items (WIN_TRAY): short texts
 *      that this server draws, so they cannot fake the prompt either
 *   5. the mouse pointer
 *
 * Only what changes is redrawn: compose() takes a "damage" rectangle,
 * draws everything clipped to it, and copies just that rectangle to the
 * screen through the backend (gpu.h: the boot framebuffer, or a driver
 * for the graphics card).
 *
 * The protocol is rat/window.h. The rules this server keeps:
 *   - it never waits for a program: events are mailbox messages, and a
 *     full mailbox only means that program misses an event;
 *   - it trusts no size it is told: a window's pixel buffer is checked
 *     against the window before anything is read from it;
 *   - programs may die at any time: the kernel tells us (watch), and their
 *     windows go away.
 */


#include "rat.h"
#include "fs.h"
#include "gpu.h"
#include "eventq.h"
#include <rat/display.h>
#include <rat/font4x8.h>
#include <rat/input.h>
#include <rat/window.h>
#include <rat/appearance.h>
#include <rat/greeter.h>
#include "gfx.h"                 /* struct gfx_font + gfx_load_font, for chrome text */
#include "keymap.h"              /* the session's keyboard layout */
#include "utf8.h"                /* titles are UTF-8 */

/* Colours, 0xRRGGBB (the XRGB pixel format). */
#define DESKTOP        0x2B4F72
#define DESKTOP_TEXT   0x9FB8CF     /* "LeptOS desktop", before the desktop opens */
#define BORDER         0x1A1A1A
#define TITLE_FOCUSED  0x3A6EA5
#define TITLE_INACTIVE 0x7A8590
#define TITLE_TEXT     0xFFFFFF
#define CLOSE_BOX      0xC0392B

#define STRIP          0x1E2A36     /* the top strip, normally */
#define STRIP_TEXT     0x9FB8CF
#define STRIP_SECURE   0xB03A2E     /* ...while the trusted prompt is shown */
#define PROMPT_BG      0xF2F2F2
#define PROMPT_TEXT    0x1A1A1A
#define PROMPT_FIELD   0xFFFFFF

/* The macros above are the built-in dark look. These are the colours the
   server actually draws, from the desktop's WIN_APPEARANCE message: the
   user's picks, and the chrome of their theme file. STRIP_SECURE and the
   whole prompt stay on the fixed macros -- the trusted-prompt indicator must
   not be restyleable by a program. */
static uint32_t c_desktop      = DESKTOP;
static uint32_t c_border       = BORDER;
static uint32_t c_title        = TITLE_FOCUSED;
static uint32_t c_title_off    = TITLE_INACTIVE;
static uint32_t c_title_text   = TITLE_TEXT;
static uint32_t c_close        = CLOSE_BOX;
static uint32_t c_maximise     = TITLE_FOCUSED;
static uint32_t c_minimise     = TITLE_FOCUSED;
static uint32_t c_strip        = STRIP;
static uint32_t c_strip_text   = STRIP_TEXT;

static int circles;                         /* title-bar buttons as circles */
static int bw = 1;                          /* the window border's width */
static int rule;                            /* the line under title bars and the strip */

static struct appearance current_look;      /* the look we are drawing */
static uint32_t session_uid = 0xFFFFFFFFu;  /* the owner of the desktop window */
static uint32_t login_uid = WIN_NO_SESSION; /* who may open it, but for root (WIN_LOGIN) */
static uint32_t session_gid = 0xFFFFFFFFu;  /* and its group (WIN_SESSION) */
static uint32_t call_gid;                   /* the group of the call being handled */

/* The session's input settings (WIN_INPUT); the defaults until one comes,
   and again when the session ends. */
static const struct keymap *layout;         /* NULL: keymap_default() */
static struct keymap_state keystate;        /* a dead key's pending accent */
static int mouse_speed = WIN_MOUSE_SPEED_DEFAULT;
static int left_handed;
static void input_defaults(void);
static int64_t set_screen_mode(int width, int height);

/* The screen mode outside a session: the one GRUB set, or what root set
   while no session was on (the login screen's, from /etc/display). A
   session's own mode (~/.config/display) lasts until it ends. */
static int system_w, system_h;

/* The font for title-bar text, when the user picks one. Only a baked
   grayscale font is used here; a mono .rfn equals the built-in 4x8, so it
   falls through to it. Loaded when WIN_APPEARANCE arrives (the fs is up by
   then; the server cannot read files at its own, pre-filesystem startup). */
static struct gfx_font chrome_font;         /* ~0.5 MB of BSS: fine in the server */
static int chrome_font_ok;

static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* Switch the drawing colours to the look `a` and its theme's chrome `ch`
   (built-in dark if it carries none). The user's title-bar colours win over
   the theme's -- but only once picked: left at the defaults, the theme's
   own (Retro's yellow band) shows. The caller recomposes. */
static void apply_appearance(const struct appearance *a, const struct appearance_chrome *ch)
{
    if (ch->set) {
        c_border = ch->border;          c_title_off = ch->title_inactive;
        c_close = ch->close;            c_maximise = ch->maximise;
        c_minimise = ch->minimise;      c_strip = ch->panel;
        c_strip_text = ch->panel_text;
        c_title = ch->title;            c_title_text = ch->title_text;
        circles = ch->title_buttons == 1;
        bw = clamp(ch->border_width, 1, 4);
        rule = clamp(ch->title_rule, 0, 4);
    } else {
        c_border = BORDER;              c_title_off = TITLE_INACTIVE;
        c_close = CLOSE_BOX;            c_maximise = c_minimise = TITLE_FOCUSED;
        c_strip = STRIP;                c_strip_text = STRIP_TEXT;
        c_title = TITLE_FOCUSED;        c_title_text = TITLE_TEXT;
        circles = 0; bw = 1; rule = 0;
    }
    if (a->titlebar != APPEARANCE_DEFAULT_TITLEBAR) c_title = a->titlebar;
    if (a->titlebar_text != APPEARANCE_DEFAULT_TITLEBAR_TEXT) c_title_text = a->titlebar_text;
    c_desktop = a->desktop_bg;
    current_look = *a;
}

#define TITLE_HEIGHT 22
#define STRIP_HEIGHT WIN_STRIP_HEIGHT  /* no window may cover it */
#define MAX_WINDOWS  32      /* = WIN_LIST_MAX */
#define ROOT_WINDOWS 2       /* of them for root alone: the lock and login screen always fit */

struct rect {
    int x, y, w, h;
};

static uint32_t *back;              /* the back buffer: one whole screen */
static int screen_w, screen_h;
static struct rect clip;            /* what compose() is drawing right now */

/* ------------------------------------------------------------------------ */
/* Rectangles and drawing into the back buffer, clipped                     */
/* ------------------------------------------------------------------------ */

static struct rect intersect(struct rect a, struct rect b)
{
    int x0 = a.x > b.x ? a.x : b.x;
    int y0 = a.y > b.y ? a.y : b.y;
    int x1 = a.x + a.w < b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h < b.y + b.h ? a.y + a.h : b.y + b.h;
    struct rect r = { x0, y0, x1 - x0, y1 - y0 };
    if (r.w < 0)
        r.w = 0;
    if (r.h < 0)
        r.h = 0;
    return r;
}

static struct rect bounding(struct rect a, struct rect b)
{
    int x0 = a.x < b.x ? a.x : b.x;
    int y0 = a.y < b.y ? a.y : b.y;
    int x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w;
    int y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return (struct rect){ x0, y0, x1 - x0, y1 - y0 };
}

static int inside(struct rect r, int x, int y)
{
    return x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
}

static void fill(int x, int y, int w, int h, uint32_t color)
{
    struct rect r = intersect((struct rect){ x, y, w, h }, clip);
    for (int row = r.y; row < r.y + r.h; row++) {
        uint32_t *line = back + (uint64_t)row * screen_w;
        for (int col = r.x; col < r.x + r.w; col++)
            line[col] = color;
    }
}

static void pixel(int x, int y, uint32_t color)
{
    if (inside(clip, x, y))
        back[(uint64_t)y * screen_w + x] = color;
}

/* Text in the 4x8 font, each font pixel drawn as scale x scale; at most
   max_chars characters. */
static void text(int x, int y, const char *s, int max_chars, uint32_t color, int scale)
{
    uint32_t cp;
    for (; max_chars > 0 && (cp = utf8_decode(&s)) != 0; max_chars--, x += FONT_WIDTH * scale) {
        for (int fy = 0; fy < FONT_HEIGHT; fy++) {
            uint8_t bits = font4x8_row_cp(cp, fy);
            for (int fx = 0; fx < FONT_WIDTH; fx++)
                if (bits & (0x8 >> fx))
                    fill(x + fx * scale, y + fy * scale, scale, scale, color);
        }
    }
}

/* Blend `color` over the back-buffer pixel at (x,y) with coverage a (0..255),
   clipped to the current compose region -- the one AA primitive the chrome
   font needs. */
static void blend_pixel(int x, int y, uint32_t color, int a)
{
    if (a <= 0 || !inside(clip, x, y))
        return;
    uint32_t *p = &back[(uint64_t)y * screen_w + x];
    if (a >= 255) { *p = color; return; }
    uint32_t d = *p;
    uint32_t r = (((color >> 16) & 0xFF) * a + ((d >> 16) & 0xFF) * (255 - a)) / 255;
    uint32_t g = (((color >> 8)  & 0xFF) * a + ((d >> 8)  & 0xFF) * (255 - a)) / 255;
    uint32_t b = (( color        & 0xFF) * a + ( d        & 0xFF) * (255 - a)) / 255;
    *p = (r << 16) | (g << 8) | b;
}

/* Draw `s` in the grayscale chrome_font at scale 1, its top at `top`, giving
   up after `max_px` horizontal pixels. Baseline follows the font's ascent. */
static void text_gray(int x, int top, const char *s, int max_px, uint32_t color)
{
    const struct gfx_font *f = &chrome_font;
    int x0 = x, baseline = top + f->ascent;
    uint32_t cp;
    while ((cp = utf8_decode(&s)) != 0) {
        if (cp < 32)
            continue;
        int i = charset_index(cp);
        if (i < 0 || i >= f->count)
            i = '?' - 32;                   /* a font without it: an old file */
        const struct gfx_glyph *g = &f->glyph[i];
        if (x - x0 + g->advance > max_px)
            break;
        const uint8_t *cov = &f->cov[g->off];
        for (int cy = 0; cy < g->h; cy++)
            for (int cx = 0; cx < g->w; cx++) {
                int a = cov[cy * g->w + cx];
                if (a)
                    blend_pixel(x + g->xoff + cx, baseline + g->yoff + cy, color, a);
            }
        x += g->advance;
    }
}

/* ------------------------------------------------------------------------ */
/* Windows                                                                  */
/* ------------------------------------------------------------------------ */

struct window {
    int used;
    uint32_t id;                    /* the number programs use */
    uint64_t owner;                 /* the program's pid */
    uint32_t uid;                   /* its user */
    uint64_t blocks;                /* WIN_STYLE_MODAL: the pid that waits for it; else 0 */
    struct rect frame;              /* the content area, without decorations */
    char title[WINDOW_TITLE_MAX];
    const uint32_t *pixels;         /* the program's pixels, read-only */
    int desktop;                    /* WIN_STYLE_DESKTOP: borderless, at the back */
    int plain;                      /* WIN_STYLE_PLAIN: borderless, stacks normally */
    int toast;                      /* WIN_STYLE_TOAST: plain, on top, never focused */
    int dialog;                     /* WIN_STYLE_DIALOG: decorated, close box only */
    int hidden;                     /* Super-D "show desktop": not drawn */
    int minimised;                  /* minimised to a desktop icon: not drawn */
    int resizable;                  /* WIN_STYLE_RESIZABLE: has a maximise button */
    int maximised;                  /* filling the screen; `restore` is where it was */
    struct rect restore;            /* the frame before maximising */
    int resizing;                   /* WIN_EVENT_RESIZE sent, WIN_MSG_RESIZE not yet in */
    struct rect target;             /* ...and the frame it will then get */
    int refit;                      /* ...for a new screen mode, not (un)maximising */
    int hide_pointer;               /* WIN_CAPTURE_HIDE: no pointer over its content */
};

/* On screen: neither minimised nor hidden by Super-D. */

/* Only a normal window has a minimise button (and Super-Down). */
static int can_minimise(const struct window *w)
{
    return !w->desktop && !w->plain && !w->dialog;     /* (a toast is plain) */
}

static struct window windows[MAX_WINDOWS];
static struct window *stack[MAX_WINDOWS];   /* bottom to top */
static int stack_count;
static struct window *focused;
static struct window *exclusive;    /* holds the input grab (screen lock), or NULL */
static uint64_t last_input_ms;      /* sys_clock at the last key or mouse event (WIN_IDLE) */

/* Drawn, and under the pointer. While the screen is locked only the lock is:
   nothing of the session is for whoever stands at the locked machine. */
static int shown(const struct window *w)
{
    return !w->hidden && !w->minimised && (!exclusive || w == exclusive);
}

/* Toasts float above every other window: after anything is raised or
   added, they go back to the top, in their own order. */
static void keep_toasts_on_top(void)
{
    struct window *t[MAX_WINDOWS];
    int nt = 0, n = 0;
    for (int i = 0; i < stack_count; i++) {
        if (stack[i]->toast)
            t[nt++] = stack[i];
        else
            stack[n++] = stack[i];
    }
    for (int i = 0; i < nt; i++)
        stack[n++] = t[i];
}
static uint32_t next_window_id = 1;

/* Everything a window covers on screen, decorations included. A desktop
   window is borderless, so its outline is just its content. */
static struct rect outline(const struct window *w)
{
    if (w->desktop || w->plain)     /* borderless: the outline is just the content */
        return w->frame;
    return (struct rect){ w->frame.x - bw, w->frame.y - TITLE_HEIGHT - bw,
                          w->frame.w + 2 * bw, w->frame.h + TITLE_HEIGHT + 2 * bw };
}

static struct rect title_bar(const struct window *w)
{
    return (struct rect){ w->frame.x, w->frame.y - TITLE_HEIGHT, w->frame.w, TITLE_HEIGHT };
}

/* Title-bar buttons, counted from the right: 0 = close, 1 = maximise,
   2 = minimise. Each occupies a TITLE_HEIGHT-wide slot. */
static struct rect title_btn(const struct window *w, int from_right)
{
    return (struct rect){ w->frame.x + w->frame.w - (from_right + 1) * TITLE_HEIGHT + 3,
                          w->frame.y - TITLE_HEIGHT + 3, TITLE_HEIGHT - 6, TITLE_HEIGHT - 6 };
}

static struct rect close_box(const struct window *w) { return title_btn(w, 0); }

/* How many title-bar buttons a decorated window shows: a dialog has only its
   close box; a normal window also has minimise, and a resizable one
   maximise between the two. */
static int title_buttons(const struct window *w)
{
    return w->dialog ? 1 : w->resizable ? 3 : 2;
}

/* What the button in a slot (counted from the right) does. */
enum { BTN_CLOSE, BTN_MAXIMISE, BTN_MINIMISE };
static int title_btn_kind(const struct window *w, int slot)
{
    if (slot == 0)
        return BTN_CLOSE;
    return slot == 1 && w->resizable ? BTN_MAXIMISE : BTN_MINIMISE;
}

/* The button of a kind the pointer is on, or -1. */
static int title_btn_at(const struct window *w, int x, int y)
{
    for (int k = 0; k < title_buttons(w); k++)
        if (inside(title_btn(w, k), x, y))
            return title_btn_kind(w, k);
    return -1;
}

static void draw_content(const struct window *w)
{
    struct rect r = intersect(w->frame, clip);
    for (int row = r.y; row < r.y + r.h; row++) {
        const uint32_t *src = w->pixels + (uint64_t)(row - w->frame.y) * w->frame.w
                              + (r.x - w->frame.x);
        uint32_t *dst = back + (uint64_t)row * screen_w + r.x;
        for (int col = 0; col < r.w; col++)
            dst[col] = src[col];
    }
}

/* A filled circle, radius r, centred on (cx, cy). */
static void disc(int cx, int cy, int r, uint32_t color)
{
    for (int dy = -r; dy <= r; dy++)
        for (int dx = -r; dx <= r; dx++)
            if (dx * dx + dy * dy <= r * r + r / 2)
                pixel(cx + dx, cy + dy, color);
}

/* A title bar with circle buttons (Retro's, after the design): a flat band
   over a rule `rule` pixels thick, and three circles ringed in the border
   colour in place of the glyph buttons -- close, maximise, minimise in the
   theme's colours, all the inactive bar's colour when not focused. A dialog
   has only the close circle. The buttons' hit boxes are the usual ones. */
static void draw_circle_title(const struct window *w, struct rect t, int text_w)
{
    int on = w == focused;
    fill(t.x, t.y, t.w, t.h, on ? c_title : c_title_off);
    fill(t.x, t.y + t.h - rule, t.w, rule, c_border);
    int band = t.h - rule;
    if (chrome_font_ok)
        text_gray(t.x + 8, t.y + (band - chrome_font.height) / 2, w->title, text_w, c_title_text);
    else
        text(t.x + 8, t.y + 2, w->title, text_w / (FONT_WIDTH * 2), c_title_text, 2);
    const uint32_t fills[3] = { c_close, c_maximise, c_minimise };
    for (int k = 0; k < title_buttons(w); k++) {
        struct rect b = title_btn(w, k);
        int cx = b.x + b.w / 2, cy = t.y + band / 2;
        disc(cx, cy, 6, c_border);
        disc(cx, cy, 4, on ? fills[title_btn_kind(w, k)] : c_title_off);
    }
}

static void draw_window(const struct window *w)
{
    if (!shown(w))                  /* minimised or hidden: nothing on screen */
        return;
    struct rect o = outline(w);
    if (intersect(o, clip).w == 0)
        return;

    /* A borderless window (desktop or plain overlay) has no decorations. */
    if (w->desktop || w->plain) {
        draw_content(w);
        return;
    }

    /* Decorations, drawn by the server so every window behaves the same. */
    struct rect t = title_bar(w), c = close_box(w);
    int nb = title_buttons(w);
    int text_w = t.w - nb * TITLE_HEIGHT - 12;      /* room before the buttons */
    if (text_w < 0) text_w = 0;
    fill(o.x, o.y, o.w, o.h, c_border);
    if (circles) {
        draw_circle_title(w, t, text_w);
        draw_content(w);
        return;
    }
    fill(t.x, t.y, t.w, t.h, w == focused ? c_title : c_title_off);
    if (rule) fill(t.x, t.y + t.h - rule, t.w, rule, c_border);
    if (chrome_font_ok)
        text_gray(t.x + 8, t.y + (TITLE_HEIGHT - chrome_font.height) / 2, w->title,
                  text_w, c_title_text);
    else
        text(t.x + 8, t.y + 3, w->title, text_w / (FONT_WIDTH * 2), c_title_text, 2);
    fill(c.x, c.y, c.w, c.h, c_close);
    text(c.x + 4, t.y + 3, "x", 1, c_title_text, 2);

    /* A normal window also shows minimise (a bar), a resizable one maximise
       (a square). */
    for (int k = 1; k < nb; k++) {
        struct rect b = title_btn(w, k);
        if (title_btn_kind(w, k) == BTN_MAXIMISE) {
            int gx = b.x + 3, gy = b.y + 3;         /* a 10x10 square outline */
            fill(gx, gy, 10, 2, c_title_text);
            fill(gx, gy + 8, 10, 2, c_title_text);
            fill(gx, gy, 2, 10, c_title_text);
            fill(gx + 8, gy, 2, 10, c_title_text);
        } else {
            fill(b.x + 3, b.y + 11, 10, 2, c_title_text);  /* a bar near the bottom */
        }
    }

    /* Content: copied from the program's pixels, only the clipped part. */
    draw_content(w);
}

static struct window *find_window(uint32_t id)
{
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].used && windows[i].id == id)
            return &windows[i];
    return NULL;
}

/* The topmost window whose outline contains (x, y). */
static struct window *window_at(int x, int y)
{
    for (int i = stack_count - 1; i >= 0; i--)
        if (shown(stack[i]) && inside(outline(stack[i]), x, y))
            return stack[i];
    return NULL;
}

/* ------------------------------------------------------------------------ */
/* The pointer                                                              */
/* ------------------------------------------------------------------------ */

/* X = outline, o = fill, . = transparent. */
#define POINTER_W 12
#define POINTER_H 19
static const char *const pointer_image[POINTER_H] = {
    "X...........", "XX..........", "XoX.........", "XooX........",
    "XoooX.......", "XooooX......", "XoooooX.....", "XooooooX....",
    "XoooooooX...", "XooooooooX..", "XoooooXXXXX.", "XooXooX.....",
    "XoX.XooX....", "XX..XooX....", "X....XooX...", ".....XooX...",
    "......XooX..", "......XooX..", ".......XX...",
};

static int pointer_x, pointer_y;
static uint8_t pointer_buttons;
static int hw_pointer;              /* the backend draws it (gpu.h cursor hooks) */
static int pointer_off;             /* left out for a moment: a screenshot */
static struct window *captured;     /* holds the pointer (WIN_CAPTURE_RELATIVE), or NULL */
static int pointer_hidden;          /* not drawn: captured, or over a hiding window */

static struct rect pointer_rect(void)
{
    return (struct rect){ pointer_x, pointer_y, POINTER_W, POINTER_H };
}

static void draw_pointer(void)
{
    if (hw_pointer || pointer_off || pointer_hidden || intersect(pointer_rect(), clip).w == 0)
        return;
    for (int y = 0; y < POINTER_H; y++)
        for (int x = 0; x < POINTER_W; x++) {
            char c = pointer_image[y][x];
            if (c != '.')
                pixel(pointer_x + x, pointer_y + y, c == 'X' ? 0x000000 : 0xFFFFFF);
        }
}

/* Give the pointer to the hardware if the backend has a cursor: then moving
   it redraws nothing here. Otherwise compose() draws it, last. */
static void pointer_setup(void)
{
    if (!gpu->cursor_image || !gpu->cursor_move)
        return;
    static uint32_t argb[POINTER_W * POINTER_H];
    for (int y = 0; y < POINTER_H; y++)
        for (int x = 0; x < POINTER_W; x++) {
            char c = pointer_image[y][x];
            argb[y * POINTER_W + x] = c == '.' ? 0 : c == 'X' ? 0xFF000000 : 0xFFFFFFFF;
        }
    if (gpu->cursor_image(argb, POINTER_W, POINTER_H, 0, 0) != 0)
        return;
    hw_pointer = 1;
    gpu->cursor_move(pointer_x, pointer_y, !pointer_hidden);
    print("hardware cursor\n");
}

static void compose(struct rect damage);

/* Is the pointer to be drawn now? Not while a window holds it, nor over
   the content of a window that hides it (WIN_CAPTURE_HIDE). Call after
   anything that may change that: it redraws the pointer if it did. */
static void pointer_update(void)
{
    struct window *w = window_at(pointer_x, pointer_y);
    int hidden = captured != NULL ||
                 (w && w->hide_pointer && inside(w->frame, pointer_x, pointer_y));
    if (hidden == pointer_hidden)
        return;
    pointer_hidden = hidden;
    if (hw_pointer)
        gpu->cursor_move(pointer_x, pointer_y, !hidden);
    else
        compose(pointer_rect());
}

/* ------------------------------------------------------------------------ */
/* The trusted prompt and the strip                                         */
/* ------------------------------------------------------------------------ */

static struct {
    int active;
    uint64_t client;                /* the root process waiting for the answer */
    char title[WIN_PROMPT_LINE];
    char lines[WIN_PROMPT_LINES][WIN_PROMPT_LINE];
    char input[WIN_PROMPT_INPUT];
    int length;
} prompt;

#define PROMPT_W 440
#define PROMPT_H (prompt.lines[WIN_PROMPT_LINES - 1][0] ? 188 : 168)

static struct rect prompt_rect(void)
{
    return (struct rect){ (screen_w - PROMPT_W) / 2, (screen_h - PROMPT_H) / 2, PROMPT_W,
                          PROMPT_H };
}

static struct rect strip_rect(void)
{
    return (struct rect){ 0, 0, screen_w, STRIP_HEIGHT };
}

static void draw_prompt(void)
{
    if (!prompt.active)
        return;
    struct rect r = prompt_rect();
    fill(r.x - 3, r.y - 3, r.w + 6, r.h + 6, STRIP_SECURE);    /* the same red */
    fill(r.x, r.y, r.w, r.h, PROMPT_BG);
    text(r.x + 12, r.y + 10, prompt.title, WIN_PROMPT_LINE, PROMPT_TEXT, 2);
    for (int i = 0; i < WIN_PROMPT_LINES; i++)
        text(r.x + 12, r.y + 36 + i * 20, prompt.lines[i], (r.w - 24) / 8, PROMPT_TEXT, 2);

    /* The field shows one * per character typed, never the characters. */
    int fy = r.y + r.h - 66;
    fill(r.x + 12, fy, r.w - 24, 26, BORDER);
    fill(r.x + 13, fy + 1, r.w - 26, 24, PROMPT_FIELD);
    char stars[WIN_PROMPT_INPUT];
    int n = (int)utf8_count(prompt.input, (size_t)prompt.length);  /* a star a character */
    if (n > (r.w - 40) / 8)
        n = (r.w - 40) / 8;
    for (int i = 0; i < n; i++)
        stars[i] = '*';
    stars[n] = '_';
    stars[n + 1] = '\0';
    text(r.x + 18, fy + 5, stars, WIN_PROMPT_INPUT, PROMPT_TEXT, 2);
    text(r.x + 12, r.y + PROMPT_H - 22, "Enter: OK   Escape: cancel", 40, PROMPT_TEXT, 2);
}

/* The tray: items at the right end of the strip, set by a session program
   (WIN_TRAY). The server keeps the texts and draws them itself. */
#define TRAY_PAD 6                  /* pixels of space at each side of an item */

struct tray_item {
    uint64_t owner;                 /* the process that set it; 0 = empty slot */
    char text[WIN_TRAY_TEXT];
    int x, w;                       /* where it is drawn, from tray_layout() */
};
static struct tray_item tray[WIN_TRAY_SLOTS];

/* The system's name in the strip: PRETTY_NAME of /etc/os-release. The server
   starts before the file system, so it is read when a session sets its look. */
static char os_name[48] = "LeptOS";

static void read_os_name(void)
{
    static const char key[] = "\nPRETTY_NAME=\"";
    char buf[2048 + sizeof(key)] = { 0 };
    int64_t h = fs_open("/etc/os-release", FS_READ_ACCESS, 0, NULL);
    if (h < 0)
        return;
    int64_t n = fs_read((uint32_t)h, 0, buf, sizeof buf - 1 - sizeof(key));
    fs_close((uint32_t)h);
    if (n <= 0)
        return;
    buf[n] = '\0';
    for (char *p = buf; *p; p++) {
        if (memcmp(p, key, sizeof key - 1) != 0)
            continue;
        p += sizeof key - 1;
        size_t len = 0;
        while (p[len] && p[len] != '"' && len < sizeof os_name - 1)
            len++;
        memcpy(os_name, p, len);
        os_name[len] = '\0';
        return;
    }
}

/* Text in the strip looks like a window's title: the session's font, or the
   built-in one at scale 2. */
static int strip_text_width(const char *s)
{
    if (!chrome_font_ok)
        return (int)utf8_count(s, strlen(s)) * FONT_WIDTH * 2;
    int w = 0;
    uint32_t cp;
    while ((cp = utf8_decode(&s)) != 0) {
        if (cp < 32)
            continue;
        int i = charset_index(cp);
        if (i < 0 || i >= chrome_font.count)
            i = '?' - 32;
        w += chrome_font.glyph[i].advance;
    }
    return w;
}

static void strip_text(int x, const char *s, int max_px)
{
    if (chrome_font_ok)
        text_gray(x, (STRIP_HEIGHT - chrome_font.height) / 2, s, max_px, c_strip_text);
    else
        text(x, 3, s, max_px / (FONT_WIDTH * 2), c_strip_text, 2);
}

/* Lay the items out from the right edge leftwards, slot 0 first. */
static void tray_layout(void)
{
    int x = screen_w - 4;
    for (int i = 0; i < WIN_TRAY_SLOTS; i++) {
        if (!tray[i].owner)
            continue;
        tray[i].w = strip_text_width(tray[i].text) + 2 * TRAY_PAD;
        x -= tray[i].w;
        tray[i].x = x;
    }
}

static void draw_strip(void)
{
    struct rect s = strip_rect();
    fill(s.x, s.y, s.w, s.h, prompt.active ? STRIP_SECURE : c_strip);
    if (prompt.active) {            /* always the built-in font: it is a warning */
        text(8, 3, "SYSTEM PASSWORD PROMPT - only the display server can make this bar red",
             screen_w / (FONT_WIDTH * 2), 0xFFFFFF, 2);
        return;                     /* nothing but the warning while it is up */
    }
    strip_text(8, os_name, screen_w / 2);
    for (int i = 0; i < WIN_TRAY_SLOTS; i++)
        if (tray[i].owner)
            strip_text(tray[i].x + TRAY_PAD, tray[i].text, tray[i].w);
    if (rule)
        fill(s.x, s.y + s.h - rule, s.w, rule, c_border);
}

/* ------------------------------------------------------------------------ */
/* Composing                                                                */
/* ------------------------------------------------------------------------ */

/* Redraw everything inside `damage`, bottom to top, and show it. */
static void compose(struct rect damage)
{
    clip = intersect(damage, (struct rect){ 0, 0, screen_w, screen_h });
    if (clip.w == 0 || clip.h == 0)
        return;

    fill(0, 0, screen_w, screen_h, c_desktop);
    text(12, screen_h - 28, "LeptOS desktop", 64, DESKTOP_TEXT, 2);
    for (int i = 0; i < stack_count; i++)
        draw_window(stack[i]);
    draw_prompt();
    draw_strip();
    draw_pointer();

    gpu->present(back, (uint32_t)screen_w, clip.x, clip.y, clip.w, clip.h);
}

/* ------------------------------------------------------------------------ */
/* Talking to programs                                                      */
/* ------------------------------------------------------------------------ */

static int64_t send_now(uint64_t to, struct rat_message *msg)
{
    return sys_send(to, msg);
}

static struct eventq events = { .send = send_now };

static void send_event(const struct window *w, uint32_t type, const void *data, size_t len)
{
    struct rat_message msg = { .type = type };
    memcpy(msg.data, data, len);
    eventq_send(&events, w->owner, &msg);   /* full mailbox: it waits, we go on */
}

/* The session's desktop window, or NULL (none yet: the login screen). */
static struct window *desktop_window(void)
{
    for (int i = 0; i < stack_count; i++)
        if (stack[i]->desktop)
            return stack[i];
    return NULL;
}

/* Tell the desktop that w was minimised (it shows an icon) or is back or
   gone (it takes the icon away). */
static void tell_desktop(const struct window *w, int minimised)
{
    struct window *d = desktop_window();
    if (!d)
        return;
    struct win_minimised_event e = { .window = d->id, .target = w->id,
                                     .minimised = (uint32_t)minimised };
    memcpy(e.title, w->title, sizeof(e.title));
    e.title[sizeof(e.title) - 1] = '\0';
    send_event(d, WIN_EVENT_MINIMISED, &e, sizeof(e));
}

static void send_focus(const struct window *w, int is_focused)
{
    struct win_focus_event f = { .window = w->id, .focused = (uint8_t)is_focused };
    send_event(w, WIN_EVENT_FOCUS, &f, sizeof(f));
}

/* Tell every window but the desktop (which sent it) that the look changed,
   with the theme's codename, so running programs can redraw in it. */
static void send_look(void)
{
    for (int i = 0; i < stack_count; i++) {
        if (stack[i]->desktop)
            continue;
        struct win_look_event e = { .window = stack[i]->id };
        for (int k = 0; k < WIN_LOOK_THEME_MAX - 1 && current_look.theme_name[k]; k++)
            e.theme[k] = current_look.theme_name[k];
        send_event(stack[i], WIN_EVENT_LOOK, &e, sizeof(e));
    }
}

static void send_mouse_full(const struct window *w, int kind, int wheel, int dx, int dy)
{
    struct win_mouse_event m = {
        .window = w->id,
        .x = (int16_t)(pointer_x - w->frame.x), .y = (int16_t)(pointer_y - w->frame.y),
        .buttons = pointer_buttons, .kind = (uint8_t)kind, .wheel = (int8_t)wheel,
        .captured = w == captured, .dx = (int16_t)dx, .dy = (int16_t)dy,
        .ms = (uint32_t)((uint64_t)sys_clock() / 1000000),
    };
    send_event(w, WIN_EVENT_MOUSE, &m, sizeof(m));
}

static void send_mouse_wheel(const struct window *w, int kind, int wheel)
{
    send_mouse_full(w, kind, wheel, 0, 0);
}

static void send_mouse(const struct window *w, int kind)
{
    send_mouse_wheel(w, kind, 0);
}

/* The server lets go of the pointer a window holds (focus lost, a Super
   key, the lock, the prompt): it is told, and the pointer shows again. */
static void release_capture(void)
{
    if (!captured)
        return;
    struct win_capture_event e = { .window = captured->id, .captured = 0 };
    send_event(captured, WIN_EVENT_CAPTURE, &e, sizeof(e));
    captured = NULL;
    pointer_update();
}

/* The dialog (WIN_STYLE_MODAL) that the program of `w` waits for: the
   topmost one on screen, or NULL. */
static struct window *dialog_of(const struct window *w)
{
    for (int i = stack_count - 1; i >= 0; i--) {
        struct window *d = stack[i];
        if (d->blocks && d->blocks == w->owner && d->uid == w->uid && d != w && shown(d))
            return d;
    }
    return NULL;
}

/* The topmost window that waits for the dialog `d`, or NULL. */
static struct window *waits_for(const struct window *d)
{
    for (int i = stack_count - 1; d->blocks && i >= 0; i--) {
        struct window *w = stack[i];
        if (w->owner == d->blocks && w->uid == d->uid && w != d && !w->desktop && !w->toast && shown(w))
            return w;
    }
    return NULL;
}

/* Put w on top of the stack, under the toasts; redraw it if it moved. */
static void raise_window(struct window *w)
{
    if (w->desktop)                     /* pinned at the back */
        return;
    int i = 0;
    while (stack[i] != w)
        i++;
    if (i == stack_count - 1)
        return;
    for (; i < stack_count - 1; i++)
        stack[i] = stack[i + 1];
    stack[stack_count - 1] = w;
    keep_toasts_on_top();
    compose(outline(w));
}

/* Focus a window and put it on top (NULL: nothing focused). A window whose
   program waits for a dialog comes up with the dialog above it, which gets
   the focus; a dialog brings the window behind it along. */
#define MODAL_DEPTH 8                   /* a dialog's dialog's dialog... */

static void focus(struct window *w)
{
    if (exclusive && w != exclusive)    /* locked: nothing else may take focus */
        return;
    if (w && w->toast)                  /* a toast never has the keys */
        return;
    if (w) {
        struct window *chain[MODAL_DEPTH], *d;
        int n = 0;
        while (n < MODAL_DEPTH - 1 && (d = dialog_of(w)) != NULL) {  /* to the last dialog */
            w = d;
            n++;
        }
        n = 0;
        for (d = w; d && n < MODAL_DEPTH; d = waits_for(d))     /* and what waits for it */
            chain[n++] = d;
        int top = stack_count - 1;                              /* in place already? */
        while (top > 0 && stack[top]->toast)
            top--;
        int placed = top >= n - 1;
        for (int i = 0; i < n && placed; i++)
            placed = stack[top - i] == chain[i];
        while (!placed && n > 0)
            raise_window(chain[--n]);
    }
    if (w == focused)
        return;
    if (captured && captured != w)
        release_capture();
    struct window *old = focused;
    focused = w;
    if (old) {
        send_focus(old, 0);
        compose(title_bar(old));
    }
    if (w) {
        send_focus(w, 1);
        compose(title_bar(w));
    }
}

static struct window *dragging;     /* moved by its title bar */
static int drag_dx, drag_dy;        /* pointer position inside the frame */
static struct window *grab;         /* got the button press: gets the release */

/* Give the focus to the topmost window on screen; none: to the desktop
   (it takes the keys then -- arrows and Enter open its icons). */
static void focus_next(void)
{
    for (int i = stack_count - 1; i >= 0; i--)
        if (!stack[i]->desktop && !stack[i]->toast && shown(stack[i])) {
            focus(stack[i]);
            return;
        }
    focus(desktop_window());
}

/* The session is over: the programs that still show a window end with it.
   The next person to log in must not find them, least of all one that runs
   as somebody else (sudo). The login screen's own windows stay; what has no
   window (a job left running with &) is not ours to judge. */
static void end_session_programs(uint64_t desktop)
{
    int64_t greeter = sys_lookup(GREETER_NAME);
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].used && windows[i].owner != desktop &&
            (int64_t)windows[i].owner != greeter)
            sys_kill(windows[i].owner);     /* its windows go when it has: handle_exited */
}

static void remove_window(struct window *w)
{
    struct rect area = outline(w);
    int i = 0;
    while (stack[i] != w)
        i++;
    for (; i < stack_count - 1; i++)
        stack[i] = stack[i + 1];
    stack_count--;

    sys_shm_unmap((uint64_t)w->pixels);
    if (w->minimised)                   /* closed while an icon: no icon now */
        tell_desktop(w, 0);
    if (w->desktop) {                   /* the session ended */
        session_uid = session_gid = 0xFFFFFFFFu;    /* its user has no say now */
        end_session_programs(w->owner);
        input_defaults();
        set_screen_mode(system_w, system_h);
    }
    if (exclusive == w)                 /* the lock window went away: release */
        exclusive = NULL;
    if (captured == w) {                /* gone: nobody to tell */
        captured = NULL;
        pointer_hidden = -1;            /* pointer_update below decides afresh */
    }
    if (focused == w)
        focused = NULL;
    if (dragging == w)
        dragging = NULL;
    if (grab == w)
        grab = NULL;
    w->used = 0;
    compose(area);
    if (!focused)
        focus_next();
    pointer_update();                   /* over what is under it now */
}

/* Who waits for a dialog of `pid`: the program that started it or, if that
   has no window (an editor in a terminal, a shell's command), the nearest
   one above it that has: the terminal. Apps the launcher started have no
   program above them. */
static uint64_t who_waits(uint64_t pid, uint32_t uid)
{
    int64_t first = sys_parent(pid), p = first;
    for (int depth = 0; p > 0 && depth < 16; depth++) {
        for (int i = 0; i < stack_count; i++)
            if (stack[i]->owner == (uint64_t)p && stack[i]->uid == uid &&
                !stack[i]->desktop && !stack[i]->toast)
                return (uint64_t)p;
        p = sys_parent((uint64_t)p);
    }
    return first > 0 ? (uint64_t)first : 0;
}

static int64_t create_window(uint64_t owner, uint32_t uid,
                             const struct win_create_request *req, uint32_t *id_out,
                             int32_t *x_out, int32_t *y_out)
{
    uint32_t kind = WIN_STYLE_KIND(req->style);
    int desktop = kind == WIN_STYLE_DESKTOP;
    int toast   = kind == WIN_STYLE_TOAST;
    int plain   = kind == WIN_STYLE_PLAIN || toast;     /* a toast is plain, and more */
    int dialog  = kind == WIN_STYLE_DIALOG;
    int bare    = desktop || plain;             /* borderless: no decoration space */
    /* A borderless window may fill the area below the strip; a normal one must
       also leave room for its own title bar and its border. */
    int max_w = bare ? screen_w : screen_w - 2 * bw;
    int max_h = bare ? screen_h - STRIP_HEIGHT : screen_h - STRIP_HEIGHT - TITLE_HEIGHT - 2 * bw;
    if (req->width < WINDOW_MIN_SIZE || req->height < WINDOW_MIN_SIZE ||
        req->width > max_w || req->height > max_h)
        return RAT_EINVAL;

    /* The desktop's owner is the session's user, with a say over the whole
       screen: only who logged in, and only one. */
    if (desktop && (desktop_window() || (uid != RAT_ROOT_UID && uid != login_uid)))
        return RAT_EPERM;

    struct window *w = NULL;
    int room = 0;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (!windows[i].used) {
            w = &windows[i];
            room++;
        }
    if (!w || (uid != RAT_ROOT_UID && room <= ROOT_WINDOWS))
        return RAT_EFULL;

    /* The pixels, and the check that they are really all there: reading
       past a too-small buffer would crash us, and with us the desktop. */
    struct rat_shm info;
    int64_t r = sys_shm_map_info(req->shm_id, &info);
    if (r < 0)
        return r;
    if (info.size < (uint64_t)req->width * req->height * 4) {
        sys_shm_unmap(info.address);
        return RAT_EINVAL;
    }
    r = sys_watch(owner);           /* tell us when it ends: its windows go too */
    if (r < 0) {                    /* it has ended already */
        sys_shm_unmap(info.address);
        return r;
    }

    /* A desktop window is placed by the server, flush under the strip. A
       normal one goes where the program wishes, or cascades from the
       top-left; either way completely on the screen. (The places are any
       int32: compared without adding to them, or the sum could wrap.) */
    static int cascade;
    int x, y;
    if (desktop) {
        x = 0;
        y = STRIP_HEIGHT;
    } else if (plain) {
        /* Placed exactly where asked (a menu at the pointer), but kept wholly
           on screen and below the strip. Borderless, so no title-bar margin. */
        x = req->x, y = req->y;
        if (x < 0) x = 0;
        if (y < STRIP_HEIGHT) y = STRIP_HEIGHT;
        if (x > screen_w - req->width) x = screen_w - req->width;
        if (y > screen_h - req->height) y = screen_h - req->height;
    } else {
        x = req->x, y = req->y;
        if (x == WINDOW_ANYWHERE || y == WINDOW_ANYWHERE) {
            x = 80 + (cascade % 8) * 40;
            y = 70 + (cascade % 8) * 36;
            cascade++;
        }
        if (x < bw)
            x = bw;
        if (y < STRIP_HEIGHT + TITLE_HEIGHT + bw)
            y = STRIP_HEIGHT + TITLE_HEIGHT + bw;
        if (x > screen_w - bw - req->width)
            x = screen_w - bw - req->width;
        if (y > screen_h - bw - req->height)
            y = screen_h - bw - req->height;
    }

    memset(w, 0, sizeof(*w));
    w->used = 1;
    w->id = next_window_id++;
    w->owner = owner;
    w->uid = uid;
    if (dialog && (req->style & WIN_STYLE_MODAL))
        w->blocks = who_waits(owner, uid);
    w->frame = (struct rect){ x, y, req->width, req->height };
    memcpy(w->title, req->title, WINDOW_TITLE_MAX - 1);
    w->pixels = (const uint32_t *)info.address;
    w->desktop = desktop;
    w->plain = plain;
    w->toast = toast;
    w->dialog = dialog;
    w->resizable = kind == WIN_STYLE_NORMAL && (req->style & WIN_STYLE_RESIZABLE);
    if (desktop)                    /* the desktop surface is the session's; its
                                       owner is who may restyle the chrome. */
        session_uid = uid, session_gid = call_gid;
    if (desktop) {                  /* goes to the back, under every window */
        for (int i = stack_count; i > 0; i--)
            stack[i] = stack[i - 1];
        stack[0] = w;
        stack_count++;
    } else {
        stack[stack_count++] = w;
        keep_toasts_on_top();       /* a new window comes up under the toasts */
    }

    compose(outline(w));
    if (!toast)                     /* a toast pops up without taking the keys */
        focus(w);
    *id_out = w->id;
    if (x_out) *x_out = w->frame.x;
    if (y_out) *y_out = w->frame.y;
    return 0;
}

/* Answer the prompt's caller and put the prompt away. The typed text is
   wiped from our memory as soon as it is sent. */
static void prompt_finish(int64_t status)
{
    struct win_prompt_reply reply = { .status = status };
    if (status == 0)
        memcpy(reply.input, prompt.input, sizeof(reply.input));
    sys_reply(prompt.client, &reply, sizeof(reply));
    memset(prompt.input, 0, sizeof(prompt.input));
    memset(reply.input, 0, sizeof(reply.input));
    prompt.length = 0;
    prompt.active = 0;
    compose(bounding(prompt_rect(), strip_rect()));
    compose((struct rect){ prompt_rect().x - 3, prompt_rect().y - 3, PROMPT_W + 6,
                           PROMPT_H + 6 });
}

/* WIN_PROMPT: only root. The reply waits until the user answers; we go on
   serving everyone else meanwhile. */
static void start_prompt(uint64_t client, uint32_t uid, const void *buffer, uint64_t len)
{
    struct win_prompt_reply reply = { .status = RAT_EINVAL };
    if (uid != RAT_ROOT_UID)
        reply.status = RAT_EPERM;
    else if (prompt.active)
        reply.status = RAT_EFULL;
    if (reply.status != RAT_EINVAL || len != sizeof(struct win_prompt_request)) {
        sys_reply(client, &reply, sizeof(reply));
        return;
    }
    struct win_prompt_request req;
    memcpy(&req, buffer, sizeof(req));
    memcpy(prompt.title, req.title, WIN_PROMPT_LINE);
    prompt.title[WIN_PROMPT_LINE - 1] = '\0';
    for (int i = 0; i < WIN_PROMPT_LINES; i++) {
        memcpy(prompt.lines[i], req.lines[i], WIN_PROMPT_LINE);
        prompt.lines[i][WIN_PROMPT_LINE - 1] = '\0';
    }
    prompt.client = client;
    prompt.length = 0;
    release_capture();              /* the user needs the pointer back */
    prompt.active = 1;
    sys_watch(client);              /* if it dies, the prompt goes away */
    dragging = grab = NULL;         /* no window keeps the mouse meanwhile */
    compose((struct rect){ 0, 0, screen_w, screen_h });
}

static int64_t set_screen_mode(int width, int height);
static void handle_mouse(const struct input_mouse *ev);

/* WIN_SHOT: copy the screen, or the focused window with its frame, into the
   caller's shared memory (rat/window.h). The back buffer holds exactly what
   is on the screen, so the copy comes from there -- without the pointer,
   which is redrawn there without it for the moment of the copy (a card
   that draws the pointer itself keeps it out of the buffer anyway). */
static void take_shot(const struct win_shot_request *req, struct win_shot_reply *sr)
{
    struct rect r = { 0, 0, screen_w, screen_h };
    if (req->what == WIN_SHOT_ACTIVE) {
        if (focused && shown(focused) && !focused->desktop)
            r = intersect(outline(focused), r);
    } else if (req->what != WIN_SHOT_SCREEN) {
        sr->status = RAT_EINVAL;
        return;
    }
    sr->x = r.x;
    sr->y = r.y;
    sr->width = r.w;
    sr->height = r.h;
    sr->status = 0;
    if (req->shm_id == 0)
        return;                             /* the size only */

    /* Writable, or refused: never a read-only mapping we would fault on. */
    struct rat_shm info;
    int64_t m = sys_shm_map_info(req->shm_id | RAT_SHM_WRITABLE, &info);
    if (m < 0) {
        sr->status = m;
        return;
    }
    if (info.size < (uint64_t)r.w * r.h * 4) {
        sys_shm_unmap(info.address);
        sr->status = RAT_EINVAL;
        return;
    }
    struct rect under = intersect(pointer_rect(), r);
    if (!hw_pointer && under.w) {
        pointer_off = 1;
        compose(under);
    }
    uint32_t *dst = (uint32_t *)info.address;
    for (int y = 0; y < r.h; y++)
        memcpy(dst + (size_t)y * r.w, back + (size_t)(r.y + y) * screen_w + r.x, (size_t)r.w * 4);
    if (pointer_off) {
        pointer_off = 0;
        compose(under);
    }
    sys_shm_unmap(info.address);
}

static void handle_call(uint64_t client, uint32_t uid, const void *buffer, uint64_t len)
{
    struct win_create_reply reply = { .status = RAT_EINVAL };
    uint32_t op = 0;
    if (len >= sizeof(op))
        memcpy(&op, buffer, sizeof(op));
    if (op == WIN_PROMPT) {
        start_prompt(client, uid, buffer, len);
        return;
    }
    if (op == WIN_SCREEN) {
        struct win_screen_reply sr = {
            .status = 0, .width = screen_w, .height = screen_h - STRIP_HEIGHT,
        };
        sys_reply(client, &sr, sizeof(sr));
        return;
    }
    if (op == WIN_MODES) {
        static struct win_modes_reply mr;
        memset(&mr, 0, sizeof(mr));
        mr.width = screen_w;
        mr.height = screen_h;
        if (gpu->modes && gpu->set_mode) {
            struct gpu_mode modes[WIN_MODES_MAX];
            int n = gpu->modes(modes, WIN_MODES_MAX);
            for (int i = 0; i < n; i++) {
                mr.mode[i].width = modes[i].width;
                mr.mode[i].height = modes[i].height;
            }
            mr.count = (uint32_t)n;
        } else {                            /* one mode: the one it has */
            mr.mode[0].width = (uint16_t)screen_w;
            mr.mode[0].height = (uint16_t)screen_h;
            mr.count = 1;
        }
        sys_reply(client, &mr, sizeof(mr));
        return;
    }
    if (op == WIN_SET_MODE && len == sizeof(struct win_set_mode_request)) {
        struct win_set_mode_request req;
        memcpy(&req, buffer, sizeof(req));
        struct win_set_mode_reply sr = { .status = RAT_EPERM };
        if (uid == session_uid || uid == RAT_ROOT_UID)
            sr.status = set_screen_mode(req.width, req.height);
        if (sr.status == 0 && !desktop_window()) {  /* no session: the login screen's */
            system_w = screen_w;
            system_h = screen_h;
        }
        sr.width = screen_w;
        sr.height = screen_h;
        sys_reply(client, &sr, sizeof(sr));
        return;
    }
    if (op == WIN_SESSION && len == sizeof(struct win_session_request)) {
        struct win_session_reply sr = { .status = 0, .uid = WIN_NO_SESSION,
                                        .gid = WIN_NO_SESSION };
        if (desktop_window()) {
            sr.uid = session_uid;
            sr.gid = session_gid;
        }
        sys_reply(client, &sr, sizeof(sr));
        return;
    }
    if (op == WIN_IDLE && len == sizeof(struct win_idle_request)) {
        struct win_idle_reply ir = { .status = RAT_EPERM };
        if (uid == session_uid || uid == RAT_ROOT_UID) {
            uint64_t now = (uint64_t)sys_clock() / 1000000;
            ir.status = 0;
            ir.idle_ms = now > last_input_ms ? now - last_input_ms : 0;
        }
        sys_reply(client, &ir, sizeof(ir));
        return;
    }
    if (op == WIN_LIST && len == sizeof(struct win_list_request)) {
        _Static_assert(MAX_WINDOWS <= WIN_LIST_MAX, "WIN_LIST tells of every window");
        static struct win_list_reply lr;
        memset(&lr, 0, sizeof(lr));
        if (uid != session_uid && uid != RAT_ROOT_UID)
            lr.status = RAT_EPERM;
        else if (prompt.active || exclusive)
            lr.status = RAT_EBUSY;
        else
            for (int i = stack_count - 1; i >= 0; i--) {
                const struct window *w = stack[i];
                struct win_list_entry *e = &lr.window[lr.count++];
                struct rect o = outline(w);
                e->pid = w->owner;
                e->uid = w->uid;
                e->id = w->id;
                e->flags = (w == focused ? WIN_LIST_FOCUSED : 0) | (w->minimised ? WIN_LIST_MINIMISED : 0) |
                           (w->hidden ? WIN_LIST_HIDDEN : 0) | (w->maximised ? WIN_LIST_MAXIMISED : 0) |
                           (w->dialog ? WIN_LIST_DIALOG : 0) | (w->desktop ? WIN_LIST_DESKTOP : 0) |
                           (w->toast ? WIN_LIST_TOAST : 0);
                e->x = o.x, e->y = o.y, e->width = o.w, e->height = o.h;
                e->content_x = w->frame.x, e->content_y = w->frame.y;
                e->content_width = w->frame.w, e->content_height = w->frame.h;
                memcpy(e->title, w->title, sizeof(e->title));
                e->title[sizeof(e->title) - 1] = '\0';
            }
        sys_reply(client, &lr, sizeof(lr));
        return;
    }
    if (op == WIN_SHOT && len == sizeof(struct win_shot_request)) {
        struct win_shot_request req;
        memcpy(&req, buffer, sizeof(req));
        struct win_shot_reply sr = { .status = RAT_EPERM };
        if (prompt.active)
            sr.status = RAT_EBUSY;          /* the password prompt is never copied */
        else if (uid == session_uid || uid == RAT_ROOT_UID)
            take_shot(&req, &sr);
        sys_reply(client, &sr, sizeof(sr));
        return;
    }
    if (op == WIN_POINTER && len == sizeof(struct win_pointer_request)) {
        struct win_pointer_request req;
        memcpy(&req, buffer, sizeof(req));
        struct win_pointer_reply pr = { .status = RAT_EPERM };
        static int have_last;
        static uint32_t last_x, last_y;     /* the last place given, while captured */
        if (uid == RAT_ROOT_UID && req.x == WIN_POINTER_QUERY && req.y == WIN_POINTER_QUERY) {
            pr.status = 0;                  /* only asking: is it captured? */
            have_last = 0;
        } else if (uid == RAT_ROOT_UID && captured) {
            /* Held: the pointer stays. A new place is a movement by the
               difference from the last one (the simulator; VirtualBox
               until vmmdevd turns absolute positions off). */
            if (have_last) {
                int dx = (int)(((int64_t)req.x - last_x) * (screen_w - 1) / WIN_POINTER_RANGE);
                int dy = (int)(((int64_t)req.y - last_y) * (screen_h - 1) / WIN_POINTER_RANGE);
                if (dx || dy) {
                    struct input_mouse m = { .dx = (int16_t)dx, .dy = (int16_t)dy,
                                             .buttons = pointer_buttons };
                    last_input_ms = (uint64_t)sys_clock() / 1000000;
                    handle_mouse(&m);
                }
            }
            last_x = req.x;
            last_y = req.y;
            have_last = 1;
            pr.status = 0;
        } else if (uid == RAT_ROOT_UID) {
            have_last = 0;
            /* The place on this screen; then as a mouse movement to there,
               so everything a move does happens (hover, drags), at no
               speed setting, with the buttons as they are. */
            uint32_t x = req.x > WIN_POINTER_RANGE ? WIN_POINTER_RANGE : req.x;
            uint32_t y = req.y > WIN_POINTER_RANGE ? WIN_POINTER_RANGE : req.y;
            int tx = (int)((uint64_t)x * (uint64_t)(screen_w - 1) / WIN_POINTER_RANGE);
            int ty = (int)((uint64_t)y * (uint64_t)(screen_h - 1) / WIN_POINTER_RANGE);
            struct input_mouse m = { .dx = (int16_t)(tx - pointer_x), .dy = (int16_t)(ty - pointer_y),
                                     .buttons = pointer_buttons };
            if (m.dx || m.dy)               /* the host's mouse moved: someone is there */
                last_input_ms = (uint64_t)sys_clock() / 1000000;
            handle_mouse(&m);
            pr.status = 0;
        }
        pr.captured = captured != NULL;
        sys_reply(client, &pr, sizeof(pr));
        return;
    }
    if (op == WIN_CAPTURE && len == sizeof(struct win_capture_request)) {
        struct win_capture_request req;
        memcpy(&req, buffer, sizeof(req));
        struct window *w = find_window(req.window);
        struct win_capture_reply cr = { .status = RAT_EINVAL };
        if (w && w->owner == client) {
            cr.status = 0;
            w->hide_pointer = (req.mode & WIN_CAPTURE_HIDE) != 0;
            if (!(req.mode & WIN_CAPTURE_RELATIVE)) {
                if (captured == w) {        /* let go: the program's own call */
                    captured = NULL;
                }
            } else if (w != focused || prompt.active || (exclusive && exclusive != w)) {
                cr.status = RAT_EBUSY;
            } else {
                captured = w;               /* captured_mouse sends it everything */
                dragging = grab = NULL;
            }
            pointer_update();
        }
        sys_reply(client, &cr, sizeof(cr));
        return;
    }
    if (op == WIN_WARP && len == sizeof(struct win_warp_request)) {
        struct win_warp_request req;
        memcpy(&req, buffer, sizeof(req));
        struct window *w = find_window(req.window);
        struct win_warp_reply wr = { .status = RAT_EINVAL };
        if (w && w->owner == client) {
            if (w != focused || !shown(w)) {
                wr.status = RAT_EBUSY;
            } else {
                wr.status = 0;
                if (!captured) {
                    int x = clamp(req.x, 0, w->frame.w - 1), y = clamp(req.y, 0, w->frame.h - 1);
                    struct rect old = pointer_rect();
                    int dx = w->frame.x + x - pointer_x, dy = w->frame.y + y - pointer_y;
                    pointer_x = clamp(w->frame.x + x, 0, screen_w - 1);
                    pointer_y = clamp(w->frame.y + y, 0, screen_h - 1);
                    send_mouse_full(w, WIN_MOUSE_MOVE, 0, dx, dy);
                    if (hw_pointer) {
                        gpu->cursor_move(pointer_x, pointer_y, !pointer_hidden);
                    } else {
                        compose(old);
                        compose(pointer_rect());
                    }
                    pointer_update();
                }
            }
        }
        sys_reply(client, &wr, sizeof(wr));
        return;
    }
    if (op == WIN_TITLE && len == sizeof(struct win_title_request)) {
        struct win_title_request req;
        memcpy(&req, buffer, sizeof(req));
        struct window *w = find_window(req.window);
        struct win_title_reply tr = { .status = RAT_EINVAL };
        if (w && w->owner == client) {
            tr.status = 0;
            req.title[WINDOW_TITLE_MAX - 1] = '\0';
            memcpy(w->title, req.title, WINDOW_TITLE_MAX);
            if (w->minimised) {             /* its icon on the desktop has the title */
                tell_desktop(w, 0);
                tell_desktop(w, 1);
            } else if (shown(w) && !w->desktop && !w->plain) {
                compose(title_bar(w));
            }
        }
        sys_reply(client, &tr, sizeof(tr));
        return;
    }
    if (op == WIN_FOCUS && len == sizeof(struct win_focus_request)) {
        struct win_focus_request req;
        memcpy(&req, buffer, sizeof(req));
        struct window *w = find_window(req.window);
        struct win_focus_reply fr = { .status = RAT_EINVAL };
        if (w && w->owner == client) {      /* only your own window */
            focus(w);
            fr.status = 0;
        }
        sys_reply(client, &fr, sizeof(fr));
        return;
    }
    if (op == WIN_GRAB && len == sizeof(struct win_grab_request)) {
        struct win_grab_request req;
        memcpy(&req, buffer, sizeof(req));
        struct window *w = find_window(req.window);
        struct win_grab_reply gr = { .status = RAT_EPERM };
        if (uid == RAT_ROOT_UID && w && w->owner == client) {   /* root only */
            if (req.grab) {
                exclusive = w;
                focus(w);                   /* focus and raise it */
            } else if (exclusive == w) {
                exclusive = NULL;
            }
            compose((struct rect){ 0, 0, screen_w, screen_h });    /* toasts go, or come back */
            gr.status = 0;
        }
        sys_reply(client, &gr, sizeof(gr));
        return;
    }
    if (op == WIN_LOGIN && len == sizeof(struct win_login_request)) {
        struct win_login_request req;
        memcpy(&req, buffer, sizeof(req));
        struct win_login_reply lr = { .status = RAT_EPERM };
        if (uid == RAT_ROOT_UID) {
            login_uid = req.uid;
            lr.status = 0;
        }
        sys_reply(client, &lr, sizeof(lr));
        return;
    }
    if (op == WIN_APPEARANCE && len == sizeof(struct win_appearance_request)) {
        struct win_appearance_request req;
        memcpy(&req, buffer, sizeof(req));
        struct win_appearance_reply ar = { .status = RAT_EPERM };
        if (uid == session_uid) {           /* only the session's own user */
            apply_appearance(&req.look, &req.chrome);
            chrome_font_ok = current_look.font[0] &&
                             gfx_load_font(current_look.font, &chrome_font) == 0 &&
                             chrome_font.mode == GFX_FONT_GRAY;
            read_os_name();
            tray_layout();
            compose((struct rect){ 0, 0, screen_w, screen_h });
            send_look();
            ar.status = 0;
        }
        sys_reply(client, &ar, sizeof(ar));
        return;
    }
    if (op == WIN_INPUT && len == sizeof(struct win_input_request)) {
        struct win_input_request req;
        memcpy(&req, buffer, sizeof(req));
        req.layout[WIN_INPUT_LAYOUT_MAX - 1] = 0;
        struct win_input_reply ir = { .status = 0 };
        const struct keymap *m = keymap_find(req.layout);
        if (uid != session_uid && uid != 0) {
            ir.status = RAT_EPERM;
        } else if (!m) {
            ir.status = RAT_EINVAL;
        } else {
            layout = m;
            keystate.dead = 0;
            mouse_speed = clamp(req.mouse_speed, WIN_MOUSE_SPEED_MIN, WIN_MOUSE_SPEED_MAX);
            left_handed = req.left_handed != 0;
        }
        sys_reply(client, &ir, sizeof(ir));
        return;
    }
    if (op == WIN_TRAY && len == sizeof(struct win_tray_request)) {
        struct win_tray_request req;
        memcpy(&req, buffer, sizeof(req));
        req.text[WIN_TRAY_TEXT - 1] = 0;
        struct win_tray_reply tr = { .status = 0 };
        if (uid != session_uid || req.slot >= WIN_TRAY_SLOTS) {
            tr.status = uid != session_uid ? RAT_EPERM : RAT_EINVAL;
        } else if (tray[req.slot].owner && tray[req.slot].owner != client) {
            tr.status = RAT_EEXIST;
        } else {
            struct tray_item *t = &tray[req.slot];
            if (!req.text[0]) {
                memset(t, 0, sizeof(*t));
            } else {
                if (!t->owner)
                    sys_watch(client);  /* its items go when it ends */
                t->owner = client;
                memcpy(t->text, req.text, WIN_TRAY_TEXT);
            }
            tray_layout();
            compose(strip_rect());
        }
        sys_reply(client, &tr, sizeof(tr));
        return;
    }
    if (op == WIN_CREATE && len == sizeof(struct win_create_request)) {
        struct win_create_request req;
        memcpy(&req, buffer, sizeof(req));
        req.title[WINDOW_TITLE_MAX - 1] = 0;
        reply.status = create_window(client, uid, &req, &reply.window, &reply.x, &reply.y);
    }
    sys_reply(client, &reply, sizeof(reply));
}

/* ---- Maximise and restore ----------------------------------------------- */

/* The frame a maximised window gets: the whole area below the strip, less
   its own title bar and border (the most create_window allows). */
static struct rect maximised_frame(void)
{
    return (struct rect){ bw, STRIP_HEIGHT + TITLE_HEIGHT + bw,
                          screen_w - 2 * bw, screen_h - STRIP_HEIGHT - TITLE_HEIGHT - 2 * bw };
}

/* The maximise button: ask the program for pixels of the other size. The
   window changes when the answer comes (apply_resize), not now: until then
   its pixels are still the old size. */
static void toggle_maximise(struct window *w)
{
    if (w->resizing)
        return;                     /* still waiting for the last answer */
    if (w->maximised) {
        w->target = w->restore;
    } else {
        w->restore = w->frame;
        w->target = maximised_frame();
    }
    w->resizing = 1;
    struct win_resize_event e = { .window = w->id, .width = w->target.w, .height = w->target.h };
    send_event(w, WIN_EVENT_RESIZE, &e, sizeof(e));
}

/*
 * The program answered toggle_maximise's WIN_EVENT_RESIZE: r->shm_id is its
 * new buffer, r->width x r->height pixels. Show it in place of the old one.
 *
 * The buffer must really hold r->width * r->height * 4 bytes: reading past
 * a short one would crash the display server, and the whole desktop with
 * it. Its size says which frame goes with it: w->target's (the window
 * takes w->target and w->maximised flips), or the present one (the
 * program could not resize and sent its old buffer back). Any other size
 * is refused. The old pixels are let go, and both the area the window
 * covered and the one it covers now are redrawn.
 *
 * 0 when the new buffer is in, a negative RAT_E* code if not (then the
 * window is exactly as it was).
 */
static int64_t apply_resize(struct window *w, const struct win_resize *r)
{
    struct rat_shm info;
    int64_t info_result = sys_shm_map_info(r->shm_id, &info);
    if (info_result < 0)
        return info_result;

    if (info.size < (uint64_t)r->width * (uint64_t)r->height * (uint64_t)4) {
        sys_shm_unmap((uint64_t)info.address);
        return RAT_EINVAL;
    }

    /* Which frame goes with this buffer: the size asked for (maximised or
       restored), or the present one (the program could not resize and sent
       its old size back). The frame must match the buffer exactly --
       draw_content reads frame.w x frame.h pixels from it -- so any other
       size is refused. */
    struct rect frame;
    int flip;
    if (r->width == w->target.w && r->height == w->target.h) {
        frame = w->target;
        flip = 1;
    } else if (r->width == w->frame.w && r->height == w->frame.h) {
        frame = w->frame;
        flip = 0;
    } else {
        sys_shm_unmap((uint64_t)info.address);
        return RAT_EINVAL;
    }

    struct rect before = outline(w);            /* what it covers now */
    uint32_t* old_pixels = (uint32_t*)w->pixels;
    w->pixels = (uint32_t*)info.address;
    w->frame = frame;
    if (flip && !w->refit)
        w->maximised = !w->maximised;
    w->refit = 0;
    sys_shm_unmap((uint64_t)old_pixels);

    // outline | compose: the area it left (restore shrinks it), and its new one
    compose(before);
    compose(outline(w));

    return 0;
}

static void handle_resize(uint64_t from, const struct rat_message *msg)
{
    struct win_resize r;
    memcpy(&r, msg->data, sizeof(r));
    struct window *w = find_window(r.window);
    if (!w || w->owner != from || !w->resizing)
        return;                     /* only the owner, and only when asked */
    w->resizing = 0;
    if (apply_resize(w, &r) < 0) {
        w->refit = 0;
        return;
    }
    /* It may have moved too: libgfx keeps the position for popups. */
    struct win_moved_event m = { .window = w->id, .x = (int16_t)w->frame.x,
                                 .y = (int16_t)w->frame.y };
    send_event(w, WIN_EVENT_MOVED, &m, sizeof(m));
}

/* ---- Minimise and restore ----------------------------------------------- */

/*
 * Minimise window w to a desktop icon (on = 1), or bring it back (on = 0).
 *
 * Without a desktop window (the login screen) nothing is minimised: there
 * would be no icon to bring it back from. A minimised window passes the
 * focus on (focus_next skips windows not shown(), so the flag is set
 * first). One brought back is shown again even after a Super-D in between
 * (w->hidden cleared) and gets the focus; focus() raises it but redraws
 * only when the stacking changed, so its outline is composed here too.
 */
static void set_minimised(struct window *w, int on)
{
    if (on) {
        /* No desktop (the login screen): no icon to bring it back from. */
        if (w == NULL || w->minimised == 1 || !desktop_window())
            return;

        w->minimised = 1;
        if (focused == w)               /* only when it had the focus */
            focus_next();
        tell_desktop(w, 1);
    } else {
        if (w->minimised == 0)
            return;

        w->minimised = 0;
        w->hidden = 0;
        tell_desktop(w, 0);
        focus(w);
    }

    compose(outline(w));
}

/* The desktop asked for a window back (its icon was opened). Only the
   desktop's own program may: no other program can unhide windows. */
static void handle_restore(uint64_t from, const struct rat_message *msg)
{
    struct win_restore r;
    memcpy(&r, msg->data, sizeof(r));
    struct window *d = desktop_window();
    struct window *w = find_window(r.window);
    if (!d || d->owner != from || !w)
        return;
    set_minimised(w, 0);
}

static void handle_damage(uint64_t from, const struct rat_message *msg)
{
    struct win_damage d;
    memcpy(&d, msg->data, sizeof(d));
    struct window *w = find_window(d.window);
    if (!w || w->owner != from)
        return;                     /* only the owner draws in its window */
    struct rect r = intersect((struct rect){ d.x, d.y, d.w, d.h },
                              (struct rect){ 0, 0, w->frame.w, w->frame.h });
    r.x += w->frame.x;
    r.y += w->frame.y;
    compose(r);
}

static void handle_exited(uint64_t pid)
{
    eventq_forget(&events, pid);
    if (prompt.active && prompt.client == pid) {
        prompt.active = 0;          /* nobody to answer: just put it away */
        memset(prompt.input, 0, sizeof(prompt.input));
        prompt.length = 0;
        compose((struct rect){ 0, 0, screen_w, screen_h });
    }
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].used && windows[i].owner == pid)
            remove_window(&windows[i]);
    int tray_changed = 0;
    for (int i = 0; i < WIN_TRAY_SLOTS; i++)
        if (tray[i].owner == pid) {
            memset(&tray[i], 0, sizeof(tray[i]));
            tray_changed = 1;
        }
    if (tray_changed) {
        tray_layout();
        compose(strip_rect());
    }
}

/* A press on the strip: if it hit a tray item, tell the item's owner. Focus
   stays where it is, so a popup the owner already shows keeps it. */
static void hotkey_to_desktop(uint32_t id);     /* defined below, in Input */

static void tray_click(uint8_t pressed)
{
    for (int i = 0; i < WIN_TRAY_SLOTS; i++) {
        struct tray_item *t = &tray[i];
        if (t->owner && pointer_x >= t->x && pointer_x < t->x + t->w) {
            struct win_tray_event e = {
                .slot = (uint32_t)i, .x = (int16_t)t->x, .w = (int16_t)t->w,
                .buttons = pressed,
            };
            struct rat_message msg = { .type = WIN_EVENT_TRAY };
            memcpy(msg.data, &e, sizeof(e));
            eventq_send(&events, t->owner, &msg);
            return;
        }
    }
    /* The system's name at the left end: the desktop's menu (Settings, Log
       out, Shut down), also when windows cover the desktop. */
    if ((pressed & INPUT_BUTTON_LEFT) && pointer_x < 16 + strip_text_width(os_name))
        hotkey_to_desktop(WIN_HOTKEY_MENU);
}

/* ------------------------------------------------------------------------ */
/* Input                                                                    */
/* ------------------------------------------------------------------------ */

static void move_window(struct window *w, int x, int y)
{
    /* Keep the title bar reachable, and the strip uncovered. */
    if (y < STRIP_HEIGHT + TITLE_HEIGHT + bw)
        y = STRIP_HEIGHT + TITLE_HEIGHT + bw;
    if (y > screen_h - 8)
        y = screen_h - 8;
    if (x < 40 - w->frame.w)
        x = 40 - w->frame.w;
    if (x > screen_w - 40)
        x = screen_w - 40;
    struct rect before = outline(w);
    w->frame.x = x;
    w->frame.y = y;
    compose(bounding(before, outline(w)));
}

/* ---- Screen modes -------------------------------------------------------- */

/* The area below the strip: what WIN_SCREEN reports, and a desktop fills. */
static struct rect usable_area(void)
{
    return (struct rect){ 0, STRIP_HEIGHT, screen_w, screen_h - STRIP_HEIGHT };
}

/* Ask a window's program for pixels of a new size, as maximising does
   (apply_resize takes the answer), but keep it maximised or not. */
static void refit_window(struct window *w, struct rect target)
{
    if (w->resizing)
        return;                     /* an answer is still due: it keeps that size */
    if (target.w == w->frame.w && target.h == w->frame.h) {
        w->frame.x = target.x;
        w->frame.y = target.y;
        return;
    }
    w->target = target;
    w->resizing = 1;
    w->refit = 1;
    struct win_resize_event e = { .window = w->id, .width = target.w, .height = target.h };
    send_event(w, WIN_EVENT_RESIZE, &e, sizeof(e));
}

/*
 * Switch the screen to width x height (WIN_SET_MODE). The backend sets the
 * mode; a new back buffer of the new size is made first, so a failure
 * leaves everything as it was. Then the windows follow:
 *   - the desktop, maximised windows, and plain windows that filled the
 *     usable area (the login screen) are asked for pixels of the new size;
 *     until their answers come they are drawn as they were, clipped;
 *   - any other window keeps its size and is moved back on screen if the
 *     screen shrank from under it;
 *   - every window hears of the new size (WIN_EVENT_SCREEN).
 */
static int64_t set_screen_mode(int width, int height)
{
    if (width == screen_w && height == screen_h)
        return 0;
    if (!gpu->set_mode || width <= 0 || height <= 0 || width > 16384 || height > 16384)
        return RAT_EINVAL;
    uint64_t old_size = (uint64_t)screen_w * screen_h * 4;
    uint64_t new_size = (uint64_t)width * height * 4;
    int64_t mem = sys_mmap(0, new_size);
    if (mem < 0)
        return mem;
    if (gpu->set_mode((uint32_t)width, (uint32_t)height) != 0 ||
        (int)gpu->width() != width || (int)gpu->height() != height) {
        sys_munmap((uint64_t)mem, new_size);
        return RAT_EINVAL;
    }
    struct rect old_area = usable_area();
    sys_munmap((uint64_t)back, old_size);
    back = (uint32_t *)mem;
    screen_w = width;
    screen_h = height;

    pointer_x = clamp(pointer_x, 0, screen_w - 1);
    pointer_y = clamp(pointer_y, 0, screen_h - 1);
    if (hw_pointer)
        gpu->cursor_move(pointer_x, pointer_y, !pointer_hidden);

    for (int i = 0; i < stack_count; i++) {
        struct window *w = stack[i];
        if (w->desktop) {
            refit_window(w, usable_area());
        } else if (w->maximised) {
            refit_window(w, maximised_frame());
        } else if (w->plain && w->frame.x == old_area.x && w->frame.y == old_area.y &&
                   w->frame.w == old_area.w && w->frame.h == old_area.h) {
            refit_window(w, usable_area());
        } else {
            int x = w->frame.x, y = w->frame.y;
            move_window(w, x, y);           /* clamps it on screen */
            if (w->frame.x != x || w->frame.y != y) {
                struct win_moved_event m = { .window = w->id, .x = (int16_t)w->frame.x,
                                             .y = (int16_t)w->frame.y };
                send_event(w, WIN_EVENT_MOVED, &m, sizeof(m));
            }
        }
    }
    tray_layout();
    compose((struct rect){ 0, 0, screen_w, screen_h });

    for (int i = 0; i < stack_count; i++) {
        struct win_screen_event e = { .window = stack[i]->id, .width = screen_w,
                                      .height = screen_h - STRIP_HEIGHT };
        send_event(stack[i], WIN_EVENT_SCREEN, &e, sizeof(e));
    }
    char line[64];
    rat_snprintf(line, sizeof line, "screen mode %dx%d\n", screen_w, screen_h);
    print(line);
    return 0;
}

/* ---- Input settings ------------------------------------------------------ */

/* The character a key types on the session's layout, in place of the
   driver's US guess. AltGr picking a character is not Alt: a program must
   not take AltGr+Q (@ on a German keyboard) for an Alt shortcut. */
static void translate_key(struct input_key *k)
{
    if (!layout)
        layout = keymap_default();
    k->ch = keymap_translate(layout, &keystate, k);
    k->ascii = k->ch < 0x80 ? (char)k->ch : 0;
    if (layout->altgr && (k->modifiers & INPUT_MOD_ALTGR))
        k->modifiers &= (uint8_t)~INPUT_MOD_ALT;
}

/* Mouse speed: the movement times a factor in quarters (speed 5 = 4/4, as
   the mouse reports). What a slow factor leaves over is kept for the next
   packet, so slow movements still add up. Left-handed: the buttons swap. */
static void adjust_mouse(struct input_mouse *m)
{
    static const int quarters[WIN_MOUSE_SPEED_MAX + 1] = { 4, 1, 2, 2, 3, 4, 5, 6, 8, 10, 12 };
    static int rest_x, rest_y;
    int f = quarters[mouse_speed];
    int x = m->dx * f + rest_x, y = m->dy * f + rest_y;
    m->dx = (int16_t)(x / 4);
    m->dy = (int16_t)(y / 4);
    rest_x = x % 4;
    rest_y = y % 4;
    if (left_handed) {
        uint8_t b = m->buttons & (uint8_t)~(INPUT_BUTTON_LEFT | INPUT_BUTTON_RIGHT);
        if (m->buttons & INPUT_BUTTON_LEFT)  b |= INPUT_BUTTON_RIGHT;
        if (m->buttons & INPUT_BUTTON_RIGHT) b |= INPUT_BUTTON_LEFT;
        m->buttons = b;
    }
}

/* The session ended: the next one starts from the defaults. */
static void input_defaults(void)
{
    layout = keymap_default();
    keystate.dead = 0;
    mouse_speed = WIN_MOUSE_SPEED_DEFAULT;
    left_handed = 0;
}

/* A window holds the pointer: it stays put, and everything the mouse
   does goes to that window, the movements as dx, dy. */
static void captured_mouse(const struct input_mouse *ev)
{
    if (ev->dx || ev->dy)
        send_mouse_full(captured, WIN_MOUSE_MOVE, 0, ev->dx, ev->dy);
    uint8_t changed = ev->buttons ^ pointer_buttons;
    uint8_t pressed = ev->buttons & ~pointer_buttons;
    pointer_buttons = ev->buttons;
    if (changed)
        send_mouse(captured, pressed ? WIN_MOUSE_PRESS : WIN_MOUSE_RELEASE);
    if (ev->wheel)
        send_mouse_wheel(captured, WIN_MOUSE_WHEEL, ev->wheel);
}

static void handle_mouse(const struct input_mouse *ev)
{
    if (captured && !prompt.active) {
        captured_mouse(ev);
        return;
    }
    if (ev->dx || ev->dy) {
        struct rect old = pointer_rect();
        int was_x = pointer_x, was_y = pointer_y;
        pointer_x += ev->dx;
        pointer_y += ev->dy;
        if (pointer_x < 0) pointer_x = 0;
        if (pointer_y < 0) pointer_y = 0;
        if (pointer_x > screen_w - 1) pointer_x = screen_w - 1;
        if (pointer_y > screen_h - 1) pointer_y = screen_h - 1;

        if (dragging) {
            move_window(dragging, pointer_x - drag_dx, pointer_y - drag_dy);
        } else {
            struct window *target = grab ? grab : window_at(pointer_x, pointer_y);
            if (target && (target == grab || (inside(target->frame, pointer_x, pointer_y) && !dialog_of(target))))
                send_mouse_full(target, WIN_MOUSE_MOVE, 0, pointer_x - was_x, pointer_y - was_y);
        }
        pointer_update();
        if (hw_pointer) {
            gpu->cursor_move(pointer_x, pointer_y, !pointer_hidden);
        } else {
            compose(old);               /* where it was: what was under it comes back */
            compose(pointer_rect());    /* where it is now */
        }
    }

    uint8_t pressed = ev->buttons & ~pointer_buttons;
    uint8_t released = pointer_buttons & ~ev->buttons;
    pointer_buttons = ev->buttons;

    if (pressed && prompt.active)
        pressed = 0;                /* the prompt is answered with keys only */
    if (pressed && exclusive) {
        /* Locked: only the grabbing window sees the mouse; the strip is dead. */
        if (inside(exclusive->frame, pointer_x, pointer_y)) {
            grab = exclusive;
            send_mouse(exclusive, WIN_MOUSE_PRESS);
        }
    } else if (pressed && pointer_y < STRIP_HEIGHT) {
        tray_click(pressed);        /* no window may be up here: only the strip */
    } else if (pressed) {
        struct window *w = window_at(pointer_x, pointer_y);
        focus(w);
        int bare = w && (w->desktop || w->plain);   /* no close box, no drag bar */
        if (w && dialog_of(w)) {
            /* Its program waits for a dialog, now in front: what is clicked
               here would only be acted on later. It can be moved aside. */
            if (!bare && (pressed & INPUT_BUTTON_LEFT) && inside(title_bar(w), pointer_x, pointer_y) &&
                title_btn_at(w, pointer_x, pointer_y) < 0) {
                dragging = w;
                drag_dx = pointer_x - w->frame.x;
                drag_dy = pointer_y - w->frame.y;
            }
        } else if (w && !bare && inside(close_box(w), pointer_x, pointer_y)) {
            send_event(w, WIN_EVENT_CLOSE, &w->id, sizeof(w->id));
        } else if (w && !bare && title_btn_at(w, pointer_x, pointer_y) == BTN_MAXIMISE) {
            toggle_maximise(w);
        } else if (w && !bare && title_btn_at(w, pointer_x, pointer_y) == BTN_MINIMISE) {
            set_minimised(w, 1);
        } else if (w && !bare && inside(title_bar(w), pointer_x, pointer_y)) {
            if (pressed & INPUT_BUTTON_LEFT) {
                dragging = w;
                drag_dx = pointer_x - w->frame.x;
                drag_dy = pointer_y - w->frame.y;
            }
        } else if (w && inside(w->frame, pointer_x, pointer_y)) {
            grab = w;
            send_mouse(w, WIN_MOUSE_PRESS);
        }
    }
    if (released) {
        if (grab)
            send_mouse(grab, WIN_MOUSE_RELEASE);
        if (!pointer_buttons && dragging) {     /* a drag ended: say where to */
            struct win_moved_event m = { .window = dragging->id,
                                         .x = (int16_t)dragging->frame.x,
                                         .y = (int16_t)dragging->frame.y };
            send_event(dragging, WIN_EVENT_MOVED, &m, sizeof(m));
        }
        if (!pointer_buttons)
            dragging = grab = NULL;
    }
    /* The wheel scrolls what is under the pointer, focused or not (the
       window holding the buttons during a drag; only the locked one while
       a window has the screen to itself). Nothing while the prompt is up. */
    if (ev->wheel && !prompt.active && !dragging) {
        struct window *w = grab ? grab : window_at(pointer_x, pointer_y);
        if (exclusive && w != exclusive)
            w = NULL;
        if (w && (w == grab || (inside(w->frame, pointer_x, pointer_y) && !dialog_of(w))))
            send_mouse_wheel(w, WIN_MOUSE_WHEEL, ev->wheel);
    }
}

/* While the prompt is shown, every key is for it: no window sees what is
   typed. Escape cancels, Enter answers, Backspace deletes. */
static void prompt_key(const struct input_key *key)
{
    if (!key->pressed)
        return;
    if (key->scancode == 0x01 && !key->extended) {
        prompt_finish(RAT_ENOENT);
        return;
    }
    if (key->scancode == 0x1C) {                    /* Enter, either one */
        prompt.input[prompt.length] = '\0';
        prompt_finish(0);
        return;
    }
    if (key->scancode == 0x0E && !key->extended) {
        utf8_pop(prompt.input, &prompt.length);
    } else if (!utf8_printable(key->ch) ||
               utf8_append(prompt.input, WIN_PROMPT_INPUT, &prompt.length, key->ch) < 0) {
        return;
    }
    struct rect r = prompt_rect();
    compose((struct rect){ r.x, r.y + 100, r.w, 30 });
}

/* Alt-Tab brings the next window to the front, Shift-Alt-Tab the previous.
   Desktop windows (pinned at the back) are skipped. Forward rotates the front
   window to the back of the app group so the one behind it surfaces; backward
   lifts the bottom app window to the front. */
static void cycle_windows(int forward)
{
    int base = 0;                           /* first non-desktop window */
    while (base < stack_count && stack[base]->desktop)
        base++;
    int end = stack_count;                  /* the toasts on top are not switched to */
    while (end > base && stack[end - 1]->toast)
        end--;
    if (end - base < 2)                     /* nothing to switch to */
        return;

    /* Rotate until a window on screen is on top: minimised ones are passed
       over (their icons bring them back). At most once round. */
    for (int turn = base; turn < end; turn++) {
        if (forward) {
            struct window *top = stack[end - 1];
            for (int i = end - 1; i > base; i--)
                stack[i] = stack[i - 1];
            stack[base] = top;
        } else {
            struct window *bottom = stack[base];
            for (int i = base; i < end - 1; i++)
                stack[i] = stack[i + 1];
            stack[end - 1] = bottom;
        }
        /* One that waits for a dialog comes up with its dialog, not alone. */
        if (shown(stack[end - 1]) && !dialog_of(stack[end - 1]))
            break;
    }
    if (!shown(stack[end - 1]))
        return;                             /* all minimised or hidden */
    focus(stack[end - 1]);                  /* events + title bars */
    compose((struct rect){ 0, 0, screen_w, screen_h });   /* the whole z-order moved */
}

/* Super-D: minimise every window to bare the desktop; press it again to bring
   them all back. A simple global "show desktop", not per-window minimise. */
static void toggle_show_desktop(void)
{
    int any_visible = 0;
    for (int i = 0; i < stack_count; i++)
        if (!stack[i]->desktop && !stack[i]->toast && shown(stack[i]))
            any_visible = 1;

    for (int i = 0; i < stack_count; i++)
        if (!stack[i]->desktop && !stack[i]->toast)     /* toasts stay */
            stack[i]->hidden = any_visible;     /* visible -> hide all; else show */

    focus_next();       /* hid them: the desktop takes the keys; else the top one */
    compose((struct rect){ 0, 0, screen_w, screen_h });
}

/* Super-E (open the file browser), PrtSc (a screenshot): the server does
   not start programs itself; it forwards the shortcut to the desktop window,
   which does. */
static void hotkey_to_desktop(uint32_t id)
{
    for (int i = 0; i < stack_count; i++)
        if (stack[i]->desktop) {
            struct win_hotkey_event h = { .window = stack[i]->id, .id = id };
            send_event(stack[i], WIN_EVENT_HOTKEY, &h, sizeof(h));
            return;
        }
}

static void handle_key(const struct input_key *key)
{
    if (prompt.active) {
        prompt_key(key);
        return;
    }
    /* A screen lock takes every key, and no window switching gets past it. */
    if (exclusive) {
        struct win_key_event k = { .window = exclusive->id, .key = *key };
        send_event(exclusive, WIN_EVENT_KEY, &k, sizeof(k));
        return;
    }
    /* A Super key lets go of a captured pointer: the user's way out of a
       game's mouse look. The key then works as ever. */
    if (captured && key->pressed && key->extended && (key->scancode == 0x5B || key->scancode == 0x5C))
        release_capture();
    /* Alt-Tab / Shift-Alt-Tab switch windows; the server keeps the keys. */
    if (key->scancode == 0x0F && !key->extended && (key->modifiers & INPUT_MOD_ALT)) {
        if (key->pressed)
            cycle_windows(!(key->modifiers & INPUT_MOD_SHIFT));
        return;
    }
    /* Super-Up: maximise or restore the focused window. */
    if (key->extended && key->scancode == 0x48 && (key->modifiers & INPUT_MOD_SUPER)) {
        if (key->pressed && focused && focused->resizable && shown(focused))
            toggle_maximise(focused);
        return;
    }
    /* Super-Down: minimise the focused window. */
    if (key->extended && key->scancode == 0x50 && (key->modifiers & INPUT_MOD_SUPER)) {
        if (key->pressed && focused && can_minimise(focused) && shown(focused))
            set_minimised(focused, 1);
        return;
    }
    /* Desktop shortcuts: Super-D shows the desktop, Super-E opens the files,
       Super-I the settings, Super-L locks the screen, Super-G the games. */
    if (!key->extended && (key->modifiers & INPUT_MOD_SUPER)) {
        if (key->scancode == 0x20) {            /* D */
            if (key->pressed)
                toggle_show_desktop();
            return;
        }
        if (key->scancode == 0x12) {            /* E */
            if (key->pressed)
                hotkey_to_desktop(WIN_HOTKEY_FILES);
            return;
        }
        if (key->scancode == 0x22) {            /* G: games (the desktop runs games --overlay) */
            if (key->pressed)
                hotkey_to_desktop(WIN_HOTKEY_GAMES);
            return;
        }
        if (key->scancode == 0x17) {            /* I: Settings */
            if (key->pressed)
                hotkey_to_desktop(WIN_HOTKEY_SETTINGS);
            return;
        }
        if (key->scancode == 0x26) {            /* L: lock (the desktop asks the greeter) */
            if (key->pressed)
                hotkey_to_desktop(WIN_HOTKEY_LOCK);
            return;
        }
    }
    /* PrtSc: a screenshot of the screen; with Shift, asking where to save
       it; with Alt, of the active window (a PS/2 keyboard sends Alt+PrtSc
       as SysRq, 0x54); with Ctrl, onto the clipboard. The desktop runs /bin/screenshot. Never past a
       screen lock or the password prompt (both return above). */
    if ((key->extended && key->scancode == 0x37) || (!key->extended && key->scancode == 0x54)) {
        if (key->pressed) {
            int copy = (key->modifiers & INPUT_MOD_CTRL) != 0;
            uint32_t id = copy ? WIN_HOTKEY_COPY_SCREEN : WIN_HOTKEY_SHOT_SCREEN;
            if (key->scancode == 0x54 || (key->modifiers & INPUT_MOD_ALT))
                id = copy ? WIN_HOTKEY_COPY_WINDOW : WIN_HOTKEY_SHOT_WINDOW;
            else if (!copy && (key->modifiers & INPUT_MOD_SHIFT))
                id = WIN_HOTKEY_SHOT_ASK;
            hotkey_to_desktop(id);
        }
        return;
    }
    if (!focused)
        return;
    struct win_key_event k = { .window = focused->id, .key = *key };
    send_event(focused, WIN_EVENT_KEY, &k, sizeof(k));
}

/* ------------------------------------------------------------------------ */

int main(uint64_t arg0, uint64_t arg1)
{
    if (gpu_init(arg0, arg1) < 0) {
        print("no usable screen\n");
        return 1;
    }
    screen_w = (int)gpu->width();
    screen_h = (int)gpu->height();
    system_w = screen_w;
    system_h = screen_h;

    int64_t mem = sys_mmap(0, (uint64_t)screen_w * screen_h * 4);
    if (mem < 0) {
        print("no memory for the back buffer\n");
        return 2;
    }
    back = (uint32_t *)mem;

    pointer_x = screen_w / 2;
    pointer_y = screen_h / 2;
    pointer_setup();
    compose((struct rect){ 0, 0, screen_w, screen_h });

    int64_t input = sys_lookup("input");
    for (int tries = 0; input < 0 && tries < 100; tries++) {
        sys_sleep(10);
        input = sys_lookup("input");
    }
    if (input >= 0) {
        struct input_feed listen = { .kind = INPUT_LISTEN };
        int64_t status = RAT_EIO;
        sys_call((uint64_t)input, &listen, sizeof listen, &status, sizeof status);
        if (status != 0)
            rat_printf("the input service refused (%ld): no keyboard and mouse\n", (long)status);
    } else {
        print("no input driver: no keyboard and mouse\n");
    }

    if (sys_register("display") < 0) {
        print("cannot register as 'display'\n");
        return 3;
    }
    rat_printf("display server: %dx%d, the screen is ours\n", screen_w, screen_h);

    for (;;) {
        /* Room for the largest request. The kernel copies at most this much
           but reports the length that was sent, so a request that did not
           fit would pass the length checks with its tail missing: every
           request type belongs in this union. */
        static union {
            struct win_create_request create;
            struct win_prompt_request prompt;
            struct win_focus_request focus;
            struct win_grab_request grab;
            struct win_appearance_request appearance;
            struct win_tray_request tray;
            struct win_shot_request shot;
            struct win_idle_request idle;
        } request_buf;
        uint8_t *request = (uint8_t *)&request_buf;
        uint64_t len;
        uint32_t uid, gid;
        uint64_t retry = eventq_flush(&events) ? EVENTQ_RETRY_MS : 0;
        int64_t client = sys_accept_timeout(request, sizeof(request_buf), &len, 1, &uid, &gid, retry);
        if (client >= 0) {
            call_gid = gid;
            handle_call((uint64_t)client, uid, request, len);
            continue;
        }
        if (client != RAT_EMSG)
            continue;

        struct rat_message msg;
        int64_t from = sys_receive(&msg);
        if (from == input && (msg.type == INPUT_MOUSE || msg.type == INPUT_KEY))
            last_input_ms = (uint64_t)sys_clock() / 1000000;
        if (from == input && msg.type == INPUT_MOUSE) {
            struct input_mouse ev;
            memcpy(&ev, msg.data, sizeof(ev));
            adjust_mouse(&ev);
            handle_mouse(&ev);
        } else if (from == input && msg.type == INPUT_KEY) {
            struct input_key key;
            memcpy(&key, msg.data, sizeof(key));
            translate_key(&key);
            handle_key(&key);
        } else if (from == RAT_KERNEL_PID && msg.type == RAT_MSG_EXITED) {
            uint64_t pid;
            memcpy(&pid, msg.data, sizeof(pid));
            handle_exited(pid);
        } else if (msg.type == WIN_MSG_DAMAGE) {
            handle_damage((uint64_t)from, &msg);
        } else if (msg.type == WIN_MSG_RESTORE) {
            handle_restore((uint64_t)from, &msg);
        } else if (msg.type == WIN_MSG_RESIZE) {
            handle_resize((uint64_t)from, &msg);
        } else if (msg.type == WIN_MSG_DESTROY) {
            uint32_t id;
            memcpy(&id, msg.data, sizeof(id));
            struct window *w = find_window(id);
            if (w && w->owner == (uint64_t)from)
                remove_window(w);
        }
    }
}
