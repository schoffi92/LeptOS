/*
 * sdltest - libSDL2.so at boot (docs/sdl2.md): SDL's subsystems on our
 * drivers. One PASS or FAIL line per check, then "sdltest: PASS all".
 *
 *   drivers   SDL_Init of video, audio, timers and events picks ours
 *   window    a window's surface is the gfx window's pixels: a fill is
 *             read back from them, and shown
 *   renderer  the software renderer in a second window: clear, a
 *             streaming texture copied, both read back
 *   opengl    an SDL_WINDOW_OPENGL window and a GL 1.1 context (libGL.so),
 *             GL reached through SDL_GL_GetProcAddress: a triangle drawn
 *             and read back, the buffers following a new window size,
 *             the attributes, the swap interval; GL 3 refused
 *   timers    a 20 ms timer fires repeatedly; SDL_Delay waits
 *   threads   a thread posts a semaphore and returns a status; two
 *             threads add under an SDL mutex
 *   audio     a device opened in float (SDL converts to audiod's 16-bit),
 *             its callback pulled by SDL's audio thread
 *   recording the list of devices, a node of ours recorded sample by sample
 *             and converted, linked only while the device is not paused; the
 *             microphone, if there is one
 *   events    an event pushed by another thread wakes SDL_WaitEvent;
 *             a pushed event is polled back
 *   paths     the base path (whatever argv[0] says) and a pref path made
 *   mouse     relative mode (a game's mouse look): the display holds the
 *             pointer and sends movements (xrel, yrel) for the pointer
 *             moved as VirtualBox's integration moves it (WIN_POINTER, as
 *             root), the reply telling vmmdevd it is held; let go when
 *             relative mode ends; SDL_WarpMouseInWindow; SDL_ShowCursor
 *   pads      a fake pad in the standard layout, which sdltest attaches to
 *             inputd's pad service (as root, as a driver would), is a game
 *             controller: its name, buttons, trigger, stick, D-pad and
 *             Misc as fed, rumble; detached, SDL is told it went
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "SDL.h"
#include "SDL_opengl.h"

#include <lsound.h>

#include "gfx.h"
#include "rat.h"
#include <rat/pad.h>
#include <rat/window.h>

static int failures;

static void check(int ok, const char *what)
{
    printf("sdltest: %s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) {
        printf("sdltest:   (SDL says: %s)\n", SDL_GetError());
        failures++;
    }
}

/* ---- window and renderer ----------------------------------------------- */

static Uint32 pixel_at(SDL_Surface *s, int x, int y)
{
    return ((Uint32 *)((Uint8 *)s->pixels + y * s->pitch))[x] & 0xFFFFFF;
}

extern char **environ;

static void test_window(void)
{
    SDL_Window *win = SDL_CreateWindow("sdltest", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       200, 150, 0);
    check(win != NULL, "a window");
    if (!win)
        return;
    SDL_Surface *s = SDL_GetWindowSurface(win);
    check(s && s->w == 200 && s->h == 150 && s->format->format == SDL_PIXELFORMAT_RGB888,
          "its surface: 200x150, XRGB");
    if (!s) {
        SDL_DestroyWindow(win);
        return;
    }
    SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 0xC0, 0x30, 0x20));
    SDL_Rect r = { 50, 40, 60, 30 };
    SDL_FillRect(s, &r, SDL_MapRGB(s->format, 0x20, 0x60, 0xE0));
    check(SDL_UpdateWindowSurface(win) == 0, "shown");
    check(pixel_at(s, 0, 0) == 0xC03020 && pixel_at(s, 60, 50) == 0x2060E0 &&
          pixel_at(s, 110, 50) == 0xC03020, "the fills read back from the window's pixels");
    SDL_Delay(300);                         /* (a screenshot can see it) */
    SDL_DestroyWindow(win);
}

static int wait_focus(SDL_Window *win)
{
    Uint32 end = SDL_GetTicks() + 2000;
    while (SDL_GetKeyboardFocus() != win && !SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_PumpEvents();
        SDL_Delay(10);
    }
    return SDL_GetKeyboardFocus() == win;
}

/* Is there a window of ours with this title on the display? */
static int on_screen(const char *title)
{
    static struct win_list_reply l;
    struct win_list_request rq = { .op = WIN_LIST };
    int64_t d = sys_lookup("display");
    if (d < 0 || sys_call((uint64_t)d, &rq, sizeof rq, &l, sizeof l) < 0 || l.status < 0)
        return -1;
    for (uint32_t i = 0; i < l.count; i++)
        if (!strcmp(l.window[i].title, title))
            return 1;
    return 0;
}

/* A closed window goes by a message, which our question may overtake. */
static int gone(const char *title)
{
    for (int i = 0; i < 100; i++) {
        if (on_screen(title) == 0)
            return 1;
        SDL_Delay(10);
    }
    return 0;
}

static void test_hidden(void)
{
    SDL_Window *win = SDL_CreateWindow("sdltest hidden", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, 120, 90, SDL_WINDOW_HIDDEN);
    SDL_Surface *s = win ? SDL_GetWindowSurface(win) : NULL;
    check(s != NULL, "a hidden window has a surface");
    if (!s)
        return;
    SDL_FillRect(s, NULL, SDL_MapRGB(s->format, 0x20, 0xA0, 0x40));
    check(SDL_UpdateWindowSurface(win) == 0 && on_screen("sdltest hidden") == 0,
          "drawing into it does not show it");
    SDL_ShowWindow(win);
    s = SDL_GetWindowSurface(win);
    check(on_screen("sdltest hidden") == 1 && s && pixel_at(s, 60, 40) == 0x20A040,
          "shown: with what was drawn");
    check(wait_focus(win), "... and with the keys");
    SDL_HideWindow(win);
    SDL_PumpEvents();
    check(SDL_GetKeyboardFocus() != win, "hidden again: no keys");
    check(gone("sdltest hidden"), "... and no longer on the display");
    s = SDL_GetWindowSurface(win);
    SDL_Rect r = { 0, 0, 10, 10 };
    SDL_FillRect(s, &r, SDL_MapRGB(s->format, 0xFF, 0, 0));
    SDL_UpdateWindowSurface(win);
    SDL_ShowWindow(win);
    s = SDL_GetWindowSurface(win);
    check(s && pixel_at(s, 5, 5) == 0xFF0000 && pixel_at(s, 60, 40) == 0x20A040 && wait_focus(win),
          "shown again: the same picture, and the keys");
    SDL_DestroyWindow(win);
}

/* The screen becomes smaller (a virtual machine's window does that) before a
   window goes fullscreen: its surface must not be larger than the window. */
static void test_screen_change(void)
{
    struct win_modes_reply was;
    SDL_Window *win = SDL_CreateWindow("sdltest screen", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, 200, 150, 0);
    if (!win || gfx_screen_modes(&was) < 0 || gfx_set_screen_mode(800, 600) < 0) {
        printf("sdltest: SKIP screen: its size cannot be changed\n");
        SDL_DestroyWindow(win);
        return;
    }
    int w = 0, h = 0, aw = 0, ah = 0;
    SDL_SetWindowFullscreen(win, SDL_WINDOW_FULLSCREEN_DESKTOP);    /* no event read between */
    SDL_Surface *s = SDL_GetWindowSurface(win);
    if (!s)
        s = SDL_GetWindowSurface(win);          /* the first told SDL the size */
    SDL_GetWindowSize(win, &w, &h);
    gfx_screen_size(&aw, &ah);
    check(s && w == aw && h == ah && s->w == aw && s->h == ah,
          "fullscreen after the screen became smaller: the new size");
    if (s)
        SDL_FillRect(s, NULL, 0x303030);        /* every pixel is there */
    SDL_PumpEvents();
    SDL_DisplayMode mode;
    check(SDL_GetDesktopDisplayMode(0, &mode) == 0 && mode.w == aw && mode.h == ah,
          "SDL's display has the new size");
    SDL_SetWindowFullscreen(win, 0);
    SDL_DestroyWindow(win);
    gfx_set_screen_mode(was.width, was.height);
    SDL_PumpEvents();
}

static Uint32 read_pixel(SDL_Renderer *ren, int x, int y)
{
    Uint32 p = 0;
    SDL_Rect r = { x, y, 1, 1 };
    if (SDL_RenderReadPixels(ren, &r, SDL_PIXELFORMAT_ARGB8888, &p, 4) < 0)
        return 0xDEAD;
    return p & 0xFFFFFF;
}

static void test_renderer(void)
{
    /* Larger than any screen: made to fit, and the program is told. */
    SDL_Window *big = SDL_CreateWindow("sdltest big", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       9000, 9000, SDL_WINDOW_RESIZABLE);
    SDL_Surface *bs = big ? SDL_GetWindowSurface(big) : NULL;
    int bw = 0, bh = 0;
    if (big)
        SDL_GetWindowSize(big, &bw, &bh);
    check(bs && bw > 100 && bw < 9000 && bh < 9000 && bs->w == bw && bs->h == bh,
          "a window larger than the screen is made to fit");
    SDL_Window *fixed = SDL_CreateWindow("sdltest fixed", SDL_WINDOWPOS_UNDEFINED,
                                         SDL_WINDOWPOS_UNDEFINED, 9000, 200, 0);
    SDL_Surface *fs = fixed ? SDL_GetWindowSurface(fixed) : NULL;
    check(fs && fs->w > 100 && fs->w < 9000 && fs->h == 200, "one of a fixed size, too");
    if (fixed) {
        SDL_SetWindowSize(fixed, 300, 9000);
        fs = SDL_GetWindowSurface(fixed);
        check(fs && fs->w == 300 && fs->h > 100 && fs->h < 9000, "... and when it is made too large");
        SDL_DestroyWindow(fixed);
    }
    if (big)
        SDL_DestroyWindow(big);

    SDL_Window *win = SDL_CreateWindow("sdltest renderer", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, 160, 120, SDL_WINDOW_RESIZABLE);
    SDL_Renderer *ren = win ? SDL_CreateRenderer(win, -1, 0) : NULL;
    SDL_RendererInfo info;
    check(ren && SDL_GetRendererInfo(ren, &info) == 0 && strcmp(info.name, "software") == 0,
          "a renderer (software)");
    if (!ren) {
        if (win)
            SDL_DestroyWindow(win);
        return;
    }
    SDL_SetRenderDrawColor(ren, 0x10, 0xA0, 0x40, 0xFF);
    SDL_RenderClear(ren);

    SDL_Texture *tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
                                         16, 16);
    void *pixels;
    int pitch;
    int ok = tex && SDL_LockTexture(tex, NULL, &pixels, &pitch) == 0;
    if (ok) {
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++)
                ((Uint32 *)((Uint8 *)pixels + y * pitch))[x] = 0xFFF0D010;
        SDL_UnlockTexture(tex);
        SDL_Rect dst = { 20, 30, 32, 32 };  /* scaled 2x */
        ok = SDL_RenderCopy(ren, tex, NULL, &dst) == 0;
    }
    check(ok, "a streaming texture, copied scaled");
    SDL_RenderPresent(ren);
    check(read_pixel(ren, 2, 2) == 0x10A040 && read_pixel(ren, 40, 50) == 0xF0D010,
          "clear and copy read back");
    SDL_Delay(300);
    if (tex)
        SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
}

/* ---- OpenGL ------------------------------------------------------------- */

static void test_gl(void)
{
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_Window *win = SDL_CreateWindow("sdltest gl", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       120, 90, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    check(win != NULL, "an OpenGL window");
    if (!win)
        return;
    SDL_GLContext none = SDL_GL_CreateContext(win);
    check(none == NULL, "no GL 3.0 core context");
    SDL_GL_ResetAttributes();           /* 2.1 compatibility: fine for GL 1.1 */
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 16);
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    check(ctx != NULL, "a GL context");
    if (!ctx) {
        SDL_DestroyWindow(win);
        return;
    }

    const GLubyte *(APIENTRY *getString)(GLenum) = SDL_GL_GetProcAddress("glGetString");
    void (APIENTRY *clearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = SDL_GL_GetProcAddress("glClearColor");
    void (APIENTRY *clear)(GLbitfield) = SDL_GL_GetProcAddress("glClear");
    void (APIENTRY *viewport)(GLint, GLint, GLsizei, GLsizei) = SDL_GL_GetProcAddress("glViewport");
    void (APIENTRY *begin)(GLenum) = SDL_GL_GetProcAddress("glBegin");
    void (APIENTRY *end)(void) = SDL_GL_GetProcAddress("glEnd");
    void (APIENTRY *color3f)(GLfloat, GLfloat, GLfloat) = SDL_GL_GetProcAddress("glColor3f");
    void (APIENTRY *vertex2f)(GLfloat, GLfloat) = SDL_GL_GetProcAddress("glVertex2f");
    void (APIENTRY *readPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) =
        SDL_GL_GetProcAddress("glReadPixels");
    GLenum (APIENTRY *getError)(void) = SDL_GL_GetProcAddress("glGetError");
    int have = getString && clearColor && clear && viewport && begin && end && color3f && vertex2f &&
               readPixels && getError;
    check(have && SDL_GL_GetProcAddress("glNoSuchThing") == NULL, "GL functions by name");
    if (!have) {
        SDL_GL_DeleteContext(ctx);
        SDL_DestroyWindow(win);
        return;
    }
    const char *ver = (const char *)getString(GL_VERSION);
    printf("sdltest:   GL %s, %s\n", ver ? ver : "?", (const char *)getString(GL_RENDERER));
    check(ver && strncmp(ver, "1.1", 3) == 0, "GL_VERSION 1.1");

    int w = 0, h = 0, depth = 0;
    SDL_GL_GetDrawableSize(win, &w, &h);
    SDL_GL_GetAttribute(SDL_GL_DEPTH_SIZE, &depth);
    check(w == 120 && h == 90 && depth > 0, "the drawable is the window, with depth");

    /* Green, and a red triangle over the lower left half. */
    clearColor(0, 1, 0, 1);
    clear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    color3f(1, 0, 0);
    begin(GL_TRIANGLES);
    vertex2f(-1, -1);
    vertex2f(1, -1);
    vertex2f(-1, 1);
    end();
    GLubyte lo[4], hi[4];
    readPixels(10, 10, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, lo);
    readPixels(110, 80, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, hi);
    check(lo[0] == 255 && lo[1] == 0 && hi[0] == 0 && hi[1] == 255, "a triangle drawn");
    SDL_GL_SwapWindow(win);

    /* A new size: the buffers follow it before the program hears. */
    SDL_SetWindowSize(win, 160, 100);
    SDL_PumpEvents();
    SDL_GL_GetDrawableSize(win, &w, &h);
    viewport(0, 0, w, h);
    clearColor(0, 0, 1, 1);
    clear(GL_COLOR_BUFFER_BIT);
    readPixels(155, 95, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, hi);
    check(w == 160 && h == 100 && hi[2] == 255 && getError() == GL_NO_ERROR,
          "the buffers follow a new window size");
    SDL_GL_SwapWindow(win);

    check(SDL_GL_SetSwapInterval(1) == 0 && SDL_GL_GetSwapInterval() == 1 &&
          SDL_GL_SetSwapInterval(-1) < 0, "the swap interval: 1 yes, adaptive no");
    Uint32 t0 = SDL_GetTicks();
    for (int i = 0; i < 6; i++)
        SDL_GL_SwapWindow(win);
    Uint32 took = SDL_GetTicks() - t0;
    SDL_GL_SetSwapInterval(0);
    check(took >= 70, "an interval of 1 paces swaps to 60 a second");

    SDL_DestroyWindow(win);
    SDL_GL_DeleteContext(ctx);              /* the wrong way round: some programs do */
    check(1, "a context deleted after its window");
    win = SDL_CreateWindow("sdltest gl2", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                           64, 64, SDL_WINDOW_OPENGL);
    ctx = win ? SDL_GL_CreateContext(win) : NULL;
    check(ctx != NULL, "... and OpenGL again after that");
    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
}

/* ---- timers ------------------------------------------------------------ */

static SDL_atomic_t ticks;

static Uint32 on_timer(Uint32 interval, void *param)
{
    (void)param;
    SDL_AtomicAdd(&ticks, 1);
    return interval;                        /* again */
}

static void test_timers(void)
{
    Uint32 t0 = SDL_GetTicks();
    SDL_Delay(50);
    Uint32 waited = SDL_GetTicks() - t0;
    check(waited >= 50 && waited < 500, "SDL_Delay(50) waits about 50 ms");

    SDL_TimerID id = SDL_AddTimer(20, on_timer, NULL);
    check(id != 0, "a 20 ms timer");
    SDL_Delay(250);
    SDL_RemoveTimer(id);
    int n = SDL_AtomicGet(&ticks);
    printf("sdltest:   the timer fired %d times in 250 ms\n", n);
    check(n >= 4, "it fires again and again");
    SDL_Delay(60);
    check(SDL_AtomicGet(&ticks) == n, "and stops when removed");
}

/* ---- threads ----------------------------------------------------------- */

static SDL_sem *sem;
static SDL_mutex *mutex;
static int counter;

static int poster(void *arg)
{
    (void)arg;
    for (int i = 0; i < 5; i++) {
        SDL_Delay(5);
        SDL_SemPost(sem);
    }
    return 42;
}

static int adder(void *arg)
{
    (void)arg;
    for (int i = 0; i < 20000; i++) {
        SDL_LockMutex(mutex);
        counter++;
        SDL_UnlockMutex(mutex);
    }
    return 0;
}

static void test_threads(void)
{
    sem = SDL_CreateSemaphore(0);
    SDL_Thread *t = SDL_CreateThread(poster, "poster", NULL);
    check(sem && t, "a thread and a semaphore");
    if (!sem || !t)
        return;
    int got = 0;
    for (int i = 0; i < 5; i++)
        got += SDL_SemWaitTimeout(sem, 2000) == 0;
    int status = 0;
    SDL_WaitThread(t, &status);
    check(got == 5 && status == 42, "five posts taken; the thread's status returned");
    check(SDL_SemTryWait(sem) == SDL_MUTEX_TIMEDOUT, "nothing more to take");
    SDL_DestroySemaphore(sem);

    mutex = SDL_CreateMutex();
    SDL_Thread *a = SDL_CreateThread(adder, "adder1", NULL);
    SDL_Thread *b = SDL_CreateThread(adder, "adder2", NULL);
    SDL_WaitThread(a, NULL);
    SDL_WaitThread(b, NULL);
    check(counter == 40000, "two threads add 20000 each under an SDL mutex");
    SDL_DestroyMutex(mutex);
}

/* ---- audio ------------------------------------------------------------- */

static SDL_atomic_t pulls;

static void on_audio(void *userdata, Uint8 *stream, int len)
{
    static float phase;
    (void)userdata;
    float *out = (float *)stream;
    int frames = len / (int)(2 * sizeof(float));
    for (int i = 0; i < frames; i++) {
        float v = SDL_sinf(phase) * 0.05f;  /* a quiet 440 Hz */
        out[2 * i] = out[2 * i + 1] = v;
        phase += 2.0f * 3.14159265f * 440.0f / 22050.0f;
        if (phase > 6.2831853f)
            phase -= 6.2831853f;
    }
    SDL_AtomicAdd(&pulls, 1);
}

static void test_audio(void)
{
    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = 22050;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 512;
    want.callback = on_audio;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    check(dev != 0 && have.format == AUDIO_F32SYS && have.freq == 22050,
          "an audio device, in float at 22050 Hz (SDL converts)");
    if (!dev)
        return;
    SDL_PauseAudioDevice(dev, 0);
    for (int i = 0; i < 200 && SDL_AtomicGet(&pulls) < 4; i++)
        SDL_Delay(10);
    int n = SDL_AtomicGet(&pulls);
    printf("sdltest:   the callback was pulled %d times\n", n);
    check(n >= 4, "SDL's audio thread pulls the callback");
    SDL_CloseAudioDevice(dev);
}

/* ---- recording ----------------------------------------------------------- */

#define RAMP "sdl ramp"

/* A node of ours. Left: 1 to 4000 and again; right: the same below zero. */
static void ramp(const struct lsound_block *b, void *ud)
{
    (void)ud;
    for (uint32_t i = 0; i < b->frames; i++) {
        float v = (float)(1 + (b->frame + i) % 4000) / 32768;
        b->out[0][i] = v;
        b->out[1][i] = -v;
    }
}

/* Does anybody hear this node? */
static int heard(const char *name)
{
    static struct audio_graph g;
    int n = 0;
    uint32_t id = lsound_graph(&g) == 0 ? lsound_find(&g, name) : 0;
    for (uint32_t i = 0; id && i < g.links; i++)
        n += g.link[i].from == id;
    return n;
}

/* Up to a second of it: the bytes that came. */
static Uint32 take(SDL_AudioDeviceID dev, void *to, Uint32 bytes)
{
    Uint32 have = 0;
    for (int i = 0; i < 300 && have < bytes; i++) {
        have += SDL_DequeueAudio(dev, (Uint8 *)to + have, bytes - have);
        SDL_Delay(10);
    }
    return have;
}

static float recorded[2 * 48000];

static void test_recording(void)
{
    lsound *l = lsound_open(RAMP, 0, 2, 0, ramp, NULL);
    check(l != NULL, "a node of our own to record from");
    SDL_QuitSubSystem(SDL_INIT_AUDIO);          /* the list is made at the start */
    SDL_InitSubSystem(SDL_INIT_AUDIO);
    int mic = 0, what = 0, ours = 0, n = SDL_GetNumAudioDevices(1);
    for (int i = 0; i < n; i++) {
        const char *name = SDL_GetAudioDeviceName(i, 1);
        printf("sdltest:   records from: %s\n", name);
        mic |= !strcmp(name, AUDIO_MIC_NAME);
        what |= !strcmp(name, "What is heard");
        ours |= !strcmp(name, RAMP);
    }
    check(what && ours, "the devices to record from: what is heard, our node");

    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = 48000;
    want.format = AUDIO_F32SYS;
    want.channels = 2;
    want.samples = 1024;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(RAMP, 1, &want, &have, SDL_AUDIO_ALLOW_FREQUENCY_CHANGE);
    check(dev != 0 && have.channels == 2, "it opens");
    if (!dev)
        printf("sdltest:   (SDL says: %s)\n", SDL_GetError());
    SDL_Delay(100);
    check(!heard(RAMP) && !SDL_GetQueuedAudioSize(dev), "paused, it does not listen");
    SDL_PauseAudioDevice(dev, 0);
    Uint32 got = take(dev, recorded, sizeof recorded) / 8;
    int right = 0, wrong = 0, last = 0;
    for (Uint32 i = 0; i < got; i++) {
        int v = (int)(recorded[2 * i] * 32768);
        wrong += recorded[2 * i + 1] != -recorded[2 * i] || recorded[2 * i] * 32768 != (float)v;
        if (v && last) {                        /* (0: a block came late) */
            wrong += v != last % 4000 + 1;
            right += v == last % 4000 + 1;
        }
        last = v;
    }
    printf("sdltest:   %u frames at %d Hz, %d carry on, %d wrong\n", (unsigned)got, have.freq, right, wrong);
    check(got == 48000 && right > 40000 && !wrong, "a second of it, sample by sample");
    check(heard(RAMP) == 2, "it listens meanwhile, to both channels");
    SDL_PauseAudioDevice(dev, 1);
    SDL_Delay(200);
    check(!heard(RAMP), "paused again: no longer");
    SDL_CloseAudioDevice(dev);

    want.freq = 22050;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    dev = SDL_OpenAudioDevice(RAMP, 1, &want, NULL, 0);
    SDL_PauseAudioDevice(dev, 0);
    Uint32 start = SDL_GetTicks();
    got = take(dev, recorded, 22050 * 2) / 2;
    Uint32 ms = SDL_GetTicks() - start;
    printf("sdltest:   %u frames in %u ms\n", (unsigned)got, (unsigned)ms);
    check(got == 22050 && ms > 700 && ms < 1500, "16 bits, one channel, 22050 Hz: a second takes a second");
    SDL_CloseAudioDevice(dev);
    lsound_close(l);

    dev = SDL_OpenAudioDevice(RAMP, 1, &want, NULL, 0);
    check(!dev, "a node that has gone does not open");
    dev = SDL_OpenAudioDevice(NULL, 1, &want, NULL, 0);
    if (!mic) {
        check(!dev, "no microphone: none opens");
        return;
    }
    SDL_PauseAudioDevice(dev, 0);
    got = take(dev, recorded, 22050) / 2;
    check(dev && got == 11025 && heard(AUDIO_MIC_NAME), "the microphone, half a second");
    SDL_CloseAudioDevice(dev);
    check(!heard(AUDIO_MIC_NAME), "closed, the microphone is off");
}

/* ---- events ------------------------------------------------------------ */

static Uint32 user_type;

static int pusher(void *arg)
{
    (void)arg;
    SDL_Delay(100);                         /* the main thread is waiting by then */
    SDL_Event e;
    SDL_zero(e);
    e.type = user_type;
    e.user.code = 7;
    SDL_PushEvent(&e);
    return 0;
}

static void test_events(void)
{
    user_type = SDL_RegisterEvents(1);
    check(user_type != (Uint32)-1, "a user event type");

    SDL_Event e;
    while (SDL_PollEvent(&e))
        ;                                   /* what the windows left */
    SDL_zero(e);
    e.type = user_type;
    e.user.code = 3;
    SDL_PushEvent(&e);
    SDL_zero(e);
    check(SDL_PollEvent(&e) && e.type == user_type && e.user.code == 3, "an event pushed, polled back");

    SDL_Thread *t = SDL_CreateThread(pusher, "pusher", NULL);
    Uint32 t0 = SDL_GetTicks();
    int got = 0;
    while (!got && SDL_GetTicks() - t0 < 3000) {
        if (SDL_WaitEventTimeout(&e, 3000) && e.type == user_type && e.user.code == 7)
            got = 1;
    }
    Uint32 took = SDL_GetTicks() - t0;
    SDL_WaitThread(t, NULL);
    printf("sdltest:   woken after %u ms\n", (unsigned)took);
    check(got && took < 1000, "another thread's event wakes SDL_WaitEvent");
}

/* ---- paths ------------------------------------------------------------- */

static void test_paths(void)
{
    char *base = SDL_GetBasePath();
    printf("sdltest:   base path %s\n", base ? base : "(none)");
    check(base && strcmp(base, "/apps/tests/bin/") == 0, "the base path is the program's folder");
    SDL_free(base);
    /* Started by its name, as the shell starts what it found along PATH. */
    char *argv[] = { "sdltest", "--base", NULL };
    pid_t pid;
    int wst = -1;
    check(posix_spawn(&pid, "/apps/tests/bin/sdltest", NULL, NULL, argv, environ) == 0 &&
          waitpid(pid, &wst, 0) == pid && wst == 0, "... also when argv[0] is a name only");

    setenv("HOME", "/tmp", 1);              /* not the boot's own home */
    unsetenv("LOCALAPPDATA");
    char *pref = SDL_GetPrefPath("LeptOS", "sdltest");
    struct stat st;
    check(pref && strcmp(pref, "/tmp/.config/LeptOS/sdltest/") == 0 && stat(pref, &st) == 0 &&
          S_ISDIR(st.st_mode), "a pref path, made: ~/.config/<org>/<app>/");
    SDL_free(pref);
}

static int64_t pad_call(const void *req, size_t len)
{
    int64_t input = sys_lookup("input");
    struct pad_reply r;
    if (input < 0 || sys_call((uint64_t)input, req, len, &r, sizeof r) < (int64_t)sizeof r)
        return RAT_ENOENT;
    return r.status;
}

/* Pump SDL's events for up to ms, until one of this type comes. */
static int wait_event(Uint32 type, Uint32 ms, SDL_Event *out)
{
    Uint32 until = SDL_GetTicks() + ms;
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), until)) {
        SDL_Event e;
        while (SDL_PollEvent(&e))
            if (e.type == type) {
                if (out)
                    *out = e;
                return 1;
            }
        SDL_Delay(20);
    }
    return 0;
}

static void test_pads(void)
{
    check(SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) == 0, "SDL_Init: game controllers");
    struct pad_attach a = { .op = PAD_ATTACH, .driver_slot = 1,
                            .info = { .type = PAD_TYPE_XBOXONE,
                                      .flags = PAD_F_STANDARD | PAD_F_RUMBLE | PAD_F_HAT,
                                      .nbuttons = 12, .naxes = 6, .vendor = 0x1234,
                                      .product = 0x0001 } };
    snprintf(a.info.name, sizeof a.info.name, "sdltest pad");
    int64_t id = pad_call(&a, sizeof a);
    check(id >= 0, "a fake pad attached to inputd");
    if (id < 0)
        return;

    /* the driver lists pads twice a second: within 2 s it is there */
    SDL_GameController *gc = NULL;
    int seen = 0;
    Uint32 until = SDL_GetTicks() + 2000;
    while (!gc && !SDL_TICKS_PASSED(SDL_GetTicks(), until)) {
        wait_event(SDL_CONTROLLERDEVICEADDED, 100, NULL);
        for (int i = 0; i < SDL_NumJoysticks() && !gc; i++) {
            const char *n = SDL_JoystickNameForIndex(i);
            if (n && strcmp(n, "sdltest pad") == 0) {
                seen = 1;
                if (SDL_IsGameController(i))
                    gc = SDL_GameControllerOpen(i);
            }
        }
    }
    check(seen, "SDL sees it as a joystick, by its name");
    check(gc != NULL, "a game controller at once (its mapping from the driver)");
    if (gc) {
        check(strcmp(SDL_GameControllerName(gc), "sdltest pad") == 0, "its name");
        check(SDL_GameControllerHasRumble(gc), "it says it can rumble");

        struct pad_feed f = { .op = PAD_FEED, .id = (uint32_t)id };
        f.raw.buttons = PAD_A | PAD_MISC;
        f.raw.axis[PAD_AXIS_LX] = -32768;
        f.raw.axis[PAD_AXIS_LT] = -32768;
        f.raw.axis[PAD_AXIS_RT] = 32767;
        f.raw.hat = PAD_HAT_UP;
        f.raw.nbuttons = 12;
        f.raw.naxes = 6;
        check(pad_call(&f, sizeof f) == 0, "a state fed");
        int got = 0;
        for (int t = 0; t < 50 && !got; t++) {
            SDL_PumpEvents();
            SDL_GameControllerUpdate();
            got = SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_A);
            if (!got)
                SDL_Delay(20);
        }
        check(got, "A pressed");
        check(!SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_B), "B not");
        check(SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_MISC1), "Misc (Share) pressed");
        check(SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_UP) &&
                  !SDL_GameControllerGetButton(gc, SDL_CONTROLLER_BUTTON_DPAD_DOWN),
              "the D-pad up, from the hat");
        Sint16 lx = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_LEFTX);
        Sint16 lt = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        Sint16 rt = SDL_GameControllerGetAxis(gc, SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
        char what[96];
        snprintf(what, sizeof what, "left stick X %d, triggers %d and %d (0..32767)", lx, lt, rt);
        check(lx == -32768 && lt == 0 && rt == 32767, what);
        check(SDL_GameControllerRumble(gc, 0x4000, 0x2000, 100) == 0, "rumble asked for");
    }

    struct pad_request d = { .op = PAD_DETACH, .id = (uint32_t)id };
    check(pad_call(&d, sizeof d) == 0, "the fake pad detached");
    check(wait_event(SDL_CONTROLLERDEVICEREMOVED, 2000, NULL), "SDL is told it went");
    if (gc)
        SDL_GameControllerClose(gc);
    SDL_QuitSubSystem(SDL_INIT_GAMECONTROLLER);
}

/* ---- the mouse ------------------------------------------------------- */

/* Move the pointer as vmmdevd does (root): to (x, y) of WIN_POINTER_RANGE,
   or only ask (both WIN_POINTER_QUERY). 1: a window holds it, 0: none,
   negative: refused. */
static int pointer_to(uint32_t x, uint32_t y)
{
    int64_t display = sys_lookup("display");
    if (display < 0)
        return (int)display;
    struct win_pointer_request q = { .op = WIN_POINTER, .x = x, .y = y };
    struct win_pointer_reply r = { .status = RAT_EINVAL };
    int64_t st = sys_call((uint64_t)display, &q, sizeof q, &r, sizeof r);
    if (st < 0 || r.status < 0)
        return st < 0 ? (int)st : (int)r.status;
    return r.captured != 0;
}

/* Motion events for a while: their xrel, yrel summed; the last x, y. */
static int motion(int ms, int *xrel, int *yrel, int *x, int *y)
{
    int n = 0;
    *xrel = *yrel = 0;
    Uint32 end = SDL_GetTicks() + (Uint32)ms;
    while (!SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_Event e;
        if (!SDL_WaitEventTimeout(&e, 20))
            continue;
        if (e.type == SDL_MOUSEMOTION) {
            *xrel += e.motion.xrel;
            *yrel += e.motion.yrel;
            *x = e.motion.x;
            *y = e.motion.y;
            n++;
        }
    }
    return n;
}

static void test_mouse(void)
{
    SDL_Window *win = SDL_CreateWindow("sdltest mouse", SDL_WINDOWPOS_UNDEFINED,
                                       SDL_WINDOWPOS_UNDEFINED, 240, 180, 0);
    check(win != NULL, "mouse: a window");
    if (!win)
        return;
    SDL_Surface *s = SDL_GetWindowSurface(win);
    if (s) {
        SDL_FillRect(s, NULL, 0x404040);
        SDL_UpdateWindowSurface(win);
    }
    Uint32 end = SDL_GetTicks() + 2000;
    while (SDL_GetKeyboardFocus() != win && !SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_PumpEvents();
        SDL_Delay(10);
    }
    check(SDL_GetKeyboardFocus() == win, "mouse: the window has the keys");

    if (pointer_to(WIN_POINTER_QUERY, WIN_POINTER_QUERY) < 0) {
        printf("sdltest: SKIP mouse: not root, cannot move the pointer\n");
        SDL_DestroyWindow(win);
        return;
    }
    check(pointer_to(WIN_POINTER_QUERY, WIN_POINTER_QUERY) == 0, "mouse: nobody holds the pointer");

    check(SDL_SetRelativeMouseMode(SDL_TRUE) == 0 && SDL_GetRelativeMouseMode(),
          "relative mode on");
    int held = pointer_to(WIN_POINTER_QUERY, WIN_POINTER_QUERY);
    check(held == 1, "the display holds the pointer (vmmdevd is told: relative movements)");

    /* The host's mouse moves right and up: two places, a movement. */
    int xr, yr, x = -1, y = -1;
    pointer_to(30000, 30000);
    pointer_to(33000, 28000);
    int n = motion(300, &xr, &yr, &x, &y);
    check(n >= 1 && xr > 0 && yr < 0, "held: the mouse moving right and up comes as xrel > 0, yrel < 0");
    printf("sdltest:   (xrel %d, yrel %d in %d events)\n", xr, yr, n);

    check(SDL_ShowCursor(SDL_DISABLE) >= 0 && SDL_ShowCursor(SDL_QUERY) == SDL_DISABLE,
          "SDL_ShowCursor(SDL_DISABLE)");
    SDL_ShowCursor(SDL_ENABLE);

    check(SDL_SetRelativeMouseMode(SDL_FALSE) == 0 && !SDL_GetRelativeMouseMode(),
          "relative mode off");
    check(pointer_to(WIN_POINTER_QUERY, WIN_POINTER_QUERY) == 0, "the display let go of the pointer");

    SDL_WarpMouseInWindow(win, 50, 40);
    x = y = -1;
    motion(300, &xr, &yr, &x, &y);
    check(x == 50 && y == 40, "SDL_WarpMouseInWindow(50, 40): a motion to there");
    printf("sdltest:   (at %d, %d)\n", x, y);

    /* Relative mode on again, then a second window takes the focus: the
       first one's hold ends, and the new focused one is held instead. */
    SDL_SetRelativeMouseMode(SDL_TRUE);
    SDL_Window *other = SDL_CreateWindow("sdltest other", SDL_WINDOWPOS_UNDEFINED,
                                         SDL_WINDOWPOS_UNDEFINED, 100, 80, 0);
    end = SDL_GetTicks() + 2000;
    while (other && SDL_GetKeyboardFocus() != other && !SDL_TICKS_PASSED(SDL_GetTicks(), end)) {
        SDL_PumpEvents();
        SDL_Delay(10);
    }
    SDL_PumpEvents();
    check(other && SDL_GetKeyboardFocus() == other &&
          pointer_to(WIN_POINTER_QUERY, WIN_POINTER_QUERY) == 1,
          "the focus moves to another window: it holds the pointer then");
    SDL_SetRelativeMouseMode(SDL_FALSE);
    if (other)
        SDL_DestroyWindow(other);
    SDL_DestroyWindow(win);
    SDL_PumpEvents();
    check(pointer_to(WIN_POINTER_QUERY, WIN_POINTER_QUERY) == 0, "the windows gone: nobody holds it");
}

/* The user's layout, for SDL's key codes: a settings folder of our own. */
static void set_layout(void)
{
    mkdir("/tmp/sdltest.cfg", 0700);
    FILE *f = fopen("/tmp/sdltest.cfg/input", "w");
    if (f) {
        fputs("layout=hu\n", f);
        fclose(f);
    }
    setenv("LOCALAPPDATA", "/tmp/sdltest.cfg", 1);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--base")) {
        char *base = SDL_GetBasePath();
        return !base || strcmp(base, "/apps/tests/bin/");
    }
    SDL_version v;
    SDL_GetVersion(&v);
    printf("sdltest: SDL %d.%d.%d\n", v.major, v.minor, v.patch);
    check(v.major == 2 && v.minor == 32, "libSDL2.so is SDL 2.32");

    set_layout();
    int ok = SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER | SDL_INIT_EVENTS) == 0;
    check(ok, "SDL_Init: video, audio, timers, events");
    if (!ok) {
        printf("sdltest: FAILED\n");
        return 1;
    }
    const char *vd = SDL_GetCurrentVideoDriver();
    const char *ad = SDL_GetCurrentAudioDriver();
    check(vd && strcmp(vd, "leptos") == 0 && ad && strcmp(ad, "leptos") == 0,
          "the drivers are LeptOS's");
    SDL_DisplayMode mode;
    check(SDL_GetDesktopDisplayMode(0, &mode) == 0 && mode.w > 0 && mode.h > 0,
          "a display mode: the desktop area");

    check(SDL_GetKeyFromScancode(SDL_SCANCODE_Y) == SDLK_z &&
          SDL_GetKeyFromScancode(SDL_SCANCODE_Z) == SDLK_y &&
          SDL_GetKeyFromScancode(SDL_SCANCODE_GRAVE) == SDLK_0 &&
          SDL_GetKeyFromScancode(SDL_SCANCODE_KP_MULTIPLY) == SDLK_KP_MULTIPLY &&
          SDL_GetKeyFromScancode(SDL_SCANCODE_RETURN) == SDLK_RETURN,
          "the key codes follow the user's layout (hu: Y and Z)");
    remove("/tmp/sdltest.cfg/input");
    rmdir("/tmp/sdltest.cfg");
    test_window();
    test_hidden();
    test_screen_change();
    test_renderer();
    test_gl();
    test_timers();
    test_threads();
    test_audio();
    test_recording();
    test_events();
    test_paths();
    test_mouse();
    test_pads();

    SDL_Quit();
    if (failures) {
        printf("sdltest: FAILED (%d)\n", failures);
        return 1;
    }
    printf("sdltest: PASS all\n");
    return 0;
}
