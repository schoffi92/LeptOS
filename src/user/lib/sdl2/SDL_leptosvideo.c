/*
 * SDL_leptosvideo.c - SDL2's video driver for LeptOS (docs/sdl2.md).
 *
 * An SDL window is a libgfx window; its framebuffer is the gfx window's
 * own pixels (XRGB, = SDL_PIXELFORMAT_RGB888), so SDL_UpdateWindowSurface
 * and the software renderer draw straight into what the display shows,
 * and an update is gfx_damage + gfx_show.
 *
 * The gfx window opens late: SDL sets a new window's title only after the
 * driver created it. So the window opens when SDL first shows it, and hiding
 * it closes the gfx window. A hidden window that a program draws into has
 * pixels of its own (`hidden`), which are shown when the window is.
 *
 * Events: the display's messages for all of the program's windows come to
 * the one process mailbox. PumpEvents takes every waiting message
 * (sys_receive_poll, never waiting) and offers each to the windows in
 * turn (gfx_handle_message); WaitEventTimeout waits for the first. Another
 * thread wakes a waiting SDL_WaitEvent by sending the process a message.
 *
 * What the window protocol has no request for is done by opening the
 * window again: a new size (SDL_SetWindowSize) and fullscreen (a borderless
 * window over the desktop area, below the top strip).
 *
 * OpenGL (SDL_WINDOW_OPENGL, SDL_GL_*) is our libGL.so.1 (<GL/lept.h>,
 * docs/opengl.md), loaded when a program first asks for GL, as other
 * drivers load theirs: an SDL GL context is an LGLcontext, drawing into its
 * own buffers, and SDL_GL_SwapWindow copies them into the gfx window. A
 * window's buffers follow its size: they are resized before SDL hears of
 * a new size, so a program's glViewport on SDL_WINDOWEVENT_RESIZED draws
 * into buffers of that size.
 *
 * This file fills SDL's place for the "dummy" driver (SDL_config.h).
 */
#include "SDL_internal.h"

#include "SDL_video.h"
#include "SDL_messagebox.h"
#include "SDL_timer.h"
#include "SDL_loadso.h"
#include "video/SDL_sysvideo.h"
#include "events/SDL_events_c.h"
#include "events/SDL_keyboard_c.h"
#include "events/SDL_mouse_c.h"
#include "events/SDL_windowevents_c.h"
#include "events/scancodes_linux.h"

#include "rat.h"
#include "gfx.h"
#include "inputcfg.h"
#include "keymap.h"
#include "clip.h"
#include "GL/lept.h"

extern char *program_invocation_short_name;     /* libc: argv[0]'s last part */

#define LEPTOS_WAKEUP 0x5D1A0001ull     /* a message type of our own, to ourselves */

struct leptos_window {
    struct gfx_window gw;
    int open;                           /* gw is a window on screen */
    int fullscreen;
    uint8_t buttons;                    /* the mouse buttons held, as last seen */
    LGLcontext *gl;                     /* the GL context last made current on it */
    int captured;                       /* the display holds the pointer for it */
    Uint32 *hidden;                     /* not open: the pixels of SDL's surface */
};

/* ---- the pointer: relative mode, hiding, warping ------------------------- */

static int cursor_hidden;               /* SDL_ShowCursor(0): hidden over our windows */
static int relative_wanted;             /* SDL_SetRelativeMouseMode(SDL_TRUE) */

/* What the pointer does over one window: hidden or not, held (relative
   mode: SDL wants it and the window has the keys) or not. */
static void pointer_mode(SDL_Window *window, struct leptos_window *lw)
{
    int relative = relative_wanted && SDL_GetKeyboardFocus() == window;
    int mode = (cursor_hidden ? GFX_POINTER_HIDE : 0) | (relative ? GFX_POINTER_RELATIVE : 0);
    lw->captured = gfx_capture_pointer(&lw->gw, mode) == 0 && relative;
}

static void pointer_mode_all(void)
{
    SDL_VideoDevice *video = SDL_GetVideoDevice();
    for (SDL_Window *window = video ? video->windows : NULL; window; window = window->next) {
        struct leptos_window *lw = window->driverdata;
        if (lw && lw->open)
            pointer_mode(window, lw);
    }
}

static int LEPTOS_SetRelativeMouseMode(SDL_bool enabled)
{
    relative_wanted = enabled != 0;     /* SDL sets mouse->relative_mode after this */
    pointer_mode_all();
    return 0;
}

/* SDL keeps a cursor; we have one pointer, the server's: shown or not. */
static SDL_Cursor *new_cursor(void)
{
    SDL_Cursor *c = SDL_calloc(1, sizeof(*c));
    if (!c)
        SDL_OutOfMemory();
    return c;
}

static SDL_Cursor *LEPTOS_CreateCursor(SDL_Surface *surface, int hot_x, int hot_y)
{
    (void)surface; (void)hot_x; (void)hot_y;
    return new_cursor();
}

static SDL_Cursor *LEPTOS_CreateSystemCursor(SDL_SystemCursor id)
{
    (void)id;
    return new_cursor();
}

static void LEPTOS_FreeCursor(SDL_Cursor *cursor)
{
    SDL_free(cursor);
}

static int LEPTOS_ShowCursor(SDL_Cursor *cursor)
{
    int hidden = cursor == NULL;
    if (hidden != cursor_hidden) {
        cursor_hidden = hidden;
        pointer_mode_all();
    }
    return 0;
}

static void LEPTOS_WarpMouse(SDL_Window *window, int x, int y)
{
    struct leptos_window *lw = window ? window->driverdata : NULL;
    if (lw && lw->open)
        gfx_warp_pointer(&lw->gw, x, y);
}

static void mouse_init(void)
{
    SDL_Mouse *mouse = SDL_GetMouse();
    mouse->CreateCursor = LEPTOS_CreateCursor;
    mouse->CreateSystemCursor = LEPTOS_CreateSystemCursor;
    mouse->ShowCursor = LEPTOS_ShowCursor;
    mouse->FreeCursor = LEPTOS_FreeCursor;
    mouse->WarpMouse = LEPTOS_WarpMouse;
    mouse->SetRelativeMouseMode = LEPTOS_SetRelativeMouseMode;
    SDL_SetDefaultCursor(new_cursor());
}

/* libGL's <GL/lept.h> functions, once SDL_GL_LoadLibrary has loaded it. */
static struct {
    LGLcontext *(*create)(int width, int height, int flags);
    void (*destroy)(LGLcontext *ctx);
    int (*make_current)(LGLcontext *ctx);
    LGLcontext *(*current)(void);
    int (*resize)(LGLcontext *ctx, int width, int height);
    void (*swap)(LGLcontext *ctx, struct gfx_window *w);
    void (*(*proc)(const char *name))(void);
} lgl;

/* A GL window's buffers: the window's size. */
static void gl_follow(SDL_Window *window, struct leptos_window *lw)
{
    if (lw->gl && lw->open)
        lgl.resize(lw->gl, lw->gw.width, lw->gw.height);
    else if (lw->gl)
        lgl.resize(lw->gl, window->w, window->h);
}

/* ---- the display's size ------------------------------------------------- */

/* The display's mode, as SDL sees it: the desktop area (what a window can
   fill: also the size of a fullscreen window). It changes while a program
   runs (a virtual machine's window is made larger or smaller), and SDL
   sizes a fullscreen window by what it knows, so it has to know. SDL calls
   this before it makes a window; a window hears WIN_EVENT_SCREEN. */
static void LEPTOS_RefreshDisplays(_THIS)
{
    int w, h;
    SDL_DisplayMode mode;
    SDL_VideoDisplay *display = _this->num_displays > 0 ? &_this->displays[0] : NULL;
    if (!display || gfx_screen_size(&w, &h) < 0 ||
        (w == display->desktop_mode.w && h == display->desktop_mode.h))
        return;
    mode = display->desktop_mode;
    mode.w = w;
    mode.h = h;
    SDL_ResetDisplayModes(0);
    SDL_SetDesktopDisplayMode(display, &mode);
    SDL_SetCurrentDisplayMode(display, &mode);
    SDL_AddDisplayMode(display, &mode);
    /* A fullscreen mode larger than the only one would fit none. */
    for (SDL_Window *window = _this->windows; window; window = window->next)
        if (window->fullscreen_mode.w > w || window->fullscreen_mode.h > h) {
            window->fullscreen_mode.w = w;
            window->fullscreen_mode.h = h;
        }
}

/* ---- windows ------------------------------------------------------------ */

/* The desktop area: the screen below the top strip, in screen coordinates. */
static void desktop_area(int *x, int *y, int *w, int *h)
{
    struct win_modes_reply m;
    *x = *y = 0;
    if (gfx_screen_size(w, h) < 0) {
        *w = 640;
        *h = 480;
    }
    if (gfx_screen_modes(&m) == 0 && m.height > *h)
        *y = m.height - *h;
}

/* The title bar and the borders around a window, with a little to spare. */
#define FRAME_W 4
#define FRAME_H 26

static int open_gfx(SDL_Window *window, struct leptos_window *lw, int w, int h)
{
    const char *title = window->title && *window->title ? window->title
                                                        : program_invocation_short_name;
    int st;
    if (lw->fullscreen) {
        int x, y;
        desktop_area(&x, &y, &w, &h);
        st = gfx_open_plain(&lw->gw, x, y, w, h, title);
    } else if (window->flags & SDL_WINDOW_RESIZABLE) {
        /* The display refuses a window larger than the desktop: it is made
           to fit, and report_geometry tells the program. */
        int x, y, most_w, most_h;
        desktop_area(&x, &y, &most_w, &most_h);
        w = SDL_min(w, most_w - FRAME_W);
        h = SDL_min(h, most_h - FRAME_H);
        st = gfx_open_resizable(&lw->gw, w, h, title);
    } else {
        st = gfx_open(&lw->gw, w, h, title);
        if (st == RAT_EINVAL) {         /* too large, or too small: as near as may be */
            int x, y, most_w, most_h;
            desktop_area(&x, &y, &most_w, &most_h);
            w = SDL_clamp(w, WINDOW_MIN_SIZE, most_w - FRAME_W);
            h = SDL_clamp(h, WINDOW_MIN_SIZE, most_h - FRAME_H);
            st = gfx_open(&lw->gw, w, h, title);
        }
    }
    if (st < 0)
        return SDL_SetError("LeptOS: the display gave no window (%d)", st);
    lw->open = 1;
    /* A change of the screen while no window of ours was open, or which was
       told to the one just closed, was not heard of. */
    LEPTOS_RefreshDisplays(SDL_GetVideoDevice());
    lw->buttons = 0;
    lw->captured = 0;
    gfx_request_focus(&lw->gw);         /* a new window has no keyboard focus */
    if (cursor_hidden)
        gfx_capture_pointer(&lw->gw, GFX_POINTER_HIDE);
    return 0;
}

/* Tell SDL where the window is and how big: the server chose. `fresh`:
   the pixels are new (the window was opened again), even at the same size. */
static void report_geometry(SDL_Window *window, struct leptos_window *lw, int fresh)
{
    gl_follow(window, lw);
    SDL_SendWindowEvent(window, SDL_WINDOWEVENT_MOVED, lw->gw.x, lw->gw.y);
    if (lw->gw.width != window->w || lw->gw.height != window->h)
        SDL_SendWindowEvent(window, SDL_WINDOWEVENT_RESIZED, lw->gw.width, lw->gw.height);
    else if (fresh)
        SDL_OnWindowResized(window);    /* SDL takes the new pixels */
}

static int ensure_open(SDL_Window *window)
{
    struct leptos_window *lw = window->driverdata;
    if (!lw)
        return SDL_SetError("LeptOS: not our window");
    if (lw->open)
        return 0;
    if (open_gfx(window, lw, window->w > 0 ? window->w : 1, window->h > 0 ? window->h : 1) < 0)
        return -1;
    if (lw->hidden && window->surface_valid) {
        /* What was drawn while it was hidden; SDL's surface has the window's
           pixels from now on (one of another size is made anew). */
        int w = SDL_min(window->w, lw->gw.width), h = SDL_min(window->h, lw->gw.height);
        for (int y = 0; y < h; y++)
            SDL_memcpy(lw->gw.pixels + (size_t)y * lw->gw.width,
                       lw->hidden + (size_t)y * window->w, (size_t)w * 4);
        if (window->w == lw->gw.width && window->h == lw->gw.height)
            window->surface->pixels = lw->gw.pixels;
        else
            window->surface_valid = SDL_FALSE;
        gfx_damage(&lw->gw, 0, 0, w, h);
        gfx_show(&lw->gw);
    }
    Uint32 *old = lw->hidden;
    lw->hidden = NULL;
    report_geometry(window, lw, 0);
    SDL_free(old);                      /* (nobody draws there any more) */
    return 0;
}

static void reopen(SDL_Window *window, int w, int h)
{
    struct leptos_window *lw = window->driverdata;
    if (!lw || !lw->open)
        return;                         /* it opens at the right size later */
    gfx_close(&lw->gw);
    lw->open = 0;
    if (open_gfx(window, lw, w, h) == 0)
        report_geometry(window, lw, 1);
}

static int LEPTOS_CreateWindow(_THIS, SDL_Window *window)
{
    struct leptos_window *lw = SDL_calloc(1, sizeof(*lw));
    if (!lw)
        return SDL_OutOfMemory();
    lw->fullscreen = (window->flags & SDL_WINDOW_FULLSCREEN) != 0;
    window->driverdata = lw;
    return 0;
}

static void LEPTOS_ShowWindow(_THIS, SDL_Window *window)
{
    ensure_open(window);
}

/* Hidden: the gfx window goes, and its pixels; what the program draws from
   now on goes to memory of its own. */
static void LEPTOS_HideWindow(_THIS, SDL_Window *window)
{
    struct leptos_window *lw = window->driverdata;
    if (SDL_GetMouseFocus() == window)
        SDL_SetMouseFocus(NULL);
    if (SDL_GetKeyboardFocus() == window)
        SDL_SetKeyboardFocus(NULL);
    if (!lw || !lw->open)
        return;
    SDL_Surface *s = window->surface;
    if (s && s->pixels == lw->gw.pixels) {
        size_t size = (size_t)s->pitch * s->h;
        if (!window->is_destroying && (lw->hidden = SDL_malloc(size)) != NULL) {
            SDL_memcpy(lw->hidden, s->pixels, size);
            s->pixels = lw->hidden;
        } else {
            s->pixels = NULL;
            s->w = s->h = 0;
            SDL_SetClipRect(s, NULL);
            window->surface_valid = SDL_FALSE;
        }
    }
    gfx_close(&lw->gw);
    lw->open = 0;
    lw->captured = 0;
}

static void LEPTOS_SetWindowSize(_THIS, SDL_Window *window)
{
    struct leptos_window *lw = window->driverdata;
    if (lw && !lw->fullscreen)
        reopen(window, window->w, window->h);
}

static void LEPTOS_SetWindowFullscreen(_THIS, SDL_Window *window, SDL_VideoDisplay *display,
                                       SDL_bool fullscreen)
{
    struct leptos_window *lw = window->driverdata;
    if (!lw || lw->fullscreen == (fullscreen != 0))
        return;
    lw->fullscreen = fullscreen != 0;
    if (window->is_destroying)
        return;
    if (window->is_hiding) {            /* LEPTOS_HideWindow comes next */
        SDL_SendWindowEvent(window, SDL_WINDOWEVENT_RESIZED, window->windowed.w,
                            window->windowed.h);
        return;
    }
    reopen(window, window->windowed.w, window->windowed.h);
}

static int LEPTOS_SetWindowInputFocus(_THIS, SDL_Window *window)
{
    struct leptos_window *lw = window->driverdata;
    return lw && lw->open ? gfx_request_focus(&lw->gw) : 0;
}

static void LEPTOS_RaiseWindow(_THIS, SDL_Window *window)
{
    LEPTOS_SetWindowInputFocus(_this, window);
}

static void LEPTOS_DestroyWindow(_THIS, SDL_Window *window)
{
    struct leptos_window *lw = window->driverdata;
    if (!lw)
        return;
    if (lw->open)
        gfx_close(&lw->gw);
    SDL_free(lw->hidden);
    SDL_free(lw);
    window->driverdata = NULL;
}

/* ---- the framebuffer: the gfx window's pixels ------------------------ */

static int LEPTOS_CreateWindowFramebuffer(_THIS, SDL_Window *window, Uint32 *format,
                                          void **pixels, int *pitch)
{
    struct leptos_window *lw = window->driverdata;
    *format = SDL_PIXELFORMAT_RGB888;
    if (lw && !lw->open && !(window->flags & SDL_WINDOW_SHOWN)) {
        SDL_free(lw->hidden);           /* (of a surface SDL has just freed) */
        lw->hidden = SDL_calloc((size_t)window->w * window->h, 4);
        if (!lw->hidden)
            return SDL_OutOfMemory();
        *pixels = lw->hidden;
        *pitch = window->w * 4;
        return 0;
    }
    if (ensure_open(window) < 0)
        return -1;
    if (window->w != lw->gw.width || window->h != lw->gw.height) {
        /* SDL took another size (fullscreen, while the screen changed): its
           surface would reach past our pixels. Tell it, for the next try. */
        report_geometry(window, lw, 0);
        return SDL_SetError("LeptOS: the window has another size now");
    }
    *pixels = lw->gw.pixels;
    *pitch = lw->gw.width * 4;
    return 0;
}

static int LEPTOS_UpdateWindowFramebuffer(_THIS, SDL_Window *window, const SDL_Rect *rects,
                                          int numrects)
{
    struct leptos_window *lw = window->driverdata;
    if (lw && lw->hidden)
        return 0;                       /* it is shown when the window is */
    if (!lw || !lw->open)
        return SDL_SetError("LeptOS: the window is not open");
    for (int i = 0; i < numrects; i++)
        gfx_damage(&lw->gw, rects[i].x, rects[i].y, rects[i].w, rects[i].h);
    gfx_show(&lw->gw);
    return 0;
}

static void LEPTOS_DestroyWindowFramebuffer(_THIS, SDL_Window *window)
{
    /* The pixels belong to the gfx window: nothing to free. */
}

/* ---- OpenGL: libGL.so.1 ------------------------------------------------ */

/* Load libGL.so.1 (or the library SDL_OPENGL_LIBRARY or the program
   names: one with <GL/lept.h>'s functions). Its thread-locals (each
   thread's current context) are fine in a dlopened library: ld.so keeps
   room for them (docs/threads.md). A program linked with -lGL has it
   loaded already, and gets that one. */
static void *gl_library;                /* loaded: lgl is its functions */
static int gl_contexts;                 /* ... and made by them, not deleted yet */

static int LEPTOS_GL_LoadLibrary(_THIS, const char *path)
{
    if (gl_library) {                   /* still here, for an old context */
        _this->gl_config.dll_handle = gl_library;
        return 0;
    }
    if (!path)
        path = SDL_getenv("SDL_OPENGL_LIBRARY");
    if (!path)
        path = "libGL.so.1";
    void *h = SDL_LoadObject(path);
    if (!h)
        return -1;                      /* (SDL_LoadObject said why) */
#define LGL_FN(field, name) (*(void **)&lgl.field = SDL_LoadFunction(h, name))
    if (!LGL_FN(create, "lglCreateContext") || !LGL_FN(destroy, "lglDestroyContext") ||
        !LGL_FN(make_current, "lglMakeCurrent") || !LGL_FN(current, "lglGetCurrentContext") ||
        !LGL_FN(resize, "lglResizeBuffers") || !LGL_FN(swap, "lglSwapWindow") ||
        !LGL_FN(proc, "lglGetProcAddress")) {
        SDL_zero(lgl);
        SDL_UnloadObject(h);
        return SDL_SetError("LeptOS: %s is not our libGL (no <GL/lept.h> functions)", path);
    }
#undef LGL_FN
    _this->gl_config.dll_handle = gl_library = h;
    SDL_strlcpy(_this->gl_config.driver_path, path, sizeof(_this->gl_config.driver_path));
    return 0;
}

static void *LEPTOS_GL_GetProcAddress(_THIS, const char *proc)
{
    void (*f)(void) = lgl.proc ? lgl.proc(proc) : NULL;
    void *p;
    SDL_memcpy(&p, &f, sizeof p);
    return p;
}

/* SDL unloads with the last GL window. A program may delete its context
   after that, which takes the library: it goes with the last context. */
static void gl_unload(void)
{
    if (!gl_library || gl_contexts > 0)
        return;
    SDL_UnloadObject(gl_library);
    gl_library = NULL;
    SDL_zero(lgl);
}

static void LEPTOS_GL_UnloadLibrary(_THIS)
{
    _this->gl_config.dll_handle = NULL;
    gl_unload();
}

static void LEPTOS_GL_GetDrawableSize(_THIS, SDL_Window *window, int *w, int *h)
{
    struct leptos_window *lw = window->driverdata;
    int open = lw && lw->open;
    if (w)
        *w = open ? lw->gw.width : window->w;
    if (h)
        *h = open ? lw->gw.height : window->h;
}

static SDL_GLContext LEPTOS_GL_CreateContext(_THIS, SDL_Window *window)
{
    /* GL 1.1, the compatibility kind: SDL asks for 2.1 by default, which
       a GL 1.1 program does not mind (GLX gives such programs whatever it
       has). A core or ES profile, or 3.0 and later, it would mind. */
    if (_this->gl_config.major_version >= 3 ||
        (_this->gl_config.profile_mask & (SDL_GL_CONTEXT_PROFILE_CORE | SDL_GL_CONTEXT_PROFILE_ES))) {
        SDL_SetError("LeptOS: OpenGL 1.1 only, not %d.%d%s", _this->gl_config.major_version,
                     _this->gl_config.minor_version,
                     _this->gl_config.profile_mask & SDL_GL_CONTEXT_PROFILE_ES ? " ES" : "");
        return NULL;
    }
    struct leptos_window *lw = window->driverdata;
    int flags = 0, w, h;
    LEPTOS_GL_GetDrawableSize(_this, window, &w, &h);
    if (_this->gl_config.depth_size > 0)
        flags |= LGL_DEPTH;
    if (_this->gl_config.stencil_size > 0)
        flags |= LGL_STENCIL;
    LGLcontext *ctx = lgl.create(w, h, flags);
    if (!ctx) {
        SDL_OutOfMemory();
        return NULL;
    }
    gl_contexts++;
    lgl.make_current(ctx);              /* SDL takes a new context as current */
    lw->gl = ctx;
    return ctx;
}

static int LEPTOS_GL_MakeCurrent(_THIS, SDL_Window *window, SDL_GLContext context)
{
    LGLcontext *ctx = context;
    if (window && ctx) {
        struct leptos_window *lw = window->driverdata;
        lw->gl = ctx;
        gl_follow(window, lw);
    }
    lgl.make_current(window ? ctx : NULL);
    return 0;
}

/* There is no vertical blank to wait for: an interval of n paces the swaps
   to 60 / n a second instead, so a program asking for vsync does not spin. */
static int swap_interval;
static Uint64 next_swap;

static int LEPTOS_GL_SetSwapInterval(_THIS, int interval)
{
    if (interval < 0)
        return SDL_SetError("LeptOS: no adaptive vsync");
    swap_interval = interval;
    next_swap = 0;
    return 0;
}

static int LEPTOS_GL_GetSwapInterval(_THIS)
{
    return swap_interval;
}

static int LEPTOS_GL_SwapWindow(_THIS, SDL_Window *window)
{
    struct leptos_window *lw = window->driverdata;
    LGLcontext *ctx = lgl.current ? lgl.current() : NULL;
    if (lw && !lw->open && !(window->flags & SDL_WINDOW_SHOWN))
        return 0;                       /* hidden: nothing to see */
    if (!lw || !lw->open)
        return SDL_SetError("LeptOS: the window is not open");
    if (!ctx)
        return SDL_SetError("LeptOS: no GL context is current");
    lgl.swap(ctx, &lw->gw);
    if (swap_interval > 0) {
        Uint64 freq = SDL_GetPerformanceFrequency();
        Uint64 period = freq * (Uint64)swap_interval / 60;
        Uint64 now = SDL_GetPerformanceCounter();
        if (next_swap > now)
            SDL_Delay((Uint32)((next_swap - now) * 1000 / freq));
        now = SDL_GetPerformanceCounter();
        next_swap = next_swap + period > now ? next_swap + period : now + period;
    }
    return 0;
}

static void LEPTOS_GL_DeleteContext(_THIS, SDL_GLContext context)
{
    LGLcontext *ctx = context;
    for (SDL_Window *w = _this->windows; w; w = w->next) {
        struct leptos_window *lw = w->driverdata;
        if (lw && lw->gl == ctx)
            lw->gl = NULL;
    }
    if (!lgl.destroy)
        return;
    lgl.destroy(ctx);                   /* (no longer current, if it was) */
    if (--gl_contexts == 0 && !_this->gl_config.dll_handle)
        gl_unload();                    /* its windows went before it */
}

/* ---- events ----------------------------------------------------------- */

/* A PC scancode (set 1) as SDL's: the plain keys are Linux's key codes,
   which are set 1's numbers up to F12; the E0 keys one by one. */
static SDL_Scancode scancode_of(const struct input_key *k)
{
    if (!k->extended)
        return k->scancode < 0x59 ? linux_scancode_table[k->scancode] : SDL_SCANCODE_UNKNOWN;
    switch (k->scancode) {
    case 0x1C: return SDL_SCANCODE_KP_ENTER;
    case 0x1D: return SDL_SCANCODE_RCTRL;
    case 0x35: return SDL_SCANCODE_KP_DIVIDE;
    case 0x37: return SDL_SCANCODE_PRINTSCREEN;
    case 0x38: return SDL_SCANCODE_RALT;
    case 0x47: return SDL_SCANCODE_HOME;
    case 0x48: return SDL_SCANCODE_UP;
    case 0x49: return SDL_SCANCODE_PAGEUP;
    case 0x4B: return SDL_SCANCODE_LEFT;
    case 0x4D: return SDL_SCANCODE_RIGHT;
    case 0x4F: return SDL_SCANCODE_END;
    case 0x50: return SDL_SCANCODE_DOWN;
    case 0x51: return SDL_SCANCODE_PAGEDOWN;
    case 0x52: return SDL_SCANCODE_INSERT;
    case 0x53: return SDL_SCANCODE_DELETE;
    case 0x5B: return SDL_SCANCODE_LGUI;
    case 0x5C: return SDL_SCANCODE_RGUI;
    case 0x5D: return SDL_SCANCODE_APPLICATION;
    default:   return SDL_SCANCODE_UNKNOWN;
    }
}

/* SDL's key codes are what each key types without Shift, on the user's
   layout: what programs take for their shortcuts (Ctrl+Z is where the Z is).
   The layout is the session's (~/.config/input); it may have been changed
   while another window had the keys, so this runs whenever we get them. */
static void load_keymap(SDL_bool send_event)
{
    const char *dir = SDL_getenv("LOCALAPPDATA"), *home = SDL_getenv("HOME");
    char path[256];
    struct input_settings set;
    SDL_Keycode map[SDL_NUM_SCANCODES];
    if (dir && *dir)
        SDL_snprintf(path, sizeof path, "%s/input", dir);
    else
        SDL_snprintf(path, sizeof path, "%s/.config/input", home ? home : "");
    input_settings_load(path, &set);    /* (no file: the defaults) */
    const struct keymap *m = keymap_find(set.layout);
    SDL_GetDefaultKeymap(map);
    for (int k = 0; m && k < KEYMAP_KEYS; k++) {
        uint32_t c = m->key[k][0] & ~KEYMAP_DEAD;
        if (c > 32 && c != 127 && k != 0x37)    /* (0x37: the keypad's *) */
            map[linux_scancode_table[k]] = (SDL_Keycode)c;
    }
    SDL_SetKeymap(0, map, SDL_NUM_SCANCODES, send_event);
}

static void send_key(const struct input_key *k)
{
    SDL_Scancode sc = scancode_of(k);
    if (sc != SDL_SCANCODE_UNKNOWN)
        SDL_SendKeyboardKey(k->pressed ? SDL_PRESSED : SDL_RELEASED, sc);
    if (!k->pressed || (k->modifiers & (INPUT_MOD_CTRL | INPUT_MOD_ALT | INPUT_MOD_SUPER)))
        return;
    char text[5];
    int n = gfx_key_utf8(k, text);      /* the letter, in the user's layout */
    if (n > 0 && (unsigned char)text[0] >= 32 && text[0] != 127)
        SDL_SendKeyboardText(text);
}

static void send_mouse(SDL_Window *window, struct leptos_window *lw, const struct gfx_event *ev)
{
    static const struct { uint8_t ours, sdl; } map[] = {
        { INPUT_BUTTON_LEFT, SDL_BUTTON_LEFT },
        { INPUT_BUTTON_RIGHT, SDL_BUTTON_RIGHT },
        { INPUT_BUTTON_MIDDLE, SDL_BUTTON_MIDDLE },
    };
    if (SDL_GetMouseFocus() != window)
        SDL_SetMouseFocus(window);
    /* Held (relative mode): the movement; otherwise the place. A click
       after the server let go (a Super key) takes the pointer back. */
    if (ev->kind == WIN_MOUSE_MOVE && lw->captured)
        SDL_SendMouseMotion(window, 0, 1, ev->dx, ev->dy);
    else if (ev->kind == WIN_MOUSE_MOVE || !lw->captured)
        SDL_SendMouseMotion(window, 0, 0, ev->x, ev->y);
    if (ev->kind == WIN_MOUSE_PRESS && !lw->captured && relative_wanted)
        pointer_mode(window, lw);
    uint8_t now = (uint8_t)ev->buttons;
    for (size_t i = 0; i < SDL_arraysize(map); i++) {
        if ((now ^ lw->buttons) & map[i].ours)
            SDL_SendMouseButton(window, 0, (now & map[i].ours) ? SDL_PRESSED : SDL_RELEASED,
                                map[i].sdl);
    }
    lw->buttons = now;
    /* SDL counts the wheel positive away from the user; we, towards */
    if (ev->kind == WIN_MOUSE_WHEEL && ev->wheel)
        SDL_SendMouseWheel(window, 0, 0.0f, (float)-ev->wheel, SDL_MOUSEWHEEL_NORMAL);
}

static void send_event(SDL_Window *window, struct leptos_window *lw, const struct gfx_event *ev)
{
    switch (ev->type) {
    case WIN_EVENT_KEY:
        send_key(&ev->key);
        break;
    case WIN_EVENT_MOUSE:
        send_mouse(window, lw, ev);
        break;
    case WIN_EVENT_CLOSE:
        SDL_SendWindowEvent(window, SDL_WINDOWEVENT_CLOSE, 0, 0);
        break;
    case WIN_EVENT_FOCUS:
        if (ev->focused) {
            load_keymap(SDL_TRUE);
            SDL_SetKeyboardFocus(window);
        } else if (SDL_GetKeyboardFocus() == window)
            SDL_SetKeyboardFocus(NULL);
        if (ev->focused && relative_wanted)
            pointer_mode(window, lw);   /* back: hold the pointer again */
        else if (!ev->focused)
            lw->captured = 0;           /* the server let go */
        break;
    case WIN_EVENT_CAPTURE:             /* let go (a Super key, the lock ...) */
        lw->captured = 0;
        break;
    case WIN_EVENT_RESIZE:              /* maximised or restored: new pixels */
        gl_follow(window, lw);
        SDL_SendWindowEvent(window, SDL_WINDOWEVENT_RESIZED, ev->width, ev->height);
        break;
    case WIN_EVENT_SCREEN:
        LEPTOS_RefreshDisplays(SDL_GetVideoDevice());
        break;
    default:                            /* a theme: nothing for SDL */
        break;
    }
}

/* One message: to the window it is for. Others (not the display's, or a
   wake-up) are dropped -- an SDL program receives through SDL. */
static void dispatch(_THIS, int64_t from, const struct rat_message *msg)
{
    for (SDL_Window *window = _this->windows; window; window = window->next) {
        struct leptos_window *lw = window->driverdata;
        if (!lw || !lw->open)
            continue;
        struct gfx_event ev;
        int r = gfx_handle_message(&lw->gw, from, msg, &ev);
        if (r == GFX_MSG_OTHER_WINDOW)
            continue;
        if (r == GFX_MSG_TAKEN)
            SDL_SendWindowEvent(window, SDL_WINDOWEVENT_MOVED, lw->gw.x, lw->gw.y);
        else if (ev.type != GFX_EVENT_MESSAGE)
            send_event(window, lw, &ev);
        return;
    }
}

static void LEPTOS_PumpEvents(_THIS)
{
    struct rat_message msg;
    int64_t from;
    while ((from = sys_receive_poll(&msg)) >= 0)
        dispatch(_this, from, &msg);
}

/* 1: something came (perhaps only a wake-up); 0: the time ran out. */
static int LEPTOS_WaitEventTimeout(_THIS, int timeout)
{
    struct rat_message msg;
    int64_t from;
    if (timeout < 0)
        from = sys_receive(&msg);
    else if (timeout == 0)
        from = sys_receive_poll(&msg);
    else
        from = sys_receive_timeout(&msg, (uint64_t)timeout);
    if (from < 0)
        return 0;
    dispatch(_this, from, &msg);
    LEPTOS_PumpEvents(_this);           /* and whatever came with it */
    return 1;
}

static void LEPTOS_SendWakeupEvent(_THIS, SDL_Window *window)
{
    struct rat_message msg;
    SDL_zero(msg);
    msg.type = LEPTOS_WAKEUP;
    sys_send((uint64_t)sys_getpid(), &msg);
}

/* ---- clipboard (clipd: text up to CLIP_TEXT_MAX bytes) ---------------- */

static int LEPTOS_SetClipboardText(_THIS, const char *text)
{
    int64_t r = clip_set_text(text, SDL_strlen(text));
    if (r == RAT_ENOSPC)
        return SDL_SetError("LeptOS: the clipboard holds at most %d bytes of text", CLIP_TEXT_MAX);
    if (r < 0)
        return SDL_SetError("LeptOS: the clipboard is not there");
    return 0;
}

static char *LEPTOS_GetClipboardText(_THIS)
{
    struct clip_data d;
    if (clip_open(&d, CLIP_KIND_TEXT) != CLIP_KIND_TEXT)
        return SDL_strdup("");
    char *text = SDL_strdup(d.data);
    clip_close(&d);
    return text;
}

static SDL_bool LEPTOS_HasClipboardText(_THIS)
{
    struct clip_info info;
    return clip_get_info(&info) == 0 && info.kind == CLIP_KIND_TEXT ? SDL_TRUE : SDL_FALSE;
}

/* ---- message boxes: the msgbox program (gfx_message) ------------------ */

/* msgbox has one button (OK) or two (OK, Cancel): SDL's Return-key button
   is OK and its Escape-key button Cancel (else the first two). */
static int show_message_box(const SDL_MessageBoxData *data, int *buttonid)
{
    const char *level = (data->flags & SDL_MESSAGEBOX_ERROR) ? "error"
                      : (data->flags & SDL_MESSAGEBOX_WARNING) ? "warning" : "info";
    int ok = -1, cancel = -1;
    for (int i = 0; i < data->numbuttons; i++) {
        if (data->buttons[i].flags & SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT)
            ok = i;
        else if (data->buttons[i].flags & SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT)
            cancel = i;
    }
    if (ok < 0)
        ok = cancel == 0 && data->numbuttons > 1 ? 1 : 0;
    if (cancel < 0 && data->numbuttons > 1)
        cancel = ok == 0 ? 1 : 0;

    const char *title = data->title ? data->title : "";
    const char *message = data->message ? data->message : "";
    size_t n = SDL_strlen(title) + SDL_strlen(message) + 3;
    char *text = SDL_malloc(n);
    if (!text)
        return SDL_OutOfMemory();
    SDL_snprintf(text, n, "%s%s%s", title, *title ? "\n" : "", message);
    int r = gfx_message(level, cancel >= 0 ? "okcancel" : "ok", text);
    SDL_free(text);
    if (data->numbuttons == 0)
        *buttonid = -1;
    else
        *buttonid = data->buttons[r == 1 && cancel >= 0 ? cancel : ok].buttonid;
    return 0;
}

static int LEPTOS_ShowMessageBox(_THIS, const SDL_MessageBoxData *data, int *buttonid)
{
    return show_message_box(data, buttonid);
}

/* ---- the device ------------------------------------------------------- */

static int LEPTOS_VideoInit(_THIS)
{
    int w, h;
    int st = gfx_screen_size(&w, &h);
    if (st < 0)
        return SDL_SetError("LeptOS: no display server (%d)", st);

    SDL_DisplayMode mode;               /* LEPTOS_RefreshDisplays keeps it true */
    SDL_zero(mode);
    mode.format = SDL_PIXELFORMAT_RGB888;
    mode.w = w;
    mode.h = h;
    mode.refresh_rate = 60;
    if (SDL_AddBasicVideoDisplay(&mode) < 0)
        return -1;
    SDL_AddDisplayMode(&_this->displays[0], &mode);
    mouse_init();
    load_keymap(SDL_FALSE);
    return 0;
}

static void LEPTOS_VideoQuit(_THIS)
{
}

static void LEPTOS_DeleteDevice(SDL_VideoDevice *device)
{
    SDL_free(device);
}

/* (Before the window is open its title goes with gfx_open.) */
static void LEPTOS_SetWindowTitle(_THIS, SDL_Window *window)
{
    struct leptos_window *lw = window->driverdata;
    if (lw && lw->gw.pixels && window->title)
        gfx_set_title(&lw->gw, window->title);
}

static SDL_VideoDevice *LEPTOS_CreateDevice(void)
{
    SDL_VideoDevice *device = SDL_calloc(1, sizeof(SDL_VideoDevice));
    if (!device) {
        SDL_OutOfMemory();
        return NULL;
    }
    device->VideoInit = LEPTOS_VideoInit;
    device->VideoQuit = LEPTOS_VideoQuit;
    device->CreateSDLWindow = LEPTOS_CreateWindow;
    device->RefreshDisplays = LEPTOS_RefreshDisplays;
    device->ShowWindow = LEPTOS_ShowWindow;
    device->HideWindow = LEPTOS_HideWindow;
    device->SetWindowTitle = LEPTOS_SetWindowTitle;
    device->SetWindowSize = LEPTOS_SetWindowSize;
    device->SetWindowFullscreen = LEPTOS_SetWindowFullscreen;
    device->SetWindowInputFocus = LEPTOS_SetWindowInputFocus;
    device->RaiseWindow = LEPTOS_RaiseWindow;
    device->DestroyWindow = LEPTOS_DestroyWindow;
    device->CreateWindowFramebuffer = LEPTOS_CreateWindowFramebuffer;
    device->UpdateWindowFramebuffer = LEPTOS_UpdateWindowFramebuffer;
    device->DestroyWindowFramebuffer = LEPTOS_DestroyWindowFramebuffer;
    device->PumpEvents = LEPTOS_PumpEvents;
    device->WaitEventTimeout = LEPTOS_WaitEventTimeout;
    device->SendWakeupEvent = LEPTOS_SendWakeupEvent;
    device->SetClipboardText = LEPTOS_SetClipboardText;
    device->GetClipboardText = LEPTOS_GetClipboardText;
    device->HasClipboardText = LEPTOS_HasClipboardText;
    device->ShowMessageBox = LEPTOS_ShowMessageBox;
    device->GL_LoadLibrary = LEPTOS_GL_LoadLibrary;
    device->GL_GetProcAddress = LEPTOS_GL_GetProcAddress;
    device->GL_UnloadLibrary = LEPTOS_GL_UnloadLibrary;
    device->GL_CreateContext = LEPTOS_GL_CreateContext;
    device->GL_MakeCurrent = LEPTOS_GL_MakeCurrent;
    device->GL_GetDrawableSize = LEPTOS_GL_GetDrawableSize;
    device->GL_SetSwapInterval = LEPTOS_GL_SetSwapInterval;
    device->GL_GetSwapInterval = LEPTOS_GL_GetSwapInterval;
    device->GL_SwapWindow = LEPTOS_GL_SwapWindow;
    device->GL_DeleteContext = LEPTOS_GL_DeleteContext;
    device->free = LEPTOS_DeleteDevice;
    return device;
}

VideoBootStrap DUMMY_bootstrap = {
    "leptos", "LeptOS display (libgfx windows)",
    LEPTOS_CreateDevice,
    show_message_box
};
