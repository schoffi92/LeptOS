/*
 * sdldemo - a small SDL 2 program on LeptOS (docs/sdl2.md): balls bounce
 * around a resizable window, drawn with an SDL_Renderer, and each bounce
 * beeps, at the ball's own pitch, through SDL's audio callback.
 *
 * Written as for any platform SDL runs on: nothing in it is LeptOS's.
 *
 *   click        a new ball where you clicked
 *   Space        a new ball;  Backspace  one fewer
 *   M            sound off/on
 *   F or F11     fullscreen (the desktop area) and back
 *   Esc          quit (so does the close box)
 *
 * A game controller (SDL_GameController), plugged in before or while it
 * runs: its left stick steers the white ball, A adds a ball (and rumbles
 * a little), B takes one away, Back quits. A panel in the corner shows
 * the controller: both sticks, the triggers, and its buttons lit when
 * held.
 */
#include <stdlib.h>

#include "SDL.h"

#define BALL_SIZE   32
#define MAX_BALLS   64
#define RATE        22050
#define MAX_BEEPS   8

struct ball {
    float x, y, vx, vy;                     /* top-left; pixels per second */
    Uint8 r, g, b;
    float pitch;                            /* its beep, Hz */
};

static struct ball balls[MAX_BALLS];
static int nballs;

/* ---- the game controller ---------------------------------------------- */

static SDL_GameController *pad;
static float px = 100, py = 100;            /* the white ball */

static void pad_open_first(void)
{
    for (int i = 0; i < SDL_NumJoysticks() && !pad; i++)
        if (SDL_IsGameController(i)) {
            pad = SDL_GameControllerOpen(i);
            if (pad)
                SDL_Log("sdldemo: controller '%s'", SDL_GameControllerName(pad));
        }
}

/* A stick at (cx, cy): its square, and a dot where it points. */
static void draw_stick(SDL_Renderer *ren, int cx, int cy, Sint16 ax, Sint16 ay)
{
    SDL_Rect box = { cx - 24, cy - 24, 48, 48 };
    SDL_SetRenderDrawColor(ren, 0x60, 0x68, 0x80, 0xFF);
    SDL_RenderDrawRect(ren, &box);
    SDL_Rect dot = { cx + ax * 20 / 32768 - 4, cy + ay * 20 / 32768 - 4, 8, 8 };
    SDL_SetRenderDrawColor(ren, 0xF0, 0xF0, 0xF0, 0xFF);
    SDL_RenderFillRect(ren, &dot);
}

static void draw_pad(SDL_Renderer *ren, int w)
{
    if (!pad)
        return;
    int x0 = w - 200, y0 = 10;
    SDL_Rect panel = { x0, y0, 190, 120 };
    SDL_SetRenderDrawColor(ren, 0x10, 0x12, 0x1A, 0xFF);
    SDL_RenderFillRect(ren, &panel);
    draw_stick(ren, x0 + 34, y0 + 40,
               SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX),
               SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY));
    draw_stick(ren, x0 + 156, y0 + 40,
               SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTX),
               SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTY));
    for (int t = 0; t < 2; t++) {           /* triggers: 0..32767 */
        int v = SDL_GameControllerGetAxis(pad, t ? SDL_CONTROLLER_AXIS_TRIGGERRIGHT
                                                 : SDL_CONTROLLER_AXIS_TRIGGERLEFT);
        SDL_Rect bar = { x0 + 74 + t * 34, y0 + 64 - v * 48 / 32768, 8, v * 48 / 32768 };
        SDL_SetRenderDrawColor(ren, 0xE0, 0x80, 0x30, 0xFF);
        SDL_RenderFillRect(ren, &bar);
    }
    /* A B X Y, shoulders, Back Guide Start, sticks pressed, the D-pad, Misc */
    static const SDL_GameControllerButton order[] = {
        SDL_CONTROLLER_BUTTON_A, SDL_CONTROLLER_BUTTON_B, SDL_CONTROLLER_BUTTON_X,
        SDL_CONTROLLER_BUTTON_Y, SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
        SDL_CONTROLLER_BUTTON_RIGHTSHOULDER, SDL_CONTROLLER_BUTTON_BACK,
        SDL_CONTROLLER_BUTTON_GUIDE, SDL_CONTROLLER_BUTTON_START,
        SDL_CONTROLLER_BUTTON_LEFTSTICK, SDL_CONTROLLER_BUTTON_RIGHTSTICK,
        SDL_CONTROLLER_BUTTON_DPAD_UP, SDL_CONTROLLER_BUTTON_DPAD_DOWN,
        SDL_CONTROLLER_BUTTON_DPAD_LEFT, SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
        SDL_CONTROLLER_BUTTON_MISC1,
    };
    for (int i = 0; i < (int)(sizeof order / sizeof order[0]); i++) {
        SDL_Rect b = { x0 + 8 + (i % 8) * 22, y0 + 76 + (i / 8) * 20, 16, 14 };
        int held = SDL_GameControllerGetButton(pad, order[i]);
        SDL_SetRenderDrawColor(ren, held ? 0x40 : 0x30, held ? 0xE0 : 0x34, held ? 0x60 : 0x48, 0xFF);
        SDL_RenderFillRect(ren, &b);
    }
}

static void move_player(float dt, int w, int h)
{
    if (!pad)
        return;
    float ax = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX) / 32768.0f;
    float ay = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY) / 32768.0f;
    if (ax > -0.2f && ax < 0.2f)
        ax = 0;                             /* a dead zone */
    if (ay > -0.2f && ay < 0.2f)
        ay = 0;
    px += ax * 400 * dt;
    py += ay * 400 * dt;
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px > w - BALL_SIZE) px = (float)(w - BALL_SIZE);
    if (py > h - BALL_SIZE) py = (float)(h - BALL_SIZE);
}

/* ---- sound: short beeps, mixed in SDL's audio thread ------------------ */

struct beep {
    float phase, step;                      /* radians, per sample */
    int left;                               /* samples to go */
};

static struct beep beeps[MAX_BEEPS];        /* guarded by SDL_LockAudioDevice */
static SDL_AudioDeviceID audio;
static int muted;

static void mix(void *userdata, Uint8 *stream, int len)
{
    (void)userdata;
    Sint16 *out = (Sint16 *)stream;
    int n = len / 2;
    for (int i = 0; i < n; i++) {
        float v = 0;
        for (int b = 0; b < MAX_BEEPS; b++) {
            struct beep *p = &beeps[b];
            if (p->left <= 0)
                continue;
            float env = p->left < 2000 ? p->left / 2000.0f : 1.0f;     /* fade out */
            v += SDL_sinf(p->phase) * env * 0.15f;
            p->phase += p->step;
            if (p->phase > 6.2831853f)
                p->phase -= 6.2831853f;
            p->left--;
        }
        if (v > 1)
            v = 1;
        if (v < -1)
            v = -1;
        out[i] = (Sint16)(v * 32000);
    }
}

static void beep(float pitch)
{
    if (!audio || muted)
        return;
    SDL_LockAudioDevice(audio);
    int slot = 0;
    for (int b = 1; b < MAX_BEEPS; b++)     /* a free one, else the oldest */
        if (beeps[b].left < beeps[slot].left)
            slot = b;
    beeps[slot].phase = 0;
    beeps[slot].step = 2 * 3.14159265f * pitch / RATE;
    beeps[slot].left = RATE / 8;            /* 125 ms */
    SDL_UnlockAudioDevice(audio);
}

/* ---- balls ------------------------------------------------------------- */

static float frand(float lo, float hi)
{
    return lo + (hi - lo) * (float)rand() / (float)RAND_MAX;
}

static void add_ball(float x, float y)
{
    static const float scale[] = { 261.6f, 293.7f, 329.6f, 392.0f, 440.0f, 523.3f, 587.3f, 659.3f };
    if (nballs == MAX_BALLS)
        return;
    struct ball *b = &balls[nballs++];
    b->x = x - BALL_SIZE / 2;
    b->y = y - BALL_SIZE / 2;
    float speed = frand(120, 320), angle = frand(0, 6.2831853f);
    b->vx = SDL_cosf(angle) * speed;
    b->vy = SDL_sinf(angle) * speed;
    b->r = (Uint8)frand(80, 255);
    b->g = (Uint8)frand(80, 255);
    b->b = (Uint8)frand(80, 255);
    b->pitch = scale[rand() % (int)SDL_arraysize(scale)];
}

static void move_balls(float dt, int w, int h)
{
    for (int i = 0; i < nballs; i++) {
        struct ball *b = &balls[i];
        int bounced = 0;
        b->x += b->vx * dt;
        b->y += b->vy * dt;
        if (b->x < 0)                    { b->x = 0; b->vx = SDL_fabsf(b->vx); bounced = 1; }
        if (b->x > w - BALL_SIZE)        { b->x = (float)(w - BALL_SIZE); b->vx = -SDL_fabsf(b->vx); bounced = 1; }
        if (b->y < 0)                    { b->y = 0; b->vy = SDL_fabsf(b->vy); bounced = 1; }
        if (b->y > h - BALL_SIZE)        { b->y = (float)(h - BALL_SIZE); b->vy = -SDL_fabsf(b->vy); bounced = 1; }
        if (bounced)
            beep(b->pitch);
    }
}

/* A white ball with a soft edge and a highlight, in a texture: each ball
   tints it with its colour (SDL_SetTextureColorMod). */
static SDL_Texture *make_ball(SDL_Renderer *ren)
{
    SDL_Texture *t = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC,
                                       BALL_SIZE, BALL_SIZE);
    if (!t)
        return NULL;
    Uint32 px[BALL_SIZE * BALL_SIZE];
    float c = (BALL_SIZE - 1) / 2.0f, rad = BALL_SIZE / 2.0f;
    for (int y = 0; y < BALL_SIZE; y++) {
        for (int x = 0; x < BALL_SIZE; x++) {
            float dx = x - c, dy = y - c;
            float d = SDL_sqrtf(dx * dx + dy * dy);
            float a = rad - d;                          /* 1 px of soft edge */
            a = a < 0 ? 0 : a > 1 ? 1 : a;
            float hx = dx + rad * 0.35f, hy = dy + rad * 0.35f;
            float light = 1.0f - SDL_sqrtf(hx * hx + hy * hy) / (rad * 2.2f);
            light = light < 0.35f ? 0.35f : light;
            Uint32 l = (Uint32)(light * 255);
            px[y * BALL_SIZE + x] = (Uint32)(a * 255) << 24 | l << 16 | l << 8 | l;
        }
    }
    SDL_UpdateTexture(t, NULL, px, BALL_SIZE * 4);
    SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
    return t;
}

static void draw(SDL_Renderer *ren, SDL_Texture *ball, int w, int h)
{
    SDL_SetRenderDrawColor(ren, 0x18, 0x1C, 0x28, 0xFF);
    SDL_RenderClear(ren);
    SDL_SetRenderDrawColor(ren, 0x26, 0x2C, 0x3C, 0xFF);
    for (int x = 0; x < w; x += 40)
        SDL_RenderDrawLine(ren, x, 0, x, h);
    for (int y = 0; y < h; y += 40)
        SDL_RenderDrawLine(ren, 0, y, w, y);
    for (int i = 0; i < nballs; i++) {
        struct ball *b = &balls[i];
        SDL_Rect dst = { (int)b->x, (int)b->y, BALL_SIZE, BALL_SIZE };
        SDL_SetTextureColorMod(ball, b->r, b->g, b->b);
        SDL_RenderCopy(ren, ball, NULL, &dst);
    }
    if (pad) {
        SDL_Rect dst = { (int)px, (int)py, BALL_SIZE, BALL_SIZE };
        SDL_SetTextureColorMod(ball, 0xFF, 0xFF, 0xFF);
        SDL_RenderCopy(ren, ball, NULL, &dst);
    }
    draw_pad(ren, w);
    SDL_RenderPresent(ren);
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_TIMER | SDL_INIT_GAMECONTROLLER) < 0) {
        SDL_Log("sdldemo: SDL_Init: %s", SDL_GetError());
        return 1;
    }
    SDL_Window *win = SDL_CreateWindow("SDL demo", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       640, 480, SDL_WINDOW_RESIZABLE);
    SDL_Renderer *ren = win ? SDL_CreateRenderer(win, -1, 0) : NULL;
    SDL_Texture *ball = ren ? make_ball(ren) : NULL;
    if (!ball) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "SDL demo", SDL_GetError(), NULL);
        SDL_Quit();
        return 1;
    }

    SDL_AudioSpec want, have;
    SDL_zero(want);
    want.freq = RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 1;
    want.samples = 512;
    want.callback = mix;
    audio = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (audio)
        SDL_PauseAudioDevice(audio, 0);
    else
        SDL_Log("sdldemo: no sound: %s", SDL_GetError());

    srand(SDL_GetTicks() ^ 0x5D1D);
    for (int i = 0; i < 8; i++)
        add_ball(320, 240);
    pad_open_first();

    int running = 1, fullscreen = 0;
    Uint32 last = SDL_GetTicks();
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_QUIT:
                running = 0;
                break;
            case SDL_CONTROLLERDEVICEADDED:
                pad_open_first();
                break;
            case SDL_CONTROLLERDEVICEREMOVED:
                if (pad && e.cdevice.which ==
                               SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad))) {
                    SDL_GameControllerClose(pad);
                    pad = NULL;
                    pad_open_first();       /* another one, if there is */
                }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
                if (e.cbutton.button == SDL_CONTROLLER_BUTTON_A) {
                    add_ball(px, py);
                    SDL_GameControllerRumble(pad, 0x6000, 0x6000, 120);
                } else if (e.cbutton.button == SDL_CONTROLLER_BUTTON_B && nballs > 0) {
                    nballs--;
                } else if (e.cbutton.button == SDL_CONTROLLER_BUTTON_BACK) {
                    running = 0;
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.button == SDL_BUTTON_LEFT)
                    add_ball((float)e.button.x, (float)e.button.y);
                break;
            case SDL_KEYDOWN:
                switch (e.key.keysym.sym) {
                case SDLK_ESCAPE:    running = 0; break;
                case SDLK_SPACE:     add_ball(frand(50, 300), frand(50, 300)); break;
                case SDLK_BACKSPACE: if (nballs > 0) nballs--; break;
                case SDLK_m:         muted = !muted; break;
                case SDLK_f:
                case SDLK_F11:
                    fullscreen = !fullscreen;
                    SDL_SetWindowFullscreen(win, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    break;
                default:
                    break;
                }
                break;
            default:
                break;
            }
        }

        Uint32 now = SDL_GetTicks();
        float dt = (now - last) / 1000.0f;
        last = now;
        if (dt > 0.1f)
            dt = 0.1f;                      /* after a pause, no jump */
        int w, h;
        SDL_GetRendererOutputSize(ren, &w, &h);
        move_balls(dt, w, h);
        move_player(dt, w, h);
        draw(ren, ball, w, h);

        Uint32 spent = SDL_GetTicks() - now;
        if (spent < 16)
            SDL_Delay(16 - spent);          /* about 60 frames a second */
    }

    if (audio)
        SDL_CloseAudioDevice(audio);
    if (pad)
        SDL_GameControllerClose(pad);
    SDL_DestroyTexture(ball);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
