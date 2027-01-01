/*
 * gears - three meshing gears in SDL 2 + OpenGL 1.1 (libSDL2.so,
 * libGL.so): the demo of our software GL (docs/opengl.md).
 *
 * Each gear is built once into a display list: a ring of teeth with flat
 * faces front and back, lit sides all round, and a lit hole through the
 * middle. One light, smooth shading, the depth test, back faces culled.
 *
 *   gears [-frames N] [-size WxH] [-post CHAIN | -preset N]
 *
 *   -frames N   draw N frames as fast as possible, print the rate, exit
 *               (a benchmark; the boot test runs it)
 *   -size WxH   the window's size (default 480x360)
 *   -post CHAIN a post-processing chain (lglSetPost, docs/opengl.md),
 *               e.g. "fxaa,bloom,vignette"
 *   -preset N   start with preset N (P steps through them)
 *   -check-post CHAIN   exit with 3 at once unless CHAIN is the chain in
 *               force (LEPTOS_GL_POST, through applaunch: gametest)
 *
 * Keys: arrows turn the view, + and - zoom, space pauses, P the next
 * post-processing preset, Esc or q quits.
 * Dragging with the mouse turns the view too. The frame rate is drawn in
 * the corner (with glBitmap) and printed every 5 seconds.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "SDL.h"
#include <GL/gl.h>
#include <GL/lept.h>

#define PI 3.14159265358979f

/* ---- a gear ------------------------------------------------------------- */

/* A gear in the z = +-width/2 slab around the z axis: `teeth` teeth, each
   a trapezoid rising from root radius r1 to tip radius r2; a hole of
   radius r0. Each tooth takes one step of the circle, split in four:
   rising flank, tip, falling flank, gap (the root). */
static void gear(float r0, float r1, float r2, float width, int teeth)
{
    const float step = 2 * PI / teeth, q = step / 4;
    const float zf = width / 2, zb = -width / 2;

    glShadeModel(GL_FLAT);

    /* The faces, front (+z) and back (-z): a strip between the hole and
       the root circle, then each tooth as a quad. */
    for (int side = 0; side < 2; side++) {
        float z = side ? zb : zf;
        glNormal3f(0, 0, side ? -1.0f : 1.0f);
        glBegin(GL_QUAD_STRIP);
        for (int i = 0; i <= teeth * 4; i++) {
            float a = i * q, c = cosf(a), s = sinf(a);
            if (side) {
                glVertex3f(r1 * c, r1 * s, z);
                glVertex3f(r0 * c, r0 * s, z);
            } else {
                glVertex3f(r0 * c, r0 * s, z);
                glVertex3f(r1 * c, r1 * s, z);
            }
        }
        glEnd();
        glBegin(GL_QUADS);
        for (int i = 0; i < teeth; i++) {
            float a = i * step;
            float p[4][2] = {
                { r1 * cosf(a), r1 * sinf(a) },
                { r2 * cosf(a + q), r2 * sinf(a + q) },
                { r2 * cosf(a + 2 * q), r2 * sinf(a + 2 * q) },
                { r1 * cosf(a + 3 * q), r1 * sinf(a + 3 * q) },
            };
            for (int k = 0; k < 4; k++) {
                int j = side ? 3 - k : k;   /* counter-clockwise seen from outside */
                glVertex3f(p[j][0], p[j][1], z);
            }
        }
        glEnd();
    }

    /* The outside: every edge of the outline, a quad from front to back
       with the edge's outward normal. */
    glBegin(GL_QUADS);
    for (int i = 0; i < teeth; i++) {
        float a = i * step;
        float o[5][2] = {
            { r1 * cosf(a), r1 * sinf(a) },
            { r2 * cosf(a + q), r2 * sinf(a + q) },
            { r2 * cosf(a + 2 * q), r2 * sinf(a + 2 * q) },
            { r1 * cosf(a + 3 * q), r1 * sinf(a + 3 * q) },
            { r1 * cosf(a + step), r1 * sinf(a + step) },
        };
        for (int k = 0; k < 4; k++) {
            float dx = o[k + 1][0] - o[k][0], dy = o[k + 1][1] - o[k][1];
            float len = sqrtf(dx * dx + dy * dy);
            if (len <= 0)
                continue;
            glNormal3f(dy / len, -dx / len, 0);
            glVertex3f(o[k][0], o[k][1], zf);
            glVertex3f(o[k][0], o[k][1], zb);
            glVertex3f(o[k + 1][0], o[k + 1][1], zb);
            glVertex3f(o[k + 1][0], o[k + 1][1], zf);
        }
    }
    glEnd();

    /* The hole, smooth: normals point in, to its axis. */
    glShadeModel(GL_SMOOTH);
    glBegin(GL_QUAD_STRIP);
    for (int i = 0; i <= teeth * 4; i++) {
        float a = i * q, c = cosf(a), s = sinf(a);
        glNormal3f(-c, -s, 0);
        glVertex3f(r0 * c, r0 * s, zb);
        glVertex3f(r0 * c, r0 * s, zf);
    }
    glEnd();
}

/* ---- the frame rate in the corner ---------------------------------------- */

/* 5 x 7 glyphs, a byte per row, the top row first, the pixels in bits 7..3. */
static const char glyph_chars[] = "0123456789.fps ";
static const GLubyte glyphs[][7] = {
    { 0x70, 0x88, 0x98, 0xA8, 0xC8, 0x88, 0x70 }, /* 0 */
    { 0x20, 0x60, 0x20, 0x20, 0x20, 0x20, 0x70 }, /* 1 */
    { 0x70, 0x88, 0x08, 0x10, 0x20, 0x40, 0xF8 }, /* 2 */
    { 0xF8, 0x10, 0x20, 0x10, 0x08, 0x88, 0x70 }, /* 3 */
    { 0x10, 0x30, 0x50, 0x90, 0xF8, 0x10, 0x10 }, /* 4 */
    { 0xF8, 0x80, 0xF0, 0x08, 0x08, 0x88, 0x70 }, /* 5 */
    { 0x30, 0x40, 0x80, 0xF0, 0x88, 0x88, 0x70 }, /* 6 */
    { 0xF8, 0x08, 0x10, 0x20, 0x40, 0x40, 0x40 }, /* 7 */
    { 0x70, 0x88, 0x88, 0x70, 0x88, 0x88, 0x70 }, /* 8 */
    { 0x70, 0x88, 0x88, 0x78, 0x08, 0x10, 0x60 }, /* 9 */
    { 0x00, 0x00, 0x00, 0x00, 0x00, 0x60, 0x60 }, /* . */
    { 0x30, 0x48, 0x40, 0xE0, 0x40, 0x40, 0x40 }, /* f */
    { 0x00, 0x00, 0xF0, 0x88, 0xF0, 0x80, 0x80 }, /* p */
    { 0x00, 0x00, 0x78, 0x80, 0x70, 0x08, 0xF0 }, /* s */
    { 0, 0, 0, 0, 0, 0, 0 },                      /* space */
};
static GLuint font_base;

/* One display list per glyph: its bitmap, then a move right. glBitmap
   wants the bottom row first, so each glyph is turned over. */
static void make_font(void)
{
    int n = (int)strlen(glyph_chars);
    font_base = glGenLists(n);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int i = 0; i < n; i++) {
        GLubyte rows[7];
        for (int r = 0; r < 7; r++)
            rows[r] = glyphs[i][6 - r];
        glNewList(font_base + i, GL_COMPILE);
        glBitmap(5, 7, 0, 0, 6, 0, rows);
        glEndList();
    }
}

static void draw_text(int x, int y, const char *text, int win_w, int win_h)
{
    GLubyte ids[32];
    int n = 0;
    for (; *text && n < (int)sizeof ids; text++) {
        const char *at = strchr(glyph_chars, *text);
        if (at && *text)
            ids[n++] = (GLubyte)(at - glyph_chars);
    }
    glPushAttrib(GL_ENABLE_BIT | GL_CURRENT_BIT | GL_LIST_BIT | GL_TRANSFORM_BIT);
    glDisable(GL_LIGHTING);
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, win_w, 0, win_h, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();
    glColor3f(1, 1, 1);
    glRasterPos2i(x, y);
    glListBase(font_base);
    glCallLists(n, GL_UNSIGNED_BYTE, ids);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glPopAttrib();
}

/* ---- the scene ---------------------------------------------------------- */

static GLuint gear_list[3];
static float view_x = 20, view_y = 30, zoom = 1;

static void make_gears(void)
{
    static const GLfloat colour[3][4] = {
        { 0.85f, 0.35f, 0.15f, 1 },     /* copper */
        { 0.20f, 0.65f, 0.55f, 1 },     /* teal */
        { 0.85f, 0.75f, 0.30f, 1 },     /* brass */
    };
    static const float shape[3][5] = { /* hole, root, tip, width, teeth */
        { 1.0f, 3.6f, 4.4f, 1.0f, 20 },
        { 0.5f, 1.6f, 2.4f, 2.0f, 10 },
        { 1.2f, 1.6f, 2.4f, 0.6f, 10 },
    };
    for (int i = 0; i < 3; i++) {
        gear_list[i] = glGenLists(1);
        glNewList(gear_list[i], GL_COMPILE);
        glMaterialfv(GL_FRONT, GL_AMBIENT_AND_DIFFUSE, colour[i]);
        gear(shape[i][0], shape[i][1], shape[i][2], shape[i][3], (int)shape[i][4]);
        glEndList();
    }
}

static void setup(void)
{
    static const GLfloat light_pos[4] = { 5, 5, 10, 0 };
    static const GLfloat ambient[4] = { 0.25f, 0.25f, 0.25f, 1 };
    glLightfv(GL_LIGHT0, GL_POSITION, light_pos);
    glLightModelfv(GL_LIGHT_MODEL_AMBIENT, ambient);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_NORMALIZE);
    glClearColor(0.10f, 0.12f, 0.16f, 1);
    make_gears();
    make_font();
}

static void reshape(int w, int h)
{
    if (h < 1)
        h = 1;
    glViewport(0, 0, w, h);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    float aspect = (float)w / h;
    glFrustum(-aspect, aspect, -1, 1, 5, 60);
    glMatrixMode(GL_MODELVIEW);
}

static void draw(float angle)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glLoadIdentity();
    glTranslatef(0, 0, -40 / zoom);
    glRotatef(view_x, 1, 0, 0);
    glRotatef(view_y, 0, 1, 0);

    /* The big gear drives: 20 teeth against 10, so the small ones turn
       twice as fast, the other way. They sit 6 away, the sum of the
       pitch radii (4 and 2, halfway up the teeth); the offsets put a
       tooth into the big gear's gap on the line between the centres. */
    glPushMatrix();
    glTranslatef(-3, -2, 0);
    glRotatef(angle, 0, 0, 1);
    glCallList(gear_list[0]);
    glPopMatrix();

    glPushMatrix();
    glTranslatef(3, -2, 0);             /* to the right */
    glRotatef(-2 * angle - 9, 0, 0, 1);
    glCallList(gear_list[1]);
    glPopMatrix();

    glPushMatrix();
    glTranslatef(-3, 4, 0);             /* above */
    glRotatef(-2 * angle + 9, 0, 0, 1);
    glCallList(gear_list[2]);
    glPopMatrix();
}

/* ---- post-processing presets --------------------------------------------- */

/* An SDL GL context on LeptOS is an LGLcontext (docs/opengl.md). */
static LGLcontext *glctx;
static char post_label[64];     /* drawn under the frame rate; "" for none */

/* The presets P steps through: libGL's (lglPostPresets), shared with the
   Games app's settings. The gears sit at about distance 0.6 between the
   planes gears gives libGL (5 and 60), where the dof preset focuses. */
static const LGLpostpreset *presets;
static int npresets;
static int cur_preset;

/* Preset i, taken round the list (-1 is the last): its chain set, its
   name drawn. A chain libGL refuses leaves things as they were. */
static void apply_preset(int i)
{
    i %= npresets;
    if (i < 0)
        i += npresets;                   /* C's % keeps the sign: -1 % 7 is -1 */
    if (lglSetPost(glctx, presets[i].chain) < 0) {
        fprintf(stderr, "gears: preset %s refused: %s\n", presets[i].name, presets[i].chain);
        return;
    }
    cur_preset = i;
    if (i == 0)
        post_label[0] = 0;
    else
        snprintf(post_label, sizeof post_label, "post: %s", presets[i].name);
}

/* ---- the program -------------------------------------------------------- */

int main(int argc, char **argv)
{
    int frames_to_run = 0, win_w = 480, win_h = 360, start_preset = 0;
    const char *post = NULL, *check_post = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-frames") && i + 1 < argc) {
            frames_to_run = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "-size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &win_w, &win_h) != 2 || win_w < 16 || win_h < 16) {
                fprintf(stderr, "gears: -size WxH, e.g. 640x480\n");
                return 2;
            }
        } else if (!strcmp(argv[i], "-post") && i + 1 < argc) {
            post = argv[++i];
        } else if (!strcmp(argv[i], "-check-post") && i + 1 < argc) {
            check_post = argv[++i];
        } else if (!strcmp(argv[i], "-preset") && i + 1 < argc) {
            start_preset = atoi(argv[++i]);
        } else {
            fprintf(stderr, "usage: gears [-frames N] [-size WxH] [-post CHAIN | -preset N]\n");
            return 2;
        }
    }

    if (SDL_Init(SDL_INIT_VIDEO) < 0) {
        fprintf(stderr, "gears: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 16);
    SDL_Window *win = SDL_CreateWindow("Gears", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED,
                                       win_w, win_h, SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE);
    SDL_GLContext ctx = win ? SDL_GL_CreateContext(win) : NULL;
    if (!ctx) {
        fprintf(stderr, "gears: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    glctx = (LGLcontext *)ctx;
    if (check_post) {
        int same = !strcmp(lglGetPost(glctx), check_post);
        if (!same)
            fprintf(stderr, "gears: the chain is \"%s\", not \"%s\"\n", lglGetPost(glctx), check_post);
        SDL_GL_DeleteContext(ctx);
        SDL_DestroyWindow(win);
        SDL_Quit();
        return same ? 0 : 3;
    }
    presets = lglPostPresets(&npresets);
    lglSetPostDepth(glctx, 5, 60);      /* glFrustum's planes: the text is drawn in glOrtho */
    if (post) {
        if (lglSetPost(glctx, post) < 0) {
            fprintf(stderr, "gears: -post \"%s\" not taken\n", post);
            return 2;
        }
        snprintf(post_label, sizeof post_label, "post: %s", post);
    } else if (start_preset) {
        apply_preset(start_preset);
    } else if (lglGetPost(glctx)[0]) {
        /* LEPTOS_GL_POST (the Games app's setting, through applaunch) */
        snprintf(post_label, sizeof post_label, "post: %s", lglGetPost(glctx));
    }
    if (!frames_to_run)
        SDL_GL_SetSwapInterval(1);      /* at most 60 a second: the CPU is shared */
    printf("gears: %s, %s\n", (const char *)glGetString(GL_RENDERER),
           (const char *)glGetString(GL_VERSION));

    setup();
    SDL_GL_GetDrawableSize(win, &win_w, &win_h);
    reshape(win_w, win_h);

    float angle = 0;
    int paused = 0, running = 1, dragging = 0;
    int frames = 0, total = 0;
    Uint32 start = SDL_GetTicks(), last = start, mark = start;
    char rate[32] = "";

    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
            case SDL_QUIT:
                running = 0;
                break;
            case SDL_WINDOWEVENT:
                if (ev.window.event == SDL_WINDOWEVENT_RESIZED ||
                    ev.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
                    SDL_GL_GetDrawableSize(win, &win_w, &win_h);
                    reshape(win_w, win_h);
                }
                break;
            case SDL_KEYDOWN:
                switch (ev.key.keysym.sym) {
                case SDLK_ESCAPE: case SDLK_q: running = 0; break;
                case SDLK_SPACE: paused = !paused; break;
                case SDLK_p: apply_preset(cur_preset + 1); break;
                case SDLK_UP: view_x += 5; break;
                case SDLK_DOWN: view_x -= 5; break;
                case SDLK_LEFT: view_y += 5; break;
                case SDLK_RIGHT: view_y -= 5; break;
                case SDLK_PLUS: case SDLK_EQUALS: case SDLK_KP_PLUS:
                    if (zoom < 3) zoom *= 1.1f;
                    break;
                case SDLK_MINUS: case SDLK_KP_MINUS:
                    if (zoom > 0.4f) zoom /= 1.1f;
                    break;
                default: break;
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (ev.button.button == SDL_BUTTON_LEFT)
                    dragging = 1;
                break;
            case SDL_MOUSEBUTTONUP:
                if (ev.button.button == SDL_BUTTON_LEFT)
                    dragging = 0;
                break;
            case SDL_MOUSEMOTION:
                if (dragging) {
                    view_y += ev.motion.xrel * 0.5f;
                    view_x += ev.motion.yrel * 0.5f;
                }
                break;
            default:
                break;
            }
        }

        /* Turn at 70 degrees a second, whatever the frame rate. */
        Uint32 now = SDL_GetTicks();
        if (!paused && !frames_to_run)
            angle = fmodf(angle + (now - last) * 0.07f, 360);
        else if (frames_to_run)
            angle += 2;
        last = now;

        draw(angle);
        if (rate[0])
            draw_text(6, 6, rate, win_w, win_h);
        if (post_label[0])
            draw_text(6, 20, post_label, win_w, win_h);
        SDL_GL_SwapWindow(win);
        frames++;
        total++;

        now = SDL_GetTicks();
        if (now - mark >= 5000) {
            float fps = frames * 1000.0f / (now - mark);
            printf("gears: %d frames in %.1f s = %.1f fps\n", frames, (now - mark) / 1000.0f, fps);
            snprintf(rate, sizeof rate, "%.1f fps", fps);
            frames = 0;
            mark = now;
        } else if (!rate[0] && now - mark >= 1000) {
            snprintf(rate, sizeof rate, "%.1f fps", frames * 1000.0f / (now - mark));
        }
        if (frames_to_run && total >= frames_to_run) {
            float secs = (now - start) / 1000.0f;
            const char *chain = lglGetPost(glctx);
            printf("gears: %d frames at %dx%d in %.2f s = %.1f fps%s%s%s\n", total, win_w, win_h,
                   secs, secs > 0 ? total / secs : 0, chain[0] ? " (post: " : "", chain,
                   chain[0] ? ")" : "");
            running = 0;
        }
    }

    SDL_GL_DeleteContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
