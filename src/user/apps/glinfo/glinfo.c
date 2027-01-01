/*
 * glinfo - everything about LeptOS's OpenGL, in a terminal
 * (docs/opengl.md).
 *
 *   glinfo [-b] [-j]
 *
 *   -b   also a short benchmark: triangles, fill rate, and what each
 *        post-processing effect costs a frame
 *   -j   JSON instead of text
 *
 * What GL says of itself (glGetString, gluGetString), its limits (glGet),
 * the buffers a context can have (<GL/lept.h>), the post-processing
 * effects (lglPostEffects) and whether LEPTOS_GL_POST is taken. It draws
 * into a context with no window, so it runs anywhere: over telnet, at
 * boot, in a script.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <GL/gl.h>
#include <GL/glu.h>
#include <GL/lept.h>

#define BENCH_W 480
#define BENCH_H 360

/* ---- JSON out ------------------------------------------------------------ */

/* A small writer: each call puts the comma before itself when something
   came before it at the same level. key is NULL inside an array. */
static int json;
static int jlevel, jcomma[16];

static void jstring(const char *s)
{
    putchar('"');
    for (; *s; s++)
    {
        if (*s == '"' || *s == '\\')
            printf("\\%c", *s);
        else if ((unsigned char)*s < 0x20)
            printf("\\u%04x", *s);
        else
            putchar(*s);
    }
    putchar('"');
}

static void jkey(const char *key)
{
    if (jcomma[jlevel])
        putchar(',');
    jcomma[jlevel] = 1;
    printf("\n%*s", 2 * jlevel, "");
    if (key)
    {
        jstring(key);
        printf(": ");
    }
}

static void jopen(const char *key, char bracket)
{
    jkey(key);
    putchar(bracket);
    jcomma[++jlevel] = 0;
}

static void jclose(char bracket)
{
    jlevel--;
    printf("\n%*s%c", 2 * jlevel, "", bracket);
}

static void jstr(const char *key, const char *s)
{
    jkey(key);
    jstring(s ? s : "");
}

static void jnum(const char *key, double v)
{
    jkey(key);
    printf("%.10g", v);
}

static void jbool(const char *key, int v)
{
    jkey(key);
    printf(v ? "true" : "false");
}

/* ---- text out ------------------------------------------------------------ */

static void heading(const char *s)
{
    printf("%s\n", s);
}

static void row(const char *name, const char *value)
{
    printf("  %-34s %s\n", name, value);
}

/* ---- what GL says of itself ---------------------------------------------- */

static void strings(void)
{
    const char *vendor = (const char *)glGetString(GL_VENDOR);
    const char *renderer = (const char *)glGetString(GL_RENDERER);
    const char *version = (const char *)glGetString(GL_VERSION);
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    const char *glu = (const char *)gluGetString(GLU_VERSION);
    const char *gluext = (const char *)gluGetString(GLU_EXTENSIONS);
    if (json)
    {
        jstr("vendor", vendor);
        jstr("renderer", renderer);
        jstr("version", version);
        jstr("glu_version", glu);
        jopen("extensions", '[');
        char buf[1024];
        snprintf(buf, sizeof buf, "%s", ext ? ext : "");
        for (char *e = strtok(buf, " "); e; e = strtok(NULL, " "))
            jstr(NULL, e);
        jclose(']');
        jopen("glu_extensions", '[');
        snprintf(buf, sizeof buf, "%s", gluext ? gluext : "");
        for (char *e = strtok(buf, " "); e; e = strtok(NULL, " "))
            jstr(NULL, e);
        jclose(']');
        return;
    }
    heading("OpenGL");
    row("vendor", vendor);
    row("renderer", renderer);
    row("version", version);
    row("GLU version", glu);
    row("extensions", ext && *ext ? "" : "(none)");
    char buf[1024];
    snprintf(buf, sizeof buf, "%s", ext ? ext : "");
    for (char *e = strtok(buf, " "); e; e = strtok(NULL, " "))
        printf("    %s\n", e);
    row("GLU extensions", gluext && *gluext ? gluext : "(none)");
}

/* ---- the limits ---------------------------------------------------------- */

/* One glGet: `count` values (1 or 2); with two, `sep` goes between them
   in text: " x " for a size, ".." for a range. */
struct limit
{
    const char *name;
    GLenum e;
    int count;
    const char *sep;
};

static const struct limit limits[] = {
    {"GL_MAX_TEXTURE_SIZE", GL_MAX_TEXTURE_SIZE, 1, NULL},
    {"GL_MAX_TEXTURE_UNITS_ARB", GL_MAX_TEXTURE_UNITS_ARB, 1, NULL},
    {"GL_MAX_VIEWPORT_DIMS", GL_MAX_VIEWPORT_DIMS, 2, " x "},
    {"GL_MAX_LIGHTS", GL_MAX_LIGHTS, 1, NULL},
    {"GL_MAX_CLIP_PLANES", GL_MAX_CLIP_PLANES, 1, NULL},
    {"GL_MAX_MODELVIEW_STACK_DEPTH", GL_MAX_MODELVIEW_STACK_DEPTH, 1, NULL},
    {"GL_MAX_PROJECTION_STACK_DEPTH", GL_MAX_PROJECTION_STACK_DEPTH, 1, NULL},
    {"GL_MAX_TEXTURE_STACK_DEPTH", GL_MAX_TEXTURE_STACK_DEPTH, 1, NULL},
    {"GL_MAX_ATTRIB_STACK_DEPTH", GL_MAX_ATTRIB_STACK_DEPTH, 1, NULL},
    {"GL_MAX_CLIENT_ATTRIB_STACK_DEPTH", GL_MAX_CLIENT_ATTRIB_STACK_DEPTH, 1, NULL},
    {"GL_MAX_NAME_STACK_DEPTH", GL_MAX_NAME_STACK_DEPTH, 1, NULL},
    {"GL_MAX_LIST_NESTING", GL_MAX_LIST_NESTING, 1, NULL},
    {"GL_MAX_EVAL_ORDER", GL_MAX_EVAL_ORDER, 1, NULL},
    {"GL_MAX_PIXEL_MAP_TABLE", GL_MAX_PIXEL_MAP_TABLE, 1, NULL},
    {"GL_POINT_SIZE_RANGE", GL_POINT_SIZE_RANGE, 2, ".."},
    {"GL_POINT_SIZE_GRANULARITY", GL_POINT_SIZE_GRANULARITY, 1, NULL},
    {"GL_LINE_WIDTH_RANGE", GL_LINE_WIDTH_RANGE, 2, ".."},
    {"GL_LINE_WIDTH_GRANULARITY", GL_LINE_WIDTH_GRANULARITY, 1, NULL},
    {"GL_SUBPIXEL_BITS", GL_SUBPIXEL_BITS, 1, NULL},
    {"GL_RED_BITS", GL_RED_BITS, 1, NULL},
    {"GL_GREEN_BITS", GL_GREEN_BITS, 1, NULL},
    {"GL_BLUE_BITS", GL_BLUE_BITS, 1, NULL},
    {"GL_ALPHA_BITS", GL_ALPHA_BITS, 1, NULL},
    {"GL_DEPTH_BITS", GL_DEPTH_BITS, 1, NULL},
    {"GL_STENCIL_BITS", GL_STENCIL_BITS, 1, NULL},
    {"GL_ACCUM_RED_BITS", GL_ACCUM_RED_BITS, 1, NULL},
    {"GL_AUX_BUFFERS", GL_AUX_BUFFERS, 1, NULL},
};
#define LIMITS (int)(sizeof limits / sizeof limits[0])

/*
 * The limits, each asked of GL (the user's piece, co-op): text rows, or a
 * JSON object of numbers and [a, b] pairs. An enum this libGL does not
 * know sets GL_INVALID_ENUM: "(not known)" in text, left out of JSON.
 */
static void print_limits(void)
{
    if (json) {
        jopen("limits", '{');
    } else {
        heading("Limits (glGet)");
    }

    for (int i = 0; i < LIMITS; i++) {
        char value[255];
        const struct limit* l = &limits[i];
        int v[2] = {0, 0};
        glGetIntegerv(l->e, v);
        value[0] = 0;

        if (!json) {
            if (glGetError() != GL_NO_ERROR) {
                snprintf(value, sizeof(value), "(not known)");
            } else {
                if (l->count == 1)
                    snprintf(value, sizeof(value), "%i", v[0]);
                else if (l->count == 2)
                    snprintf(value, sizeof(value), "%i%s%i", v[0], l->sep, v[1]);
            }

            row(l->name, value);
        } else if (glGetError() == GL_NO_ERROR) {
            if (l->count == 1) {
                jnum(l->name, v[0]);
            }

            if (l->count == 2) {
                jopen(l->name, '[');
                jnum(NULL, v[0]);
                jnum(NULL, v[1]);
                jclose(']');
            }
        }
    }
    
    if (json) {
        jclose('}');
    }
}

/* ---- contexts ------------------------------------------------------------ */

static void contexts(void)
{
    if (json)
    {
        jopen("contexts", '{');
        jstr("color", "8 bits a channel, 0xAARRGGBB");
        jnum("depth_bits", 24);
        jstr("depth", "float, with LGL_DEPTH (SDL_GL_DEPTH_SIZE)");
        jnum("stencil_bits", 8);
        jstr("stencil", "with LGL_STENCIL (SDL_GL_STENCIL_SIZE)");
        jbool("accum", 0);
        jbool("double_buffer", 1);
        jnum("threads", lglGetThreads());
        jstr("LEPTOS_GL_THREADS", getenv("LEPTOS_GL_THREADS") ? getenv("LEPTOS_GL_THREADS") : "");
        jclose('}');
        return;
    }
    heading("Contexts (<GL/lept.h>, SDL_GL_*)");
    row("colour", "8 bits a channel, 0xAARRGGBB");
    row("depth", "24-bit float, with LGL_DEPTH");
    row("stencil", "8 bits, with LGL_STENCIL");
    row("accumulation, aux, index", "none");
    row("double buffering", "lglSwapWindow / SDL_GL_SwapWindow");
    char threads[96];
    const char *env = getenv("LEPTOS_GL_THREADS");
    snprintf(threads, sizeof threads, "%d%s%s%s", lglGetThreads(),
             env && *env ? " (LEPTOS_GL_THREADS=" : " (the processors running)",
             env && *env ? env : "", env && *env ? ")" : "");
    row("drawing threads", threads);
}

/* ---- post-processing ----------------------------------------------------- */

static void post(LGLcontext *ctx)
{
    const char *env = getenv("LEPTOS_GL_POST");
    const char *taken = lglGetPost(ctx);
    int n;
    const LGLposteffect *e = lglPostEffects(&n);
    if (json)
    {
        jopen("post", '{');
        jstr("LEPTOS_GL_POST", env ? env : "");
        jbool("taken", env && *env && *taken);
        jopen("effects", '[');
        for (int i = 0; i < n; i++)
        {
            jopen(NULL, '{');
            jstr("name", e[i].name);
            if (e[i].value)
            {
                jnum("min", e[i].min);
                jnum("max", e[i].max);
                jnum("default", e[i].def);
                jbool("whole", e[i].whole);
            }
            jbool("needs_depth", e[i].needs_depth);
            if (e[i].more)
                jstr("more", e[i].more);
            jstr("what", e[i].what);
            jclose('}');
        }
        jclose(']');
        jclose('}');
        return;
    }
    heading("Post-processing (lglSetPost)");
    char buf[256];
    if (!env || !*env)
        snprintf(buf, sizeof buf, "(not set)");
    else
        snprintf(buf, sizeof buf, "\"%s\": %s", env, *taken ? "taken" : "NOT taken");
    row("LEPTOS_GL_POST", buf);
    printf("  effects, in the order they run:\n");
    for (int i = 0; i < n; i++)
    {
        char range[64] = "";
        if (e[i].value)
            snprintf(range, sizeof range, e[i].whole ? ":%.0f..%.0f (%.0f)" : ":%g..%g (%g)",
                     e[i].min, e[i].max, e[i].def);
        printf("    %-11s %-16s %s%s\n", e[i].name, range, e[i].what,
               e[i].needs_depth ? " [needs depth]" : "");
        if (e[i].more)
            printf("    %-11s %-16s then %s\n", "", "", e[i].more);
    }
}

/* ---- benchmark ----------------------------------------------------------- */

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* Runs fn until at least 0.3 s have gone by; seconds a call. */
static double timed(void (*fn)(void))
{
    fn(); /* once to warm up */
    int n = 0;
    double t0 = now(), t;
    do
    {
        fn();
        glFinish();
        n++;
    } while ((t = now() - t0) < 0.3);
    return t / n;
}

static GLUquadric *quad;
static GLuint tex;
static uint32_t *picture;
static LGLcontext *bench_ctx;

/* Two lit, smooth spheres of 48 x 32 slices: 6144 triangles. */
static void draw_spheres(void)
{
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    gluPerspective(45, (double)BENCH_W / BENCH_H, 1, 50);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glTranslatef(-1.2f, 0, -6);
    gluSphere(quad, 1, 48, 32);
    glTranslatef(2.4f, 0, 0);
    gluSphere(quad, 1, 48, 32);
    glDisable(GL_LIGHTING);
}

/* The whole picture covered 8 times by one quad (texture as set). */
static void fill(void)
{
    glDisable(GL_DEPTH_TEST);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    for (int i = 0; i < 8; i++)
    {
        glBegin(GL_QUADS);
        glColor3f(0.2f + i * 0.1f, 0.5f, 0.7f);
        glTexCoord2f(0, 0); glVertex2f(-1, -1);
        glTexCoord2f(4, 0); glVertex2f(1, -1);
        glTexCoord2f(4, 4); glVertex2f(1, 1);
        glTexCoord2f(0, 4); glVertex2f(-1, 1);
        glEnd();
    }
}

static void fill_textured(void)
{
    glEnable(GL_TEXTURE_2D);
    fill();
    glDisable(GL_TEXTURE_2D);
}

static void copy_out(void)
{
    lglCopyToXRGB(bench_ctx, picture, BENCH_W, BENCH_W, BENCH_H);
}

static void bench_row(const char *what, double value, const char *unit, const char *key)
{
    if (json)
        jnum(key, value);
    else
    {
        char buf[64];
        snprintf(buf, sizeof buf, "%.1f %s", value, unit);
        row(what, buf);
    }
}

static int benchmark(void)
{
    bench_ctx = lglCreateContext(BENCH_W, BENCH_H, LGL_DEPTH);
    picture = malloc((size_t)BENCH_W * BENCH_H * 4);
    quad = gluNewQuadric();
    if (!bench_ctx || !picture || !quad || lglMakeCurrent(bench_ctx) < 0)
    {
        fprintf(stderr, "glinfo: no memory for the benchmark\n");
        return -1;
    }
    lglSetPost(bench_ctx, NULL); /* the effects are timed one by one below */

    static uint32_t checker[64 * 64];
    for (int i = 0; i < 64 * 64; i++)
        checker[i] = ((i / 64 / 8 + i % 64 / 8) & 1) ? 0xFFFFFFFF : 0xFF404040;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 64, 64, 0, GL_RGBA, GL_UNSIGNED_BYTE, checker);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    double pixels = 8.0 * BENCH_W * BENCH_H;
    double t_tri = timed(draw_spheres);
    double t_fill = timed(fill);
    double t_tex = timed(fill_textured);
    /* The same on one thread: what the bands (lglSetThreads) buy. */
    int threads = lglGetThreads();
    double t1_tri = 0, t1_fill = 0, t1_tex = 0;
    if (threads > 1)
    {
        lglSetThreads(1);
        t1_tri = timed(draw_spheres);
        t1_fill = timed(fill);
        t1_tex = timed(fill_textured);
        lglSetThreads(0);
    }
    draw_spheres(); /* the picture the effects work on */

    if (json)
        jopen("benchmark", '{');
    else
    {
        char buf[64];
        snprintf(buf, sizeof buf, "Benchmark (%dx%d)", BENCH_W, BENCH_H);
        heading(buf);
    }
    bench_row("triangles, lit and smooth", 6144 / t_tri / 1000, "thousand/s", "triangles_k_per_s");
    bench_row("fill, flat colour", pixels / t_fill / 1e6, "Mpixels/s", "fill_mpixels_per_s");
    bench_row("fill, textured (bilinear)", pixels / t_tex / 1e6, "Mpixels/s", "textured_mpixels_per_s");
    if (json)
        jnum("threads", threads);
    else
    {
        char buf[64];
        snprintf(buf, sizeof buf, "%d", threads);
        row("drawing threads", buf);
    }
    if (threads > 1)
    {
        bench_row("  triangles, 1 thread", 6144 / t1_tri / 1000, "thousand/s", "triangles_k_per_s_1");
        bench_row("  fill, 1 thread", pixels / t1_fill / 1e6, "Mpixels/s", "fill_mpixels_per_s_1");
        bench_row("  textured, 1 thread", pixels / t1_tex / 1e6, "Mpixels/s", "textured_mpixels_per_s_1");
        bench_row("  speedup, textured fill", t1_tex / t_tex, "times", "textured_speedup");
    }

    if (json)
        jopen("post_ms", '{');
    else
        printf("  post-processing, ms a frame:\n");
    int n;
    const LGLposteffect *e = lglPostEffects(&n);
    for (int i = -1; i < n; i++)
    {
        const char *name = i < 0 ? "" : e[i].name;
        lglSetPost(bench_ctx, name);
        double ms = timed(copy_out) * 1000;
        if (json)
            jnum(i < 0 ? "copy" : name, ms);
        else
            printf("    %-11s %6.2f\n", i < 0 ? "(the copy)" : name, ms);
    }
    if (json)
    {
        jclose('}');
        jclose('}');
    }
    gluDeleteQuadric(quad);
    glDeleteTextures(1, &tex);
    lglDestroyContext(bench_ctx);
    free(picture);
    return 0;
}

/* ---- the program --------------------------------------------------------- */

int main(int argc, char **argv)
{
    int bench = 0;
    for (int i = 1; i < argc; i++)
    {
        if (!strcmp(argv[i], "-b"))
            bench = 1;
        else if (!strcmp(argv[i], "-j"))
            json = 1;
        else
        {
            fprintf(stderr, "usage: glinfo [-b] [-j]\n"
                            "  -b  also a short benchmark\n"
                            "  -j  JSON\n");
            return 2;
        }
    }

    /* A small context with every buffer, so GL_DEPTH_BITS and
       GL_STENCIL_BITS say what a context can have, and a LEPTOS_GL_POST
       with fog or dof can be taken. */
    LGLcontext *ctx = lglCreateContext(64, 64, LGL_DEPTH | LGL_STENCIL);
    if (!ctx || lglMakeCurrent(ctx) < 0)
    {
        fprintf(stderr, "glinfo: no GL context\n");
        return 1;
    }

    if (json)
        jopen(NULL, '{');
    strings();
    if (!json)
        putchar('\n');
    print_limits();
    if (!json)
        putchar('\n');
    contexts();
    if (!json)
        putchar('\n');
    post(ctx);
    int status = 0;
    if (bench)
    {
        if (!json)
            putchar('\n');
        status = benchmark() < 0;
        lglMakeCurrent(ctx);
    }
    if (json)
    {
        jclose('}');
        putchar('\n');
    }
    lglDestroyContext(ctx);
    return status;
}
